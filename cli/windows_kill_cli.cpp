/*
 * windows-kill - send a POSIX-style signal to a process by PID.
 *
 * Usage: windows-kill [options] -SIGNAL PID
 *   -SIGINT | -2       Ctrl+C
 *   -SIGBREAK | -1     Ctrl+Break
 *   -SIGCLOSE | -3     console close event, to the target only
 *   -SIGTERM | -15     graceful close: WM_CLOSE to the app's windows, or a close event to a console app
 *   -SIGKILL | -9      forced kill: TerminateProcess (needs --allow-terminate)
 *   -l                 list signals
 *   -h                 help, with the version
 *   --version          print the version
 *   --method=LIST      comma-separated: helper, kernel32, window, terminate
 *   --close-ends-process[=MS]  after SIGCLOSE, end the process like a real console close
 *   --allow-terminate  allow the terminate method (SIGKILL)
 *   --allow-console-wide  allow Ctrl+C / Ctrl+Break to reach every process on the target's console
 *   --wait=MS          after a successful send or request, wait up to MS for the process to exit
 *   --force-after=MS   if the process is still running MS after the signal, end it (TerminateProcess)
 *   --tree             the process and all its descendants, deepest first, each on its own
 *   --children         its descendants only
 *   --trace            print each delivery attempt to stderr
 *   --json             print the result as one JSON object on stdout, and nothing else
 *
 * Exit codes: 0 success; 1 usage; 2 invalid argument; 3 no such process; 4 permission denied;
 * 5 target not attached to a console; 6 no delivery method succeeded; 7 system error;
 * 8 still running (after --wait, or -SIGCLOSE --close-ends-process could not end it). With --tree or
 * --children: 0 only if every process got the signal (one that exited meanwhile counts), otherwise the
 * first failure's code; --children with no child processes is 3.
 *
 * The library is built into this program (no windows_kill.dll), and with WK_SELF_HELPER the program
 * is also the library's native helper: run with --wk-helper first, it is wk-helper-*.exe instead of
 * the command-line tool (see run_as_helper). Only a 64-bit build's 32-bit targets still need a
 * helper file, wk-helper-x86.exe, next to it.
 */
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "windows_kill.h"

#include <vector>

#if defined(_WIN32) && defined(WK_SELF_HELPER)
#include "common/helper_codes.hpp"
#include "helper/wk_helper.hpp"

#include <string>
#endif

