/*
 * wk_explain against the real send. Windows only.
 *
 *   - Nothing sent: every explanation of every kind of target, then each target is still running with nothing in its
 *     marker file, and no process was started (the helper is one; this test and its children are in a job that counts).
 *   - No drift: for each kind of target, signal and set of options, the explanation and then the send itself. What the
 *     explanation says is what the send does: the status, the method, the reason, the error and the notes, and
 *     whether the target got something. Where the explanation is unsure, the send's result is the one known for that
 *     kind of target.
 *   - The same with no helper in the helper folder, and for a target that refuses the rights a send needs.
 *   - A window of a program with a higher integrity level than the caller: unsure, and Windows refuses the send (on
 *     Server Core it lets it through). The caller is the command line, started one level below this test and its
 *     targets.
 *   - The command line's --explain: its exit codes, and its text and --json output.
 *
 * Usage: wk_explain_test.exe <wk_ctrl_child.exe> <wk_gui_child.exe> <windows-kill.exe> <scratch dir>
 *   The children may be of another architecture than this test and its library.
 */
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "windows_kill.h"
#include "send_helpers.hpp"
#include "test_support.hpp"

using namespace wk_test;

namespace {

std::wstring g_ctrl_child;
std::wstring g_gui_child;
std::wstring g_dir;

/* A kind of target, and what the helper method answers for it (only the attempt can tell, so an explanation can't). */
struct Kind {
    const char* name;
    const wchar_t* gui_mode; /* nullptr: the console child */
    DWORD flags;
    wk_status helper_status;
    wk_reason helper_reason;
};

constexpr DWORD kOwnConsole = CREATE_NO_WINDOW; /* a console of its own, with no window to flash */
const Kind kKinds[] = {
    {"console", nullptr, kOwnConsole, WK_OK, WK_REASON_NONE},
    {"console, ignores Ctrl+C", nullptr, kOwnConsole | CREATE_NEW_PROCESS_GROUP, WK_OK, WK_REASON_NONE},
    {"on this test's console", nullptr, 0, WK_ERR_METHOD_UNAVAILABLE, WK_REASON_SHARED_CONSOLE},
    {"console program, no console", nullptr, DETACHED_PROCESS, WK_ERR_NOT_ATTACHED, WK_REASON_NONE},
    {"GUI", L"", 0, WK_ERR_NOT_ATTACHED, WK_REASON_NONE},
    {"GUI, hidden windows", L"hidden", 0, WK_ERR_NOT_ATTACHED, WK_REASON_NONE},
    {"GUI, no window", L"windowless", 0, WK_ERR_NOT_ATTACHED, WK_REASON_NONE},
    {"GUI, message-only window", L"message-only", 0, WK_ERR_NOT_ATTACHED, WK_REASON_NONE},
    {"GUI, owned dialog", L"owned", 0, WK_ERR_NOT_ATTACHED, WK_REASON_NONE},
};

bool ignores(const Kind& kind) {
    return (kind.flags & CREATE_NEW_PROCESS_GROUP) != 0; /* Windows starts those with Ctrl+C ignored */
}

struct Case {
    wk_signal sig;
    uint32_t methods;
    uint32_t flags;
    uint32_t close_end_ms;
};
const Case kCases[] = {
    {WK_SIGINT, WK_METHOD_DEFAULT, 0, 0},
    {WK_SIGINT, WK_METHOD_DEFAULT, WK_FLAG_BREAK_IF_CTRL_C_IGNORED, 0},
    {WK_SIGINT, WK_METHOD_KERNEL32_LOOKUP, 0, 0},
    {WK_SIGINT, WK_METHOD_HELPER_ATTACH, 0, 0},
    {WK_SIGINT, WK_METHOD_HELPER_ATTACH, WK_FLAG_BREAK_IF_CTRL_C_IGNORED, 0},
    {WK_SIGINT, WK_METHOD_WINDOW_CLOSE, 0, 0},
    {WK_SIGBREAK, WK_METHOD_DEFAULT, 0, 0},
    {WK_SIGBREAK, WK_METHOD_HELPER_ATTACH, 0, 0},
    {WK_SIGCLOSE, WK_METHOD_DEFAULT, 0, 0},
    {WK_SIGCLOSE, WK_METHOD_DEFAULT, 0, 5000},
    {WK_SIGSHUTDOWN, WK_METHOD_DEFAULT, 0, 0},
    {WK_SIGTERM, WK_METHOD_DEFAULT, 0, 0},
    {WK_SIGTERM, WK_METHOD_DEFAULT, WK_FLAG_ALLOW_END_SESSION, 0},
    {WK_SIGTERM, WK_METHOD_DEFAULT, WK_FLAG_ALLOW_THREAD_QUIT, 0},
    {WK_SIGTERM, WK_METHOD_WINDOW_CLOSE, 0, 0},
    {WK_SIGKILL, WK_METHOD_DEFAULT, 0, 0},
    {WK_SIGKILL, WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0},
};

wk_options options_of(const Case& c) {
    wk_options opts{};
    opts.struct_size = sizeof(opts);
    opts.methods = c.methods;
    opts.flags = c.flags;
    opts.close_end_ms = c.close_end_ms;
    return opts;
}

/* One started child, ended when it goes out of scope. */
class Target {
public:
    explicit Target(const Kind& kind, SECURITY_ATTRIBUTES* security = nullptr) {
        static int count = 0;
        const std::wstring base = g_dir + L"\\explain-" + std::to_wstring(++count);
        marker_ = base + L".marker";
        const std::wstring ready = base + L".ready";
        DeleteFileW(marker_.c_str());
        DeleteFileW(ready.c_str());
        std::wstring args = L"\"" + marker_ + L"\" \"" + ready + L"\"";
        if (kind.gui_mode != nullptr) {
            args += std::wstring(L" ") + kind.gui_mode;
        }
        started_ = launch(kind.gui_mode != nullptr ? g_gui_child : g_ctrl_child, args, kind.flags, child_, security) &&
                   read_pid(ready, kReadyTimeoutMs, pid_);
        started_at_ = GetTickCount64();
        if (!started_) {
            std::fprintf(stderr, "could not start a target: %s\n", kind.name);
            ++failures;
        }
    }
    ~Target() {
        if (child_.started) {
            TerminateProcess(child_.info.hProcess, 1); /* its own child, by the handle from its start */
        }
        release(child_);
        DeleteFileW(marker_.c_str());
    }
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;

