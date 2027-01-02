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
 *   --helper-timeout=MS  how long to wait for a helper process (default 10000, at most 3600000)
 *   --allow-terminate  allow the terminate method (SIGKILL)
 *   --allow-console-wide  allow Ctrl+C / Ctrl+Break to reach every process on the target's console
 *   --allow-end-session  let SIGTERM ask an app with no visible window to close, as installers do
 *   --allow-thread-quit  let SIGTERM post WM_QUIT to a GUI program with no top-level window (a message loop only)
 *   --allow-critical   signal a critical system process too (csrss, wininit, services): its end crashes Windows
 *   --break-if-ctrl-c-ignored  with SIGINT, send Ctrl+Break instead to a process that ignores Ctrl+C
 *   --wait=MS          after a successful send or request, wait up to MS for the process to exit; with -0, only wait
 *   --force-after=MS   if the process is still running MS after the signal, end it (TerminateProcess)
 *   --escalate=STEPS   instead of a signal: several in turn, each with a wait, as in INT:2s,BREAK:3s,KILL
 *   --ctrl-c-exit-code  end a process (SIGKILL, --force-after) with exit code 0xC000013A, not 1
 *   --tree             the process and all its descendants, deepest first, each on its own
 *   --descendants-only         its descendants only
 *   --end-batch-prompt  with --tree or --descendants-only, end a skipped cmd.exe left at its batch prompt
 *   --name=NAME        instead of a PID: the processes whose program has this file name (node.exe)
 *   --port=PORT        instead of a PID: the process that listens on this TCP port
 *   --path=PATH        instead of a PID: the processes whose program is at this full path
 *   --directory=DIR    instead of a PID: the processes whose program is in this folder, at any depth
 *   --command-line=TEXT  instead of a PID: the processes whose command line contains TEXT (never windows-kill or
 *                        a program that started it, which are skipped)
 *   --env=NAME[=VALUE]  instead of a PID: the processes with the variable NAME in their environment (with exactly
 *                       VALUE); windows-kill and the programs that started it are skipped
 *   --all              signal every process a search finds (several are refused without it)
 *   --allow-unknown-ancestors  search even when who started windows-kill can't be told (Git Bash)
 *   -                  in place of the PID: PIDs from stdin, separated by spaces or new lines
 *   --ok-if-missing    exit 0 instead of 3 when there is nothing to signal; the output is the same
 *   --explain          say what the send would do and why; nothing is sent
 *   --trace            print each delivery attempt to stderr
 *   --json             print the result as one JSON object on stdout, and nothing else
 *   --pids             with -0 and a search, print only the PIDs found, one per line
 *   --quiet            print no result and no error of a send or search: only the exit code tells
 *
 * MS is milliseconds, or a whole number with a unit: 500ms, 30s, 5m.
 *
 * Exit codes: 0 success; 1 usage; 2 invalid argument; 3 no such process; 4 permission denied;
 * 5 target not attached to a console; 6 no delivery method succeeded; 7 system error;
 * 8 still running (after --wait, or -SIGCLOSE --close-ends-process could not end it); 9 refused, nothing sent: a
 * search found several processes without --all, or a process found or given is windows-kill itself, one that started
 * it, or PID 0 or 4, or who started it can't be told, or a process is a critical system process. A search that finds
 * nothing is 3; with several processes, as with
 * --tree: 0 only if all got the signal, otherwise the first failure's code. With --tree or
 * --descendants-only: 0 only if every process got the signal (one that exited meanwhile counts), otherwise the
 * first failure's code; --descendants-only with no child processes is 3. With --escalate: 0 only if every process has
 * exited, whatever became of the single sends; otherwise 8, or the last send's own failure. With --explain: the code of
 * a send that is known to fail (3, 4, 6, 7 or 9; whether the target has a console, 5, can't be told without a send),
 * otherwise 0.
 *
 * The library is built into this program (no windows_kill.dll), and with WK_SELF_HELPER the program
 * is also the library's native helper: run with --wk-helper first, it is wk-helper-*.exe instead of
 * the command-line tool (see wmain). Only a 64-bit build's 32-bit targets still need a
 * helper file, wk-helper-x86.exe, next to it.
 */
#include <algorithm>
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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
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
/* --escalate's KILL without a time: how long to wait for the exit, as --force-after's default wait after its end. */
constexpr uint32_t kDefaultKillWaitMs = 5000;

/* --json: the result goes to stdout as JSON, and no other output is printed (usage errors still are). */
bool g_json = false;
/* --quiet: g_json is set too, so no text is printed, and the JSON isn't either. Set again by each run(). */
bool g_quiet = false;
/* --pids: -0 prints a match's PID alone. Set again by each run(). */
bool g_pids = false;
/* What follows each JSON object: a line's end, or nothing inside the results list of a search or of PIDs from stdin. */
const char* g_json_end = "\n";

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
    kRefused = 9,
};

/* What -l lists, in its order. The names and numbers are the library's (wk_signal_name, wk_signal_from_name). */
struct SignalHelp {
    wk_signal sig;
    const char* description;
};

