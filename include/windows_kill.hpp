/*
 * windows-kill C++ wrapper. Header-only, C++17, over the C API in windows_kill.h.
 *
 *   #include <windows_kill.hpp>
 *
 *   wk::send(pid, wk::signal::sigint);                        // throws wk::error on failure
 *   wk::send(pid, wk::signal::sigkill, {wk::method::defaults, wk::flag::allow_terminate});
 *
 *   wk::result r = wk::try_send(pid, wk::signal::sigterm);    // never throws
 *   wk::send_handle(child_handle, wk::signal::sigint);        // a HANDLE you hold: no PID reuse
 *   if (!r) { ... r.status, r.win32_error, r.reason ... }
 *
 * send() returns normally for wk::status::ok and wk::status::requested. A requested result
 * (WK_SIGTERM) means the request was posted but the target may still refuse it, so check
 * r.requested() when that matters. Everything else throws wk::error, which carries the result.
 *
 * The library itself never throws: the wrapper turns results into exceptions on the caller's side.
 */
#ifndef WINDOWS_KILL_HPP
#define WINDOWS_KILL_HPP

#include <cstdint>
#include <stdexcept>
#include <string>

#include "windows_kill.h"

namespace wk {

enum class signal : int {
    sigbreak = WK_SIGBREAK,
    sigint = WK_SIGINT,
    sigclose = WK_SIGCLOSE,
    sigkill = WK_SIGKILL,
    sigterm = WK_SIGTERM,
};

enum class status : int {
    ok = WK_OK,
    invalid_argument = WK_ERR_INVALID_ARGUMENT,
    no_such_process = WK_ERR_NO_SUCH_PROCESS,
    permission = WK_ERR_PERMISSION,
    not_attached = WK_ERR_NOT_ATTACHED,
    method_unavailable = WK_ERR_METHOD_UNAVAILABLE,
    system = WK_ERR_SYSTEM,
    requested = WK_REQUESTED,
    buffer_too_small = WK_ERR_BUFFER_TOO_SMALL,
};

enum class reason : int {
    none = WK_REASON_NONE,
    not_supported = WK_REASON_NOT_SUPPORTED,
    flag_required = WK_REASON_FLAG_REQUIRED,
    helper_missing = WK_REASON_HELPER_MISSING,
    shared_console = WK_REASON_SHARED_CONSOLE,
    no_window = WK_REASON_NO_WINDOW,
    helper_mismatch = WK_REASON_HELPER_MISMATCH,
    others_on_console = WK_REASON_OTHERS_ON_CONSOLE,
    routine_mismatch = WK_REASON_ROUTINE_MISMATCH,
};

/* Delivery methods, combinable with |. See windows_kill.h for what each one does. */
enum class method : std::uint32_t {
    none = WK_METHOD_NONE, /* result::method_used only; options with no method are invalid_argument */
    helper_attach = WK_METHOD_HELPER_ATTACH,
    kernel32_lookup = WK_METHOD_KERNEL32_LOOKUP,
    window_close = WK_METHOD_WINDOW_CLOSE,
    terminate = WK_METHOD_TERMINATE,
    defaults = WK_METHOD_DEFAULT,
};

/* Option flags, combinable with |. */
enum class flag : std::uint32_t {
    none = 0,
    debug_trace = WK_FLAG_DEBUG_TRACE,
    allow_terminate = WK_FLAG_ALLOW_TERMINATE,
    allow_console_wide = WK_FLAG_ALLOW_CONSOLE_WIDE,
};

constexpr method operator|(method a, method b) noexcept {
    return static_cast<method>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
constexpr method operator&(method a, method b) noexcept {
    return static_cast<method>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}
constexpr flag operator|(flag a, flag b) noexcept {
    return static_cast<flag>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
constexpr flag operator&(flag a, flag b) noexcept {
    return static_cast<flag>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

/*
 * Which methods to try and which opt-in flags to set. The defaults match passing NULL options to
 * the C API. With methods left at method::defaults, an allow flag also enables its method.
 */
struct options {
    method methods = method::defaults;
    flag flags = flag::none;
    /* wk_options.close_end_ms: for sigclose, end the process after waiting this long for its handler. */
    std::uint32_t close_end_ms = 0;
};

struct result {
    wk::status status = wk::status::ok;
    wk::method method_used = wk::method::none; /* the method that delivered, or none */
    std::uint32_t win32_error = 0;     /* GetLastError() of the failing attempt, 0 if none */
    wk::reason reason = wk::reason::none;  /* why, when status is method_unavailable */
    std::uint32_t notes = 0;               /* WK_NOTE_* bits about a delivered send */

    /* True for ok and requested: the signal was sent or the request was posted. */
    [[nodiscard]] constexpr bool succeeded() const noexcept { return status == wk::status::ok || status == wk::status::requested; }
    /* True when the request was only posted (WK_SIGTERM); the target may still refuse it. */
    [[nodiscard]] constexpr bool requested() const noexcept { return status == wk::status::requested; }
    constexpr explicit operator bool() const noexcept { return succeeded(); }
    /*
     * Sent, but another process joined the target's console during the send and may have received
     * it too (WK_NOTE_OTHERS_MAY_HAVE_RECEIVED). Only the target-only console fallback can set it.
     */
    [[nodiscard]] constexpr bool others_may_have_received() const noexcept {
        return (notes & WK_NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0;
    }
    /* sigclose with close_end_ms: sent, but the process is still running and could not be ended. */
    [[nodiscard]] constexpr bool process_not_ended() const noexcept { return (notes & WK_NOTE_PROCESS_NOT_ENDED) != 0; }
};

[[nodiscard]] inline const char* to_string(status s) noexcept {
    return wk_status_string(static_cast<wk_status>(s));
}

[[nodiscard]] inline const char* to_string(reason r) noexcept {
    return wk_reason_string(static_cast<wk_reason>(r));
}

/* Thrown by send() and send_handle() when the result is not ok or requested. */
class error : public std::runtime_error {
public:
    /* wk::result, not result: inside the class, `result` names the member function below. */
    explicit error(const wk::result& r) : std::runtime_error(describe(r)), result_(r) {}

    [[nodiscard]] const wk::result& result() const noexcept { return result_; }
    [[nodiscard]] wk::status status() const noexcept { return result_.status; }
    [[nodiscard]] wk::method method_used() const noexcept { return result_.method_used; }
    [[nodiscard]] std::uint32_t win32_error() const noexcept { return result_.win32_error; }
    [[nodiscard]] wk::reason reason() const noexcept { return result_.reason; }

private:
    static std::string describe(const wk::result& r) {
        std::string text = "windows-kill: ";
        text += to_string(r.status);
        if (r.reason != wk::reason::none) {
            text += ": ";
            text += to_string(r.reason);
        }
        if (r.win32_error != 0) {
            text += " (win32 error " + std::to_string(r.win32_error) + ")";
        }
        return text;
    }

    wk::result result_;
};

namespace detail {

inline wk_options to_c(const options& opts) noexcept {
    return wk_options{static_cast<std::uint32_t>(sizeof(wk_options)), static_cast<std::uint32_t>(opts.methods),
                      static_cast<std::uint32_t>(opts.flags), opts.close_end_ms};
}

inline result from_c(const wk_result& r) noexcept {
    return result{static_cast<wk::status>(r.status), static_cast<wk::method>(r.method_used), r.win32_error,
                  static_cast<wk::reason>(r.reason), r.notes};
}

/* A C result asking for every field this header knows. */
inline wk_result empty_c_result() noexcept {
    wk_result r{};
    r.struct_size = static_cast<std::uint32_t>(sizeof(wk_result));
    return r;
}

} // namespace detail

/* Sends a signal and returns the result. Never throws, so check the result. */
[[nodiscard]] inline result try_send(std::uint32_t pid, signal sig, const options& opts = {}) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    wk_result r = detail::empty_c_result();
    wk_send(pid, static_cast<wk_signal>(sig), &c_opts, &r);
    return detail::from_c(r);
}

/* Sends a signal. Returns the result when it is ok or requested; throws wk::error otherwise. */
inline result send(std::uint32_t pid, signal sig, const options& opts = {}) {
    const result r = try_send(pid, sig, opts);
    if (!r.succeeded()) {
        throw error(r);
    }
    return r;
}

/*
 * Sends a signal to a process given by its handle (a Windows HANDLE), as wk_send_handle does: the
 * PID can't be reused while the handle is open. The handle is not closed. Never throws, so check
 * the result.
 */
[[nodiscard]] inline result try_send_handle(void* process, signal sig, const options& opts = {}) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    wk_result r = detail::empty_c_result();
    wk_send_handle(process, static_cast<wk_signal>(sig), &c_opts, &r);
    return detail::from_c(r);
}

/* Like try_send_handle, but throws wk::error unless the result is ok or requested. */
inline result send_handle(void* process, signal sig, const options& opts = {}) {
    const result r = try_send_handle(process, sig, opts);
    if (!r.succeeded()) {
        throw error(r);
    }
    return r;
}

struct version_info {
    unsigned major;
    unsigned minor;
    unsigned patch;
};

/* The loaded library's version. */
inline version_info version() noexcept {
    const std::uint32_t v = wk_version();
    return version_info{(v >> 16) & 0xFFu, (v >> 8) & 0xFFu, v & 0xFFu};
}

/* The loaded library's full version as text, pre-release label included ("4.0.0-beta.3"). */
inline const char* version_string() noexcept {
    return wk_version_string();
}

} // namespace wk

#endif /* WINDOWS_KILL_HPP */