namespace {

/* Longest --wait the CLI accepts: one hour. */
constexpr unsigned long kMaxWaitMs = 3600000UL;
/* TerminateProcess returns before the process has ended: after a force, wait at least this long for it. */
constexpr unsigned long kForceGraceMs = 1000;
/* --close-ends-process without a value: the time Windows gives a close handler on a real console close. */
constexpr uint32_t kDefaultCloseEndMs = 5000;

/* --json: the result goes to stdout as JSON, and no other output is printed (usage errors still are). */
bool g_json = false;

enum ExitCode : int {
    kOk = 0,
    kUsage = 1,
    kInvalidArgument = 2,
    kNoSuchProcess = 3,
    kPermission = 4,
    kNotAttached = 5,
    kMethodUnavailable = 6,
    kSystem = 7,
    kStillRunning = 8,
};

struct SignalName {
    const char* long_name;
    const char* short_name;
    wk_signal   sig;
    const char* description;
};

constexpr SignalName kSignals[] = {
    {"-SIGBREAK", "-1", WK_SIGBREAK, "CTRL + Break"},
    {"-SIGINT",   "-2", WK_SIGINT,   "CTRL + C"},
    {"-SIGCLOSE", "-3", WK_SIGCLOSE, "console close event, to the target only"},
    {"-SIGTERM",  "-15", WK_SIGTERM,  "graceful close: ask the app to close"},
    {"-SIGKILL",  "-9",  WK_SIGKILL,  "forced kill (TerminateProcess; needs --allow-terminate)"},
};

struct MethodName {
    const char* name;
    wk_method   method;
};

constexpr MethodName kMethods[] = {
    {"helper",    WK_METHOD_HELPER_ATTACH},
    {"kernel32",  WK_METHOD_KERNEL32_LOOKUP},
    {"window",    WK_METHOD_WINDOW_CLOSE},
    {"terminate", WK_METHOD_TERMINATE},
};

const SignalName* find_signal(const char* text) {
    for (const SignalName& s : kSignals) {
        if (std::strcmp(text, s.long_name) == 0 || std::strcmp(text, s.short_name) == 0) {
            return &s;
        }
    }
    return nullptr;
}

const char* method_name(uint32_t method) {
    for (const MethodName& m : kMethods) {
        if (static_cast<uint32_t>(m.method) == method) {
            return m.name;
        }
    }
    return "none";
}

const char* signal_name(wk_signal sig) {
    for (const SignalName& s : kSignals) {
        if (s.sig == sig) {
            return s.long_name + 1; /* without the leading '-' */
        }
    }
    return "?";
}

/*
 * Parses a millisecond count in [min, max]. Digits only: strtoul would accept "-1" and wrap it to
 * INFINITE on Windows.
 */
bool parse_ms(const char* digits, unsigned long min, unsigned long max, unsigned long& out) {
    bool ok = *digits != '\0' && std::strlen(digits) <= 9;
    unsigned long value = 0;
    for (const char* c = digits; ok && *c != '\0'; ++c) {
        ok = *c >= '0' && *c <= '9';
        value = value * 10 + static_cast<unsigned long>(*c - '0');
    }
    if (!ok || value < min || value > max) {
        return false;
    }
    out = value;
    return true;
}

/* Parses "helper,kernel32" into a method mask. Returns false on an unknown name. */
bool parse_methods(const char* list, uint32_t& mask) {
    mask = WK_METHOD_NONE;
    const char* p = list;
    while (*p != '\0') {
        const char* end = std::strchr(p, ',');
        const size_t length = end ? static_cast<size_t>(end - p) : std::strlen(p);
        bool found = false;
        for (const MethodName& m : kMethods) {
            if (std::strlen(m.name) == length && std::strncmp(p, m.name, length) == 0) {
                mask |= static_cast<uint32_t>(m.method);
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        p = end ? end + 1 : p + length;
    }
    return mask != WK_METHOD_NONE;
}

/* The version, pre-release label included. The library is built into the tool, so it has the same one. */
void print_version() {
    std::printf("Windows Kill %s\n", wk_version_string());
    /* The MIT License asks for this notice wherever the program is shipped, so it is shown with the version. */
    std::printf("%s. MIT License: https://github.com/ElyDotDev/windows-kill\n", WK_COPYRIGHT);
}

void print_help() {
    std::printf(
        "You should give the signal type and the pid to send the signal.\n"
        "Example: windows-kill -SIGINT 1236\n"
        "Options:\n"
        "  -SIGINT | -2       CTRL + C, to the target only (see --allow-console-wide)\n"
        "  -SIGBREAK | -1     CTRL + Break, to the target only (see --allow-console-wide)\n"
        "  -SIGCLOSE | -3     console close event (CTRL_CLOSE_EVENT), to the target only. If its\n"
        "                     handler returns TRUE, the process keeps running unless\n"
        "                     --close-ends-process is given\n"
        "  -l                 list of signal types\n"
        "  --version          print the version and exit\n"
        "  -h                 this help\n"
        "  -SIGTERM | -15     graceful close: WM_CLOSE to the app's windows, or for a console\n"
        "                     app, its close event (to the target only). The app may refuse\n"
        "  -SIGKILL | -9      forced kill (TerminateProcess; needs --allow-terminate)\n"
        "  --method=LIST      methods to try: helper, kernel32, window, terminate.\n"
        "                     The list is used as given; --allow-* adds a method only without it\n"
        "  --close-ends-process[=MS]  with -SIGCLOSE, wait up to MS (default 5000, as Windows\n"
        "                     does) for the handler, then end the process if it is still running\n"
        "  --allow-terminate  allow the terminate method (for -SIGKILL)\n"
        "  --allow-console-wide  let -SIGINT / -SIGBREAK reach every process on the target's\n"
        "                     console, as typing Ctrl+C there would (its children too). Used only\n"
        "                     when the target can't be signaled alone\n"
        "  --wait=MS          after a successful send or request, wait up to MS (at most 3600000)\n"
        "                     for the process to exit; exit 8 if it is still running\n"
        "  --force-after=MS   if the process is still running MS after the signal, end it\n"
        "                     (TerminateProcess), then wait for it to exit. --wait defaults\n"
        "                     to MS + 5000. With --tree, every process still running then\n"
        "  --tree             signal the process and all its descendants (children, their\n"
        "                     children...), deepest first, each to it alone. Exit 0 only if all\n"
        "                     got it. A cmd.exe with child processes is skipped for Ctrl+C\n"
        "                     and Ctrl+Break (it exits when they do). Not with\n"
        "                     --allow-console-wide or --close-ends-process\n"
        "  --children         signal its descendants only; exit 3 if it has none\n"
        "  --trace            print each delivery attempt to stderr\n"
        "  --json             print the result as one JSON object, for scripts; the exit\n"
        "                     code is the same\n"
        "A process started in a new process group (and anything it starts) ignores\n"
        "Ctrl+C: it is delivered and reported sent, but nothing happens. -SIGBREAK reaches\n"
        "such a process.\n");
}

void print_list() {
    std::printf("Available signal types\n");
    for (const SignalName& s : kSignals) {
        std::printf("\t(%s) (%s) : %s\n", s.short_name + 1, s.long_name + 1, s.description);
    }
}

#if defined(_WIN32)
/*
 * After a send or request: wait up to `ms` for the process to exit. `process` is the handle the
 * signal was sent through, opened before the send, so a process that exits at once can't be mixed
 * up with a new one given its PID.
 */
int wait_for_exit_or_report(HANDLE process, unsigned long pid, unsigned long ms) {
    if (WaitForSingleObject(process, static_cast<DWORD>(ms)) == WAIT_OBJECT_0) {
        if (!g_json) {
            std::printf("Process %lu has exited.\n", pid);
        }
        return kOk;
    }
    if (!g_json) {
        std::printf("Process %lu is still running after %lu ms.\n", pid, ms);
    }
    return kStillRunning;
}

/* Ticks left until deadline, 0 once it has passed. */
unsigned long left_until(ULONGLONG deadline) {
    const ULONGLONG now = GetTickCount64();
    return now < deadline ? static_cast<unsigned long>(deadline - now) : 0;
}

/* --force-after: SIGKILL (TerminateProcess) through the handle held from before the signal, so never to
   another process given the PID. Reports it unless --json. */
bool force(HANDLE process, uint32_t flags, unsigned long force_after_ms) {
    const wk_options opts{sizeof(wk_options), WK_METHOD_TERMINATE,
                          (flags & WK_FLAG_DEBUG_TRACE) | WK_FLAG_ALLOW_TERMINATE, 0};
    wk_result result{};
    result.struct_size = sizeof(wk_result);
    const bool forced = wk_succeeded(wk_send_handle(process, WK_SIGKILL, &opts, &result));
    if (!g_json) {
        const unsigned long pid = GetProcessId(process);
        if (forced) {
            std::printf("Process %lu was still running after %lu ms: ended it.\n", pid, force_after_ms);
        } else {
            std::fprintf(stderr, "Error: process %lu was still running after %lu ms and could not be ended: %s.\n",
                         pid, force_after_ms, wk_status_string(result.status));
        }
    }
    return forced;
}

/*
 * The opening access for a process to wait for. To force it, with PROCESS_TERMINATE too; a process that
 * refuses that right is held without it (forcing it then fails).
 */
HANDLE open_held(uint32_t pid, bool to_force) {
    const DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    if (to_force) {
        const HANDLE process = OpenProcess(access | PROCESS_TERMINATE, FALSE, pid);
        if (process != nullptr || GetLastError() != ERROR_ACCESS_DENIED) {
            return process;
        }
    }
    return OpenProcess(access, FALSE, pid);
}
#endif

int exit_for(wk_status status) {
    switch (status) {
        case WK_OK:                       return kOk;
        case WK_REQUESTED:                return kOk;
        case WK_ERR_INVALID_ARGUMENT:     return kInvalidArgument;
        case WK_ERR_NO_SUCH_PROCESS:      return kNoSuchProcess;
        case WK_ERR_PERMISSION:           return kPermission;
        case WK_ERR_NOT_ATTACHED:         return kNotAttached;
        case WK_ERR_METHOD_UNAVAILABLE:   return kMethodUnavailable;
        case WK_ERR_SYSTEM:               return kSystem;
        case WK_ERR_BUFFER_TOO_SMALL:     return kSystem;
    }
    return kSystem;
}

/* -SIGCLOSE with --close-ends-process: the close was delivered, but ending the process failed. */
bool close_end_failed(const wk_result& result) {
    return result.status == WK_OK && (result.notes & WK_NOTE_PROCESS_NOT_ENDED) != 0;
}

void print_result(const wk_result& result, wk_signal sig, unsigned long pid) {
    if (result.status == WK_REQUESTED) {
        std::printf("Request sent (the app may still refuse). type: %s | pid: %lu | method: %s\n",
                    signal_name(sig), pid, method_name(result.method_used));
        return;
    }
    if (close_end_failed(result)) {
        std::printf("Signal sent. type: %s | pid: %lu | method: %s\n", signal_name(sig), pid,
                    method_name(result.method_used));
        std::fprintf(stderr, "Error: the process is still running and could not be ended (win32 error %lu).\n",
                     static_cast<unsigned long>(result.win32_error));
        return;
    }
    if (result.status == WK_OK) {
        std::printf("Signal sent successfully. type: %s | pid: %lu | method: %s\n",
                    signal_name(sig), pid, method_name(result.method_used));
        if ((result.notes & WK_NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0) {
            std::fprintf(stderr, "Warning: another process joined the target's console during the send and may "
                                 "have received the signal too.\n");
        }
        return;
    }
    switch (result.status) {
        case WK_ERR_NO_SUCH_PROCESS:
            std::fprintf(stderr, "Error: Pid doesn't exist.\n");
            break;
        case WK_ERR_PERMISSION:
            std::fprintf(stderr, "Not enough permission to send the signal.\n");
            break;
        case WK_ERR_NOT_ATTACHED:
            std::fprintf(stderr, "Error: the target process isn't attached to a console this tool can reach.\n");
            break;
        case WK_ERR_METHOD_UNAVAILABLE:
            if (result.reason == WK_REASON_OTHERS_ON_CONSOLE) {
                std::fprintf(stderr, "Error: the target can't be signaled alone, and other processes share its "
                                     "console. --allow-console-wide signals all of them (try --trace).\n");
            } else if (result.reason == WK_REASON_FLAG_REQUIRED && sig == WK_SIGKILL) {
                std::fprintf(stderr, "Error: -SIGKILL needs --allow-terminate.\n");
            } else {
                std::fprintf(stderr, "Error: no delivery method succeeded: %s (try --trace).\n", wk_reason_string(result.reason));
            }
            break;
        default:
            std::fprintf(stderr, "Error: %s (win32 error %lu)\n", wk_status_string(result.status),
                        static_cast<unsigned long>(result.win32_error));
            break;
    }
}

/* --json names: the same as the npm and Python packages' results. */
const char* status_key(int32_t status) {
    static const char* const kKeys[] = {"ok",     "invalid-argument", "no-such-process", "permission", "not-attached",
                                        "method-unavailable", "system", "requested", "system"};
    return status >= 0 && status < 9 ? kKeys[status] : "system";
}

const char* reason_key(int32_t reason) {
    static const char* const kKeys[] = {nullptr,         "not-supported",   "flag-required",
                                        "helper-missing", "shared-console", "no-window",
                                        "helper-mismatch", "others-on-console", "routine-mismatch"};
    return reason > 0 && reason < 9 ? kKeys[reason] : nullptr;
}

void print_json_text(const char* text) {
    if (text == nullptr) {
        std::printf("null");
    } else {
        std::printf("\"%s\"", text); /* only fixed ASCII names, nothing to escape */
    }
}

const char* json_bool(bool value) {
    return value ? "true" : "false";
}

/* One process's result, as JSON fields without the braces. exited: -1 not waited for, 0 still running, 1 exited. */
void print_json_fields(const wk_result& result, unsigned long pid, wk_signal sig, int exited, bool forced) {
    const char* method = method_name(result.method_used);
    std::printf("\"ok\":%s,\"requested\":%s,\"pid\":%lu,\"signal\":\"%s\",\"method\":",
                json_bool(result.status == WK_OK || result.status == WK_REQUESTED),
                json_bool(result.status == WK_REQUESTED), pid, signal_name(sig));
    print_json_text(std::strcmp(method, "none") == 0 ? nullptr : method);
    std::printf(",\"status\":\"%s\",\"reason\":", status_key(result.status));
    print_json_text(reason_key(result.reason));
    std::printf(",\"win32_error\":%lu,\"others_may_have_received\":%s,\"process_not_ended\":%s,\"exited\":%s,"
                "\"forced\":%s",
                static_cast<unsigned long>(result.win32_error),
                json_bool((result.notes & WK_NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0),
                json_bool((result.notes & WK_NOTE_PROCESS_NOT_ENDED) != 0),
                exited < 0 ? "null" : json_bool(exited == 1), json_bool(forced));
}

#if defined(_WIN32)
/* The exit code for a failed OpenProcess. */
int exit_for_open_error(DWORD error) {
    return error == ERROR_INVALID_PARAMETER ? kNoSuchProcess : error == ERROR_ACCESS_DENIED ? kPermission : kSystem;
}

wk_status status_for_open_error(DWORD error) {
    return error == ERROR_INVALID_PARAMETER ? WK_ERR_NO_SUCH_PROCESS
           : error == ERROR_ACCESS_DENIED   ? WK_ERR_PERMISSION
                                            : WK_ERR_SYSTEM;
}

struct TreeEntry {
    unsigned long pid = 0;
    wk_result result{};
    bool skipped = false;
    int exited = -1;
    bool forced = false;
};

/* --json for --tree and --children; returns code. list_status is about listing the tree, as in the packages. */
int finish_tree(int code, wk_status list_status, unsigned long pid, wk_signal sig, uint32_t unopened,
                const std::vector<TreeEntry>& entries) {
    if (!g_json) {
        return code;
    }
    const wk_status listed = list_status == WK_OK || list_status == WK_ERR_NO_SUCH_PROCESS ||
                                     list_status == WK_ERR_PERMISSION || list_status == WK_ERR_INVALID_ARGUMENT
                                 ? list_status
                                 : WK_ERR_SYSTEM;
    std::printf("{\"ok\":%s,\"list_status\":\"%s\",\"pid\":%lu,\"signal\":\"%s\",\"unopened\":%lu,\"processes\":[",
                json_bool(code == kOk), status_key(listed), pid, signal_name(sig), static_cast<unsigned long>(unopened));
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::printf(i == 0 ? "{" : ",{");
        print_json_fields(entries[i].result, entries[i].pid, sig, entries[i].exited, entries[i].forced);
        std::printf(",\"skipped\":%s}", json_bool(entries[i].skipped));
    }
    std::printf("]}\n");
    return code;
}

/* Closes the handles it holds, however the run ends. */
struct HeldHandles {
    std::vector<void*> handles;
    HeldHandles() = default;
    ~HeldHandles() { wk_close_handles(handles.data(), static_cast<uint32_t>(handles.size())); }
    HeldHandles(const HeldHandles&) = delete;
    HeldHandles& operator=(const HeldHandles&) = delete;
    HeldHandles(HeldHandles&&) = delete;
    HeldHandles& operator=(HeldHandles&&) = delete;
};

/*
 * True for a cmd.exe that has child processes. Sent Ctrl+C or Ctrl+Break while it runs a batch file,
 * cmd.exe asks "Terminate batch job (Y/N)?" once the child exits, and waits for an answer nobody
 * gives. Left alone, it goes on when its children exit: to the next line of the batch file, or out.
 */
bool is_cmd_with_children(void* process) {
    wchar_t path[MAX_PATH] = {0};
    DWORD size = MAX_PATH;
    if (!QueryFullProcessImageNameW(static_cast<HANDLE>(process), 0, path, &size)) {
        return false;
    }
    const wchar_t* name = path;
    for (const wchar_t* c = path; *c != L'\0'; ++c) {
        if (*c == L'\\' || *c == L'/') {
            name = c + 1;
        }
    }
    if (_wcsicmp(name, L"cmd.exe") != 0) {
        return false;
    }
    uint32_t children = 0;
    uint32_t unopened = 0;
    return wk_open_descendants_handle(process, nullptr, 0, &children, &unopened) == WK_OK &&
           (children != 0 || unopened != 0);
}

/*
 * --tree and --children: the target's descendants, deepest first, then (with --tree) the target, each
 * signaled on its own through a handle held from before the sends, so a process that exits can't be
 * mixed up with one given its PID. A process that has exited by its turn counts as done.
 */
int run_tree(uint32_t pid, wk_signal sig, const wk_options& opts, bool include_target, bool wait_requested,
             unsigned long wait_ms, long force_after_ms) {
    HeldHandles held;
    const HANDLE target = open_held(pid, force_after_ms >= 0);
    std::vector<TreeEntry> entries;
    if (target == nullptr) {
        const DWORD error = GetLastError();
        if (!g_json) {
            std::fprintf(stderr, "Error: can't open process %lu (win32 error %lu); nothing sent.\n",
                         static_cast<unsigned long>(pid), static_cast<unsigned long>(error));
        }
        return finish_tree(exit_for_open_error(error), status_for_open_error(error), pid, sig, 0, entries);
    }

    /* Room for most trees at once; if the tree is larger (or grows), ask again with the count needed. */
    uint32_t count = 0;
    uint32_t unopened = 0;
    wk_status status = WK_ERR_BUFFER_TOO_SMALL;
    std::size_t capacity = 64;
    for (int attempt = 0; attempt < 5 && status == WK_ERR_BUFFER_TOO_SMALL; ++attempt) {
        held.handles.assign(capacity, nullptr);
        status = wk_open_descendants_handle(target, held.handles.data(), static_cast<uint32_t>(held.handles.size()),
                                            &count, &unopened);
        capacity = static_cast<std::size_t>(count) + 16;
    }
    if (status != WK_OK) {
        if (!g_json) {
            std::fprintf(stderr, "Error: can't list the child processes of %lu: %s; nothing sent.\n",
                         static_cast<unsigned long>(pid), wk_status_string(status));
        }
        held.handles.clear();
        CloseHandle(target);
        return finish_tree(exit_for(status), status, pid, sig, unopened, entries);
    }
    held.handles.resize(count);
    if (include_target) {
        held.handles.push_back(target); /* closed with the rest */
    } else {
        CloseHandle(target);
    }

    int code = kOk;
    if (unopened != 0) {
        if (!g_json) {
            std::fprintf(stderr,
                         "Error: %lu child process(es) can't be opened by this process and won't be signaled.\n",
                         static_cast<unsigned long>(unopened));
        }
        code = kPermission;
    }
    if (held.handles.empty()) {
        if (code == kOk) {
            if (!g_json) {
                std::fprintf(stderr, "Error: process %lu has no child processes.\n", static_cast<unsigned long>(pid));
            }
            code = kNoSuchProcess;
        }
        return finish_tree(code, WK_OK, pid, sig, unopened, entries);
    }

    /* Decided before anything is sent: once its children have exited, a cmd.exe has none left to tell by. */
    std::vector<bool> skip(held.handles.size(), false);
    if (sig == WK_SIGINT || sig == WK_SIGBREAK) {
        for (std::size_t i = 0; i < held.handles.size(); ++i) {
            skip[i] = is_cmd_with_children(held.handles[i]);
        }
    }

    std::vector<std::size_t> signaled; /* indexes into held.handles and entries */
    entries.resize(held.handles.size());
    for (std::size_t i = 0; i < held.handles.size(); ++i) {
        void* process = held.handles[i];
        const unsigned long process_pid = GetProcessId(static_cast<HANDLE>(process));
        entries[i].pid = process_pid;
        if (skip[i]) {
            if (!g_json) {
                std::printf("Skipped process %lu (cmd.exe with child processes): it ends when they do; given %s it "
                            "would ask \"Terminate batch job (Y/N)?\" and wait.\n",
                            process_pid, signal_name(sig));
            }
            entries[i].skipped = true;
            signaled.push_back(i); /* --wait waits for it too */
            continue;
        }
        wk_result& result = entries[i].result;
        result.struct_size = sizeof(wk_result);
        wk_send_handle(process, sig, &opts, &result);
        if (result.status == WK_ERR_NO_SUCH_PROCESS) {
            if (!g_json) {
                std::printf("Process %lu has already exited.\n", process_pid);
            }
            continue;
        }
        if (!g_json) {
            print_result(result, sig, process_pid);
        }
        int this_code = exit_for(result.status);
        if (close_end_failed(result)) {
            this_code = kStillRunning;
        }
        if (result.status == WK_OK || result.status == WK_REQUESTED) {
            signaled.push_back(i);
        }
        if (code == kOk && this_code != kOk) {
            code = this_code;
        }
    }

    if (wait_requested) {
        /*
         * Two passes, so a process that outlives its wait (a skipped cmd.exe still running its batch file, or
         * one that couldn't be forced) can't hold up the others: first force every process still running at
         * the one force deadline, then wait for them all by the one overall deadline.
         */
        const ULONGLONG started = GetTickCount64();
        ULONGLONG deadline = started + wait_ms;
        if (force_after_ms >= 0) {
            bool forced_any = false;
            for (const std::size_t i : signaled) {
                if (entries[i].skipped) {
                    continue; /* never forced: it ends when its children do */
                }
                const HANDLE process = static_cast<HANDLE>(held.handles[i]);
                if (WaitForSingleObject(process, left_until(started + static_cast<ULONGLONG>(force_after_ms))) ==
                    WAIT_TIMEOUT) {
                    entries[i].forced = force(process, opts.flags, static_cast<unsigned long>(force_after_ms));
                    forced_any = forced_any || entries[i].forced;
                }
            }
            if (forced_any) { /* one grace for all of them, from when the last one was forced */
                const ULONGLONG graced = GetTickCount64() + kForceGraceMs;
                deadline = deadline > graced ? deadline : graced;
            }
        }
        bool all_exited = true;
        for (const std::size_t i : signaled) {
            const unsigned long left = left_until(deadline);
            const int waited = wait_for_exit_or_report(static_cast<HANDLE>(held.handles[i]), entries[i].pid, left);
            entries[i].exited = waited == kOk ? 1 : 0;
            all_exited = all_exited && waited == kOk;
        }
        if (code == kOk && !all_exited) {
            code = kStillRunning;
        }
    }
    return finish_tree(code, WK_OK, pid, sig, unopened, entries);
}
#endif

#if defined(_WIN32) && defined(WK_SELF_HELPER)
/*
 * The helper mode: argv[0] is --wk-helper, then the helper's arguments. Every one of them is a word
 * or a decimal number in ASCII, so each byte becomes one wide character; any other byte becomes '?',
 * which the helper refuses like any bad argument.
 */
int run_as_helper(int argc, char* argv[]) {
    std::vector<std::wstring> wide(static_cast<std::size_t>(argc));
    std::vector<wchar_t*> pointers(static_cast<std::size_t>(argc) + 1, nullptr);
    for (int i = 0; i < argc; ++i) {
        for (const char* c = argv[i]; *c != '\0'; ++c) {
            const unsigned char byte = static_cast<unsigned char>(*c);
            wide[i].push_back(byte < 0x80 ? static_cast<wchar_t>(byte) : L'?');
        }
        pointers[i] = wide[i].data();
    }
    return wk::helper::helper_main(argc, pointers.data());
}
#endif

} // namespace

int main(int argc, char* argv[]) {
#if defined(_WIN32) && defined(WK_SELF_HELPER)
    /* First, before any output or other work: in helper mode this process is only the helper. */
    if (argc >= 2 && std::strcmp(argv[1], wk::common::kHelperModeArgumentNarrow) == 0) {
        return run_as_helper(argc - 1, argv + 1);
    }
#endif
    if (argc == 1) {
        std::fprintf(stderr, "Not enough argument. Use -h for help.\n");
        return kUsage;
    }

    const SignalName* signal = nullptr;
    const char* pid_text = nullptr;
    uint32_t methods = WK_METHOD_DEFAULT;
    uint32_t flags = 0;
    unsigned long wait_ms = 0;
    bool wait_requested = false; /* --wait=0 is a request too: check at once whether it has exited */
    long force_after_ms = -1;    /* --force-after; -1: never */
    uint32_t close_end_ms = 0;
    bool tree = false;     /* --tree */
    bool children = false; /* --children */

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];

        if (std::strcmp(arg, "-h") == 0) {
            print_version();
            print_help();
            return kOk;
        }
        if (std::strcmp(arg, "--version") == 0) {
            print_version();
            return kOk;
        }
        if (std::strcmp(arg, "-l") == 0) {
            print_list();
            return kOk;
        }
        if (std::strncmp(arg, "--method=", 9) == 0) {
            if (!parse_methods(arg + 9, methods)) {
                std::fprintf(stderr, "Unknown method in %s. Use -h for help.\n", arg);
                return kUsage;
            }
            continue;
        }
        if (std::strcmp(arg, "--allow-console-wide") == 0) {
            flags |= WK_FLAG_ALLOW_CONSOLE_WIDE;
            continue;
        }
        if (std::strcmp(arg, "--allow-terminate") == 0) {
            flags |= WK_FLAG_ALLOW_TERMINATE;
            continue;
        }
        if (std::strncmp(arg, "--wait=", 7) == 0) {
            if (!parse_ms(arg + 7, 0, kMaxWaitMs, wait_ms)) {
                std::fprintf(stderr, "Invalid %s (use 0 to %lu milliseconds). Use -h for help.\n", arg, kMaxWaitMs);
                return kUsage;
            }
            wait_requested = true;
            continue;
        }
        if (std::strncmp(arg, "--force-after=", 14) == 0) {
            unsigned long value = 0;
            if (!parse_ms(arg + 14, 0, kMaxWaitMs, value)) {
                std::fprintf(stderr, "Invalid %s (use 0 to %lu milliseconds). Use -h for help.\n", arg, kMaxWaitMs);
                return kUsage;
            }
            force_after_ms = static_cast<long>(value);
            continue;
        }
        if (std::strcmp(arg, "--close-ends-process") == 0) {
            close_end_ms = kDefaultCloseEndMs;
            continue;
        }
        if (std::strncmp(arg, "--close-ends-process=", 21) == 0) {
            unsigned long value = 0;
            if (!parse_ms(arg + 21, 1, WK_CLOSE_END_MS_MAX, value)) {
                std::fprintf(stderr, "Invalid %s (use 1 to %lu milliseconds). Use -h for help.\n", arg,
                             static_cast<unsigned long>(WK_CLOSE_END_MS_MAX));
                return kUsage;
            }
            close_end_ms = static_cast<uint32_t>(value);
            continue;
        }
        if (std::strcmp(arg, "--tree") == 0) {
            tree = true;
            continue;
        }
        if (std::strcmp(arg, "--children") == 0) {
            children = true;
            continue;
        }
        if (std::strcmp(arg, "--trace") == 0) {
            flags |= WK_FLAG_DEBUG_TRACE;
            continue;
        }
        if (std::strcmp(arg, "--json") == 0) {
            g_json = true;
            continue;
        }
        if (arg[0] == '-') {
            const SignalName* found = find_signal(arg);
            if (found == nullptr) {
                std::fprintf(stderr, "Signal type %s not supported. Use -h for help.\n", arg);
                return kUsage;
            }
            if (signal != nullptr) {
                std::fprintf(stderr, "Only one signal type can be given. Use -h for help.\n");
                return kUsage;
            }
            signal = found;
            continue;
        }
        if (pid_text != nullptr) {
            std::fprintf(stderr, "Only one pid can be given. Use -h for help.\n");
            return kUsage;
        }
        pid_text = arg;
    }

    if (signal == nullptr || pid_text == nullptr) {
        std::fprintf(stderr, "Not enough argument. Use -h for help.\n");
        return kUsage;
    }

    char* end = nullptr;
    errno = 0;
    const unsigned long long parsed = std::strtoull(pid_text, &end, 10);
    if (end == pid_text || *end != '\0' || errno == ERANGE || parsed == 0 || parsed > 0xFFFFFFFFull) {
        std::fprintf(stderr, "Invalid pid: %s\n", pid_text);
        return kUsage;
    }
    if ((parsed & 3u) != 0) {
        /* Windows ignores these bits when opening a process, so the library refuses such a PID. */
        std::fprintf(stderr, "Invalid pid: %s (a Windows process ID never has its two low bits set)\n", pid_text);
        return kUsage;
    }

    if (close_end_ms != 0 && signal->sig != WK_SIGCLOSE) {
        std::fprintf(stderr, "--close-ends-process applies to -SIGCLOSE only. Use -h for help.\n");
        return kUsage;
    }

    if (tree && children) {
        std::fprintf(stderr, "--tree and --children can't be used together. Use -h for help.\n");
        return kUsage;
    }
    if ((tree || children) && close_end_ms != 0) {
        /* It would wait for each process's handler in turn; a real console close reaches them all at once. */
        std::fprintf(stderr, "--close-ends-process can't be used with --tree or --children. Use -h for help.\n");
        return kUsage;
    }
    if ((tree || children) && (flags & WK_FLAG_ALLOW_CONSOLE_WIDE) != 0) {
        /* A console-wide send reaches every process on the console, so a tree on one console would get it twice. */
        std::fprintf(stderr, "--tree and --children signal each process alone: not with --allow-console-wide. "
                             "Use -h for help.\n");
        return kUsage;
    }

    if (force_after_ms >= 0) {
        if (signal->sig == WK_SIGKILL) {
            std::fprintf(stderr, "--force-after doesn't apply to -SIGKILL. Use -h for help.\n");
            return kUsage;
        }
        if (!wait_requested) {
            wait_ms = static_cast<unsigned long>(force_after_ms) + 5000 > kMaxWaitMs
                          ? kMaxWaitMs
                          : static_cast<unsigned long>(force_after_ms) + 5000;
            wait_requested = true;
        } else if (wait_ms < static_cast<unsigned long>(force_after_ms)) {
            std::fprintf(stderr, "--wait can't be less than --force-after. Use -h for help.\n");
            return kUsage;
        }
    }

    const uint32_t pid = static_cast<uint32_t>(parsed);
    wk_options opts{sizeof(wk_options), methods, flags, close_end_ms};
    if (tree || children) {
#if defined(_WIN32)
        return run_tree(pid, signal->sig, opts, tree, wait_requested, wait_ms, force_after_ms);
#else
        std::fprintf(stderr, "--tree and --children are supported on Windows only.\n");
        return kUsage;
#endif
    }
    wk_result result{};
    result.struct_size = sizeof(wk_result);
#if defined(_WIN32)
    /*
     * With --wait, hold the process from before the send and wait on that same handle: opening it
     * again afterwards could find a new process that was given the PID after the target exited.
     */
    HANDLE held = nullptr;
    if (wait_requested) {
        held = open_held(pid, force_after_ms >= 0);
        if (held == nullptr) {
            /* Refuse before sending: a signal sent to a process we can't wait for would be reported as failed. */
            const DWORD error = GetLastError();
            if (g_json) {
                result.status = status_for_open_error(error);
                result.win32_error = error;
                std::printf("{");
                print_json_fields(result, static_cast<unsigned long>(pid), signal->sig, -1, false);
                std::printf("}\n");
            } else {
                std::fprintf(stderr, "Error: can't wait for process %lu (win32 error %lu); nothing sent.\n",
                             static_cast<unsigned long>(pid), static_cast<unsigned long>(error));
            }
            return exit_for_open_error(error);
        }
    }
    if (held != nullptr) {
        wk_send_handle(held, signal->sig, &opts, &result);
    } else {
        wk_send(pid, signal->sig, &opts, &result);
    }
#else
    wk_send(pid, signal->sig, &opts, &result);
#endif
    if (!g_json) {
        print_result(result, signal->sig, static_cast<unsigned long>(pid));
    }
    int code = exit_for(result.status);
    int exited = -1;
    bool forced = false;
    if (close_end_failed(result)) {
        code = kStillRunning;
    } else if (wait_requested) {
        if (result.status == WK_REQUESTED || result.status == WK_OK) {
#if defined(_WIN32)
            const ULONGLONG deadline = GetTickCount64() + wait_ms;
            unsigned long left = wait_ms;
            if (force_after_ms >= 0 &&
                WaitForSingleObject(held, static_cast<DWORD>(force_after_ms)) == WAIT_TIMEOUT) {
                forced = force(held, flags, static_cast<unsigned long>(force_after_ms));
                left = left_until(deadline);
                left = forced && left < kForceGraceMs ? kForceGraceMs : left;
            } else if (force_after_ms >= 0) {
                left = 0; /* exited before force_after: it has, so no wait is left to do */
            }
            code = wait_for_exit_or_report(held, static_cast<unsigned long>(pid), left);
            exited = code == kOk ? 1 : 0;
#else
            std::fprintf(stderr, "--wait is supported on Windows only.\n");
            code = kUsage;
#endif
        } else if (!g_json) {
            std::fprintf(stderr, "--wait not applied: the signal was not sent (status %s).\n",
                         wk_status_string(result.status));
        }
    }
    if (g_json) {
        std::printf("{");
        print_json_fields(result, static_cast<unsigned long>(pid), signal->sig, exited, forced);
        std::printf("}\n");
    }
#if defined(_WIN32)
    if (held != nullptr) {
        CloseHandle(held);
    }
#endif
    return code;
}
