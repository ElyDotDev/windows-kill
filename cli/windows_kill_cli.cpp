/*
 * windows-kill - send a POSIX-style signal to a process by PID.
 *
 * Usage: windows-kill [options] -SIGNAL PID
 *        windows-kill [--wait=MS] [--force-after=MS] --service=NAME   (stop a Windows service, as `sc stop`)
 *   -SIGINT | -2       Ctrl+C
 *   -SIGBREAK | -21    Ctrl+Break
 *   -SIGCLOSE          console close event, to the target only
 *   -SIGSHUTDOWN       shutdown event (CTRL_SHUTDOWN_EVENT), to the target only
 *   -SIGTERM | -15     graceful close: WM_CLOSE to the app's windows, or a close event to a console app
 *   -SIGKILL | -9      forced kill: TerminateProcess (needs --allow-terminate)
 *   -s NAME            the signal by name (-s INT, -s SIGINT, -s 0); names in any case, with or without SIG
 *   -l                 list signals (alone)
 *   -h                 help, with the version
 *   --version          print the version
 *   --method=LIST      comma-separated: helper, kernel32, window, terminate
 *   --close-ends-process[=MS]  after SIGCLOSE, end the process like a real console close
 *   --allow-terminate  allow the terminate method (SIGKILL)
 *   --allow-console-wide  allow Ctrl+C / Ctrl+Break to reach every process on the target's console
 *   --allow-end-session  let SIGTERM ask an app with no visible window to close, as installers do
 *   --allow-thread-quit  let SIGTERM post WM_QUIT to a GUI program with no top-level window (a message loop only)
 *   --break-if-ctrl-c-ignored  with SIGINT, send Ctrl+Break instead to a process that ignores Ctrl+C
 *   --wait=MS          after a successful send or request, wait up to MS for the process to exit
 *   --force-after=MS   if the process is still running MS after the signal, end it (TerminateProcess)
 *   --ctrl-c-exit-code  end a process (SIGKILL, --force-after) with exit code 0xC000013A, not 1
 *   --tree             the process and all its descendants, deepest first, each on its own
 *   --descendants-only         its descendants only
 *   --end-batch-prompt  with --tree or --descendants-only, end a skipped cmd.exe left at its batch prompt
 *   --explain          say what the send would do and why; nothing is sent
 *   --trace            print each delivery attempt to stderr
 *   --json             print the result as one JSON object on stdout, and nothing else
 *
 * Exit codes: 0 success; 1 usage; 2 invalid argument; 3 no such process; 4 permission denied;
 * 5 target not attached to a console; 6 no delivery method succeeded; 7 system error;
 * 8 still running (after --wait, or -SIGCLOSE --close-ends-process could not end it). With --tree or
 * --descendants-only: 0 only if every process got the signal (one that exited meanwhile counts), otherwise the
 * first failure's code; --descendants-only with no child processes is 3. With --explain: the code of a send that is
 * known to fail (3, 4 or 6; whether the target has a console, 5, can't be told without a send), otherwise 0.
 *
 * The library is built into this program (no windows_kill.dll), and with WK_SELF_HELPER the program
 * is also the library's native helper: run with --wk-helper first, it is wk-helper-*.exe instead of
 * the command-line tool (see wmain). Only a 64-bit build's 32-bit targets still need a
 * helper file, wk-helper-x86.exe, next to it.
 */
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>

#if defined(_WIN32)
#  include <windows.h>
#endif

#include "windows_kill.h"

#include <memory>
#include <new>
#include <span>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(WK_SELF_HELPER)
#  include "common/helper_codes.hpp"
#  include "core/process_util.hpp"
#  include "helper/wk_helper.hpp"

#  include <string>
#endif

namespace {

/* Longest --wait the CLI accepts: one hour. */
constexpr unsigned long kMaxWaitMs = 3600000UL;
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
    const char* short_name; /* the number, as on Linux, macOS or Windows' CRT; nullptr: a signal none of them has */
    wk_signal sig;
    const char* description;
};

constexpr SignalName kSignals[] = {
    {"-0", "-0", 0, "check that the process exists; nothing is sent"},
    {"-SIGBREAK", "-21", WK_SIGBREAK, "CTRL + Break"},
    {"-SIGINT", "-2", WK_SIGINT, "CTRL + C"},
    {"-SIGCLOSE", nullptr, WK_SIGCLOSE, "console close event, to the target only"},
    {"-SIGSHUTDOWN", nullptr, WK_SIGSHUTDOWN, "shutdown event, to the target only"},
    {"-SIGTERM", "-15", WK_SIGTERM, "graceful close: ask the app to close"},
    {"-SIGKILL", "-9", WK_SIGKILL, "forced kill (TerminateProcess; needs --allow-terminate)"},
};

struct MethodName {
    const char* name;
    wk_method method;
};

constexpr MethodName kMethods[] = {
    {"helper", WK_METHOD_HELPER_ATTACH},
    {"kernel32", WK_METHOD_KERNEL32_LOOKUP},
    {"window", WK_METHOD_WINDOW_CLOSE},
    {"terminate", WK_METHOD_TERMINATE},
};

/* Numbers that name another signal elsewhere (and were ours before 4.0.0-beta.22): refused, with what to use. */
struct OldNumber {
    const char* arg;
    const char* hint;
};

constexpr OldNumber kOldNumbers[] = {
    {"-1", "SIGHUP on Linux and macOS; for Ctrl+Break use -SIGBREAK or -21"},
    {"-3",
     "SIGQUIT on Linux and macOS; the nearest here is Ctrl+Break, -SIGBREAK. The console close event is -SIGCLOSE"},
    {"-6", "SIGABRT on Linux and macOS; for the shutdown event use -SIGSHUTDOWN"},
};

/* ASCII only, so no locale can change what a signal name matches. */
bool same_ignoring_case(const char* a, const char* b) {
    const auto upper = [](char c) {
        return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    };
    for (; *a != '\0' && upper(*a) == upper(*b); ++a, ++b) {
    }
    return upper(*a) == upper(*b);
}

/*
 * The signal `text` names: what follows the dash of -SIGNAL, or the argument of -s. A number as written (2, not 02),
 * or a name in any case, with or without SIG, as POSIX kill takes it: INT, int, SIGINT, sigint.
 */
const SignalName* find_signal(const char* text) {
    const char* name =
        (text[0] == 'S' || text[0] == 's') && (text[1] == 'I' || text[1] == 'i') && (text[2] == 'G' || text[2] == 'g')
            ? text + 3
            : text;
    for (const SignalName& s : kSignals) {
        if ((s.short_name != nullptr && std::strcmp(text, s.short_name + 1) == 0) ||
            (s.long_name[1] == 'S' && *name != '\0' && same_ignoring_case(name, s.long_name + 4))) {
            return &s;
        }
    }
    return nullptr;
}

