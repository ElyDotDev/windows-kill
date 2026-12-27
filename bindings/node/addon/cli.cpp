/*
 * The command line (cli/windows_kill_cli.cpp) built into the addon, for the package's windows-kill command
 * (src/cli.ts). The same source as windows-kill.exe, without WK_SELF_HELPER: the library uses the helpers next to
 * this .node file, as the package's functions do.
 */
#define wmain wk_cli_wmain
#include "../../../cli/windows_kill_cli.cpp"
#undef wmain

#include <mutex>

/* The command line's exit code. The addon has its own C runtime, so its output is flushed here, before Node.js
   writes anything. No C++ exception leaves: one can only come from running out of memory. */
int wk_node_cli(int argc, wchar_t* argv[]) noexcept {
    static std::mutex one_at_a_time; /* g_json is process-wide: a call from a Worker waits for the one running */
    int code = kSystem;
    try {
        const std::lock_guard<std::mutex> lock(one_at_a_time);
        g_json = false; /* the command line's settings kept between calls; run_many's exception path skips its reset */
        g_json_end = "\n";
        /* Node.js has made an argument that isn't valid UTF-16 U+FFFD (process.argv), so wmain's own check can't see
           it. Refused, as windows-kill.exe refuses the argument it stands for; a real U+FFFD is refused too. */
        int bad = 0;
        for (int i = 1; i < argc && bad == 0; ++i) {
            bad = std::wcschr(argv[i], L'\xFFFD') != nullptr ? i : 0;
        }
        if (bad != 0) {
            std::fprintf(stderr, "Argument %d is not valid UTF-16. Use -h for help.\n", bad);
            code = kUsage;
        } else {
            code = wk_cli_wmain(argc, argv);
        }
    } catch (...) {
        std::fprintf(stderr, "Out of memory.\n");
    }
    std::fflush(stdout);
    std::fflush(stderr);
    return code;
}