    bool started() const { return started_; }
    DWORD pid() const { return pid_; }
    /* Whether it is running `ms` from now, and its marker file says that nothing came. */
    bool untouched(DWORD ms) const {
        return alive_after(child_.info.hProcess, ms) && GetFileAttributesW(marker_.c_str()) == INVALID_FILE_ATTRIBUTES;
    }
    bool exits() { return wait_for_exit(child_, kExitTimeoutMs) != -1; }
    /* Whether it exited, and its marker file says that something came. */
    bool reached() { return exits() && GetFileAttributesW(marker_.c_str()) != INVALID_FILE_ATTRIBUTES; }
    /* A 32-bit caller can't read a 64-bit target's memory, so not whether it ignores Ctrl+C either. */
    bool readable() const { return !is_wow64(GetCurrentProcess()) || is_wow64(child_.info.hProcess); }
    /* The Ctrl event's thread is started by a helper: a 32-bit target of a 64-bit caller, or no exported routine. */
    bool via_helper() const {
        static const bool exported = GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CtrlRoutine") != nullptr ||
                                     GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CtrlRoutine") != nullptr;
        return !exported || (sizeof(void*) == 8 && is_wow64(child_.info.hProcess));
    }
    /* The console child ends itself after 15 seconds. */
    bool fresh() const { return started_ && GetTickCount64() - started_at_ < 8000 && untouched(0); }

private:
    Child child_;
    DWORD pid_ = 0;
    ULONGLONG started_at_ = 0;
    std::wstring marker_;
    bool started_ = false;
};

/* How many processes were ever in the job this test runs in: itself, and all it started. */
HANDLE g_job = nullptr;
DWORD processes_started() {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    CHECK(QueryInformationJobObject(g_job, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr));
    return info.TotalProcesses;
}

wk_explanation explain(DWORD pid, const Case& c) {
    const wk_options opts = options_of(c);
    wk_explanation e{};
    e.struct_size = sizeof(e);
    const DWORD before = processes_started();
    const wk_status status = wk_explain(pid, c.sig, &opts, &e);
    CHECK(processes_started() == before); /* no helper */
    CHECK(status == e.status && e.others_on_console == -1);
    return e;
}

wk_check check_of(const wk_explanation& e, uint32_t method) {
    switch (method) {
        case WK_METHOD_KERNEL32_LOOKUP:
            return e.kernel32.check;
        case WK_METHOD_HELPER_ATTACH:
            return e.helper.check;
        case WK_METHOD_WINDOW_CLOSE:
            return e.window.check;
        case WK_METHOD_TERMINATE:
            return e.terminate.check;
        default:
            return WK_CHECK_NOT_TRIED;
    }
}

/* Explains, sends, and compares. The target is left for the next case when nothing was sent to it. */
void compare(const Kind& kind, const Case& c, Target& target) {
    const int failed_before = failures;
    const wk_explanation e = explain(target.pid(), c);
    CHECK(target.untouched(0));
    const bool unsure = check_of(e, e.method) == WK_CHECK_UNSURE;
    /* Unsure where only the started helper can compare the routine's address, and only there. */
    const wk_check wrong = target.via_helper() ? WK_CHECK_PASSED : WK_CHECK_UNSURE;
    CHECK(e.kernel32.check != wrong);
    if ((c.flags & WK_FLAG_ALLOW_THREAD_QUIT) == 0) {
        CHECK(e.window.check != (kind.gui_mode == nullptr ? wrong : WK_CHECK_UNSURE)); /* console: its close event */
    }

    const wk_options opts = options_of(c);
    const wk_result sent = send_pid(target.pid(), c.sig, &opts);

    wk_status status = e.status;
    wk_reason reason = e.reason;
    if (unsure && e.method == WK_METHOD_HELPER_ATTACH) {
        CHECK(e.status == WK_OK);
        status = kind.helper_status;
        reason = kind.helper_reason;
    }
    CHECK(sent.status == status);
    CHECK(sent.reason == reason);
    if (wk_succeeded(status)) {
        CHECK(sent.method_used == e.method);
        CHECK(sent.win32_error == e.win32_error);
        CHECK(sent.notes == e.notes);
        const bool ignored = c.sig == WK_SIGINT && ignores(kind) && (e.notes & WK_NOTE_SENT_BREAK) == 0;
        CHECK(!ignored || !target.readable() || (e.notes & WK_NOTE_CTRL_C_IGNORED) != 0);
        CHECK(ignored ? target.untouched(100) : target.exits());
    } else {
        if (!unsure) {
            CHECK(e.method == 0);
            CHECK(sent.win32_error == e.win32_error);
            CHECK(sent.notes == e.notes);
        }
        CHECK(target.untouched(100));
    }
    if (failures != failed_before) {
        std::fprintf(stderr,
                     "  ^ %s: signal %d methods 0x%lx flags 0x%lx end %lu\n"
                     "    explained: status %d method 0x%lx error %lu reason %d notes 0x%lx%s\n"
                     "    sent:      status %d method 0x%lx error %lu reason %d notes 0x%lx\n",
                     kind.name, static_cast<int>(c.sig), static_cast<unsigned long>(c.methods),
                     static_cast<unsigned long>(c.flags), static_cast<unsigned long>(c.close_end_ms),
                     static_cast<int>(e.status), static_cast<unsigned long>(e.method),
                     static_cast<unsigned long>(e.win32_error), static_cast<int>(e.reason),
                     static_cast<unsigned long>(e.notes), unsure ? " (unsure)" : "", static_cast<int>(sent.status),
                     static_cast<unsigned long>(sent.method_used), static_cast<unsigned long>(sent.win32_error),
                     static_cast<int>(sent.reason), static_cast<unsigned long>(sent.notes));
    }
}

/* Each case on the kind of target, a new one whenever the last was signaled. */
template <std::size_t N>
void compare_all(const Kind& kind, const Case (&cases)[N], SECURITY_ATTRIBUTES* security = nullptr) {
    std::unique_ptr<Target> target;
    for (const Case& c : cases) {
        if (!target || !target->fresh()) {
            target.reset(); /* ended before the next one starts */
            target = std::make_unique<Target>(kind, security);
            if (!target->started()) {
                return;
            }
        }
        compare(kind, c, *target);
    }
}

void test_nothing_is_sent() {
    std::vector<std::unique_ptr<Target>> targets;
    for (const Kind& kind : kKinds) {
        targets.push_back(std::make_unique<Target>(kind));
    }
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (!targets[i]->started()) {
            continue;
        }
        const Kind& kind = kKinds[i];
        for (const Case& c : kCases) {
            const wk_explanation e = explain(targets[i]->pid(), c);
            CHECK(e.subsystem == (kind.gui_mode != nullptr ? 2u : 3u));
            CHECK(e.ignores_ctrl_c == (!targets[i]->readable() ? -1 : ignores(kind) ? 1 : 0));
            CHECK(e.machine != 0);
        }
    }
    Sleep(kSettleMs); /* long enough for anything sent to show */
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (targets[i]->started() && !targets[i]->untouched(0)) {
            std::fprintf(stderr, "FAILED: an explanation reached the target: %s\n", kKinds[i].name);
            ++failures;
        }
    }
}