/* `text` as find_signal takes it. */
const char* old_number_hint(const char* text) {
    for (const OldNumber& o : kOldNumbers) {
        if (std::strcmp(text, o.arg + 1) == 0) {
            return o.hint;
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

/* Parses "helper,kernel32" into a method mask. Returns false on an unknown or empty name. */
bool parse_methods(const char* list, uint32_t& mask) {
    mask = WK_METHOD_NONE;
    const char* p = list;
    for (;;) {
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
        if (end == nullptr) {
            return true;
        }
        p = end + 1; /* a trailing comma leaves an empty name, refused as one in the middle is */
    }
}

/* The version, pre-release label included. The library is built into the tool, so it has the same one. */
void print_version() {
    std::printf("Windows Kill %s\n", wk_version_string());
    /* The MIT License asks for this notice wherever the program is shipped, so it is shown with the version. */
    std::printf("%s. MIT License: https://github.com/ElyDotDev/windows-kill\n", WK_COPYRIGHT);
}

void print_help() {
    std::printf("You should give the signal type and the pid to send the signal.\n"
                "Example: windows-kill -SIGINT 1236\n"
                "Or stop a Windows service, as `sc stop` does: windows-kill --service=NAME\n"
                "Options:\n"
                "  -SIGINT | -2       CTRL + C, to the target only (see --allow-console-wide)\n"
                "  -SIGBREAK | -21    CTRL + Break, to the target only (see --allow-console-wide)\n"
                "  -SIGCLOSE          console close event (CTRL_CLOSE_EVENT), to the target only. If its\n"
                "                     handler returns TRUE, the process keeps running unless\n"
                "                     --close-ends-process is given\n"
                "  -SIGSHUTDOWN       shutdown event (CTRL_SHUTDOWN_EVENT), to the target only, as when\n"
                "                     Windows shuts down or a container stops. .NET apps on the Generic\n"
                "                     Host (ASP.NET Core) stop gracefully on it\n"
                "  -l                 list of signal types\n"
                "  --version          print the version and exit\n"
                "  -h                 this help\n"
                "  -SIGTERM | -15     graceful close: WM_CLOSE to the app's windows, or for a console\n"
                "                     app, its close event (to the target only). The app may refuse\n"
                "  -SIGKILL | -9      forced kill (TerminateProcess; needs --allow-terminate)\n"
                "  -0                 nothing is sent: exit 0 if the process exists, 3 if not, 4 if it\n"
                "                     exists but this account can't open it. Only --json goes with it\n"
                "  -s NAME            the signal by name, as POSIX kill takes it: -s INT, -s SIGINT,\n"
                "                     or -s 0. Names go in any case, with or without SIG: -INT, -int\n"
                "  --method=LIST      methods to try: helper, kernel32, window, terminate.\n"
                "                     The list is used as given; --allow-* adds a method only without it\n"
                "  --close-ends-process[=MS]  with -SIGCLOSE, wait up to MS (default 5000, as Windows\n"
                "                     does) for the handler, then end the process if it is still running\n"
                "  --allow-terminate  allow the terminate method (for -SIGKILL)\n"
                "  --allow-console-wide  let -SIGINT / -SIGBREAK reach every process on the target's\n"
                "                     console, as typing Ctrl+C there would (its children too). Used only\n"
                "                     when the target can't be signaled alone\n"
                "  --allow-end-session  let -SIGTERM ask an app with no visible window (a tray app)\n"
                "                     to close, as an installer does: the end-session messages\n"
                "  --allow-thread-quit  let -SIGTERM post WM_QUIT to a GUI program with no top-level\n"
                "                     window (a message loop only): its loop may end and it exit.\n"
                "                     Message-only windows don't count; a console program gets its\n"
                "                     close event instead. Without it, such a program is refused\n"
                "                     (no-window)\n"
                "  --break-if-ctrl-c-ignored  with -SIGINT, send Ctrl+Break instead to a\n"
                "                     process that ignores Ctrl+C. One without a Ctrl+Break handler\n"
                "                     is ended at once, with no cleanup; PowerShell stops in its\n"
                "                     debugger instead (end it with -SIGCLOSE or -SIGTERM)\n"
                "  --wait=MS          after a successful send or request, wait up to MS (at most 3600000)\n"
                "                     for the process to exit; exit 8 if it is still running\n"
                "  --force-after=MS   if the process is still running MS after the signal, end it\n"
                "                     (TerminateProcess), then wait for it to exit. --wait defaults\n"
                "                     to MS + 5000. With --tree, MS counts from the last send, and\n"
                "                     it ends each process the signal reached, except a skipped\n"
                "                     cmd.exe\n"
                "  --ctrl-c-exit-code  end a process (-SIGKILL, --force-after) with exit code\n"
                "                     0xC000013A, as Ctrl+C does, instead of 1: its parent sees it\n"
                "                     as interrupted\n"
                "  --tree             signal the process and all its descendants (children, their\n"
                "                     children...), deepest first, each to it alone. Exit 0 only if all\n"
                "                     got it. A cmd.exe with child processes is skipped for Ctrl+C\n"
                "                     and Ctrl+Break (it goes on when they exit). When one is ended by\n"
                "                     force, what it started meanwhile is ended too. Not with\n"
                "                     --allow-console-wide or --close-ends-process\n"
                "  --descendants-only signal its descendants only; exit 3 if it has none\n"
                "  --end-batch-prompt  with --tree or --descendants-only: if a child of a skipped cmd.exe\n"
                "                     ends by Ctrl+C, that cmd.exe asks \"Terminate batch job (Y/N)?\";\n"
                "                     end it then (watched for --wait, or 5000 ms without it). Not for\n"
                "                     an interactive cmd.exe, which it would close\n"
                "  --service=NAME     instead of a signal and pid: stop the Windows service NAME (its\n"
                "                     service name, as `sc query` shows) through the Service Control\n"
                "                     Manager. --wait waits for it to stop; --force-after ends its\n"
                "                     process, if it has one of its own. Usually needs admin rights\n"
                "  --explain          say what the send would do and why, and send nothing: is the\n"
                "                     process there, does it ignore Ctrl+C, which methods would be\n"
                "                     tried. Exit 0 if nothing seen would stop the send, or else the\n"
                "                     code it would fail with. No promise: the process can change.\n"
                "                     Not with --wait, --force-after, --tree, --descendants-only,\n"
                "                     --service, --trace or -0\n"
                "  --trace            print each delivery attempt to stderr\n"
                "  --json             print the result as one JSON object, for scripts; the exit\n"
                "                     code is the same\n"
                "A process started in a new process group without a console of its own (and\n"
                "anything it starts) ignores Ctrl+C: it is delivered and reported sent, but\n"
                "nothing happens. -SIGBREAK (or --break-if-ctrl-c-ignored) reaches such a process.\n");
}

void print_list() {
    std::printf("Available signal types\n");
    for (const SignalName& s : kSignals) {
        if (s.short_name == nullptr) {
            std::printf("\t(%s) : %s\n", s.long_name + 1, s.description); /* a name only: no number */
        } else {
            std::printf("\t(%s) (%s) : %s\n", s.short_name + 1, s.long_name + 1, s.description);
        }
    }
}

#if defined(_WIN32)
/* After the wait: whether --force-after tried to end it, then whether it exited. Unless --json. */
void report_force(const wk_process_result& r, unsigned long force_after_ms) {
    if (g_json || r.skipped != 0) {
        return;
    }
    if (r.forced != 0) {
        std::printf("Process %lu was still running after %lu ms: ending it.\n", static_cast<unsigned long>(r.pid),
                    force_after_ms);
    } else if (r.exited == 0) {
        std::fprintf(stderr, "Error: process %lu was still running after %lu ms and could not be ended.\n",
                     static_cast<unsigned long>(r.pid), force_after_ms);
    }
}

void report_exit(const wk_process_result& r, unsigned long wait_ms) {
    if (g_json) {
        return;
    }
    if (r.exited == 1) {
        std::printf("Process %lu has exited.\n", static_cast<unsigned long>(r.pid));
    } else {
        std::printf("Process %lu is still running after %lu ms.\n", static_cast<unsigned long>(r.pid), wait_ms);
    }
}
#endif

int exit_for(wk_status status) {
    switch (status) {
        case WK_OK:
            return kOk;
        case WK_REQUESTED:
            return kOk;
        case WK_ERR_INVALID_ARGUMENT:
            return kInvalidArgument;
        case WK_ERR_NO_SUCH_PROCESS:
            return kNoSuchProcess;
        case WK_ERR_PERMISSION:
            return kPermission;
        case WK_ERR_NOT_ATTACHED:
            return kNotAttached;
        case WK_ERR_METHOD_UNAVAILABLE:
            return kMethodUnavailable;
        case WK_ERR_SYSTEM:
            return kSystem;
        case WK_ERR_BUFFER_TOO_SMALL:
            return kSystem;
    }
    return kSystem;
}

/* -SIGCLOSE with --close-ends-process: the close was delivered, but ending the process failed, and it wasn't seen
   to exit within the wait either. */
bool close_end_failed(const wk_process_result& result) {
    return result.status == WK_OK && (result.notes & WK_NOTE_PROCESS_NOT_ENDED) != 0 && result.exited != 1;
}

/* The signal that went out: SIGBREAK instead of SIGINT with --break-if-ctrl-c-ignored (WK_NOTE_SENT_BREAK). */
wk_signal sent_signal(const wk_process_result& result, wk_signal sig) {
    return (result.notes & WK_NOTE_SENT_BREAK) != 0 ? WK_SIGBREAK : sig;
}

/* What the option that would help says, for the failures that have one; nullptr for the others. */
const char* failure_hint(wk_reason reason, wk_signal sig) {
    if (reason == WK_REASON_OTHERS_ON_CONSOLE) {
        return "the target can't be signaled alone, and other processes share its console. --allow-console-wide "
               "signals all of them (try --trace).";
    }
    if (reason == WK_REASON_FLAG_REQUIRED && sig == WK_SIGKILL) {
        return "-SIGKILL needs --allow-terminate.";
    }
    if (reason == WK_REASON_FLAG_REQUIRED && sig == WK_SIGTERM) {
        return "the app has no visible window. --allow-end-session asks it to close the way an installer does.";
    }
    if (reason == WK_REASON_NO_WINDOW && sig == WK_SIGTERM) {
        return "the target has no window that SIGTERM can close. If it has no top-level window at all and runs a "
               "message loop, --allow-thread-quit posts WM_QUIT to it (no help for a window that ignores WM_CLOSE).";
    }
    return nullptr;
}

void print_result(const wk_process_result& result, wk_signal asked, unsigned long pid) {
    const wk_signal sig = sent_signal(result, asked);
    if (result.status == WK_REQUESTED) {
        std::printf("Signal sent successfully%s. type: %s | pid: %lu | method: %s\n",
                    result.exited == 1 && result.forced != 1 ? "" : " (the app may still refuse)", signal_name(sig),
                    pid, method_name(result.method_used));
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
        std::printf("Signal sent successfully. type: %s | pid: %lu | method: %s\n", signal_name(sig), pid,
                    method_name(result.method_used));
        if ((result.notes & WK_NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0) {
            std::fprintf(stderr, "Warning: another process joined the target's console during the send and may "
                                 "have received the signal too.\n");
        }
        if ((result.notes & WK_NOTE_SENT_BREAK) != 0) {
            std::fprintf(stderr, "Note: the process ignores Ctrl+C, so Ctrl+Break was sent instead "
                                 "(--break-if-ctrl-c-ignored).\n");
        } else if ((result.notes & WK_NOTE_CTRL_C_IGNORED) != 0) {
            std::fprintf(stderr,
                         "Warning: the process ignores Ctrl+C (started in a new process group, or it turned "
                         "Ctrl+C off), so nothing happens. -SIGBREAK or --break-if-ctrl-c-ignored reaches it.\n");
        }
        const bool acted = (result.notes & WK_NOTE_CTRL_C_IGNORED) == 0 || (result.notes & WK_NOTE_SENT_BREAK) != 0;
        if ((result.notes & WK_NOTE_GUI_PROGRAM) != 0 && acted) {
            std::fprintf(stderr, "Note: the target is a GUI program. Unless it set up a Ctrl handler of its own, "
                                 "Windows ended it at once (0xC000013A), without asking it to save. -SIGTERM asks "
                                 "it to close.\n");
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
            if (const char* hint = failure_hint(result.reason, sig); hint != nullptr) {
                std::fprintf(stderr, "Error: %s\n", hint);
            } else {
                std::fprintf(stderr, "Error: no delivery method succeeded: %s (try --trace).\n",
                             wk_reason_string(result.reason));
            }
            break;
        default:
            if (pid == 0) { /* a tree's entry for no process (see wk_send_tree) */
                std::fprintf(stderr,
                             "Error: can't look for children started later, so some may still be running (win32 error "
                             "%lu).\n",
                             static_cast<unsigned long>(result.win32_error));
                break;
            }
            std::fprintf(stderr, "Error: %s (win32 error %lu)\n", wk_status_string(result.status),
                         static_cast<unsigned long>(result.win32_error));
            break;
    }
}

/* --json names: the same as the npm and Python packages' results. */
const char* status_key(int32_t status) {
    static const char* const kKeys[] = {"ok",         "invalid-argument", "no-such-process",
                                        "permission", "not-attached",     "method-unavailable",
                                        "system",     "requested",        "system"};
    return status >= 0 && status < static_cast<int32_t>(std::size(kKeys)) ? kKeys[status] : "system";
}

const char* reason_key(int32_t reason) {
    static const char* const kKeys[] = {nullptr,           "not-supported",     "flag-required",
                                        "helper-missing",  "shared-console",    "no-window",
                                        "helper-mismatch", "others-on-console", "routine-mismatch"};
    return reason > 0 && reason < static_cast<int32_t>(std::size(kKeys)) ? kKeys[reason] : nullptr;
}

void print_json_text(const char* text) {
    if (text == nullptr) {
        std::printf("null");
    } else {
        std::printf("\"%s\"", text); /* only fixed ASCII names, nothing to escape */
    }
}

#if defined(_WIN32)
/* Caller text as a JSON string: printable ASCII as it is, but " and \, and every other UTF-16 unit as \uXXXX. */
void print_json_wide(const std::wstring& text) {
    std::putchar('"');
    for (const wchar_t c : text) {
        if (c >= 0x20 && c < 0x7F && c != L'"' && c != L'\\') {
            std::putchar(static_cast<char>(c));
        } else {
            std::printf("\\u%04x", static_cast<unsigned>(static_cast<std::uint16_t>(c)));
        }
    }
    std::putchar('"');
}
#endif

const char* json_bool(bool value) {
    return value ? "true" : "false";
}

/* One process's result, as JSON fields without the braces. */
void print_json_fields(const wk_process_result& result, wk_signal sig) {
    const unsigned long pid = result.pid;
    const int exited = result.exited;
    const bool forced = result.forced != 0;
    const char* method = method_name(result.method_used);
    std::printf("\"ok\":%s,\"requested\":%s,\"pid\":%lu,\"signal\":\"%s\",\"method\":",
                json_bool(result.status == WK_OK || result.status == WK_REQUESTED),
                json_bool(result.status == WK_REQUESTED), pid, signal_name(sig));
    print_json_text(std::strcmp(method, "none") == 0 ? nullptr : method);
    std::printf(",\"status\":\"%s\",\"reason\":", status_key(result.status));
    print_json_text(reason_key(result.reason));
    std::printf(",\"win32_error\":%lu,\"others_may_have_received\":%s,\"process_not_ended\":%s,"
                "\"ctrl_c_ignored\":%s,\"sent_break\":%s,\"gui_program\":%s,\"exited\":%s,\"forced\":%s",
                static_cast<unsigned long>(result.win32_error),
                json_bool((result.notes & WK_NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0),
                json_bool((result.notes & WK_NOTE_PROCESS_NOT_ENDED) != 0),
                json_bool((result.notes & WK_NOTE_CTRL_C_IGNORED) != 0),
                json_bool((result.notes & WK_NOTE_SENT_BREAK) != 0),
                json_bool((result.notes & WK_NOTE_GUI_PROGRAM) != 0), exited < 0 ? "null" : json_bool(exited == 1),
                json_bool(forced));
}

/* -0: whether the process exists (wk_process_exists); nothing is sent. Returns the exit code. */
int run_exists(uint32_t pid) {
    wk_result r{};
    wk_process_exists(pid, &r);
    wk_process_result p{};
    p.status = r.status;
    p.win32_error = r.win32_error;
    p.reason = r.reason;
    p.pid = pid;
    p.exited = -1;
    if (g_json) {
        std::printf("{");
        print_json_fields(p, 0);
        std::printf("}\n");
    } else if (r.status == WK_OK) {
        std::printf("Process %lu exists.\n", static_cast<unsigned long>(pid));
    } else if (r.status == WK_ERR_PERMISSION) {
        std::fprintf(stderr, "Process %lu exists, but this account can't open it (win32 error %lu).\n",
                     static_cast<unsigned long>(pid), static_cast<unsigned long>(r.win32_error));
    } else {
        print_result(p, 0, pid);
    }
    return exit_for(r.status);
}

/* The machine's --json name, and what the text calls it; nullptr for one that isn't known. */
struct MachineName {
    uint32_t machine; /* IMAGE_FILE_MACHINE_* */
    const char* key;
    const char* text;
};
constexpr MachineName kMachines[] = {
    {0x8664, "x64", "64-bit"},
    {0x014C, "x86", "32-bit"},
    {0xAA64, "arm64", "ARM64"},
    {0x01C4, "arm", "32-bit ARM"},
};

const MachineName* find_machine(uint32_t machine) {
    for (const MachineName& m : kMachines) {
        if (m.machine == machine) {
            return &m;
        }
    }
    return nullptr;
}

/* "gui" or "console" (IMAGE_SUBSYSTEM_WINDOWS_GUI and _CUI); nullptr for another, or one that couldn't be read. */
const char* program_key(uint32_t subsystem) {
    return subsystem == 2 ? "gui" : subsystem == 3 ? "console" : nullptr;
}

struct NamedCheck {
    const char* method;
    const wk_method_check& check;
};

void print_explained_json(const wk_explanation& e, wk_signal asked, uint32_t pid, wk_signal sig,
                          std::span<const NamedCheck> checks) {
    static const char* const kCheckKeys[] = {"not-tried", "passed", "unsure", "refused"};
    const MachineName* machine = find_machine(e.machine);
    std::printf("{\"sent\":false,\"pid\":%lu,\"signal\":\"%s\",\"would_send\":", static_cast<unsigned long>(pid),
                signal_name(asked));
    print_json_text(wk_succeeded(e.status) ? signal_name(sig) : nullptr);
    std::printf(",\"status\":\"%s\",\"method\":", status_key(e.status));
    print_json_text(e.method != 0 ? method_name(e.method) : nullptr);
    std::printf(",\"reason\":");
    print_json_text(reason_key(e.reason));
    std::printf(",\"win32_error\":%lu,\"machine\":", static_cast<unsigned long>(e.win32_error));
    print_json_text(machine != nullptr ? machine->key : nullptr);
    std::printf(",\"program\":");
    print_json_text(program_key(e.subsystem));
    std::printf(",\"ctrl_c_ignored\":%s,\"others_on_console\":\"not-checked\",\"methods\":{",
                e.ignores_ctrl_c < 0 ? "null" : json_bool(e.ignores_ctrl_c != 0));
    const char* separator = "";
    for (const NamedCheck& c : checks) {
        std::printf("%s\"%s\":{\"check\":\"%s\",\"reason\":", separator, c.method,
                    c.check.check < std::size(kCheckKeys) ? kCheckKeys[c.check.check] : "refused");
        print_json_text(reason_key(c.check.reason));
        std::printf(",\"win32_error\":%lu}", static_cast<unsigned long>(c.check.win32_error));
        separator = ",";
    }
    std::printf("}}\n");
}

/* The line on the target: its architecture, its kind, and Ctrl+C. */
void print_target(const wk_explanation& e, unsigned long pid) {
    const MachineName* machine = find_machine(e.machine);
    const char* program = e.subsystem == 2 ? "GUI program" : e.subsystem == 3 ? "console program" : "program";
    std::printf("PID %lu: %s%s%s. ", pid, machine != nullptr ? machine->text : "", machine != nullptr ? " " : "",
                program);
    std::printf("%s\n", e.ignores_ctrl_c < 0    ? "Whether it ignores Ctrl+C can't be read."
                        : e.ignores_ctrl_c != 0 ? "It ignores Ctrl+C."
                                                : "It doesn't ignore Ctrl+C.");
}

/* The line on the send as a whole. `unsure`: only the attempt tells whether the first method works. `close_end_ms`:
   --close-ends-process, or 0. */
void print_would(const wk_explanation& e, wk_signal sig, bool unsure, uint32_t close_end_ms) {
    if (!wk_succeeded(e.status)) {
        if (const char* hint = failure_hint(e.reason, sig); hint != nullptr) {
            std::printf("Would fail: %s\n", hint);
            return;
        }
        std::printf("Would fail: %s", wk_status_string(e.status));
        if (e.reason != WK_REASON_NONE) {
            std::printf(": %s", wk_reason_string(e.reason));
        }
        if (e.win32_error != 0) {
            std::printf(" (win32 error %lu)", static_cast<unsigned long>(e.win32_error));
        }
        std::printf(".\n");
        return;
    }
    std::printf("Would %s %s with: %s.", unsure ? "try to send" : "send", signal_name(sig), method_name(e.method));
    if ((e.notes & WK_NOTE_SENT_BREAK) != 0) {
        std::printf(" Not SIGINT, which it ignores (--break-if-ctrl-c-ignored).");
    } else if ((e.notes & WK_NOTE_CTRL_C_IGNORED) != 0) {
        std::printf(" Nothing would happen: use -SIGBREAK, or --break-if-ctrl-c-ignored.");
    }
    const bool acts = (e.notes & WK_NOTE_CTRL_C_IGNORED) == 0 || (e.notes & WK_NOTE_SENT_BREAK) != 0;
    if ((e.notes & WK_NOTE_GUI_PROGRAM) != 0 && acts) {
        std::printf(" Unless this GUI program set up a Ctrl handler of its own, Windows would end it at once, without "
                    "asking it to save: -SIGTERM asks it to close.");
    }
    if (e.status == WK_REQUESTED) {
        std::printf(" The app may still refuse.");
    }
    if (close_end_ms != 0) {
        std::printf(" Then its process would be ended, once its handler returns or after %lu ms.",
                    static_cast<unsigned long>(close_end_ms));
    }
    std::printf("\n");
}

/* --explain: what the send would do (wk_explain); nothing is sent. Returns the exit code. */
int run_explain(uint32_t pid, wk_signal asked, const wk_options& opts) {
    wk_explanation e{};
    wk_explain(pid, asked, &opts, &e);
    const wk_signal sig = (e.notes & WK_NOTE_SENT_BREAK) != 0 ? WK_SIGBREAK : asked;
    const NamedCheck checks[] = {
        {"kernel32", e.kernel32}, {"helper", e.helper}, {"window", e.window}, {"terminate", e.terminate}};
    if (g_json) {
        print_explained_json(e, asked, pid, sig, checks);
        return exit_for(e.status);
    }
    /* All zero: it doesn't exist, or can't be opened, and so nothing is known of it. */
    bool opened = false;
    bool unsure = false;
    for (const NamedCheck& c : checks) {
        opened = opened || c.check.check != WK_CHECK_NOT_TRIED;
        unsure = unsure || (c.check.check == WK_CHECK_UNSURE && std::strcmp(c.method, method_name(e.method)) == 0);
    }
    opened = opened || e.machine != 0 || e.subsystem != 0;
    if (opened) {
        print_target(e, static_cast<unsigned long>(pid));
    }
    print_would(e, sig, unsure, opts.close_end_ms);
    if (opened) {
        bool first = true;
        for (const NamedCheck& c : checks) {
            std::printf("  %-10s ", c.method);
            switch (c.check.check) {
                case WK_CHECK_PASSED:
                case WK_CHECK_UNSURE:
                    std::printf("would be tried %s%s\n", first ? "first" : "if those before it fail",
                                c.check.check == WK_CHECK_UNSURE ? "; only the attempt tells whether it works" : "");
                    first = false;
                    break;
                case WK_CHECK_REFUSED:
                    if (c.check.reason != WK_REASON_NONE || c.check.win32_error == 0) {
                        const char* reason = reason_key(c.check.reason);
                        std::printf("would not send (%s)\n", reason != nullptr ? reason : "not-supported");
                    } else {
                        std::printf("would fail (win32 error %lu)\n", static_cast<unsigned long>(c.check.win32_error));
                    }
                    break;
                default:
                    std::printf("not enabled\n");
                    break;
            }
        }
        std::printf("Others on its console: not checked.\n");
    }
    std::printf("Nothing was sent.\n");
    return exit_for(e.status);
}

#if defined(_WIN32)
/*
 * Turns on the debug privilege (SeDebugPrivilege) for this process, if its user has it (administrators, elevated):
 * without it, Windows refuses them another account's process or a service's. Without the privilege nothing changes,
 * and the send reports what it can't open. Only here: the library never changes its caller's rights.
 */
void enable_debug_privilege() {
    HANDLE token = nullptr;
    TOKEN_PRIVILEGES debug{};
    debug.PrivilegeCount = 1;
    debug.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &debug.Privileges[0].Luid) &&
        OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
        AdjustTokenPrivileges(token, FALSE, &debug, 0, nullptr, nullptr);
        CloseHandle(token);
    }
}

/* --json for --tree and --descendants-only; returns code. list_status is about listing the tree, as in the packages. */
int finish_tree(int code, wk_status list_status, unsigned long pid, wk_signal sig, uint32_t unopened,
                std::span<const wk_process_result> entries) {
    if (!g_json) {
        return code;
    }
    const wk_status listed = list_status == WK_OK || list_status == WK_ERR_NO_SUCH_PROCESS ||
                                     list_status == WK_ERR_PERMISSION || list_status == WK_ERR_INVALID_ARGUMENT
                                 ? list_status
                                 : WK_ERR_SYSTEM;
    std::printf("{\"ok\":%s,\"list_status\":\"%s\",\"pid\":%lu,\"signal\":\"%s\",\"unopened\":%lu,\"processes\":[",
                json_bool(code == kOk), status_key(listed), pid, signal_name(sig),
                static_cast<unsigned long>(unopened));
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::printf(i == 0 ? "{" : ",{");
        print_json_fields(entries[i], sig);
        std::printf(",\"skipped\":%s}", json_bool(entries[i].skipped != 0));
    }
    std::printf("]}\n");
    return code;
}

/* The --service name back in UTF-16 (wmain made every argument UTF-8); empty if it isn't valid UTF-8. */
std::wstring wide_service_name(const char* name) {
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, nullptr, 0);
    std::wstring wide;
    if (length > 1) {
        wide.resize(static_cast<std::size_t>(length));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide.data(), length);
        wide.resize(static_cast<std::size_t>(length - 1));
    }
    return wide;
}

/*
 * The service name for the text reports, in the console's code page. No best fit: a character the code page lacks
 * shows as '?', never as another letter that would name another service.
 */
std::string shown_name(const std::wstring& wide) {
    const UINT page = GetConsoleOutputCP() != 0 ? GetConsoleOutputCP() : CP_ACP;
    const DWORD no_best_fit = page == CP_UTF8 ? 0 : WC_NO_BEST_FIT_CHARS;
    const char* fallback = page == CP_UTF8 ? nullptr : "?";
    const int length = WideCharToMultiByte(page, no_best_fit, wide.c_str(), -1, nullptr, 0, fallback, nullptr);
    if (length <= 0) {
        return "?";
    }
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(page, no_best_fit, wide.c_str(), -1, out.data(), length, fallback, nullptr);
    out.resize(static_cast<std::size_t>(length - 1));
    return out;
}

/* --service=NAME: wk_stop_service, then the reports. */
int run_service(const char* name, uint32_t flags, bool wait_requested, unsigned long wait_ms, long force_after_ms) {
    const std::wstring wide = wide_service_name(name);
    if (wide.empty()) {
        std::fprintf(stderr, "Invalid service name: %s\n", name);
        return kUsage;
    }
    const std::string shown = shown_name(wide);
    const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, flags, 0};
    const wk_wait_options wait{sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
                               force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE, 0};
    wk_process_result r{};
    wk_stop_service(wide.c_str(), &opts, &wait, nullptr, &r);
    int code = exit_for(r.status);
    if (wk_succeeded(r.status) && wait_requested) {
        code = r.exited == 1 ? kOk : kStillRunning;
    }
    if (g_json) {
        std::printf("{\"ok\":%s,\"requested\":%s,\"service\":", json_bool(wk_succeeded(r.status)),
                    json_bool(r.status == WK_REQUESTED));
        print_json_wide(wide); /* caller text: escaped */
        std::printf(",\"pid\":%lu,\"method\":", static_cast<unsigned long>(r.pid));
        print_json_text(r.method_used == WK_METHOD_SERVICE_CONTROL ? "service" : nullptr); /* no --method: not listed */
        std::printf(",\"status\":\"%s\",\"win32_error\":%lu,\"exited\":%s,\"forced\":%s}\n", status_key(r.status),
                    static_cast<unsigned long>(r.win32_error), r.exited < 0 ? "null" : json_bool(r.exited == 1),
                    json_bool(r.forced != 0));
        return code;
    }
    if (!wk_succeeded(r.status)) {
        std::fprintf(stderr, "Error: could not stop service %s: %s (win32 error %lu).\n", shown.c_str(),
                     wk_status_string(r.status), static_cast<unsigned long>(r.win32_error));
        return code;
    }
    std::printf("Stop requested. service: %s | pid: %lu\n", shown.c_str(), static_cast<unsigned long>(r.pid));
    if (r.win32_error != 0) { /* asked, but with no answer: see wk_stop_service */
        const bool tried = r.win32_error != ERROR_SERVICE_REQUEST_TIMEOUT && r.win32_error != ERROR_BROKEN_PIPE;
        std::fprintf(stderr, "Service %s %s (win32 error %lu).\n", shown.c_str(),
                     tried ? "did not answer the stop, and its process could not be ended"
                     : r.win32_error == ERROR_BROKEN_PIPE ? "ended its process while it handled the stop"
                                                          : "did not answer the stop in time",
                     static_cast<unsigned long>(r.win32_error));
        if (!tried && force_after_ms >= 0 && r.forced == 0 && r.exited == 0) {
            std::fprintf(stderr,
                         "Nothing was ended: the service does not report that it is stopping in that process.\n");
        }
    }
    if (r.forced != 0) {
        std::printf("Service %s had not stopped after %ld ms: its process was ended.\n", shown.c_str(), force_after_ms);
    }
    if (wait_requested) {
        if (r.exited == 1) {
            std::printf("Service %s stopped.\n", shown.c_str());
        } else {
            std::fprintf(stderr, "Service %s has not stopped after %lu ms.\n", shown.c_str(), wait_ms);
        }
    }
    return code;
}

