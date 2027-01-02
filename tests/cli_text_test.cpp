/*
 * The command line's text for results that no test can bring about: a tree entry with PID 0 (a forced end that
 * couldn't look for later children), SIGTERM's failure for a window in another session (WK_REASON_OTHER_SESSION, which
 * needs a second Windows session), a critical process refused (never signaled, even in a test), and, with the argument
 * "service", a service stop whose wait failed after its process was ended at --force-after; with "match x", a search's
 * match that exited before its signal. CTest compares the output. With "escalate x y z [json]", --escalate's text or
 * JSON for made-up steps, which Python's test_the_command_reports_an_escalation has too; with one more argument
 * (Windows), a call that failed. With "read the times", it checks parse_ms instead, and the exit code says whether it
 * passed. With "trees" (Windows), it checks that a search or - with --tree signals no tree if one has a critical
 * process (a made-up one), with processes it starts itself.
 */
#define main wk_cli_main
#define wmain wk_cli_wmain
#include "../cli/windows_kill_cli.cpp" // NOLINT(bugprone-suspicious-include): to call its print functions
#undef main
#undef wmain

#if defined(_WIN32)
#  include "../src/core/process_util.hpp" // g_query_critical

#  include <io.h>
#endif

/* parse_ms with --wait's limits (0 to an hour), then with --helper-timeout's (from 1). Returns how many were wrong. */
int check_times() {
    struct Time {
        const char* text;
        long ms; /* -1: refused */
    };
    static constexpr Time kTimes[] = {
        {"0", 0},
        {"1500", 1500},
        {"3600000", 3600000},
        {"500ms", 500},
        {"3600000ms", 3600000},
        {"0s", 0},
        {"30s", 30000},
        {"3600s", 3600000},
        {"5m", 300000},
        {"60m", 3600000},
        {"007s", 7000},
        {"3600001", -1},
        {"3600001ms", -1},
        {"3601s", -1},
        {"61m", -1},
        {"4294968s", -1},
        {"999999999m", -1},
        {"71583m", -1},
        {"0000000001", -1},
        {"99999999999999999999s", -1},
        {"", -1},
        {"ms", -1},
        {"s", -1},
        {"m", -1},
        {"1h", -1},
        {"1d", -1},
        {"1S", -1},
        {"1M", -1},
        {"1sec", -1},
        {"1mss", -1},
        {"1m30s", -1},
        {"1.5s", -1},
        {"1,5s", -1},
        {"-1", -1},
        {"-1s", -1},
        {"+1s", -1},
        {" 1s", -1},
        {"1 s", -1},
        {"1s ", -1},
        {"0x1s", -1},
        {"\xEF\xBC\x91s", -1}, /* a fullwidth 1 */
    };
    int wrong = 0;
    for (const Time& t : kTimes) {
        for (const unsigned long min : {0UL, 1UL}) {
            const bool taken = t.ms >= static_cast<long>(min);
            unsigned long ms = 12345; /* left as it is when refused */
            if (parse_ms(t.text, min, kMaxWaitMs, ms) != taken ||
                ms != (taken ? static_cast<unsigned long>(t.ms) : 12345UL)) {
                std::printf("parse_ms(\"%s\") from %lu: wrong, value %lu\n", t.text, min, ms);
                ++wrong;
            }
        }
    }
    return wrong;
}

/* A step's result: struct_size 0, "not run", unless it is made here. */
wk_process_result ran(uint32_t pid, wk_status status, int32_t exited) {
    wk_process_result r{};
    r.struct_size = sizeof(r);
    r.pid = pid;
    r.status = status;
    r.method_used = wk_succeeded(status) ? WK_METHOD_KERNEL32_LOOKUP : 0;
    r.exited = exited;
    return r;
}

