/*
 * The command line (cli/windows_kill_cli.cpp) built into the addon, for the package's windows-kill command
 * (src/cli.ts). The same source as windows-kill.exe, without WK_SELF_HELPER: the library uses the helpers next to
 * this .node file, as the package's functions do.
 */
#define wmain wk_cli_wmain
#include "../../../cli/windows_kill_cli.cpp"
#undef wmain

/* The command line's exit code. The addon has its own C runtime, so its output is flushed here, before Node.js
   writes anything. No C++ exception leaves: one can only come from running out of memory. */
int wk_node_cli(int argc, wchar_t* argv[]) noexcept {
    int code = kSystem;
    try {
        g_json = false; /* the command line's one setting kept between calls */
        code = wk_cli_wmain(argc, argv);
    } catch (...) {
        std::fprintf(stderr, "Out of memory.\n");
    }
    std::fflush(stdout);
    std::fflush(stderr);
    return code;
}
