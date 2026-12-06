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
 *   --trace            print each delivery attempt to stderr
 *
 * Exit codes: 0 success; 1 usage; 2 invalid argument; 3 no such process; 4 permission denied;
 * 5 target not attached to a console; 6 no delivery method succeeded; 7 system error;
 * 8 still running (after --wait, or -SIGCLOSE --close-ends-process could not end it).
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

#if defined(_WIN32) && defined(WK_SELF_HELPER)
#include "common/helper_codes.hpp"
#include "helper/wk_helper.hpp"

#include <string>
#include <vector>
#endif

namespace {

/* Longest --wait the CLI accepts: one hour. */
constexpr unsigned long kMaxWaitMs = 3600000UL;
/* --close-ends-process without a value: the time Windows gives a close handler on a real console close. */
constexpr uint32_t kDefaultCloseEndMs = 5000;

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

/* The tool's version as built (with its pre-release label), and the version of the DLL it loaded. */
void print_version() {
    const char* label = WK_VERSION_PRERELEASE;
    const uint32_t v = wk_version();
    std::printf("Windows Kill %u.%u.%u%s%s | Windows Kill Library %u.%u.%u\n", WK_VERSION_MAJOR, WK_VERSION_MINOR,
                WK_VERSION_PATCH, label[0] != '\0' ? "-" : "", label, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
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
        "  --trace            print each delivery attempt to stderr\n");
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
        std::printf("Process %lu has exited.\n", pid);
        return kOk;
    }
    std::printf("Process %lu is still running after %lu ms.\n", pid, ms);
    return kStillRunning;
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
    uint32_t close_end_ms = 0;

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
        if (std::strcmp(arg, "--trace") == 0) {
            flags |= WK_FLAG_DEBUG_TRACE;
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

    const uint32_t pid = static_cast<uint32_t>(parsed);
    wk_options opts{sizeof(wk_options), methods, flags, close_end_ms};
    wk_result result{};
    result.struct_size = sizeof(wk_result);
#if defined(_WIN32)
    /*
     * With --wait, hold the process from before the send and wait on that same handle: opening it
     * again afterwards could find a new process that was given the PID after the target exited.
     */
    HANDLE held = nullptr;
    if (wait_requested) {
        held = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        if (held == nullptr) {
            /* Refuse before sending: a signal sent to a process we can't wait for would be reported as failed. */
            const DWORD error = GetLastError();
            std::fprintf(stderr, "Error: can't wait for process %lu (win32 error %lu); nothing sent.\n",
                         static_cast<unsigned long>(pid), static_cast<unsigned long>(error));
            return error == ERROR_INVALID_PARAMETER ? kNoSuchProcess
                   : error == ERROR_ACCESS_DENIED   ? kPermission
                                                    : kSystem;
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
    print_result(result, signal->sig, static_cast<unsigned long>(pid));
    int code = exit_for(result.status);
    if (close_end_failed(result)) {
        code = kStillRunning;
    } else if (wait_requested) {
        if (result.status == WK_REQUESTED || result.status == WK_OK) {
#if defined(_WIN32)
            code = wait_for_exit_or_report(held, static_cast<unsigned long>(pid), wait_ms);
#else
            std::fprintf(stderr, "--wait is supported on Windows only.\n");
            code = kUsage;
#endif
        } else {
            std::fprintf(stderr, "--wait not applied: the signal was not sent (status %s).\n",
                         wk_status_string(result.status));
        }
    }
#if defined(_WIN32)
    if (held != nullptr) {
        CloseHandle(held);
    }
#endif
    return code;
}
