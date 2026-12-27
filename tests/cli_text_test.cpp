/*
 * The command line's text for results no test can bring about: a tree entry with PID 0 (a forced end that couldn't
 * look for later children), and SIGTERM's failure for a window in another session (WK_REASON_OTHER_SESSION, which
 * needs a second Windows session). CTest compares the output.
 */
#define main wk_cli_main
#define wmain wk_cli_wmain
#include "../cli/windows_kill_cli.cpp" // NOLINT(bugprone-suspicious-include): to call its print_result
#undef main
#undef wmain

int main() {
    wk_process_result entry{};
    entry.status = WK_ERR_SYSTEM;
    entry.win32_error = 8;
    entry.exited = -1;
    print_result(entry, WK_SIGKILL, entry.pid);
    wk_process_result other{};
    other.status = WK_ERR_METHOD_UNAVAILABLE;
    other.reason = WK_REASON_OTHER_SESSION;
    print_result(other, WK_SIGTERM, 1236);
    return 0;
}
