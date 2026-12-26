/*
 * The command line's text for results no test can bring about: a tree entry with PID 0 (a forced end that couldn't
 * look for later children), and SIGTERM's no-window failure for a target in another session (that needs a second
 * Windows session). CTest compares the output.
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
    std::fprintf(stderr, "%s\n", no_window_hint(2).c_str()); /* stderr, as the error above: kept in order */
    return 0;
}
