#ifndef WK_CORE_ABI_HPP
#define WK_CORE_ABI_HPP

/* Checks on what callers pass in, shared by every public function. */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "windows_kill.h"

namespace wk::core {

/*
 * Windows ignores a PID's two low bits when opening a process, so 1233 opens process 1232, while
 * every other use of the PID (the console's process list, a window's owner) compares it exactly.
 * No process is given such an ID, so one is a caller's mistake: refused, not resolved to whichever
 * process it aliases.
 */
constexpr bool valid_pid(std::uint32_t pid) {
    return pid != 0 && pid != 4 && (pid & 3u) == 0; /* 0: no process; 4: System, which a send can only fail or harm */
}

std::uint32_t target_pid(void* process); /* process_util.hpp: GetProcessId, 0 off Windows or for no process */

/*
 * A process handle to look at: not NULL, and not INVALID_HANDLE_VALUE (-1), what a failed call may have returned. That
 * is also what GetCurrentProcess() returns, so a handle that was never opened would mean the calling process.
 */
inline bool valid_handle(const void* process) {
    return process != nullptr && reinterpret_cast<std::intptr_t>(process) != -1 &&
           target_pid(const_cast<void*>(process)) != 4; /* System, refused as its PID is */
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

/*
 * A struct_size that may be 0 is usable: 0 (the 4.0 layout), or at least the 4.0 size and made of whole fields.
 * Never compared with this library's own size: a caller built for 4.0 passes the 4.0 size to every 4.x.
 */
constexpr bool size_ok(std::uint32_t size, std::uint32_t size_4_0) {
    return size == 0 || (size >= size_4_0 && whole_fields(size));
}

/*
 * Fills a caller's output struct as far as both sides know it: `asked` is its size (0: the 4.0 layout), and a
 * larger one than this library's gets this library's fields. struct_size is set to the bytes filled.
 */
template <typename T> void copy_out(const T& own, void* out, std::uint32_t asked, std::uint32_t size_4_0) {
    const std::uint32_t size = asked == 0 ? size_4_0 : asked;
    T copy = own;
    copy.struct_size = size < sizeof(T) ? size : static_cast<std::uint32_t>(sizeof(T));
    std::memcpy(out, &copy, copy.struct_size);
}

/* The status for OpenProcess's error: no such PID (ERROR_INVALID_PARAMETER), denied, or other. */
constexpr wk_status open_error_status(std::uint32_t error) {
    return error == 87 ? WK_ERR_NO_SUCH_PROCESS : error == 5 ? WK_ERR_PERMISSION : WK_ERR_SYSTEM;
}

} // namespace wk::core

#endif