void test_no_helper() {
    const std::wstring empty = g_dir + L"\\explain-no-helper";
    CreateDirectoryW(empty.c_str(), nullptr);
    CHECK(wk_set_helper_dir(empty.c_str()) == WK_OK);
    {
        const Target target(kKinds[0]);
        const wk_explanation e = explain(target.pid(), {WK_SIGINT, WK_METHOD_HELPER_ATTACH, 0, 0});
        CHECK(e.status == WK_ERR_METHOD_UNAVAILABLE && e.reason == WK_REASON_HELPER_MISSING);
        CHECK(e.helper.check == WK_CHECK_REFUSED && e.helper.reason == WK_REASON_HELPER_MISSING);
    }
    compare_all(kKinds[0], kCases);
    CHECK(wk_set_helper_dir(nullptr) == WK_OK);
}

/* What the command line prints for a target it must leave alone, and its exit code. */
void check_cli(const std::wstring& cli, const std::wstring& args, const Target& target, long code,
               std::initializer_list<const char*> expected, HANDLE token = nullptr) {
    const std::wstring out = g_dir + L"\\explain-cli.txt";
    const long got = run_cli_to_file(cli, args + L" " + std::to_wstring(target.pid()), out, token);
    std::string text = take_text(out);
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    bool ok = got == code && target.untouched(100);
    for (const char* part : expected) {
        ok = ok && text.find(part) != std::string::npos;
    }
    if (!ok) {
        std::fprintf(stderr, "FAILED: windows-kill %ls: exit %ld, wanted %ld\n%s\n", args.c_str(), got, code,
                     text.c_str());
        ++failures;
    }
}

