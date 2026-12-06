/*
 * The helper's entry point, shared by wk-helper-*.exe and windows-kill.exe's helper mode.
 */
#ifndef WK_HELPER_WK_HELPER_HPP
#define WK_HELPER_WK_HELPER_HPP

namespace wk::helper {

/*
 * Runs the helper with its command line: argv[0] is the program, argv[1] the protocol version and
 * the rest the helper's arguments (wk_helper.cpp). Returns the helper's exit code. Call it before
 * anything else in the process: it frees, attaches and detaches the process's console.
 */
int helper_main(int argc, wchar_t* argv[]);

} // namespace wk::helper

#endif