/*
 * --tree and --descendants-only: wk_send_tree, which signals the descendants deepest first, then (with --tree) the
 * target, each through a handle held from before the sends; then the reports. A process that has exited by
 * its turn counts as done.
 */
int run_tree(uint32_t pid, wk_signal sig, const wk_options& opts, bool include_target, bool end_prompt,
             bool wait_requested, unsigned long wait_ms, long force_after_ms) {
    const wk_wait_options wait{sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
                               force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE,
                               (include_target ? 0u : WK_TREE_DESCENDANTS_ONLY) |
                                   (end_prompt ? WK_TREE_END_BATCH_PROMPT : 0u)};
    wk_process_result* array = nullptr;
    wk_tree_result tree{};
    tree.entry_size = sizeof(wk_process_result); /* the array is indexed below */
    wk_send_tree(pid, sig, &opts, &wait, nullptr, &array, &tree);
    /* The library's array as it is: a copy could fail to allocate after the tree was signaled. */
    const std::unique_ptr<wk_process_result, void (*)(wk_process_result*)> owned(array, wk_free_results);
    const std::span<const wk_process_result> entries(array, array != nullptr ? tree.count : 0);
    /* The library can't tell a target with no children from one that doesn't exist (win32_error 0 for both). */
    if (tree.status == WK_ERR_NO_SUCH_PROCESS && !include_target) {
        if (!g_json) {
            std::fprintf(stderr, "Error: process %lu has no child processes, or doesn't exist.\n",
                         static_cast<unsigned long>(pid));
        }
        return finish_tree(kNoSuchProcess, tree.status, pid, sig, tree.unopened, {});
    }
    if (tree.status != WK_OK) {
        if (!g_json) {
            std::fprintf(stderr, "Error: can't signal the tree of %lu: %s (win32 error %lu); nothing sent.\n",
                         static_cast<unsigned long>(pid), wk_status_string(tree.status),
                         static_cast<unsigned long>(tree.win32_error));
        }
        return finish_tree(exit_for(tree.status), tree.status, pid, sig, tree.unopened, {});
    }

    int code = kOk;
    if (tree.unopened != 0) {
        if (!g_json) {
            std::fprintf(stderr,
                         "Error: %lu child process(es) can't be opened by this process and won't be signaled.\n",
                         static_cast<unsigned long>(tree.unopened));
        }
        code = kPermission;
    }
    if (entries.empty()) { /* every descendant unopened */
        return finish_tree(code, WK_OK, pid, sig, tree.unopened, entries);
    }

    /* Signaled, or skipped: --wait waits for those too. */
    const auto waited_for = [](const wk_process_result& e) {
        return e.skipped != 0 || wk_succeeded(e.status);
    };
    /* Started after the listing, under a process --force-after ended: ended too, never sent the signal. */
    const auto late = [sig](const wk_process_result& e) {
        return sig != WK_SIGKILL && e.status == WK_OK && e.method_used == WK_METHOD_TERMINATE;
    };
    for (const wk_process_result& entry : entries) {
        const unsigned long entry_pid = entry.pid;
        if (entry.skipped != 0) {
            if (!g_json) {
                std::printf(
                    "Skipped process %lu (cmd.exe with child processes): it goes on when they exit; given %s it "
                    "would ask \"Terminate batch job (Y/N)?\" and wait.\n",
                    entry_pid, signal_name(sig));
                if (entry.forced != 0) {
                    std::printf("Ending process %lu: a child of it ended by Ctrl+C, so it was waiting at \"Terminate "
                                "batch job (Y/N)?\".\n",
                                entry_pid);
                }
            }
            continue;
        }
        if (entry.status == WK_ERR_NO_SUCH_PROCESS) {
            if (!g_json) {
                std::printf("Process %lu has already exited.\n", entry_pid);
            }
            continue;
        }
        if (late(entry)) {
            if (!g_json) {
                std::printf("Process %lu was started during the call by one that was ended: ending it.\n", entry_pid);
            }
            continue;
        }
        if (!g_json) {
            print_result(entry, sig, entry_pid);
        }
        if (code == kOk && exit_for(entry.status) != kOk) {
            code = exit_for(entry.status);
        }
    }

    if (wait_requested) {
        if (force_after_ms >= 0) {
            for (const wk_process_result& entry : entries) {
                if (waited_for(entry) && !late(entry)) {
                    report_force(entry, static_cast<unsigned long>(force_after_ms));
                }
            }
        }
        bool all_exited = true;
        for (const wk_process_result& entry : entries) {
            if (waited_for(entry)) {
                report_exit(entry, wait_ms);
                all_exited = all_exited && entry.exited == 1;
            }
        }
        if (code == kOk && !all_exited) {
            code = kStillRunning;
        }
    }
    return finish_tree(code, WK_OK, pid, sig, tree.unopened, entries);
}
#endif

} // namespace