void test_cli(const std::wstring& cli) {
    const Target console(kKinds[0]);
    const Target ignoring(kKinds[1]);
    if (!console.started() || !ignoring.started()) {
        return;
    }
    const bool readable = console.readable();
    check_cli(cli, L"--explain --method=kernel32 -SIGKILL", console, 6,
              {readable ? "console program. It doesn't ignore Ctrl+C.\n" : "Whether it ignores Ctrl+C can't be read.\n",
               /* the flag alone wouldn't help: the list has no terminate */
               "Would fail: no delivery method succeeded: signal or target not supported by any enabled method.\n",
               "  terminate  not enabled\n", "Others on its console: not checked.\nNothing was sent.\n"});
    check_cli(cli, L"--explain -SIGKILL", console, 6,
              {"Would fail: -SIGKILL needs --allow-terminate.\n", "  terminate  would not send (flag-required)\n"});
    check_cli(cli, L"--explain -SIGKILL --allow-terminate", console, 0, {"Would send SIGKILL with: terminate.\n"});
    if (readable) { /* a 32-bit caller can't send SIGCLOSE to a 64-bit target */
        const bool unsure = console.via_helper();
        const char* const line = unsure ? "  kernel32   would be tried first; only the attempt tells whether it works\n"
                                        : "  kernel32   would be tried first\n";
        check_cli(
            cli, L"--explain -SIGCLOSE --close-ends-process=3000", console, 0,
            {unsure ? "Would try to send SIGCLOSE with: kernel32. Then" : "Would send SIGCLOSE with: kernel32. Then",
             " its process would be ended, once its handler returns or after 3000 ms.\n", line});
        check_cli(cli, L"--explain --json -SIGTERM", console, 0,
                  {unsure ? "\"window\":{\"check\":\"unsure\"" : "\"window\":{\"check\":\"passed\""});
    }
    check_cli(cli, L"--explain --method=helper -SIGBREAK", console, 0,
              {"Would try to send SIGBREAK with: helper.\n", "  kernel32   not enabled\n",
               "  helper     would be tried first; only the attempt tells whether it works\n"});
    check_cli(cli, L"--explain --method=helper -SIGINT", ignoring, 0,
              {readable ? "It ignores Ctrl+C.\n" : "Whether it ignores Ctrl+C can't be read.\n",
               readable ? "Nothing would happen: use -SIGBREAK, or --break-if-ctrl-c-ignored.\n" : "with: helper.\n"});
    check_cli(cli, L"--explain --json --method=helper,window -SIGINT", ignoring, 0,
              {"{\"sent\":false,\"pid\":", "\"signal\":\"SIGINT\",\"would_send\":\"SIGINT\",\"status\":\"ok\"",
               "\"method\":\"helper\"", "\"program\":\"console\",\"ctrl_c_ignored\":", readable ? ":true," : ":null,",
               "\"others_on_console\":\"not-checked\"", "\"helper\":{\"check\":\"unsure\"",
               "\"window\":{\"check\":\"refused\",\"reason\":\"not-supported\"",
               "\"terminate\":{\"check\":\"not-tried\",\"reason\":null,\"win32_error\":0}}}\n"});
    check_cli(cli, L"--explain --json -SIGTERM --method=window", console, 6,
              {"\"would_send\":null,\"status\":\"method-unavailable\",\"method\":null,\"reason\":\"no-window\""});
}

