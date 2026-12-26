/*
 * The command line's text for a tree entry with PID 0: a forced end that couldn't look for later children, which no
 * test can bring about. CTest compares the output.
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
    return 0;
}