namespace {

/* The command line, its arguments in UTF-8 on Windows (see wmain). */
int run(int argc, char* argv[]) {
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
    bool tree = false;             /* --tree */
    bool children = false;         /* --descendants-only */
    bool end_prompt = false;       /* --end-batch-prompt */
    bool explain = false;          /* --explain */
    const char* service = nullptr; /* --service=NAME */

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
            if (argc != 2) { /* leaves room to give -l an argument later (kill -l N), and --json a list */
                std::fprintf(stderr, "-l goes alone, with no other argument. Use -h for help.\n");
                return kUsage;
            }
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
        if (std::strcmp(arg, "--allow-end-session") == 0) {
            flags |= WK_FLAG_ALLOW_END_SESSION;
            continue;
        }
        if (std::strcmp(arg, "--allow-thread-quit") == 0) {
            flags |= WK_FLAG_ALLOW_THREAD_QUIT;
            continue;
        }
        if (std::strcmp(arg, "--break-if-ctrl-c-ignored") == 0) {
            flags |= WK_FLAG_BREAK_IF_CTRL_C_IGNORED;
            continue;
        }
        if (std::strcmp(arg, "--ctrl-c-exit-code") == 0) {
            flags |= WK_FLAG_CTRL_C_EXIT_CODE;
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
        if (std::strncmp(arg, "--service=", 10) == 0) {
            service = arg + 10;
            if (*service == '\0') {
                std::fprintf(stderr, "--service needs a service name. Use -h for help.\n");
                return kUsage;
            }
            continue;
        }
        if (std::strcmp(arg, "--tree") == 0) {
            tree = true;
            continue;
        }
        if (std::strcmp(arg, "--descendants-only") == 0) {
            children = true;
            continue;
        }
        if (std::strcmp(arg, "--end-batch-prompt") == 0) {
            end_prompt = true;
            continue;
        }
        if (std::strcmp(arg, "--explain") == 0) {
            explain = true;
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
        if (std::strncmp(arg, "--", 2) == 0) { /* every signal name has one dash */
            std::fprintf(stderr, "Unknown option %s. A value goes after =, as in --wait=5000. Use -h for help.\n", arg);
            return kUsage;
        }
        if (arg[0] == '-') {
            /* -s NAME as POSIX kill takes it: a name, or 0. -s never means anything else. */
            const bool after_s = std::strcmp(arg, "-s") == 0;
            if (after_s && ++i == argc) {
                std::fprintf(stderr, "-s needs a signal name, as in -s INT. Use -h for help.\n");
                return kUsage;
            }
            const char* text = after_s ? argv[i] : arg + 1;
            const std::string shown = after_s ? std::string("-s ") + text : std::string(arg);
            const SignalName* found = find_signal(text);
            const char* hint = found == nullptr ? old_number_hint(text) : nullptr;
            if (hint != nullptr) {
                std::fprintf(stderr, "Signal type %s not supported: %s is %s. Use -h for help.\n", shown.c_str(),
                             after_s ? text : arg, hint);
                return kUsage;
            }
            if (found != nullptr && after_s && found->sig != 0 && text[0] >= '0' && text[0] <= '9') {
                std::fprintf(stderr,
                             "Signal type %s not supported: -s takes a name, as POSIX kill does (-s %s), or 0. "
                             "A number goes alone: %s. Use -h for help.\n",
                             shown.c_str(), found->long_name + 4, found->short_name);
                return kUsage;
            }
            if (found == nullptr) {
                std::fprintf(stderr, "Signal type %s not supported. Use -h for help.\n", shown.c_str());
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

    if (explain && (service != nullptr || tree || children || end_prompt || wait_requested || force_after_ms >= 0 ||
                    (flags & WK_FLAG_DEBUG_TRACE) != 0 || (signal != nullptr && signal->sig == 0))) {
        std::fprintf(stderr, "--explain is about one send, and sends nothing: not with --wait, --force-after, --tree, "
                             "--descendants-only, --end-batch-prompt, --service, --trace or -0. Use -h for help.\n");
        return kUsage;
    }

#if defined(_WIN32)
    /* Once, before anything is opened: a retry after a refusal could send twice with --tree. For -0 too, so that it
       says "can't be opened" only of a process a send couldn't open either. */
    enable_debug_privilege();
#endif

    if (service != nullptr) {
        if (signal != nullptr || pid_text != nullptr || tree || children || end_prompt || close_end_ms != 0 ||
            methods != WK_METHOD_DEFAULT || (flags & ~(WK_FLAG_DEBUG_TRACE | WK_FLAG_CTRL_C_EXIT_CODE)) != 0) {
            std::fprintf(stderr, "--service takes no signal or pid, and of the options only --wait, --force-after, "
                                 "--ctrl-c-exit-code, --trace and --json. Use -h for help.\n");
            return kUsage;
        }
        if (force_after_ms >= 0) {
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
#if defined(_WIN32)
        return run_service(service, flags, wait_requested, wait_ms, force_after_ms);
#else
        std::fprintf(stderr, "--service is supported on Windows only.\n");
        return kUsage;
#endif
    }
    if (signal == nullptr || pid_text == nullptr) {
        std::fprintf(stderr, "Not enough argument. Use -h for help.\n");
        return kUsage;
    }

    /* Digits only, as in the Python CLI: strtoull would also take spaces and a sign, and wrap a large negative. */
    const bool digits = pid_text[0] != '\0' && std::strspn(pid_text, "0123456789") == std::strlen(pid_text);
    char* end = nullptr;
    errno = 0;
    const unsigned long long parsed = digits ? std::strtoull(pid_text, &end, 10) : 0;
    if (!digits || errno == ERANGE || parsed == 0 || parsed > 0xFFFFFFFFull) {
        std::fprintf(stderr, "Invalid pid: %s\n", pid_text);
        return kUsage;
    }
    if ((parsed & 3u) != 0) {
        /* Windows ignores these bits when opening a process, so the library refuses such a PID. */
        std::fprintf(stderr, "Invalid pid: %s (a Windows process ID never has its two low bits set)\n", pid_text);
        return kUsage;
    }

    if (signal->sig == 0) {
        if (tree || children || end_prompt || close_end_ms != 0 || wait_requested || force_after_ms >= 0 ||
            methods != WK_METHOD_DEFAULT || flags != 0) {
            std::fprintf(stderr, "-0 only checks that the process exists: no option but --json goes with it. "
                                 "Use -h for help.\n");
            return kUsage;
        }
        return run_exists(static_cast<uint32_t>(parsed));
    }

    if (close_end_ms != 0 && signal->sig != WK_SIGCLOSE) {
        std::fprintf(stderr, "--close-ends-process applies to -SIGCLOSE only. Use -h for help.\n");
        return kUsage;
    }

    if (tree && children) {
        std::fprintf(stderr, "--tree and --descendants-only can't be used together. Use -h for help.\n");
        return kUsage;
    }
    if (end_prompt && !tree && !children) {
        std::fprintf(stderr, "--end-batch-prompt is for --tree and --descendants-only. Use -h for help.\n");
        return kUsage;
    }
    if ((tree || children) && close_end_ms != 0) {
        /* It would wait for each process's handler in turn; a real console close reaches them all at once. */
        std::fprintf(stderr,
                     "--close-ends-process can't be used with --tree or --descendants-only. Use -h for help.\n");
        return kUsage;
    }
    if ((tree || children) && (flags & WK_FLAG_ALLOW_CONSOLE_WIDE) != 0) {
        /* A console-wide send reaches every process on the console, so a tree on one console would get it twice. */
        std::fprintf(stderr, "--tree and --descendants-only signal each process alone: not with --allow-console-wide. "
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
    if (explain) {
        return run_explain(pid, signal->sig, opts);
    }
    if (tree || children) {
#if defined(_WIN32)
        return run_tree(pid, signal->sig, opts, tree, end_prompt, wait_requested, wait_ms, force_after_ms);
#else
        std::fprintf(stderr, "--tree and --descendants-only are supported on Windows only.\n");
        return kUsage;
#endif
    }
    /* With --wait, the library holds the process from before the send and waits on that same handle. */
    const wk_wait_options wait{sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
                               force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE, 0};
    wk_process_result result{};
    wk_send_wait(pid, signal->sig, &opts, &wait, nullptr, &result);
    if (!g_json) {
        print_result(result, signal->sig, static_cast<unsigned long>(pid));
    }
    int code = exit_for(result.status);
    if (close_end_failed(result)) {
        code = kStillRunning;
    } else if (wait_requested) {
        if (wk_succeeded(result.status)) {
#if defined(_WIN32)
            if (force_after_ms >= 0) {
                report_force(result, static_cast<unsigned long>(force_after_ms));
            }
            report_exit(result, wait_ms);
            code = result.exited == 1 ? kOk : kStillRunning;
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
        print_json_fields(result, signal->sig);
        std::printf("}\n");
    }
    return code;
}

} // namespace

#if defined(_WIN32)
/*
 * The arguments as typed, in UTF-16. A narrow main would get them through the code page, whose best-fit mapping
 * turns a fullwidth hyphen or quote into an ASCII one, and a character it lacks into another (Ā into A, naming
 * another service). UTF-8 keeps every one, and an option only matches its ASCII spelling.
 */
int wmain(int argc, wchar_t* argv[]) {
#  if defined(WK_SELF_HELPER)
    /* First, before any output or other work: in helper mode this process is only the helper. */
    if (argc >= 2 && std::wcscmp(argv[1], wk::common::kHelperModeArgument) == 0) {
        return wk::helper::helper_main(argc - 1, argv + 1);
    }
    wk::core::g_self_helper = true;
#  endif
    std::vector<std::string> utf8;
    std::vector<char*> pointers;
    try {
        utf8.resize(static_cast<std::size_t>(argc));
        pointers.assign(static_cast<std::size_t>(argc) + 1, nullptr);
        for (int i = 0; i < argc; ++i) {
            /* Strict: an unpaired surrogate would become U+FFFD, and so could name another service. */
            const int length =
                WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, nullptr, 0, nullptr, nullptr);
            if (length == 0 && argv[i][0] != L'\0') {
                std::fprintf(stderr, "Argument %d is not valid UTF-16. Use -h for help.\n", i);
                return kUsage;
            }
            if (length > 1) {
                utf8[i].resize(static_cast<std::size_t>(length));
                WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, utf8[i].data(), length, nullptr,
                                    nullptr);
                utf8[i].resize(static_cast<std::size_t>(length - 1));
            }
            pointers[i] = utf8[i].data();
        }
    } catch (const std::exception&) {
        std::fprintf(stderr, "Out of memory.\n");
        return kSystem;
    }
    return run(argc, pointers.data());
}
#else
int main(int argc, char* argv[]) {
    return run(argc, argv);
}
#endif
