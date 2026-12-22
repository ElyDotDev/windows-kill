/*
 * libFuzzer target: the check wk_set_helper_dir makes on a folder path (drive or UNC, never a device path
 * such as \\?\C:\, under 32767 characters). The input's bytes are read as UTF-16 code units, as Windows passes
 * the path.
 */
#include <cstdint>
#include <cstdlib>
#include <string>

#include "../src/core/process_util.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::wstring path;
    for (std::size_t i = 0; i + 1 < size; i += 2) {
        path.push_back(static_cast<wchar_t>(data[i] | (data[i + 1] << 8)));
    }
    if (wk::core::is_helper_directory_path(path)) {
        /* What it accepts must be a drive path or a UNC path with a server and a share. */
        const bool drive = path.size() >= 3 && path[1] == L':';
        const bool unc = path.size() >= 5 && (path[0] == L'\\' || path[0] == L'/');
        /* Never a \\?\ or \\.\ device path, with either slash: the helper's path is built by joining. */
        const auto separator = [&path](std::size_t i) {
            return path[i] == L'\\' || path[i] == L'/';
        };
        const bool device =
            path.size() >= 4 && separator(0) && separator(1) && (path[2] == L'?' || path[2] == L'.') && separator(3);
        if (!(drive || unc) || device || path.size() >= 32767) {
            std::abort();
        }
    }
    return 0;
}