/* Whether this is a Server Core installation of Windows Server. */
bool server_core() {
    wchar_t type[32] = {0};
    DWORD size = sizeof(type);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"InstallationType",
                        RRF_RT_REG_SZ, nullptr, type, &size) == ERROR_SUCCESS &&
           std::wcscmp(type, L"Server Core") == 0;
}

/*
 * Windows takes a window message only from a program with the same integrity level as the target's, or a higher one
 * (UIPI). The same target from both sides: this test's own level, where the send would work, and one level lower.
 * Server Core is the exception: there the lower caller's WM_CLOSE went through (Windows Server 2025, as administrator),
 * and no Microsoft page says whether UIPI applies there. So the explanation's "unsure" is the answer everywhere.
 */
void test_higher_integrity(const std::wstring& cli) {
    const HANDLE lower = lowered_token();
    if (lower == nullptr) {
        std::fprintf(stderr, "FAILED: no token with a lower integrity level (error %lu)\n", GetLastError());
        ++failures;
        return;
    }
    /* Microsoft doesn't say whether a standard user may start one. Only that refusal is a skip. */
    const std::wstring probe = g_dir + L"\\explain-lower.txt";
    if (run_cli_to_file(cli, L"--version", probe, lower) != 0 && GetLastError() == ERROR_PRIVILEGE_NOT_HELD) {
        std::printf("a caller with a lower integrity level: skipped, this user may not start one\n");
        CloseHandle(lower);
        return;
    }
    DeleteFileW(probe.c_str());
    const bool core = server_core();
    if (core) {
        std::printf("Server Core: a lower caller's window close is expected to go through\n");
    }
    const struct {
        const Kind& kind;
        std::wstring args;
    } cases[] = {{kKinds[4], L"-SIGTERM"}, {kKinds[5], L"--allow-end-session -SIGTERM"}};
    for (const auto& c : cases) {
        Target target(c.kind); /* not const: on Server Core it is waited for */
        if (!target.started()) {
            continue;
        }
        check_cli(
            cli, L"--explain " + c.args, target, 0,
            {"Would send SIGTERM with: window. The app may still refuse.\n", "  window     would be tried first\n"});
        check_cli(cli, L"--explain " + c.args, target, 0,
                  {"Would try to send SIGTERM with: window. The app may still refuse.\n",
                   "  window     would be tried first; only the attempt tells whether it works\n"},
                  lower);
        check_cli(cli, L"--explain --json " + c.args, target, 0,
                  {"\"status\":\"requested\",\"method\":\"window\"", "\"window\":{\"check\":\"unsure\""}, lower);
        if (core) { /* the close goes through: the target gets it and exits */
            const std::wstring out = g_dir + L"\\explain-cli.txt";
            const long got =
                run_cli_to_file(cli, L"--json " + c.args + L" " + std::to_wstring(target.pid()), out, lower);
            const std::string text = take_text(out);
            const bool reached = target.reached();
            if (got != 0 || text.find("\"method\":\"window\",\"status\":\"requested\"") == std::string::npos ||
                !reached) {
                std::fprintf(stderr, "FAILED: windows-kill --json %ls: exit %ld, wanted 0, target %s\n%s\n",
                             c.args.c_str(), got, reached ? "closed" : "not closed", text.c_str());
                ++failures;
            }
        } else {
            check_cli(cli, L"--json " + c.args, target, 4, {"\"status\":\"permission\"", "\"win32_error\":5,"}, lower);
        }
    }
    CloseHandle(lower);
}