/* --escalate=INT:2s,BREAK:3s,KILL's report of seven processes, with each one's exit code. */
void print_escalated() {
    const std::vector<wk_step> steps{{WK_SIGINT, 2000}, {WK_SIGBREAK, 3000}, {WK_SIGKILL, 5000}};
    wk_process_result cmd = ran(24, WK_OK, 0);
    cmd.skipped = 1;
    cmd.method_used = 0;
    wk_process_result killed = ran(24, WK_OK, 1);
    killed.method_used = WK_METHOD_TERMINATE;
    killed.forced = 1;
    wk_process_result late = killed;
    late.pid = 28;
    const std::vector<std::vector<wk_process_result>> processes{
        {ran(8, WK_OK, 1), {}, {}},                               /* exits on the first */
        {ran(12, WK_OK, 0), ran(12, WK_OK, 1), {}},               /* on the second */
        {ran(16, WK_ERR_NOT_ATTACHED, 0), ran(16, WK_OK, 0), {}}, /* cancelled before the third: still there */
        {ran(20, WK_OK, 0), ran(20, WK_OK, 0), ran(20, WK_ERR_PERMISSION, 0)}, /* the last one fails */
        {cmd, cmd, killed},                                                    /* a cmd.exe, skipped until KILL */
        {{}, {}, late},                                                        /* started during the call */
        {ran(32, WK_ERR_NO_SUCH_PROCESS, -1), {}, {}},                         /* gone before the first */
    };
    for (const auto& results : processes) {
        const Escalated e{results, steps};
        const int code = report_escalated(e, true);
        if (g_json) {
            print_json_escalated(e);
            std::printf("\n");
        }
        std::printf("code %d\n", code);
    }
}

#if defined(_WIN32)
/*
 * --escalate when a PID can't be opened and then wk_escalate fails as a whole: in the order of the PIDs, with the first
 * one's code. Nothing can be sent: the library refuses the step's wait, and also a handle on the calling process.
 */
void print_failed_call() {
    void* self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    Sending how{};
    how.sig = WK_SIGINT;
    how.steps = {{WK_SIGINT, WK_NO_WAIT}};
    std::printf("code %d\n", run_escalate({4320, 4294967292u, 4324}, {self, nullptr, self}, how, true));
    wk_close_handles(&self, 1);
}

uint32_t g_critical_pid = 0; /* the one process called critical; no real one is asked about */
uint32_t g_query_error = 0;

bool fake_critical(void* process, bool& critical, std::uint32_t& error) {
    error = 0;
    critical = GetProcessId(static_cast<HANDLE>(process)) == g_critical_pid;
    if (g_query_error != 0) { /* then it can't be told of any */
        error = g_query_error;
        return false;
    }
    return true;
}

/* This program again, with `arguments`, in `job` from its first instruction on. */
bool start_in_job(HANDLE job, const std::wstring& arguments, PROCESS_INFORMATION& child) {
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    std::wstring command = L"\"" + exe + L"\" " + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                       nullptr, nullptr, &startup, &child) == FALSE) {
        return false;
    }
    if (job != nullptr && AssignProcessToJobObject(job, child.hProcess) == FALSE) {
        TerminateProcess(child.hProcess, 1);
        return false;
    }
    return ResumeThread(child.hThread) != static_cast<DWORD>(-1);
}

/* A tree's process: "root <token>" starts a child without the token, so that only the root matches the search. */
int tree_process(bool root) {
    PROCESS_INFORMATION child{};
    if (root && !start_in_job(nullptr, L"child", child)) { /* in the parent's job already */
        return 1;
    }
    Sleep(120000); /* ended by the test, or with its job */
    return 0;
}

/* The PID of the one child of `root`, once it runs, with a handle in `child`; 0 if it doesn't come. */
uint32_t wait_for_child(HANDLE root, void*& child) {
    for (int i = 0; i < 300; ++i) {
        uint32_t count = 0;
        if (wk_open_descendants_handle(root, &child, 1, &count, nullptr) == WK_OK && count == 1) {
            return GetProcessId(static_cast<HANDLE>(child));
        }
        Sleep(100);
    }
    return 0;
}

/*
 * Two trees of a parent and a child. Whichever child is critical, and so whichever tree comes first, nothing is sent to
 * either; with none critical, both trees end.
 */
