#ifndef WK_CORE_ABI_HPP
#define WK_CORE_ABI_HPP

/* Checks on what callers pass in, shared by every public function. */

#include <cstddef>
#include <cstdint>

#include "windows_kill.h"

namespace wk::core {

/*
 * Windows ignores a PID's two low bits when opening a process, so 1233 opens process 1232, while
 * every other use of the PID (the console's process list, a window's owner) compares it exactly.
 * No process is given such an ID, so one is a caller's mistake: refused, not resolved to whichever
 * process it aliases.
 */
constexpr bool valid_pid(std::uint32_t pid) {
    return pid != 0 && (pid & 3u) == 0;
}

/* Larger structs are refused: no real caller's struct comes near it, and it bounds the scan below. */
constexpr std::uint32_t kMaxStructSize = 4096;

/*
 * Every field of the public structs is 4 bytes, so a real struct_size is a multiple of 4. Any other
 * size ends inside a field and is refused, not rounded.
 */
constexpr bool whole_fields(std::uint32_t struct_size) {
    return struct_size % 4 == 0;
}

/*
 * A caller built against a newer header passes a larger struct. Its fields this library doesn't know
 * must all be 0 (the "unset" value of every option), or the call is refused: an option the caller
 * set but this library can't apply is never silently dropped. The rule Linux uses for openat2.
 */
inline bool tail_is_zero(const void* data, std::uint32_t size, std::size_t own) {
    if (size > kMaxStructSize) {
        return false;
    }
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = own; i < size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

/* The status for OpenProcess's error: no such PID (ERROR_INVALID_PARAMETER), denied, or other. */
constexpr wk_status open_error_status(std::uint32_t error) {
    return error == 87 ? WK_ERR_NO_SUCH_PROCESS : error == 5 ? WK_ERR_PERMISSION : WK_ERR_SYSTEM;
}

} // namespace wk::core

#endif
