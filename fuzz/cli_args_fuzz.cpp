/*
 * libFuzzer target: the command line's argument parsing. The input is split on NUL bytes into argv and
 * passed to the CLI's main. Built on Linux, where the library sends nothing, so only parsing runs.
 * Run with -close_fd_mask=3 to silence the CLI's own messages.
 */
#include <cstdint>
#include <string>
#include <vector>

#define main wk_cli_main
#include "../cli/windows_kill_cli.cpp"
#undef main

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::vector<std::string> args{"windows-kill"};
    std::string current;
    for (std::size_t i = 0; i < size; ++i) {
        if (data[i] == 0) {
            args.push_back(current);
            current.clear();
        } else {
            current.push_back(static_cast<char>(data[i]));
        }
    }
    args.push_back(current);
    std::vector<char*> argv;
    for (auto& a : args) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);
    g_json = false; /* the CLI's one setting kept between calls: each input starts as a fresh run */
    wk_cli_main(static_cast<int>(args.size()), argv.data());
    return 0;
}