int check_trees_critical() {
    HANDLE job = CreateJobObjectW(nullptr, nullptr); /* closed by this process's end: then its processes end too */
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job == nullptr ||
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) == FALSE) {
        return 1;
    }
    Search search{};
    search.command_line = L"wk-trees-" + std::to_wstring(GetCurrentProcessId());
    PROCESS_INFORMATION roots[2] = {};
    void* all[4] = {};
    uint32_t children[2] = {};
    for (int i = 0; i < 2; ++i) {
        if (!start_in_job(job, L"root " + search.command_line, roots[i])) {
            return 2;
        }
        all[i] = roots[i].hProcess;
        children[i] = wait_for_child(roots[i].hProcess, all[2 + i]);
        if (children[i] == 0) {
            return 3;
        }
    }
    const auto running = [&all] {
        int count = 0;
        for (void* process : all) {
            count += WaitForSingleObject(static_cast<HANDLE>(process), 0) == WAIT_TIMEOUT ? 1 : 0;
        }
        return count;
    };
    std::FILE* in = nullptr; /* the roots' PIDs, for - */
    if (tmpfile_s(&in) != 0 || in == nullptr) {
        return 4;
    }
    std::fprintf(in, "%lu %lu\n", static_cast<unsigned long>(roots[0].dwProcessId),
                 static_cast<unsigned long>(roots[1].dwProcessId));
    std::fflush(in);
    if (_dup2(_fileno(in), _fileno(stdin)) != 0) {
        return 5;
    }

    Sending how{};
    how.sig = WK_SIGKILL;
    how.opts = {sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    how.wait_requested = true;
    how.wait_ms = 10000;
    how.force_after_ms = -1;
    wk::core::g_query_critical = fake_critical;
    for (const bool descendants_only : {false, true}) {
        how.tree = !descendants_only;
        how.children = descendants_only;
        for (const uint32_t critical : children) {
            g_critical_pid = critical;
            for (const Search* by : {static_cast<const Search*>(&search), static_cast<const Search*>(nullptr)}) {
                if (std::fseek(stdin, 0, SEEK_SET) != 0) {
                    return 5;
                }
                const int code = run_many(by, true, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS, how);
                if (code != kRefused || running() != 4) {
                    std::printf("code %d, %d running\n", code, running());
                    return 6;
                }
            }
        }
    }
    g_critical_pid = 0;
    how.tree = false;
    how.children = false;
    g_query_error = 5; /* not known: the JSON, which CTest compares, says why */
    g_json = true;
    const int by_search = run_many(&search, true, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS, how);
    const int by_tree = run_tree(roots[0].dwProcessId, nullptr, how.sig, how.opts, true, false, false, 0, -1);
    g_json = false;
    g_query_error = 0;
    if (by_search != kRefused || by_tree != kRefused || running() != 4) {
        std::printf("not known: codes %d and %d, %d running\n", by_search, by_tree, running());
        return 8;
    }
    how.tree = true;
    const int code = run_many(&search, true, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS, how);
    if (code != kOk || running() != 0) {
        std::printf("none critical: code %d, %d running\n", code, running());
        return 7;
    }
    std::printf("trees ended\n");
    return 0;
}
#endif

int main(int argc, char** argv) {
#if defined(_WIN32)
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "root" || mode == "child") {
        return tree_process(mode == "root");
    }
    if (mode == "trees") {
        return check_trees_critical();
    }
    if (argc > 6) {
        g_json = true;
        print_failed_call();
        return 0;
    }
#else
    static_cast<void>(argv);
#endif
    if (argc > 4) {
        g_json = argc > 5;
        print_escalated();
        return 0;
    }
    if (argc > 3) {
        return check_times() == 0 ? 0 : 1;
    }
    wk_process_result entry{};
    entry.status = WK_ERR_SYSTEM;
    entry.win32_error = 8;
    entry.exited = -1;
    if (argc > 2) { /* "match x": a search's match that exited before its signal is done, exit code 0 */
        wk_process_result gone{};
        gone.pid = 1236;
        gone.status = WK_ERR_NO_SUCH_PROCESS;
        gone.exited = -1;
        const int code = report_match(gone, WK_SIGINT, true, 100, -1);
        std::printf("code %d\n", code);
        return 0;
    }
    if (argc > 1) {
        entry.forced = 1;
        print_service_error("x", entry, 100);
        return 0;
    }
    print_result(entry, WK_SIGKILL, entry.pid);
    wk_process_result other{};
    other.status = WK_ERR_METHOD_UNAVAILABLE;
    other.reason = WK_REASON_OTHER_SESSION;
    print_result(other, WK_SIGTERM, 1236);
    wk_process_result critical{};
    critical.status = WK_ERR_PROTECTED_MATCH;
    print_result(critical, WK_SIGKILL, 1240);
    critical.win32_error = 5;
    print_result(critical, WK_SIGKILL, 1244);
    return 0;
}