constexpr SignalHelp kSignals[] = {
    {0, "check that the process exists; nothing is sent"},
    {WK_SIGBREAK, "CTRL + Break"},
    {WK_SIGINT, "CTRL + C"},
    {WK_SIGCLOSE, "console close event, to the target only"},
    {WK_SIGSHUTDOWN, "shutdown event, to the target only"},
    {WK_SIGTERM, "graceful close: ask the app to close"},
    {WK_SIGKILL, "forced kill (TerminateProcess; needs --allow-terminate)"},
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

/*
 * The signal `text` names: what follows the dash of -SIGNAL, or the argument of -s, as wk_signal_from_name takes it, or
 * 0, which asks whether the process exists. Empty if it names none.
 */
std::optional<wk_signal> find_signal(const char* text) {
    const wk_signal sig = wk_signal_from_name(text);
    if (sig != 0 || std::strcmp(text, "0") == 0) {
        return sig;
    }
    return std::nullopt;
}

/* `text` as find_signal takes it: the hint for 1, 3 and 6, or nullptr. */
const char* old_number_hint(const char* text) {
    for (const OldNumber& o : kOldNumbers) {
        if (std::strcmp(text, o.arg + 1) == 0) {
            return o.hint;
        }
    }
    return nullptr;
}

const char* method_name(uint32_t method) {
    const char* name = wk_method_name(method);
    return name != nullptr ? name : "none";
}

/* The library's name, or "0" for -0, which sends nothing. */
const char* signal_name(wk_signal sig) {
    const char* name = wk_signal_name(sig);
    return name != nullptr ? name : sig == 0 ? "0" : "?";
}

/*
 * Parses a whole number in [min, max]. Digits only: strtoul would accept "-1" and wrap it to
 * INFINITE on Windows.
 */
bool parse_number(const char* digits, unsigned long min, unsigned long max, unsigned long& out) {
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

/*
 * Parses a time in [min, max] milliseconds: a whole number, alone (milliseconds) or with ms, s or m right after it.
 * No h: the longest time is an hour, 60m.
 */
bool parse_ms(const char* text, unsigned long min, unsigned long max, unsigned long& out) {
    const std::size_t digits = std::strspn(text, "0123456789");
    const std::string_view unit = text + digits;
    const unsigned long scale = unit.empty() || unit == "ms" ? 1 : unit == "s" ? 1000 : unit == "m" ? 60000 : 0;
    unsigned long value = 0;
    if (scale == 0 || !parse_number(std::string(text, digits).c_str(), 0, max / scale, value) || value * scale < min) {
        return false;
    }
    out = value * scale;
    return true;
}

/* Parses "helper,kernel32" into a method mask. Returns false on an unknown or empty name. */
bool parse_methods(const char* list, uint32_t& mask) {
    mask = WK_METHOD_NONE;
    const char* p = list;
    for (;;) {
        const char* end = std::strchr(p, ',');
        const size_t length = end ? static_cast<size_t>(end - p) : std::strlen(p);
        const wk_method method = wk_method_from_name(std::string(p, length).c_str());
        if (method == WK_METHOD_NONE) {
            return false;
        }
        mask |= method;
        if (end == nullptr) {
            return true;
        }
        p = end + 1; /* a trailing comma leaves an empty name, refused as one in the middle is */
    }
}

/*
 * Parses --escalate's "INT:2s,BREAK:3s,KILL": each a signal's name (no number: "2:2s" would read as two times), and the
 * time to wait after it, which only KILL can go without. Whether KILL is last is the caller's to check.
 */
bool parse_steps(const char* list, std::vector<wk_step>& steps) {
    steps.clear();
    std::string_view rest = list;
    for (;;) {
        const std::size_t comma = rest.find(',');
        const std::string_view step = rest.substr(0, comma);
        const std::size_t colon = step.find(':');
        const std::string name(step.substr(0, colon));
        const wk_signal sig = wk_signal_from_name(name.c_str());
        unsigned long wait_ms = kDefaultKillWaitMs;
        if (sig == 0 || (name[0] >= '0' && name[0] <= '9') ||
            (colon == std::string_view::npos
                 ? sig != WK_SIGKILL
                 : !parse_ms(std::string(step.substr(colon + 1)).c_str(), 0, kMaxWaitMs, wait_ms))) {
            return false;
        }
        steps.push_back({sig, static_cast<uint32_t>(wait_ms)});
        if (comma == std::string_view::npos) {
            return true;
        }
        rest.remove_prefix(comma + 1); /* a trailing comma leaves an empty name, refused as one in the middle is */
    }
}

/*
 * Which text field of a search `arg` sets: 0 --name=, 1 --path=, 2 --directory=, 3 --command-line=, 4 --env=; -1 for
 * none.
 */
int search_option(const char* arg) {
    static constexpr std::string_view kOptions[] = {"--name=", "--path=", "--directory=", "--command-line=", "--env="};
    for (std::size_t i = 0; i < std::size(kOptions); ++i) {
        if (std::string_view(arg).starts_with(kOptions[i])) {
            return static_cast<int>(i);
        }
    }
    return -1;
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
                "                     exists but this account can't open it, 7 if opening it failed\n"
                "                     otherwise. With --wait, wait up to MS for it to exit: 0 once it has,\n"
                "                     8 if it is still running. --tree or --descendants-only (only with\n"
                "                     --wait) waits for the processes in the tree at the start. Else only\n"
                "                     --json, --quiet and --pids go with it\n"
                "  -s NAME            the signal by name, as POSIX kill takes it: -s INT, -s SIGINT,\n"
                "                     or -s 0. Names go in any case, with or without SIG: -INT, -int\n"
                "  --method=LIST      methods to try: helper, kernel32, window, terminate.\n"
                "                     The list is used as given; --allow-* adds a method only without it\n"
                "  --close-ends-process[=MS]  with -SIGCLOSE, wait up to MS (default 5000, as Windows\n"
                "                     does) for the handler, then end the process if it is still running\n"
                "  --helper-timeout=MS  wait up to MS (1 to 3600000, default 10000) for a helper process\n"
                "                     to start and send the event; then end it and exit 7\n"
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
                "  --allow-critical   signal a critical system process too (csrss, wininit,\n"
                "                     services): its end crashes Windows. Without it, any signal to\n"
                "                     one is refused (exit 9), and nothing is sent to a tree or a\n"
                "                     search's matches if one of them is critical\n"
                "  --break-if-ctrl-c-ignored  with -SIGINT, send Ctrl+Break instead to a\n"
                "                     process that ignores Ctrl+C. One without a Ctrl+Break handler\n"
                "                     is ended at once, with no cleanup; PowerShell stops in its\n"
                "                     debugger instead (end it with -SIGCLOSE or -SIGTERM)\n"
                "  --wait=MS          after a successful send or request, wait up to MS (at most 3600000)\n"
                "                     for the process to exit; exit 8 if it is still running. With -0,\n"
                "                     nothing is sent before the wait\n"
                "  --force-after=MS   if the process is still running MS after the signal, end it\n"
                "                     (TerminateProcess), then wait for it to exit. --wait defaults\n"
                "                     to MS + 5000. With --tree, MS counts from the last send, and\n"
                "                     it ends each process the signal reached, except a skipped\n"
                "                     cmd.exe\n"
                "  --escalate=STEPS   instead of a signal: several in turn, each with a wait, as in\n"
                "                     --escalate=INT:2s,BREAK:3s,KILL --allow-terminate. A step is a\n"
                "                     signal's name and how long to wait for an exit before the next one,\n"
                "                     which goes only to a process still running. A step that can't be\n"
                "                     sent is reported, and the next one tried at once. KILL can only be\n"
                "                     last, and waits 5s unless told. At most 16 steps. Exit 0 if every\n"
                "                     process has exited, 8 if one is still running, or the code of the\n"
                "                     last step's failure. Not with a signal, --wait, --force-after,\n"
                "                     --close-ends-process, --explain or --service\n"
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
                "  --name=NAME        instead of a pid: the processes whose program has this file\n"
                "                     name (node.exe), case ignored, without wildcards\n"
                "  --port=PORT        instead of a pid: the process that listens on this TCP port\n"
                "  --path=PATH        instead of a pid: the processes whose program is at this path\n"
                "  --directory=DIR    instead of a pid: the processes whose program is in this\n"
                "                     folder, at any depth (C:\\App, not C:\\App2)\n"
                "  --command-line=TEXT  instead of a pid: the processes whose command line contains\n"
                "                     TEXT, case ignored\n"
                "  --env=NAME[=VALUE]  instead of a pid: the processes with the variable NAME\n"
                "                     in their environment (inherited: a program and what it\n"
                "                     started), with exactly VALUE if given. Others can see VALUE\n"
                "                     on this command line: use a variable that holds no secret\n"
                "                     Together, a process must match each of these. Several matches\n"
                "                     are refused (exit 9) unless --all is given. Never windows-kill\n"
                "                     itself, a program that started it, or PID 0 or 4, nor a\n"
                "                     critical system process without --allow-critical: if one of\n"
                "                     them matches, nothing is sent (exit 9). --command-line and\n"
                "                     --env skip windows-kill and the programs that started it\n"
                "                     instead: TEXT is in their command lines, NAME in their\n"
                "                     environments\n"
                "  --all              signal every process that matches\n"
                "  --allow-unknown-ancestors  search even when who started windows-kill can't be\n"
                "                     told: under Git Bash, MSYS2 or Cygwin, the program that started\n"
                "                     the shell may then be found. Refused without it (exit 9)\n"
                "  -                  in place of the pid: pids from stdin, separated by spaces or new\n"
                "                     lines. The same rules as for a search, but several are taken\n"
                "  --ok-if-missing    exit 0 instead of 3 when there is nothing to signal: no process\n"
                "                     matches, no such pid, or no child for --descendants-only. The output\n"
                "                     is the same, --json too, and so is every other exit code. Not with\n"
                "                     -0 or --service\n"
                "  --explain          say what the send would do and why, and send nothing: is the\n"
                "                     process there, does it ignore Ctrl+C, which methods would be\n"
                "                     tried. Exit 0 if nothing seen would stop the send, or else the\n"
                "                     code it would fail with (3, 4, 6, 7 or 9). No promise: the process\n"
                "                     can change. --wait, --force-after and --helper-timeout are\n"
                "                     checked as for the send, then not used. Not with --tree,\n"
                "                     --descendants-only, --end-batch-prompt, --service, --trace, -0,\n"
                "                     a search or -\n"
                "  --trace            print each delivery attempt to stderr\n"
                "  --json             print the result as one JSON object, for scripts; the exit\n"
                "                     code is the same. \"signal\" is the one asked for: SIGINT, with\n"
                "                     \"sent_break\": true, when Ctrl+Break went instead\n"
                "  --pids             with -0 and a search: print only the pids found, one per line.\n"
                "                     Errors still go to stderr. Several still need --all. Not with --wait\n"
                "  --quiet            print no result and no error of a send or a search: only the exit\n"
                "                     code tells. Usage errors and --trace still go to stderr. Not\n"
                "                     with --json or --pids\n"
                "MS is milliseconds, or a whole number with a unit: 500ms, 30s, 5m\n"
                "A process started in a new process group without a console of its own (and\n"
                "anything it starts) ignores Ctrl+C: it is delivered and reported sent, but\n"
                "nothing happens. -SIGBREAK (or --break-if-ctrl-c-ignored) reaches such a process.\n");
}

void print_list() {
    std::printf("Available signal types\n");
    for (const SignalHelp& s : kSignals) {
        if (s.sig == 0) {
            std::printf("\t(0) (0) : %s\n", s.description);
        } else if (s.sig < 0x100) { /* below windows-kill's own range: the number other systems use too */
            std::printf("\t(%ld) (%s) : %s\n", static_cast<long>(s.sig), wk_signal_name(s.sig), s.description);
        } else {
            std::printf("\t(%s) : %s\n", wk_signal_name(s.sig), s.description); /* a name only: no number */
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
    return wk_exit_code(status);
}

/* The exit code with --ok-if-missing: 0 when there was nothing to signal. */
int unless_missing(int code, bool ok_if_missing) {
    return ok_if_missing && code == kNoSuchProcess ? kOk : code;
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
    if (reason == WK_REASON_OTHER_SESSION) {
        return "the target runs in another session, and a window in another session can't be reached from this one "
               "(nor can --allow-thread-quit reach it). Run windows-kill in that session to close it with -SIGTERM. "
               "From here, -SIGKILL --allow-terminate ends it, and a console program takes -SIGINT, -SIGBREAK or "
               "-SIGCLOSE.";
    }
    return nullptr;
}

/* What a process is that is refused for want of --allow-critical (WK_ERR_PROTECTED_MATCH from a send). */
const char* critical_text(uint32_t win32_error) {
    return win32_error == 0 ? "a critical system process, whose end crashes Windows"
                            : "a process that may be critical to Windows (that can't be read)";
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
        case WK_ERR_PROTECTED_MATCH:
            std::fprintf(
                stderr, "Error: process %lu is %s. Nothing was sent to it: --allow-critical signals it all the same.\n",
                pid, critical_text(result.win32_error));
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

/* --json names: the library's, as the packages' results give them. A status it doesn't know is an error. */
const char* status_key(int32_t status) {
    const char* name = wk_status_name(status);
    return name != nullptr ? name : "system";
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
    print_json_text(wk_reason_name(result.reason));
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

#if defined(_WIN32)
/* What -0 --json adds for a search's match (wk_get_process_details); null for what can't be read. */
void print_json_details(const wk_process_details& details, const wchar_t* path) {
    const MachineName* machine = find_machine(details.machine);
    std::printf(",\"machine\":");
    print_json_text(machine != nullptr ? machine->key : nullptr);
    std::printf(",\"program\":");
    print_json_text(program_key(details.subsystem));
    std::printf(",\"elevated\":%s,\"session\":", details.elevated < 0 ? "null" : json_bool(details.elevated != 0));
    if (details.session != WK_SESSION_UNKNOWN) {
        std::printf("%lu", static_cast<unsigned long>(details.session));
    } else {
        std::printf("null");
    }
    std::printf(",\"started\":");
    const FILETIME time{static_cast<DWORD>(details.started), static_cast<DWORD>(details.started >> 32)};
    if (SYSTEMTIME utc{}; details.started != 0 && FileTimeToSystemTime(&time, &utc)) {
        std::printf("\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\"", utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute,
                    utc.wSecond, utc.wMilliseconds);
    } else {
        std::printf("null");
    }
    std::printf(",\"parent_pid\":");
    if (details.parent_pid != 0) {
        std::printf("%lu", static_cast<unsigned long>(details.parent_pid));
    } else {
        std::printf("null");
    }
    std::printf(",\"path\":");
    if (details.path_size != 0) {
        print_json_wide(path);
    } else {
        std::printf("null");
    }
}
#endif

/*
 * What -0 found of one process, printed; `details` and `path`: --json's, for a search's match, else nullptr. Returns
 * the exit code.
 */
int report_exists(const wk_process_result& p, [[maybe_unused]] const wk_process_details* details,
                  [[maybe_unused]] const wchar_t* path) {
    if (g_quiet) {
        return exit_for(p.status);
    }
    if (g_json) {
        std::printf("{");
        print_json_fields(p, 0);
#if defined(_WIN32)
        if (details != nullptr) {
            print_json_details(*details, path);
        }
#endif
        std::printf("}%s", g_json_end);
    } else if (p.status == WK_OK && g_pids) {
        std::printf("%lu\n", static_cast<unsigned long>(p.pid));
    } else if (p.status == WK_OK) {
        std::printf("Process %lu exists.\n", static_cast<unsigned long>(p.pid));
    } else if (p.status == WK_ERR_PERMISSION) {
        std::fprintf(stderr, "Process %lu exists, but this account can't open it (win32 error %lu).\n",
                     static_cast<unsigned long>(p.pid), static_cast<unsigned long>(p.win32_error));
    } else {
        print_result(p, 0, p.pid);
    }
    return exit_for(p.status);
}

/*
 * -0: whether the process exists; nothing is sent. `process`: the handle a search holds on it, which then tells
 * (wk_get_process_details, with --json's details), or nullptr (wk_process_exists by PID). Returns the exit code.
 */
int run_exists(uint32_t pid, [[maybe_unused]] void* process = nullptr) {
    wk_process_result p{};
    p.pid = pid;
    p.exited = -1;
#if defined(_WIN32)
    wk_process_details details{};
    details.elevated = -1; /* unknown, should the call refuse the handle and write nothing */
    details.session = WK_SESSION_UNKNOWN;
    std::wstring path;
    if (process != nullptr) {
        path.resize(32768); /* enough for any path */
        p.status = wk_get_process_details(process, &details, path.data(), static_cast<uint32_t>(path.size()));
        if (p.status == WK_OK && details.exited == 1) {
            p.status = WK_ERR_NO_SUCH_PROCESS;
        }
    } else
#endif
    {
        wk_result r{};
        /* Its status is in the result as well, which is read below. */
        static_cast<void>(wk_process_exists(pid, &r));
        p.status = r.status;
        p.win32_error = r.win32_error;
        p.reason = r.reason;
    }
#if defined(_WIN32)
    if (process != nullptr) {
        return report_exists(p, &details, path.c_str());
    }
#endif
    return report_exists(p, nullptr, nullptr);
}

/*
 * One process of --escalate: its result of each step, in order (struct_size 0: not run for it, see wk_escalate). The
 * last one that was run is its outcome. Off Windows only cli_text_test calls these.
 */
struct Escalated {
    std::span<const wk_process_result> results;
    std::span<const wk_step> steps;

    /* The index of the outcome. At least one step was run for each process. */
    [[nodiscard]] std::size_t last() const {
        std::size_t i = results.size() - 1;
        while (i > 0 && results[i].struct_size == 0) {
            --i;
        }
        return i;
    }
};

/* --json for it: the outcome's fields, then which step it exited after, and every step that was run. */
[[maybe_unused]] void print_json_escalated(const Escalated& e) {
    const std::size_t last = e.last();
    const wk_process_result& outcome = e.results[last];
    std::printf("{");
    print_json_fields(outcome, e.steps[last].sig);
    std::printf(",\"skipped\":%s,\"ended_by\":", json_bool(outcome.skipped != 0));
    print_json_text(outcome.exited == 1 ? signal_name(e.steps[last].sig) : nullptr);
    std::printf(",\"steps\":[");
    const char* separator = "";
    for (std::size_t i = 0; i <= last; ++i) {
        if (e.results[i].struct_size != 0) {
            std::printf("%s{", separator);
            print_json_fields(e.results[i], e.steps[i].sig);
            std::printf(",\"skipped\":%s}", json_bool(e.results[i].skipped != 0));
            separator = ",";
        }
    }
    std::printf("]}");
}

/*
 * The text for it, step by step, and its exit code: 0 once it has exited. `several`: one of a tree or a search, where
 * one that exited before its turn is done.
 */
[[maybe_unused]] int report_escalated(const Escalated& e, bool several) {
    const std::size_t last = e.last();
    const wk_process_result& outcome = e.results[last];
    const unsigned long pid = outcome.pid;
    const bool missing = outcome.status == WK_ERR_NO_SUCH_PROCESS && several;
    if (!g_json) {
        const bool late = last > 0 && e.results[0].struct_size == 0 && outcome.status == WK_OK;
        if (missing) {
            std::printf("Process %lu has already exited.\n", pid);
        } else if (late) { /* started after the listing, under a process KILL ended: ended too */
            std::printf("Process %lu was started during the call by one that was ended: ending it.\n", pid);
        }
        bool skipped = false;
        for (std::size_t i = 0; i <= last && !missing && !late; ++i) {
            const wk_process_result& r = e.results[i];
            if (r.struct_size == 0) {
                continue;
            }
            if (r.skipped == 0) {
                print_result(r, e.steps[i].sig, pid);
            } else if (!skipped) {
                std::printf("Skipped process %lu (cmd.exe with child processes) for Ctrl+C and Ctrl+Break: it goes on "
                            "when they exit; given one it would ask \"Terminate batch job (Y/N)?\" and wait.\n",
                            pid);
                skipped = true;
            }
            if (r.skipped != 0 && r.forced != 0) {
                std::printf("Ending process %lu: a child of it ended by Ctrl+C, so it was waiting at \"Terminate batch "
                            "job (Y/N)?\".\n",
                            pid);
            }
            if (i < last && r.skipped == 0 && wk_succeeded(r.status)) {
                std::printf("Process %lu is still running after %lu ms.\n", pid,
                            static_cast<unsigned long>(e.steps[i].wait_ms));
            }
        }
        if (outcome.exited == 1) {
            std::printf("Process %lu has exited.\n", pid);
        } else if (outcome.exited == 0) {
            std::printf("Process %lu is still running.\n", pid);
        }
    }
    if (outcome.exited == 1 || missing) {
        return kOk;
    }
    return wk_succeeded(outcome.status) ? kStillRunning : exit_for(outcome.status);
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
    print_json_text(wk_reason_name(e.reason));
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
        print_json_text(wk_reason_name(c.check.reason));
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
        if (e.status == WK_ERR_PROTECTED_MATCH) {
            std::printf("Would fail: it is %s. --allow-critical signals it all the same.\n",
                        critical_text(e.win32_error));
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
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_explain(pid, asked, &opts, &e));
    const wk_signal sig = (e.notes & WK_NOTE_SENT_BREAK) != 0 ? WK_SIGBREAK : asked;
    const NamedCheck checks[] = {
        {"kernel32", e.kernel32}, {"helper", e.helper}, {"window", e.window}, {"terminate", e.terminate}};
    if (g_quiet) {
        return exit_for(e.status);
    }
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
                        const char* reason = wk_reason_name(c.check.reason);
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

/*
 * A stop that failed. Its process may have been ended at --force-after before the wait for the stop failed. Outside
 * Windows only the text test calls it.
 */
[[maybe_unused]] void print_service_error(const std::string& shown, const wk_process_result& r, long force_after_ms) {
    std::fprintf(stderr, "Error: could not stop service %s: %s (win32 error %lu).\n", shown.c_str(),
                 wk_status_string(r.status), static_cast<unsigned long>(r.win32_error));
    if (r.forced != 0) {
        std::fprintf(stderr, "Service %s had not stopped after %ld ms: its process was ended.\n", shown.c_str(),
                     force_after_ms);
    }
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
        /* Best effort: see above. */
        static_cast<void>(AdjustTokenPrivileges(token, FALSE, &debug, 0, nullptr, nullptr));
        CloseHandle(token);
    }
}

/* The start of --json's object for a tree, up to its processes. `ok`: the exit code is 0. */
void print_tree_json(bool ok, wk_status list_status, uint32_t win32_error, unsigned long pid, wk_signal sig,
                     uint32_t unopened) {
    const wk_status listed = list_status == WK_OK || list_status == WK_ERR_NO_SUCH_PROCESS ||
                                     list_status == WK_ERR_PERMISSION || list_status == WK_ERR_INVALID_ARGUMENT ||
                                     list_status == WK_ERR_PROTECTED_MATCH
                                 ? list_status
                                 : WK_ERR_SYSTEM;
    std::printf("{\"ok\":%s,\"list_status\":\"%s\",\"pid\":%lu,\"signal\":\"%s\",\"unopened\":%lu,\"win32_error\":%lu,"
                "\"processes\":[",
                json_bool(ok), status_key(listed), pid, signal_name(sig), static_cast<unsigned long>(unopened),
                static_cast<unsigned long>(win32_error));
}

/* --json for --tree and --descendants-only; returns code. list_status is about listing the tree, as in the packages. */
int finish_tree(int code, wk_status list_status, uint32_t win32_error, unsigned long pid, wk_signal sig,
                uint32_t unopened, std::span<const wk_process_result> entries) {
    if (!g_json || g_quiet) {
        return code;
    }
    print_tree_json(code == kOk, list_status, win32_error, pid, sig, unopened);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::printf(i == 0 ? "{" : ",{");
        print_json_fields(entries[i], sig);
        std::printf(",\"skipped\":%s}", json_bool(entries[i].skipped != 0));
    }
    std::printf("]}%s", g_json_end);
    return code;
}

/* An argument (the --service name, a search's text) back in UTF-16, as wmain made every argument UTF-8; empty if it
   isn't valid UTF-8. */
std::wstring wide_argument(const char* name) {
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, nullptr, 0);
    std::wstring wide;
    if (length > 1) {
        wide.resize(static_cast<std::size_t>(length));
        const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide.data(), length);
        wide.resize(static_cast<std::size_t>(std::max<int>(written, 1) - 1)); /* without the \0; 0 written: it failed */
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
    const int written = WideCharToMultiByte(page, no_best_fit, wide.c_str(), -1, out.data(), length, fallback, nullptr);
    out.resize(static_cast<std::size_t>(std::max<int>(written, 1) - 1)); /* as in wide_argument */
    return out;
}

/* --service=NAME: wk_stop_service, then the reports. */
int run_service(const char* name, uint32_t flags, bool wait_requested, unsigned long wait_ms, long force_after_ms) {
    const std::wstring wide = wide_argument(name);
    if (wide.empty()) {
        std::fprintf(stderr, "Invalid service name: %s\n", name);
        return kUsage;
    }
    const std::string shown = shown_name(wide);
    const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, flags, 0};
    const wk_wait_options wait{sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
                               force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE, 0};
    wk_process_result r{};
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_stop_service(wide.c_str(), &opts, &wait, nullptr, &r));
    int code = exit_for(r.status);
    if (wk_succeeded(r.status) && wait_requested) {
        code = r.exited == 1 ? kOk : kStillRunning;
    }
    if (g_quiet) {
        return code;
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
        print_service_error(shown, r, force_after_ms);
        return code;
    }
    std::printf("Stop requested. service: %s | pid: %lu\n", shown.c_str(), static_cast<unsigned long>(r.pid));
    /* Asked, but with no answer (see wk_stop_service), or the forced end at force_after failed. */
    const bool tried = r.win32_error != ERROR_SERVICE_REQUEST_TIMEOUT && r.win32_error != ERROR_BROKEN_PIPE;
    if (r.win32_error != 0 && tried) {
        std::fprintf(stderr,
                     "Service %s had not stopped after %ld ms, and its process could not be ended (win32 error "
                     "%lu).\n",
                     shown.c_str(), force_after_ms, static_cast<unsigned long>(r.win32_error));
    } else if (r.win32_error != 0) {
        std::fprintf(stderr, "Service %s %s (win32 error %lu).\n", shown.c_str(),
                     r.win32_error == ERROR_BROKEN_PIPE ? "ended its process while it handled the stop"
                                                        : "did not answer the stop in time",
                     static_cast<unsigned long>(r.win32_error));
        if (force_after_ms >= 0 && r.forced == 0 && r.exited == 0) {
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

/* Why no process of a tree was sent anything, when its listing or the library refused it. */
void print_tree_error(unsigned long pid, wk_status status, uint32_t win32_error) {
    if (status == WK_ERR_PROTECTED_MATCH) {
        std::fprintf(stderr,
                     "Error: the tree of %lu has %s. Nothing was sent: --allow-critical signals it all the same.\n",
                     pid, critical_text(win32_error));
    } else {
        std::fprintf(stderr, "Error: can't signal the tree of %lu: %s (win32 error %lu); nothing sent.\n", pid,
                     wk_status_string(status), static_cast<unsigned long>(win32_error));
    }
}

/*
 * --tree and --descendants-only: wk_send_tree (wk_send_tree_handle for a process a search found), which signals the
 * descendants deepest first, then (with --tree) the target, each through a handle held from before the sends; then the
 * reports. A process that has exited by its turn counts as done.
 */
int run_tree(uint32_t pid, void* process, wk_signal sig, const wk_options& opts, bool include_target, bool end_prompt,
             bool wait_requested, unsigned long wait_ms, long force_after_ms) {
    const wk_wait_options wait{sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
                               force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE,
                               (include_target ? 0u : WK_TREE_DESCENDANTS_ONLY) |
                                   (end_prompt ? WK_TREE_END_BATCH_PROMPT : 0u)};
    wk_process_result* array = nullptr;
    wk_tree_result tree{};
    tree.struct_size = sizeof(wk_tree_result);   /* with ok, read below */
    tree.entry_size = sizeof(wk_process_result); /* the array is indexed below */
    /* Its status is in the result as well, which is read below. */
    if (process != nullptr) { /* held since a search found it */
        static_cast<void>(wk_send_tree_handle(process, sig, &opts, &wait, nullptr, &array, &tree));
    } else {
        static_cast<void>(wk_send_tree(pid, sig, &opts, &wait, nullptr, &array, &tree));
    }
    /* The library's array as it is: a copy could fail to allocate after the tree was signaled. */
    const std::unique_ptr<wk_process_result, void (*)(wk_process_result*)> owned(array, wk_free_results);
    const std::span<const wk_process_result> entries(array, array != nullptr ? tree.count : 0);
    /* The library can't tell a target with no children from one that doesn't exist (win32_error 0 for both). */
    if (tree.status == WK_ERR_NO_SUCH_PROCESS && !include_target) {
        if (!g_json) {
            std::fprintf(stderr, "Error: process %lu has no child processes, or doesn't exist.\n",
                         static_cast<unsigned long>(pid));
        }
        return finish_tree(kNoSuchProcess, tree.status, tree.win32_error, pid, sig, tree.unopened, {});
    }
    if (tree.status != WK_OK) {
        if (!g_json) {
            print_tree_error(static_cast<unsigned long>(pid), tree.status, tree.win32_error);
        }
        return finish_tree(exit_for(tree.status), tree.status, tree.win32_error, pid, sig, tree.unopened, {});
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
        return finish_tree(code, WK_OK, 0, pid, sig, tree.unopened, entries);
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
        for (const wk_process_result& entry : entries) {
            if (waited_for(entry)) {
                report_exit(entry, wait_ms);
            }
        }
    }
    /* The library's rule (wk_tree_result.ok): with every send and the listing fine, only a process still running is
       left to fail it. */
    if (code == kOk && tree.ok == 0) {
        code = kStillRunning;
    }
    return finish_tree(code, WK_OK, 0, pid, sig, tree.unopened, entries);
}
#endif

/*
 * The library's option rules (wk_check_options), with the CLI's words for a refusal: false once one is printed. Else
 * wait_requested and wait_ms are the wait the send uses: --wait, or --force-after + 5000 (at most 3600000) without it.
 */
bool check_options(wk_signal sig, const wk_options* opts, uint32_t call, uint32_t tree_flags, bool& wait_requested,
                   unsigned long& wait_ms, long force_after_ms) {
    if (!wait_requested && force_after_ms >= 0) { /* the default, capped as --wait is: at most an hour */
        const unsigned long implied = static_cast<unsigned long>(force_after_ms) + 5000;
        wait_ms = implied > kMaxWaitMs ? kMaxWaitMs : implied; /* not std::min: windows.h defines min */
        wait_requested = true;
    }
    const wk_wait_options wait{sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
                               force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE, tree_flags};
    wk_option_check check{sizeof(check), WK_OPTION_OK, WK_NO_WAIT};
    if (wk_check_options(sig, opts, &wait, call, &check) == WK_OK) {
        wait_requested = check.wait_ms != WK_NO_WAIT;
        wait_ms = check.wait_ms;
        return true;
    }
    switch (check.problem) {
        case WK_OPTION_CLOSE_END_SIGNAL:
            std::fprintf(stderr, "--close-ends-process applies to -SIGCLOSE only. Use -h for help.\n");
            break;
        case WK_OPTION_FORCE_WITH_KILL:
            std::fprintf(stderr, "--force-after doesn't apply to -SIGKILL. Use -h for help.\n");
            break;
        case WK_OPTION_WAIT_BELOW_FORCE:
            std::fprintf(stderr, "--wait can't be less than --force-after. Use -h for help.\n");
            break;
        case WK_OPTION_TREE_ONLY:
            std::fprintf(stderr, "--end-batch-prompt is for --tree and --descendants-only. Use -h for help.\n");
            break;
        case WK_OPTION_NOT_FOR_TREE:
            /* A real console close reaches them all at once, where this would wait for each process's handler in turn;
               and a console-wide send reaches every process on the console, so a tree on one console would get it
               twice. */
            if (opts != nullptr && opts->close_end_ms != 0) {
                std::fprintf(stderr, "--close-ends-process can't be used with --tree or --descendants-only. "
                                     "Use -h for help.\n");
            } else {
                std::fprintf(stderr, "--tree and --descendants-only signal each process alone: not with "
                                     "--allow-console-wide. Use -h for help.\n");
            }
            break;
        default: /* the parser builds options that break no other rule; this is for a rule added later */
            std::fprintf(stderr, "Invalid options (the library's rule %u).\n", static_cast<unsigned>(check.problem));
            break;
    }
    return false;
}

/* --wait and --force-after for the library: WK_NO_WAIT and WK_NO_FORCE when not given. */
wk_wait_options wait_options(bool wait_requested, unsigned long wait_ms, long force_after_ms) {
    return {sizeof(wk_wait_options), wait_requested ? static_cast<uint32_t>(wait_ms) : WK_NO_WAIT,
            force_after_ms >= 0 ? static_cast<uint32_t>(force_after_ms) : WK_NO_FORCE, 0};
}

/* One process's send and wait, printed as text or one JSON object. Returns the exit code. */
int report_single(const wk_process_result& result, uint32_t pid, wk_signal sig, bool wait_requested,
                  unsigned long wait_ms, long force_after_ms) {
    if (!g_json) {
        print_result(result, sig, static_cast<unsigned long>(pid));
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
            static_cast<void>(wait_ms);
            static_cast<void>(force_after_ms);
            std::fprintf(stderr, "--wait is supported on Windows only.\n");
            code = kUsage;
#endif
        } else if (!g_json) {
            std::fprintf(stderr, "--wait not applied: the signal was not sent (status %s).\n",
                         wk_status_string(result.status));
        }
    }
    if (g_json && !g_quiet) {
        std::printf("{");
        print_json_fields(result, sig);
        std::printf("}%s", g_json_end);
    }
    return code;
}

/*
 * One match of a search's send (wk_send_matching), reported as one PID's. Returns its exit code. One that exited
 * before its signal is done, as in a tree (wk_tree_result.ok): 0.
 */
[[maybe_unused]] /* off Windows only cli_text_test calls it */
int report_match(const wk_process_result& entry, wk_signal sig, bool wait_requested, unsigned long wait_ms,
                 long force_after_ms) {
    if (entry.status != WK_ERR_NO_SUCH_PROCESS) {
        return report_single(entry, entry.pid, sig, wait_requested, wait_ms, force_after_ms);
    }
    if (g_json) {
        static_cast<void>(report_single(entry, entry.pid, sig, false, 0, -1)); /* its entry, as it is */
    } else {
        std::printf("Process %lu has already exited.\n", static_cast<unsigned long>(entry.pid));
    }
    return kOk;
}

/* One send to a PID, and --wait (wk_send_wait). Returns the exit code. */
int run_single(uint32_t pid, wk_signal sig, const wk_options& opts, bool wait_requested, unsigned long wait_ms,
               long force_after_ms) {
    /* With --wait, the library holds the process from before the send and waits on that same handle. */
    const wk_wait_options wait = wait_options(wait_requested, wait_ms, force_after_ms);
    wk_process_result result{};
    /* Its status is in the result as well, which is read by report_single. */
    static_cast<void>(wk_send_wait(pid, sig, &opts, &wait, nullptr, &result));
    return report_single(result, pid, sig, wait_requested, wait_ms, force_after_ms);
}

#if defined(_WIN32)
/*
 * The handles `open` finds, added to `out`: `open` gets the slots, how many there are, and where to say how many it
 * needs, as wk_open_matching and wk_open_descendants_handle do. Asked again while there are more than fit.
 */
template <typename Open> wk_status open_all(std::vector<void*>& out, Open open) {
    const std::size_t before = out.size();
    out.resize(before + 16, nullptr);
    for (int attempt = 0;; ++attempt) {
        uint32_t count = 0;
        const wk_status status = open(out.data() + before, static_cast<uint32_t>(out.size() - before), &count);
        if (status != WK_ERR_BUFFER_TOO_SMALL || attempt == 4) {
            out.resize(before + (status == WK_OK ? count : 0)); /* only empty slots go */
            return status;
        }
        out.resize(before + count + 16, nullptr);
    }
}

/* What -0 --wait waits for on behalf of one PID or match: it, or with --tree the processes in its tree. */
struct Awaited {
    uint32_t pid = 0;
    wk_result opened{}; /* why there is nothing to wait for, unless WK_OK */
    uint32_t unopened = 0;
    std::size_t first = 0; /* its handles: `count` of all those waited for */
    std::size_t count = 0;
    bool detailed = false;
    wk_process_details details{};
    std::wstring path;
};

/* The report on one of them, once waited for. `exited`: wk_wait_handles', for each of its handles. */
int report_awaited(const Awaited& a, bool include_target, bool children, std::span<void* const> handles,
                   std::span<const int32_t> exited, unsigned long wait_ms) {
    wk_process_result p{};
    p.pid = a.pid;
    p.status = a.opened.status;
    p.win32_error = a.opened.win32_error;
    p.reason = a.opened.reason;
    p.exited = -1;
    if (!include_target && !children) {
        int code = kOk;
        if (p.status == WK_OK) {
            p.exited = exited[0];
        }
        if (g_json || p.status != WK_OK) {
            code = report_exists(p, a.detailed ? &a.details : nullptr, a.path.c_str());
        } else {
            report_exit(p, wait_ms);
        }
        return code == kOk && p.exited != 1 ? kStillRunning : code;
    }
    if (p.status != WK_OK) {
        if (g_json) {
            return finish_tree(exit_for(p.status), p.status, p.win32_error, p.pid, 0, a.unopened, {});
        }
        if (p.status == WK_ERR_NO_SUCH_PROCESS && children) {
            std::fprintf(stderr, "Error: process %lu has no child processes, or doesn't exist.\n",
                         static_cast<unsigned long>(p.pid));
        } else {
            std::fprintf(stderr, "Error: can't wait for the tree of %lu: %s (win32 error %lu).\n",
                         static_cast<unsigned long>(p.pid), wk_status_string(p.status),
                         static_cast<unsigned long>(p.win32_error));
        }
        return exit_for(p.status);
    }
    int code = kOk;
    if (a.unopened != 0) {
        if (!g_json) {
            std::fprintf(stderr,
                         "Error: %lu child process(es) can't be opened by this process and won't be waited for.\n",
                         static_cast<unsigned long>(a.unopened));
        }
        code = kPermission;
    }
    std::vector<wk_process_result> entries(handles.size(), p);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        entries[i].pid = GetProcessId(static_cast<HANDLE>(handles[i]));
        entries[i].exited = exited[i];
        report_exit(entries[i], wait_ms);
        if (code == kOk && exited[i] != 1) {
            code = kStillRunning;
        }
    }
    return finish_tree(code, WK_OK, 0, p.pid, 0, a.unopened, entries);
}

/*
 * -0 --wait: nothing is sent; one wait (wk_wait_handles) for all of `pids` to exit, or with --tree or
 * --descendants-only for the processes in their trees now. `found`: the handle a search holds on each, or nullptr:
 * opened here. All are opened before the wait, so no PID can go to another process during it. Returns the first
 * failure's exit code, or 0.
 */
int run_exit_wait(const std::vector<uint32_t>& pids, const std::vector<void*>& found, bool include_target,
                  bool children, unsigned long wait_ms) {
    std::vector<void*> opened; /* closed here, unlike `found` */
    const auto close_all = [](std::vector<void*>* list) {
        wk_close_handles(list->data(), static_cast<uint32_t>(list->size()));
    };
    const std::unique_ptr<std::vector<void*>, decltype(close_all)> closer(&opened, close_all);
    std::vector<Awaited> all(pids.size());
    std::vector<void*> roots = found;
    opened.resize(pids.size(), nullptr);
    for (std::size_t i = 0; i < pids.size(); ++i) {
        all[i].pid = pids[i];
        if (roots[i] == nullptr) {
            /* Its status is in the result as well, which report_awaited reads. */
            static_cast<void>(wk_open_process(pids[i], &opened[i], &all[i].opened));
            roots[i] = opened[i];
        }
    }
    std::vector<void*> waited;
    for (std::size_t i = 0; i < pids.size(); ++i) {
        Awaited& a = all[i];
        a.first = waited.size();
        if (a.opened.status != WK_OK) {
            continue;
        }
        if (include_target || children) {
            const std::size_t before = opened.size();
            a.opened.status = open_all(opened, [&](void** slots, uint32_t capacity, uint32_t* count) {
                return wk_open_descendants_handle(roots[i], slots, capacity, count, &a.unopened);
            });
            waited.insert(waited.end(), opened.begin() + static_cast<std::ptrdiff_t>(before), opened.end());
            if (a.opened.status == WK_OK && children && opened.size() == before && a.unopened == 0) {
                a.opened.status = WK_ERR_NO_SUCH_PROCESS;
            }
        } else if (found[i] != nullptr && g_json && !g_quiet) { /* now: an exited process's path can't be read */
            a.path.resize(32768);                               /* enough for any path */
            a.details.elevated = -1;
            a.details.session = WK_SESSION_UNKNOWN;
            static_cast<void>(wk_get_process_details(roots[i], &a.details, a.path.data(), 32768));
            a.path.resize(a.details.path_size == 0 ? 0 : a.details.path_size - 1);
            a.detailed = true;
        }
        if (!children && a.opened.status == WK_OK) {
            waited.push_back(roots[i]);
        }
        a.count = waited.size() - a.first;
    }
    std::vector<int32_t> exited(waited.size(), 0);
    /* Every handle was opened to be waited on, so it isn't refused; if it were, 0 says still running, never exited. */
    static_cast<void>(wk_wait_handles(waited.data(), static_cast<uint32_t>(waited.size()),
                                      static_cast<uint32_t>(wait_ms), nullptr, exited.data()));
    int code = kOk;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (i != 0 && g_json && !g_quiet) {
            std::printf(",");
        }
        const int one =
            report_awaited(all[i], include_target, children, std::span(waited).subspan(all[i].first, all[i].count),
                           std::span(exited).subspan(all[i].first, all[i].count), wait_ms);
        if (code == kOk) {
            code = one;
        }
    }
    return code;
}

/* How each process found by a search, or given on stdin, is sent the signal: the options of a send to one PID. */
struct Sending {
    wk_signal sig;
    wk_options opts;
    bool tree;
    bool children;
    bool end_prompt;
    bool wait_requested;
    unsigned long wait_ms;
    long force_after_ms;
    bool ok_if_missing;
    std::vector<wk_step> steps; /* --escalate; else empty */
};

/* The search's text options, back in UTF-16. */
struct Search {
    std::wstring name;
    std::wstring path;
    std::wstring directory;
    std::wstring command_line;
    std::wstring env_name;
    std::wstring env_value; /* empty: any value */
    uint32_t port = 0;
};

/*
 * The start of the one JSON object of a search or of PIDs from stdin: its status, the PIDs, and the opening of the
 * results list. "ok" comes last, once every process has had its turn.
 */
void print_search_json(const char* status, wk_signal sig, uint32_t unopened, const std::vector<uint32_t>& pids,
                       std::optional<uint32_t> win32_error = 0u) {
    const std::string error = win32_error ? std::to_string(*win32_error) : "null"; /* null: not known */
    std::printf("{\"list_status\":\"%s\",\"signal\":\"%s\",\"unopened\":%lu,\"win32_error\":%s,\"matches\":[", status,
                signal_name(sig), static_cast<unsigned long>(unopened), error.c_str());
    for (std::size_t i = 0; i < pids.size(); ++i) {
        std::printf(i == 0 ? "%lu" : ",%lu", static_cast<unsigned long>(pids[i]));
    }
    std::printf("],\"results\":[");
}

/*
 * --escalate (wk_escalate): the steps to all of `pids`, or with --tree or --descendants-only to their trees, with one
 * wait per step for all of them. `found`: the handle a search holds on each, or nullptr: opened here, before the first
 * step. `many`: a search or PIDs from stdin, whose one JSON object it prints too; `unopened`: the search's. Returns the
 * exit code: the first failure's, or 0.
 */
int run_escalate(const std::vector<uint32_t>& pids, const std::vector<void*>& found, const Sending& how, bool many,
                 uint32_t unopened = 0) {
    const bool tree = how.tree || how.children;
    const wk_signal first = how.steps[0].sig;
    std::vector<void*> opened(pids.size(), nullptr); /* closed here, unlike `found` */
    const auto close_all = [](std::vector<void*>* list) {
        wk_close_handles(list->data(), static_cast<uint32_t>(list->size()));
    };
    const std::unique_ptr<std::vector<void*>, decltype(close_all)> closer(&opened, close_all);
    std::vector<void*> targets;
    std::vector<wk_process_result> failed(pids.size()); /* by place in `pids`; struct_size 0: it didn't fail */
    const auto fail = [&](std::size_t i, wk_status status, uint32_t win32_error) {
        failed[i].struct_size = sizeof(wk_process_result);
        failed[i].pid = pids[i];
        failed[i].status = status;
        failed[i].win32_error = win32_error;
        failed[i].exited = -1;
    };
    for (std::size_t i = 0; i < pids.size(); ++i) {
        wk_result r{};
        if (found[i] != nullptr) {
            targets.push_back(found[i]);
        } else if (wk_open_process(pids[i], &opened[i], &r) == WK_OK) {
            targets.push_back(opened[i]);
        } else {
            fail(i, r.status, r.win32_error);
        }
    }
    wk_tree_result t{};
    t.struct_size = sizeof(t);
    t.entry_size = sizeof(wk_process_result); /* the array is indexed below */
    wk_process_result* array = nullptr;
    if (!targets.empty()) {
        const uint32_t tree_flags =
            (how.children ? WK_TREE_DESCENDANTS_ONLY : 0u) | (how.end_prompt ? WK_TREE_END_BATCH_PROMPT : 0u);
        /* Its status is in the result as well, which is read below. */
        static_cast<void>(wk_escalate(targets.data(), static_cast<uint32_t>(targets.size()), how.steps.data(),
                                      static_cast<uint32_t>(how.steps.size()), &how.opts,
                                      tree ? WK_FOR_TREE : WK_FOR_SEND, tree_flags, nullptr, &array, &t));
    }
    const std::unique_ptr<wk_process_result, void (*)(wk_process_result*)> owned(array, wk_free_results);
    if (t.status != WK_OK) {
        for (std::size_t i = 0; i < pids.size(); ++i) {
            if (failed[i].struct_size == 0) {
                fail(i, t.status, t.win32_error);
            }
        }
    }

    int code = kOk;
    bool all_done = true;
    const auto add = [&](int one) {
        all_done = all_done && one == kOk;
        code = code == kOk ? unless_missing(one, many && how.ok_if_missing) : code;
    };
    if (unopened != 0) { /* said by the caller */
        add(kPermission);
    }
    if (t.unopened != 0) {
        if (!g_json) {
            std::fprintf(stderr,
                         "Error: %lu child process(es) can't be opened by this process and won't be signaled.\n",
                         static_cast<unsigned long>(t.unopened));
        }
        add(kPermission);
    }
    const auto report_failed = [&](const wk_process_result& r) {
        if (!g_json && how.children && r.status == WK_ERR_NO_SUCH_PROCESS) {
            std::fprintf(stderr, "Error: process %lu has no child processes, or doesn't exist.\n",
                         static_cast<unsigned long>(r.pid));
        } else if (!g_json && pids.size() > 1 && r.status == WK_ERR_PROTECTED_MATCH) { /* which one isn't known */
            std::fprintf(stderr,
                         "Error: nothing was sent to %lu: one of the processes, or of their trees, is or may be "
                         "critical to Windows. --allow-critical signals it all the same.\n",
                         static_cast<unsigned long>(r.pid));
        } else if (!g_json && tree) {
            print_tree_error(static_cast<unsigned long>(r.pid), r.status, r.win32_error);
        } else if (!g_json) {
            print_result(r, first, r.pid);
        }
        add(exit_for(r.status));
    };
    const auto process = [&](std::size_t i) {
        return Escalated{{array + i * how.steps.size(), how.steps.size()}, how.steps};
    };
    /* In the order of `pids`. A tree's processes have no place there: they come after the failed ones. */
    const auto each = [&](const auto& on_failed, const auto& on_process) {
        std::size_t i = 0;
        for (const wk_process_result& r : failed) {
            if (r.struct_size != 0) {
                on_failed(r);
            } else if (!tree && i < t.count) {
                on_process(i++);
            }
        }
        for (; i < t.count; ++i) {
            on_process(i);
        }
    };
    each(report_failed, [&](std::size_t i) {
        add(report_escalated(process(i), tree || many));
    });
    if (!g_json || g_quiet) {
        return code;
    }

    if (many) {
        print_search_json("ok", first, unopened + t.unopened, pids);
    } else if (tree) {
        print_tree_json(code == kOk, failed[0].status, failed[0].win32_error, pids[0], first, t.unopened);
    }
    const char* separator = "";
    each(
        [&](const wk_process_result& r) {
            if (many || !tree) { /* a tree's own failure is its list_status */
                std::printf("%s{", separator);
                print_json_fields(r, first);
                std::printf(",\"skipped\":false,\"ended_by\":null,\"steps\":[]}");
                separator = ",";
            }
        },
        [&](std::size_t i) {
            std::printf("%s", separator);
            print_json_escalated(process(i));
            separator = ",";
        });
    if (many) {
        std::printf("],\"ok\":%s}\n", json_bool(code == kOk && all_done));
    } else {
        std::printf(tree ? "]}\n" : "\n");
    }
    return code;
}

/* Why nothing was sent, when the library refused the search or the PIDs (WK_ERR_PROTECTED_MATCH and the like).
   `win32_error`: nothing where the library gives only a status. */
int refuse(wk_status status, wk_signal sig, std::optional<uint32_t> win32_error = std::nullopt,
           bool by_environment = false) {
    if (g_quiet) {
        return exit_for(status);
    }
    if (g_json) {
        print_search_json(status_key(status), sig, 0, {}, win32_error);
        std::printf("],\"ok\":false}\n");
    } else if (status == WK_ERR_PROTECTED_MATCH) {
        const std::string why =
            win32_error.value_or(0) != 0 ? " (win32 error " + std::to_string(*win32_error) + ")" : "";
        std::fprintf(stderr,
                     "Error: one of the processes is windows-kill itself, a program that started it, PID 0 or 4 "
                     "(System: Windows' web server, http.sys, listens as PID 4), or a critical system process, whose "
                     "end crashes Windows, or Windows can't say whether it is critical%s. Nothing was sent: "
                     "--allow-critical takes a process that is or may be critical.\n",
                     why.c_str());
    } else if (status == WK_ERR_ANCESTORS_UNKNOWN) {
        std::fprintf(stderr,
                     "Error: can't tell who started windows-kill: an MSYS2 or Cygwin program above it (Git Bash) has a "
                     "parent that has exited, so a process found could be one that started it. Nothing was sent. "
                     "--allow-unknown-ancestors searches all the same.\n");
    } else if (BOOL wow64 = FALSE;
               status == WK_ERR_SYSTEM && by_environment && IsWow64Process(GetCurrentProcess(), &wow64) && wow64) {
        std::fprintf(stderr, "Error: a 32-bit windows-kill can't read the environment of 64-bit processes: use the "
                             "x64 or ARM64 one. Nothing was sent.\n");
    } else {
        std::fprintf(stderr, "Error: can't look for the processes: %s. Nothing was sent.\n", wk_status_string(status));
    }
    return exit_for(status);
}

/* The PIDs on stdin, separated by white space; false, with a message, for anything else or none. */
bool read_stdin_pids(std::vector<uint32_t>& out) {
    constexpr std::size_t kMaxStdinPids = 65536; /* far more processes than Windows runs at once */
    std::unordered_set<uint32_t> seen;
    std::string word;
    for (int c = std::getchar();; c = std::getchar()) {
        if (c != EOF && c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            if (word.size() <= 10) { /* a longer one is refused below, and not kept: stdin has no size limit */
                word.push_back(static_cast<char>(c));
            }
            continue;
        }
        if (!word.empty()) {
            const bool digits = word.size() <= 10 && std::strspn(word.c_str(), "0123456789") == word.size();
            const unsigned long long value = digits ? std::strtoull(word.c_str(), nullptr, 10) : 0;
            word.clear();
            if (value == 0 || value > 0xFFFFFFFFull || (value & 3u) != 0) {
                // Not echoed: stdin can hold terminal escapes.
                std::fprintf(stderr, "Invalid pid on stdin: each must be a number above 0 that 4 divides. Use -h for "
                                     "help.\n");
                return false;
            }
            if (seen.insert(static_cast<uint32_t>(value)).second) {
                if (out.size() == kMaxStdinPids) {
                    std::fprintf(stderr, "Too many pids on stdin: at most %zu. Use -h for help.\n", kMaxStdinPids);
                    return false;
                }
                out.push_back(static_cast<uint32_t>(value));
            }
        }
        if (c == EOF) {
            break;
        }
    }
    if (out.empty()) {
        std::fprintf(stderr, "No pid on stdin. Use -h for help.\n");
        return false;
    }
    return true;
}

/*
 * Before the first of several trees is signaled: WK_ERR_PROTECTED_MATCH if a process in any of them is critical, or why
 * one couldn't be listed. `handles`: a search's matches, or nullptr for a PID that is opened here. What it opens goes
 * to `held`: kept until the last send, so that no PID checked here can be reused.
 */
wk_status check_trees(const std::vector<uint32_t>& pids, const std::vector<void*>& handles, uint32_t match_flags,
                      std::vector<void*>& held) {
    std::vector<uint32_t> listed;
    for (std::size_t i = 0; i < pids.size(); ++i) {
        void* root = handles[i];
        if (root == nullptr) {
            if (wk_open_process(pids[i], &root, nullptr) != WK_OK || root == nullptr) {
                continue; /* nothing can be sent to it either: its send says why */
            }
            held.push_back(root);
        }
        const std::size_t before = held.size();
        const wk_status status = open_all(held, [&](void** slots, uint32_t capacity, uint32_t* count) {
            return wk_open_descendants_handle(root, slots, capacity, count, nullptr);
        });
        if (status != WK_OK) {
            return status;
        }
        for (std::size_t k = before; k < held.size(); ++k) {
            listed.push_back(GetProcessId(static_cast<HANDLE>(held[k])));
        }
    }
    return wk_check_not_protected(listed.data(), static_cast<uint32_t>(listed.size()), match_flags);
}

/*
 * A search or PIDs from stdin: the processes, then the signal to each, as to one PID, through the handle the search
 * holds. `match_flags`: WK_MATCH_ALLOW_*. Returns the exit code: as --tree's, the first failure's (--ok-if-missing: of
 * those that aren't a missing process), or 0. --json's "ok" doesn't depend on --ok-if-missing.
 */
int run_many(const Search* search, bool all, uint32_t match_flags, const Sending& how) {
    std::vector<void*> handles;
    std::vector<uint32_t> pids;
    uint32_t unopened = 0;
    const auto close_all = [](std::vector<void*>* list) {
        wk_close_handles(list->data(), static_cast<uint32_t>(list->size()));
    };
    const std::unique_ptr<std::vector<void*>, decltype(close_all)> closer(&handles, close_all);
    std::vector<void*> in_trees;
    const std::unique_ptr<std::vector<void*>, decltype(close_all)> trees_closer(&in_trees, close_all);
    std::unique_ptr<wk_process_result, decltype(&wk_free_results)> sent(nullptr, &wk_free_results);
    bool sent_ok = true; /* the library's wk_tree_result.ok for a search's send */
    if (search == nullptr) {
        if (!read_stdin_pids(pids)) {
            return kUsage;
        }
        const wk_status checked = wk_check_not_protected(pids.data(), static_cast<uint32_t>(pids.size()), match_flags);
        if (checked != WK_OK) {
            return refuse(checked, how.sig);
        }
        /* Sent by PID, as one given on the command line, each with its own wait: wk_send_matching takes a search. */
        handles.assign(pids.size(), nullptr);
    } else {
        const auto text = [](const std::wstring& value) {
            return value.empty() ? nullptr : value.c_str();
        };
        wk_match m{};
        m.struct_size = sizeof(m);
        m.flags = match_flags | (all ? WK_MATCH_ALL : 0u); /* without it, the library refuses several */
        m.port = search->port;
        m.name = text(search->name);
        m.path = text(search->path);
        m.directory = text(search->directory);
        m.command_line = text(search->command_line);
        m.env_name = text(search->env_name);
        m.env_value = text(search->env_value);
        wk_status status = WK_OK;
        std::optional<uint32_t> win32_error; /* wk_open_matching gives none */
        if (how.sig != 0 && !how.tree && !how.children && how.steps.empty()) {
            /* Every match is sent the signal first, then one wait (and --force-after) for all of them. */
            const wk_wait_options wait = wait_options(how.wait_requested, how.wait_ms, how.force_after_ms);
            wk_tree_result t{};
            t.struct_size = sizeof(t);
            t.entry_size = sizeof(wk_process_result);
            wk_process_result* entries = nullptr;
            status = wk_send_matching(&m, how.sig, &how.opts, &wait, nullptr, &entries, &t);
            sent.reset(entries);
            sent_ok = t.ok != 0;
            unopened = t.unopened;
            win32_error = t.win32_error;
            for (uint32_t i = 0; i < t.count; ++i) {
                pids.push_back(entries[i].pid); /* with several, the PIDs it refused: nothing was sent */
            }
            if (t.count == 0 && (status == WK_ERR_NO_SUCH_PROCESS || status == WK_ERR_PERMISSION)) {
                status = WK_OK; /* nothing matched, or nothing it could open: said below, as for wk_open_matching */
            }
        } else {
            /* -0, --escalate, and --tree or --descendants-only for each match, which wk_send_matching doesn't do: the
               handles. */
            const auto open = [&]() {
                return open_all(handles, [&](void** slots, uint32_t capacity, uint32_t* count) {
                    return wk_open_matching(&m, slots, capacity, count, &unopened);
                });
            };
            status = open();
            if (status == WK_ERR_SEVERAL_MATCHES) {
                m.flags |= WK_MATCH_ALL; /* again, only to say which: nothing is sent to them */
                static_cast<void>(open());
            }
            for (void* process : handles) {
                pids.push_back(GetProcessId(static_cast<HANDLE>(process)));
            }
        }
        if (status == WK_ERR_SEVERAL_MATCHES) {
            if (g_quiet) {
                return kRefused;
            }
            if (g_json) {
                print_search_json("several-matches", how.sig, unopened, pids);
                std::printf("],\"ok\":false}\n");
            } else {
                std::fprintf(stderr, "Error: %lu processes match:", static_cast<unsigned long>(pids.size()));
                for (const uint32_t pid : pids) {
                    std::fprintf(stderr, " %lu", static_cast<unsigned long>(pid));
                }
                std::fprintf(stderr, ". Nothing was sent: --all signals all of them.\n");
            }
            return kRefused;
        }
        if (status != WK_OK) {
            return refuse(status, how.sig, win32_error, !search->env_name.empty());
        }
        if (pids.empty()) {
            const int code = unopened != 0 ? kPermission : unless_missing(kNoSuchProcess, how.ok_if_missing);
            if (g_quiet) {
                return code;
            }
            if (g_json) {
                print_search_json(unopened != 0 ? "permission" : "no-such-process", how.sig, unopened, pids);
                std::printf("],\"ok\":false}\n");
            } else if (unopened != 0) {
                std::fprintf(stderr, "Error: %lu matching process(es) can't be opened by this process.\n",
                             static_cast<unsigned long>(unopened));
            } else {
                std::fprintf(stderr, "Error: no process matches.\n");
            }
            return code;
        }
    }
    /* Each tree is its own call below, which checks only itself; --escalate is one call for all of them. */
    if (how.sig != 0 && (how.tree || how.children) && how.steps.empty() &&
        (match_flags & WK_MATCH_ALLOW_CRITICAL) == 0) {
        const wk_status checked = check_trees(pids, handles, match_flags, in_trees);
        if (checked != WK_OK) {
            return refuse(checked, how.sig);
        }
    }

    int code = kOk;
    bool all_done = true;
    if (unopened != 0) {
        if (!g_json) {
            std::fprintf(stderr, "Error: %lu matching process(es) can't be opened by this process and won't be %s.\n",
                         static_cast<unsigned long>(unopened),
                         how.sig == 0 && how.wait_requested ? "waited for" : "signaled");
        }
        code = kPermission;
    }
    if (!how.steps.empty()) {
        return run_escalate(pids, handles, how, true, unopened);
    }
    const bool json = g_json && !g_quiet;
    if (json) {
        print_search_json("ok", how.sig, unopened, pids);
        g_json_end = "";
    }
    const bool exit_wait = how.sig == 0 && how.wait_requested; /* one wait for all, not one each */
    if (exit_wait) {
        const int waited = run_exit_wait(pids, handles, how.tree, how.children, how.wait_ms);
        code = code == kOk ? waited : code;
    }
    for (std::size_t i = 0; i < pids.size() && !exit_wait; ++i) {
        if (json && i != 0) {
            std::printf(",");
        }
        const int one =
            sent           ? report_match(sent.get()[i], how.sig, how.wait_requested, how.wait_ms, how.force_after_ms)
            : how.sig == 0 ? run_exists(pids[i], handles[i])
            : how.tree || how.children
                ? run_tree(pids[i], handles[i], how.sig, how.opts, how.tree, how.end_prompt, how.wait_requested,
                           how.wait_ms, how.force_after_ms)
                : run_single(pids[i], how.sig, how.opts, how.wait_requested, how.wait_ms, how.force_after_ms);
        all_done = all_done && one == kOk;
        if (code == kOk) {
            code = unless_missing(one, how.ok_if_missing);
        }
    }
    /* The library's rule, as in run_tree: with every send and the search fine, only a process still running is left. */
    if (code == kOk && !sent_ok) {
        code = kStillRunning;
    }
    if (json) {
        g_json_end = "\n";
        std::printf("],\"ok\":%s}\n", json_bool(code == kOk && all_done));
    }
    return code;
}
#endif

} // namespace

