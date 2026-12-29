/*
 * The command line's text for results that no test can bring about: a tree entry with PID 0 (a forced end that
 * couldn't look for later children), SIGTERM's failure for a window in another session (WK_REASON_OTHER_SESSION, which
 * needs a second Windows session), and, with the argument "service", a service stop whose wait failed after its
 * process was ended at --force-after; with "match x", a search's match that exited before its signal. CTest compares
 * the output.
 */
#define main wk_cli_main
#define wmain wk_cli_wmain
#include "../cli/windows_kill_cli.cpp" // NOLINT(bugprone-suspicious-include): to call its print functions
#undef main
#undef wmain

int main(int argc, char** /*argv*/) {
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
    return 0;
}