/* Last: it gives up the debug privilege, which opens any process. */
void test_locked(const std::wstring& cli) {
    set_debug_privilege(SE_PRIVILEGE_REMOVED);
    /* Everyone may wait for it and query it (what holding it takes), and no more. */
    BYTE everyone[SECURITY_MAX_SID_SIZE];
    DWORD sid_size = sizeof(everyone);
    alignas(DWORD) BYTE dacl[256];
    ACL* const acl = reinterpret_cast<ACL*>(dacl);
    SECURITY_DESCRIPTOR sd{};
    if (!CreateWellKnownSid(WinWorldSid, nullptr, everyone, &sid_size) ||
        !InitializeAcl(acl, sizeof(dacl), ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, everyone) ||
        !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE)) {
        std::fprintf(stderr, "FAILED: no access list for the locked target\n");
        ++failures;
        return;
    }
    SECURITY_ATTRIBUTES limited{sizeof(limited), &sd, FALSE};
    const Case cases[] = {
        {WK_SIGINT, WK_METHOD_KERNEL32_LOOKUP, 0, 0},
        {WK_SIGCLOSE, WK_METHOD_DEFAULT, 0, 0},
        {WK_SIGTERM, WK_METHOD_DEFAULT, 0, 0},
        {WK_SIGKILL, WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0},
    };
    compare_all(kKinds[0], cases, &limited);
    {
        const Target target(kKinds[0], &limited);
        const wk_explanation e = explain(target.pid(), {WK_SIGKILL, WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0});
        CHECK(e.status == WK_ERR_PERMISSION && e.terminate.win32_error == ERROR_ACCESS_DENIED);
        CHECK(e.machine != 0 && e.ignores_ctrl_c == -1); /* the query is allowed, reading its memory isn't */
    }

    /* No one may open it at all: nothing is known of it. */
    ACL no_one{};
    InitializeAcl(&no_one, sizeof(no_one), ACL_REVISION);
    SetSecurityDescriptorDacl(&sd, TRUE, &no_one, FALSE);
    compare_all(kKinds[0], cases, &limited);
    const Target target(kKinds[0], &limited);
    const wk_explanation e = explain(target.pid(), cases[0]);
    CHECK(e.status == WK_ERR_PERMISSION && e.machine == 0 && e.kernel32.check == WK_CHECK_NOT_TRIED);
    check_cli(cli, L"--explain -SIGINT", target, 4, {"Would fail: permission denied", "Nothing was sent.\n"});
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: wk_explain_test <wk_ctrl_child.exe> <wk_gui_child.exe> <windows-kill.exe> "
                             "<scratch dir>\n");
        return 2;
    }
    g_ctrl_child = argv[1];
    g_gui_child = argv[2];
    const std::wstring cli = argv[3];
    g_dir = argv[4];

    g_job = CreateJobObjectW(nullptr, nullptr);
    if (g_job == nullptr || !AssignProcessToJobObject(g_job, GetCurrentProcess())) {
        std::fprintf(stderr, "no job to count processes in (error %lu)\n", GetLastError());
        return 1;
    }
    DWORD on_console[1];
    if (GetConsoleProcessList(on_console, 1) == 0 && !AllocConsole()) { /* for the target on this test's console */
        std::fprintf(stderr, "no console (error %lu)\n", GetLastError());
        return 1;
    }

    test_nothing_is_sent();
    for (const Kind& kind : kKinds) {
        compare_all(kind, kCases);
    }
    test_no_helper();
    test_cli(cli);
    test_higher_integrity(cli);
    test_locked(cli);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("each explanation sent nothing, and each send did what its explanation said\n");
    return 0;
}