namespace {

/* The command line, its arguments in UTF-8 on Windows (see wmain). */
int run(int argc, char* argv[]) {
    g_quiet = false; /* the npm addon runs it more than once in a process */
    g_pids = false;
    if (argc == 1) {
        std::fprintf(stderr, "Not enough argument. Use -h for help.\n");
        return kUsage;
    }

    std::optional<wk_signal> signal;
    const char* pid_text = nullptr;
    uint32_t methods = WK_METHOD_DEFAULT;
    uint32_t flags = 0;
    unsigned long wait_ms = 0;
    bool wait_requested = false; /* --wait=0 is a request too: check at once whether it has exited */
    long force_after_ms = -1;    /* --force-after; -1: never */
    uint32_t close_end_ms = 0;
    uint32_t helper_timeout_ms = 0; /* 0: the library's default */
    bool tree = false;              /* --tree */
    bool children = false;          /* --descendants-only */
    bool end_prompt = false;        /* --end-batch-prompt */
    bool explain = false;           /* --explain */
    const char* service = nullptr;  /* --service=NAME */
    /* A search: --name, --path, --directory, --command-line (UTF-8 here, as every argument) and --port. */
    const char* search_text[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    unsigned long port = 0;
    bool all = false;            /* --all */
    bool allow_unknown = false;  /* --allow-unknown-ancestors */
    bool allow_critical = false; /* --allow-critical */
    bool ok_if_missing = false;  /* --ok-if-missing */
    std::vector<wk_step> steps;  /* --escalate */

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
        if (std::strcmp(arg, "--allow-critical") == 0) {
            allow_critical = true;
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
                std::fprintf(stderr,
                             "Invalid %s (use 0 to %lu milliseconds, or a unit: 500ms, 30s, 5m). Use -h for help.\n",
                             arg, kMaxWaitMs);
                return kUsage;
            }
            wait_requested = true;
            continue;
        }
        if (std::strncmp(arg, "--force-after=", 14) == 0) {
            unsigned long value = 0;
            if (!parse_ms(arg + 14, 0, kMaxWaitMs, value)) {
                std::fprintf(stderr,
                             "Invalid %s (use 0 to %lu milliseconds, or a unit: 500ms, 30s, 5m). Use -h for help.\n",
                             arg, kMaxWaitMs);
                return kUsage;
            }
            force_after_ms = static_cast<long>(value);
            continue;
        }
        if (std::strncmp(arg, "--escalate=", 11) == 0) {
            if (!parse_steps(arg + 11, steps)) {
                std::fprintf(stderr,
                             "Invalid %s (each step is a signal's name and a time of 0 to %lu milliseconds, or with a "
                             "unit, as in INT:2s,BREAK:3s,KILL; only KILL can go without). Use -h for help.\n",
                             arg, kMaxWaitMs);
                return kUsage;
            }
            continue;
        }
        if (std::strcmp(arg, "--close-ends-process") == 0) {
            close_end_ms = kDefaultCloseEndMs;
            continue;
        }
        if (std::strncmp(arg, "--close-ends-process=", 21) == 0) {
            unsigned long value = 0;
            if (!parse_ms(arg + 21, 1, WK_CLOSE_END_MS_MAX, value)) {
                std::fprintf(stderr,
                             "Invalid %s (use 1 to %lu milliseconds, or a unit: 500ms, 30s, 5m). Use -h for help.\n",
                             arg, static_cast<unsigned long>(WK_CLOSE_END_MS_MAX));
                return kUsage;
            }
            close_end_ms = static_cast<uint32_t>(value);
            continue;
        }
        if (std::strncmp(arg, "--helper-timeout=", 17) == 0) {
            unsigned long value = 0;
            if (!parse_ms(arg + 17, 1, WK_CLOSE_END_MS_MAX, value)) {
                std::fprintf(stderr,
                             "Invalid %s (use 1 to %lu milliseconds, or a unit: 500ms, 30s, 5m). Use -h for help.\n",
                             arg, static_cast<unsigned long>(WK_CLOSE_END_MS_MAX));
                return kUsage;
            }
            helper_timeout_ms = static_cast<uint32_t>(value);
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
        if (std::strncmp(arg, "--port=", 7) == 0) {
            if (!parse_number(arg + 7, 1, 65535, port)) {
                std::fprintf(stderr, "Invalid %s (use 1 to 65535). Use -h for help.\n", arg);
                return kUsage;
            }
            continue;
        }
        if (const int field = search_option(arg); field >= 0) {
            if (field == 4 && search_text[4] != nullptr) {
                std::fprintf(stderr, "--env can be given once: a search looks for one variable. Use -h for help.\n");
                return kUsage;
            }
            search_text[field] = std::strchr(arg, '=') + 1;
            if (*search_text[field] == '\0') {
                std::fprintf(stderr, "%s needs a value. Use -h for help.\n", arg);
                return kUsage;
            }
            continue;
        }
        if (std::strcmp(arg, "--all") == 0) {
            all = true;
            continue;
        }
        if (std::strcmp(arg, "--allow-unknown-ancestors") == 0) {
            allow_unknown = true;
            continue;
        }
        if (std::strcmp(arg, "--ok-if-missing") == 0) {
            ok_if_missing = true;
            continue;
        }
        if (std::strcmp(arg, "-") == 0) { /* PIDs from stdin, in place of the PID */
            if (pid_text != nullptr) {
                std::fprintf(stderr, "Only one pid can be given. Use -h for help.\n");
                return kUsage;
            }
            pid_text = arg;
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
        if (std::strcmp(arg, "--pids") == 0) {
            g_pids = true;
            continue;
        }
        if (std::strcmp(arg, "--quiet") == 0) {
            g_quiet = true;
            continue;
        }
        if (std::strncmp(arg, "--", 2) == 0) { /* every signal name has one dash */
            std::fprintf(stderr, "Unknown option %s. A value goes after =, as in --wait=5000. Use -h for help.\n", arg);
            return kUsage;
        }
        if (arg[0] == '-') {
            /* -s NAME as POSIX kill takes it: a name, or 0. -s never means anything else. */
            const bool after_s = std::strcmp(arg, "-s") == 0;
            if (after_s) {
                ++i;
                if (i == argc) {
                    std::fprintf(stderr, "-s needs a signal name, as in -s INT. Use -h for help.\n");
                    return kUsage;
                }
            }
            const char* text = after_s ? argv[i] : arg + 1;
            const std::string shown = after_s ? std::string("-s ") + text : std::string(arg);
            const std::optional<wk_signal> found = find_signal(text);
            const char* hint = !found ? old_number_hint(text) : nullptr;
            if (hint != nullptr) {
                std::fprintf(stderr, "Signal type %s not supported: %s is %s. Use -h for help.\n", shown.c_str(),
                             after_s ? text : arg, hint);
                return kUsage;
            }
            if (found && after_s && *found != 0 && text[0] >= '0' && text[0] <= '9') {
                std::fprintf(stderr,
                             "Signal type %s not supported: -s takes a name, as POSIX kill does (-s %s), or 0. "
                             "A number goes alone: %s. Use -h for help.\n",
                             shown.c_str(), wk_signal_name(*found) + 3, ("-" + std::string(text)).c_str());
                return kUsage;
            }
            if (!found) {
                std::fprintf(stderr, "Signal type %s not supported. Use -h for help.\n", shown.c_str());
                return kUsage;
            }
            if (signal) {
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

    const bool search = port != 0 || search_text[0] != nullptr || search_text[1] != nullptr ||
                        search_text[2] != nullptr || search_text[3] != nullptr || search_text[4] != nullptr;
    const bool from_stdin = pid_text != nullptr && std::strcmp(pid_text, "-") == 0;
    if (!steps.empty()) {
        if (signal || wait_requested || force_after_ms >= 0 || close_end_ms != 0 || explain || service != nullptr) {
            std::fprintf(stderr, "--escalate names its own signals and waits: not with a signal, --wait, "
                                 "--force-after, --close-ends-process, --explain or --service. Use -h for help.\n");
            return kUsage;
        }
        if (steps.size() > WK_MAX_STEPS) {
            std::fprintf(stderr, "--escalate takes at most %u steps. Use -h for help.\n", WK_MAX_STEPS);
            return kUsage;
        }
        const auto kill = std::find_if(steps.begin(), steps.end(), [](const wk_step& step) {
            return step.sig == WK_SIGKILL;
        });
        if (kill != steps.end() && kill + 1 != steps.end()) {
            std::fprintf(stderr, "--escalate: KILL ends the process, so it can only be the last step. Use -h for "
                                 "help.\n");
            return kUsage;
        }
        /* Before the first signal, not once the others have failed. */
        if (kill != steps.end() &&
            ((flags & WK_FLAG_ALLOW_TERMINATE) == 0 || (methods & (WK_METHOD_DEFAULT | WK_METHOD_TERMINATE)) == 0)) {
            std::fprintf(stderr, "--escalate: a KILL step needs --allow-terminate, and terminate in --method if that "
                                 "is given. Use -h for help.\n");
            return kUsage;
        }
        signal = steps[0].sig;
    }
    /* --wait and --force-after are checked as for the send (wk_check_options, below), then not used. */
    if (explain &&
        (service != nullptr || tree || children || end_prompt || (flags & WK_FLAG_DEBUG_TRACE) != 0 || signal == 0)) {
        std::fprintf(stderr, "--explain is about one send, and sends nothing: not with --tree, --descendants-only, "
                             "--end-batch-prompt, --service, --trace or -0. Use -h for help.\n");
        return kUsage;
    }
    if (explain && (search || from_stdin)) {
        std::fprintf(stderr, "--explain explains one send to one pid: not with a search or -. Use -h for help.\n");
        return kUsage;
    }
    if (search && pid_text != nullptr) {
        std::fprintf(stderr, "A search (--name, --port, --path, --directory, --command-line, --env) takes the place "
                             "of the pid: give one or the other. Use -h for help.\n");
        return kUsage;
    }
    if (all && !search) {
        std::fprintf(stderr, "--all is for a search: --name, --port, --path, --directory, --command-line or --env. "
                             "Use -h for help.\n");
        return kUsage;
    }
    if (allow_unknown && !search && !from_stdin) {
        std::fprintf(stderr, "--allow-unknown-ancestors is for a search or pids from stdin (-). Use -h for help.\n");
        return kUsage;
    }

    if (g_quiet && (g_json || g_pids)) {
        std::fprintf(stderr, "--quiet prints no result: not with --json or --pids. Use -h for help.\n");
        return kUsage;
    }
    if (g_pids && (g_json || signal != 0 || !search || wait_requested)) {
        std::fprintf(stderr, "--pids lists what a search finds: only with -0 and a search, and not with --json, which "
                             "has the pids in \"matches\", or --wait. Use -h for help.\n");
        return kUsage;
    }
    g_json = g_json || g_quiet;
    if (allow_critical && signal != 0) { /* -0 sends nothing: for its search only, as a match flag */
        flags |= WK_FLAG_ALLOW_CRITICAL;
    }

#if defined(_WIN32)
    /* Once, before anything is opened: a retry after a refusal could send twice with --tree. For -0 too, so that it
       says "can't be opened" only of a process a send couldn't open either. */
    enable_debug_privilege();
#endif

    if (service != nullptr) {
        if (signal || pid_text != nullptr || tree || children || end_prompt || close_end_ms != 0 ||
            helper_timeout_ms != 0 || methods != WK_METHOD_DEFAULT ||
            (flags & ~(WK_FLAG_DEBUG_TRACE | WK_FLAG_CTRL_C_EXIT_CODE)) != 0 || search || all || allow_unknown ||
            allow_critical ||
            ok_if_missing) { /* a service that isn't there is more likely a wrong name than nothing to stop */
            std::fprintf(stderr, "--service takes no signal or pid, and of the options only --wait, --force-after, "
                                 "--ctrl-c-exit-code, --trace, --json and --quiet. Use -h for help.\n");
            return kUsage;
        }
        /* As wk_stop_service checks its wait: for WK_SIGTERM, with no options. */
        if (!check_options(WK_SIGTERM, nullptr, WK_FOR_SEND, 0, wait_requested, wait_ms, force_after_ms)) {
            return kUsage;
        }
#if defined(_WIN32)
        return run_service(service, flags, wait_requested, wait_ms, force_after_ms);
#else
        std::fprintf(stderr, "--service is supported on Windows only.\n");
        return kUsage;
#endif
    }
    if (!signal || (pid_text == nullptr && !search)) {
        std::fprintf(stderr, "Not enough argument. Use -h for help.\n");
        return kUsage;
    }
    const bool many = search || from_stdin;

    unsigned long long parsed = 0; /* the PID; 0 for a search or PIDs from stdin */
    if (!many) {
        /* Digits only, as in the Python CLI: strtoull would also take spaces and a sign, and wrap a large negative. */
        const std::string_view pid_view(pid_text);
        const bool digits = !pid_view.empty() && pid_view.find_first_not_of("0123456789") == std::string_view::npos;
        char* end = nullptr;
        errno = 0;
        parsed = digits ? std::strtoull(pid_text, &end, 10) : 0;
        if (!digits || errno == ERANGE || parsed == 0 || parsed > 0xFFFFFFFFull) {
            std::fprintf(stderr, "Invalid pid: %s\n", pid_text);
            return kUsage;
        }
        if ((parsed & 3u) != 0) {
            /* Windows ignores these bits when opening a process, so the library refuses such a PID. */
            std::fprintf(stderr, "Invalid pid: %s (a Windows process ID never has its two low bits set)\n", pid_text);
            return kUsage;
        }
        if (parsed == 4 && *signal != 0) { /* -0 only asks whether it exists */
            std::fprintf(stderr,
                         "Invalid pid: %s (the System process, which can't be signaled; http.sys, Windows' "
                         "web server, listens on its ports as PID 4)\n",
                         pid_text);
            return kUsage;
        }
    }

    if (*signal == 0) {
        if (((tree || children) && !wait_requested) || end_prompt || close_end_ms != 0 || helper_timeout_ms != 0 ||
            force_after_ms >= 0 || methods != WK_METHOD_DEFAULT || flags != 0 ||
            ok_if_missing || /* the exit code is -0's answer */
            (allow_critical && !many)) {
            std::fprintf(stderr, "-0 only checks that the process exists, or with --wait waits for it to exit: no "
                                 "option but --wait (with it, --tree or --descendants-only), --json, --quiet and "
                                 "--pids goes with it, and --allow-critical with a search or -. Use -h for help.\n");
            return kUsage;
        }
        if (!many && !wait_requested) {
            return run_exists(static_cast<uint32_t>(parsed));
        }
    }

    if (tree && children) {
        std::fprintf(stderr, "--tree and --descendants-only can't be used together. Use -h for help.\n");
        return kUsage;
    }
    const wk_options opts{sizeof(wk_options), methods, flags, close_end_ms};
    const uint32_t tree_flags =
        (children ? WK_TREE_DESCENDANTS_ONLY : 0u) | (end_prompt ? WK_TREE_END_BATCH_PROMPT : 0u);
    for (const wk_step& step : steps) {
        bool waits = true;
        unsigned long step_ms = step.wait_ms;
        if (!check_options(step.sig, &opts, tree || children ? WK_FOR_TREE : WK_FOR_SEND, tree_flags, waits, step_ms,
                           -1)) {
            return kUsage;
        }
    }
    if (*signal != 0 && steps.empty() && /* -0's options are checked above, and it is no signal of the library's */
        !check_options(*signal, &opts, tree || children ? WK_FOR_TREE : WK_FOR_SEND, tree_flags, wait_requested,
                       wait_ms, force_after_ms)) {
        return kUsage;
    }

    (void)wk_set_helper_timeout(helper_timeout_ms); /* in range: checked above */
    const uint32_t pid = static_cast<uint32_t>(parsed);
#if defined(_WIN32)
    const Sending how{*signal,        opts,    tree,           children,      end_prompt,
                      wait_requested, wait_ms, force_after_ms, ok_if_missing, steps};
#endif
    if (many) {
#if defined(_WIN32)
        Search wanted;
        std::wstring* const fields[] = {&wanted.name, &wanted.path, &wanted.directory, &wanted.command_line,
                                        &wanted.env_name};
        const char* const options[] = {"--name", "--path", "--directory", "--command-line", "--env"};
        for (std::size_t i = 0; i < std::size(fields); ++i) {
            if (search_text[i] != nullptr) {
                *fields[i] = wide_argument(search_text[i]);
                if (fields[i]->empty()) { /* never dropped: the search would find more. Not echoed, as for stdin */
                    std::fprintf(stderr, "Invalid text in %s (not UTF-8). Use -h for help.\n", options[i]);
                    return kUsage;
                }
            }
        }
        /* --env=NAME=VALUE: a name can't hold =, so the first one ends it. Neither part is ever echoed: it may be a
           secret. */
        if (const std::size_t equals = wanted.env_name.find(L'='); equals != std::wstring::npos) {
            wanted.env_value = wanted.env_name.substr(equals + 1);
            wanted.env_name.resize(equals);
            if (wanted.env_name.empty() || wanted.env_value.empty()) {
                std::fprintf(stderr, "--env takes NAME or NAME=VALUE, both not empty (NAME alone for any value). Use "
                                     "-h for help.\n");
                return kUsage;
            }
        }
        wanted.port = static_cast<uint32_t>(port);
        const uint32_t match_flags =
            (allow_unknown ? WK_MATCH_ALLOW_UNKNOWN_ANCESTORS : 0u) | (allow_critical ? WK_MATCH_ALLOW_CRITICAL : 0u);
        return run_many(search ? &wanted : nullptr, all, match_flags, how);
#else
        std::fprintf(stderr, "A search and pids from stdin are supported on Windows only.\n");
        return kUsage;
#endif
    }
    if (*signal == 0) { /* with --wait: without it, answered above */
#if defined(_WIN32)
        return run_exit_wait({pid}, {nullptr}, tree, children, wait_ms);
#else
        std::fprintf(stderr, "--wait is supported on Windows only.\n");
        return kUsage;
#endif
    }
    if (!steps.empty()) {
#if defined(_WIN32)
        return unless_missing(run_escalate({pid}, {nullptr}, how, false), ok_if_missing);
#else
        std::fprintf(stderr, "--escalate is supported on Windows only.\n");
        return kUsage;
#endif
    }
    if (explain) {
        return unless_missing(run_explain(pid, *signal, opts), ok_if_missing);
    }
    if (tree || children) {
#if defined(_WIN32)
        return unless_missing(
            run_tree(pid, nullptr, *signal, opts, tree, end_prompt, wait_requested, wait_ms, force_after_ms),
            ok_if_missing);
#else
        std::fprintf(stderr, "--tree and --descendants-only are supported on Windows only.\n");
        return kUsage;
#endif
    }
    return unless_missing(run_single(pid, *signal, opts, wait_requested, wait_ms, force_after_ms), ok_if_missing);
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
                if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, utf8[i].data(), length, nullptr,
                                        nullptr) != length) {
                    std::fprintf(stderr, "Argument %d is not valid UTF-16. Use -h for help.\n", i);
                    return kUsage;
                }
                utf8[i].resize(static_cast<std::size_t>(length - 1));
            }
            pointers[i] = utf8[i].data();
        }
        return run(argc, pointers.data()); /* in the try too: no exception from it ends the program in terminate */
    } catch (const std::bad_alloc&) {
        std::fprintf(stderr, "Out of memory.\n");
        return kSystem;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Error: %s\n", e.what());
        return kSystem;
    }
}
#else
int main(int argc, char* argv[]) {
    return run(argc, argv);
}
#endif
