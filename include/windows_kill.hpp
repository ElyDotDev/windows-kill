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
 *   for (void* h : wk::open_descendants(pid)) {               // children first; handles closed after
 *       wk::try_send_handle(h, wk::signal::sigint);
 *   }
 *
 *   wk::match m;                                              // by what it runs: name, path, port...
 *   m.name = L"node.exe";
 *   for (void* h : wk::open_matching(m)) { wk::try_send_handle(h, wk::signal::sigint); }
 *   wk::send_matching(m, wk::signal::sigint, {}, {10000});    // the same, and wait for them; m.all for several
 *
 *   wk::process_details d = wk::get_process_details(h);       // its path, start time, parent...; sends nothing
 *   auto p = wk::open_process(pid);                           // held, so its PID can't be reused
 *   wk::wait_handles({p[0]}, 5000);                           // wait for it to exit; sends nothing
 *   wk::escalate({p[0]}, {{wk::signal::sigint, 2000}, {wk::signal::sigbreak, 3000}}); // each only if still running
 *
 *   wk::explanation e = wk::explain(pid, wk::signal::sigint);   // what a send would do; sends nothing
 *
 *   wk::send_wait(pid, wk::signal::sigint, {}, {10000, 5000});  // wait 10 s, end it after 5 s
 *   wk::tree_result t = wk::send_tree(pid, wk::signal::sigint); // one entry per process
 *   wk::send_tree_handle(child_handle, wk::signal::sigint);     // its tree, also once it has exited
 *   wk::stop_service(L"MyService", {}, {30000, 20000});         // usually needs administrator rights
 *
 *   wk::set_trace([](const wk::trace_event& e) { log(e.text); }); // flag::debug_trace's lines, not on stderr
 *
 * send() returns normally for wk::status::ok and wk::status::requested. A requested result
 * (WK_SIGTERM) means the request was posted but the target may still refuse it, so check
 * r.requested() when that matters. Everything else throws wk::error, which carries the result.
 *
 * The library itself never throws: the wrapper turns results into exceptions on the caller's side.
 */
#ifndef WINDOWS_KILL_HPP
#define WINDOWS_KILL_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "windows_kill.h"

#if defined(_WIN32)
/* As windows.h declares it, which this header doesn't include. */
extern "C" __declspec(dllimport) unsigned long __stdcall GetLastError(void);
#endif

namespace wk {

enum class signal : int {
    sigbreak = WK_SIGBREAK,
    sigint = WK_SIGINT,
    sigclose = WK_SIGCLOSE,
    sigshutdown = WK_SIGSHUTDOWN,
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
    cancelled = WK_ERR_CANCELLED,
    protected_match = WK_ERR_PROTECTED_MATCH,
    ancestors_unknown = WK_ERR_ANCESTORS_UNKNOWN,
    several_matches = WK_ERR_SEVERAL_MATCHES,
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
    other_session = WK_REASON_OTHER_SESSION,
};

/* Delivery methods, combinable with |. See windows_kill.h for what each one does. */
enum class method : std::uint32_t {
    none = WK_METHOD_NONE, /* result::method_used only; options with no method are invalid_argument */
    helper_attach = WK_METHOD_HELPER_ATTACH,
    kernel32_lookup = WK_METHOD_KERNEL32_LOOKUP,
    window_close = WK_METHOD_WINDOW_CLOSE,
    terminate = WK_METHOD_TERMINATE,
    service_control = WK_METHOD_SERVICE_CONTROL, /* process_result::method_used of a service stop only */
    defaults = WK_METHOD_DEFAULT,
};

/* Option flags, combinable with |. */
enum class flag : std::uint32_t {
    none = 0,
    debug_trace = WK_FLAG_DEBUG_TRACE,
    allow_terminate = WK_FLAG_ALLOW_TERMINATE,
    allow_console_wide = WK_FLAG_ALLOW_CONSOLE_WIDE,
    allow_end_session = WK_FLAG_ALLOW_END_SESSION,
    allow_thread_quit = WK_FLAG_ALLOW_THREAD_QUIT,
    allow_critical = WK_FLAG_ALLOW_CRITICAL,
    break_if_ctrl_c_ignored = WK_FLAG_BREAK_IF_CTRL_C_IGNORED,
    ctrl_c_exit_code = WK_FLAG_CTRL_C_EXIT_CODE,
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
    /*
     * wk_options.close_end_ms: for sigclose, end the process after waiting this long for its handler. 0: don't.
     * Any other value with another signal is status::invalid_argument, and nothing is sent.
     */
    std::uint32_t close_end_ms = 0;
};

struct result {
    wk::status status = wk::status::ok;
    wk::method method_used = wk::method::none; /* the method that delivered, or none */
    std::uint32_t win32_error = 0;             /* GetLastError() of the failing attempt, 0 if none */
    wk::reason reason = wk::reason::none;      /* why, when status is method_unavailable */
    std::uint32_t notes = 0;                   /* WK_NOTE_* bits about a delivered send */

    /* True for ok and requested: the signal was sent or the request was posted. */
    [[nodiscard]] constexpr bool succeeded() const noexcept {
        return status == wk::status::ok || status == wk::status::requested;
    }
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
    /* sigint sent, but the process ignores Ctrl+C (WK_NOTE_CTRL_C_IGNORED): sigbreak reaches it. */
    [[nodiscard]] constexpr bool ctrl_c_ignored() const noexcept { return (notes & WK_NOTE_CTRL_C_IGNORED) != 0; }
    /* flag::break_if_ctrl_c_ignored: sigbreak went out instead (WK_NOTE_SENT_BREAK). */
    [[nodiscard]] constexpr bool sent_break() const noexcept { return (notes & WK_NOTE_SENT_BREAK) != 0; }
    /* A console event went to a GUI program: its own Ctrl handler ran, or without one it was ended
     * (WK_NOTE_GUI_PROGRAM). */
    [[nodiscard]] constexpr bool gui_program() const noexcept { return (notes & WK_NOTE_GUI_PROGRAM) != 0; }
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
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_send(pid, static_cast<wk_signal>(sig), &c_opts, &r));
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
 * PID can't be reused while the handle is open. The handle is not closed. NULL and INVALID_HANDLE_VALUE,
 * which GetCurrentProcess() returns too, are invalid_argument. Never throws, so check the result.
 */
[[nodiscard]] inline result try_send_handle(void* process, signal sig, const options& opts = {}) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    wk_result r = detail::empty_c_result();
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_send_handle(process, static_cast<wk_signal>(sig), &c_opts, &r));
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

/* Whether process pid exists, as wk_process_exists tells (ok, no_such_process, permission, ...). Never throws. */
[[nodiscard]] inline result try_process_exists(std::uint32_t pid) noexcept {
    wk_result r = detail::empty_c_result();
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_process_exists(pid, &r));
    return detail::from_c(r);
}

/*
 * Whether process pid exists: true when it does, even one this process may not open (permission); false when no
 * process has that PID. Throws wk::error otherwise (0, a PID with its low bits set, a failed open). 4 (System) exists.
 */
inline bool process_exists(std::uint32_t pid) {
    const result r = try_process_exists(pid);
    if (r.status == status::ok || r.status == status::permission) {
        return true;
    }
    if (r.status == status::no_such_process) {
        return false;
    }
    throw error(r);
}

/* What an explanation says of one method (wk_check). */
enum class check : std::uint32_t {
    not_tried = WK_CHECK_NOT_TRIED,
    passed = WK_CHECK_PASSED,
    unsure = WK_CHECK_UNSURE, /* it would be tried, but only the attempt tells whether it works */
    refused = WK_CHECK_REFUSED,
};

struct method_check {
    wk::check check = wk::check::not_tried;
    wk::reason reason = wk::reason::none; /* refused: why, unless win32_error says it */
    std::uint32_t win32_error = 0;
};

/*
 * What a send would do (wk_explanation). The result part is the one the send is expected to give, method_used the
 * method that would go first: succeeded() means that nothing seen would stop the send, not that anything was sent.
 */
struct explanation : result {
    std::uint32_t machine = 0;             /* IMAGE_FILE_MACHINE_* of what the target runs; 0: unknown */
    std::uint32_t subsystem = 0;           /* IMAGE_SUBSYSTEM_*: 2 a GUI program, 3 a console program; 0: unknown */
    std::optional<bool> ignores_ctrl_c;    /* empty: unknown */
    std::optional<bool> others_on_console; /* empty: not checked. Always so in this version */
    method_check kernel32;                 /* the methods, in the order they would be tried */
    method_check helper;
    method_check window;
    method_check terminate;
};

namespace detail {

inline method_check from_c(const wk_method_check& c) noexcept {
    return method_check{static_cast<wk::check>(c.check), static_cast<wk::reason>(c.reason), c.win32_error};
}

/* A yes, no or -1 for not known. */
inline std::optional<bool> known(std::int32_t value) noexcept {
    return value < 0 ? std::nullopt : std::optional<bool>(value != 0);
}

} // namespace detail

/*
 * What send(pid, sig, opts) would do, as wk_explain tells: nothing is sent. Never throws: a send that would fail is
 * the answer, not an error of this call, and so is status::invalid_argument. Added in 4.0.0-beta.22.
 */
[[nodiscard]] inline explanation explain(std::uint32_t pid, signal sig, const options& opts = {}) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    wk_explanation c{};
    c.struct_size = static_cast<std::uint32_t>(sizeof(wk_explanation));
    /* Its status is in the explanation as well, which is read below. */
    static_cast<void>(wk_explain(pid, static_cast<wk_signal>(sig), &c_opts, &c));
    explanation e;
    static_cast<result&>(e) = result{static_cast<wk::status>(c.status), static_cast<wk::method>(c.method),
                                     c.win32_error, static_cast<wk::reason>(c.reason), c.notes};
    e.machine = c.machine;
    e.subsystem = c.subsystem;
    e.ignores_ctrl_c = detail::known(c.ignores_ctrl_c);
    e.others_on_console = detail::known(c.others_on_console);
    e.kernel32 = detail::from_c(c.kernel32);
    e.helper = detail::from_c(c.helper);
    e.window = detail::from_c(c.window);
    e.terminate = detail::from_c(c.terminate);
    return e;
}

/* What a process is (wk_process_details). Added in 4.0.0-beta.26. */
struct process_details {
    std::uint32_t machine = 0;            /* IMAGE_FILE_MACHINE_* of what it runs; 0: unknown */
    std::uint32_t subsystem = 0;          /* IMAGE_SUBSYSTEM_*: 2 a GUI program, 3 a console program; 0: unknown */
    std::optional<bool> elevated;         /* empty: unknown */
    std::optional<std::uint32_t> session; /* the Windows session it runs in; empty: unknown */
    std::uint32_t parent_pid = 0;         /* what started it, which may have exited since; 0: unknown */
    std::uint64_t started = 0;            /* a FILETIME in one number: 100 ns units since 1601, UTC; 0: unknown */
    std::optional<bool> exited;           /* empty: unknown, as the handle lacks SYNCHRONIZE */
    std::wstring path;                    /* the program's full path; empty: unknown */
};

/*
 * What the process behind a handle you hold is (wk_get_process_details; not closed): one of open_matching's or
 * open_descendants', say. What can't be read is unknown, not an error. Throws wk::error for a handle that
 * wk_send_handle refuses (invalid_argument), and off Windows (system). Added in 4.0.0-beta.26.
 */
[[nodiscard]] inline process_details get_process_details(void* process) {
    process_details d;
    d.path.resize(32768); /* enough for any path */
    wk_process_details c{};
    c.struct_size = static_cast<std::uint32_t>(sizeof(wk_process_details));
    const wk_status status =
        wk_get_process_details(process, &c, d.path.data(), static_cast<std::uint32_t>(d.path.size()));
    if (status != WK_OK) {
        wk::result r;
        r.status = static_cast<wk::status>(status);
        throw error(r);
    }
    d.path.resize(c.path_size == 0 ? 0 : c.path_size - 1);
    d.path.shrink_to_fit();
    d.machine = c.machine;
    d.subsystem = c.subsystem;
    d.elevated = detail::known(c.elevated);
    if (c.session != WK_SESSION_UNKNOWN) {
        d.session = c.session;
    }
    d.parent_pid = c.parent_pid;
    d.started = c.started;
    d.exited = detail::known(c.exited);
    return d;
}

/* What to wait for after a send (wk_wait_options). The defaults: no wait, no force. */
struct wait_options {
    std::uint32_t wait_ms = WK_NO_WAIT;         /* how long to wait for the exit; WK_NO_WAIT: not at all */
    std::uint32_t force_after_ms = WK_NO_FORCE; /* end it if still running then; WK_NO_FORCE: never */
    std::uint32_t tree_flags = 0;               /* send_tree only: WK_TREE_DESCENDANTS_ONLY, WK_TREE_END_BATCH_PROMPT */
};

/* A send with its wait, for one process (wk_process_result). */
struct process_result : result {
    std::uint32_t pid = 0;
    int exited = -1;      /* 1: exited within the wait; 0: still running; -1: not waited for */
    bool forced = false;  /* still running at force_after_ms, and ending it was accepted */
    bool skipped = false; /* send_tree: a cmd.exe with children, not sent Ctrl+C or Ctrl+Break */
};

/*
 * Thrown by send_wait(), send_wait_handle() and stop_service(): a wk::error that keeps the whole process_result, so a
 * caller still learns its pid, exited and forced (a service whose process was ended before its status read failed).
 */
class process_error : public error {
public:
    explicit process_error(const wk::process_result& r) : error(r), process_result_(r) {}

    [[nodiscard]] const wk::process_result& process_result() const noexcept { return process_result_; }

private:
    wk::process_result process_result_;
};

/* What send_tree or send_tree_handle did: one entry per process, deepest first, then the root, then children a forced
 * end found later. send_matching: one entry per match. */
struct tree_result {
    std::vector<process_result> entries;
    std::uint32_t unopened = 0; /* descendants found but not openable by this process: not signaled, not ended */
    /* The library's wk_tree_result.ok: every process got the signal (or was skipped, or had exited), none unopened, and
       none still running after the wait. Added in 4.0.0-beta.24. */
    bool ok = false;
};

/*
 * Ends a wait from another thread (wk_cancel): set() wakes it at once, and nothing is forced after it. A call
 * whose cancel is set before its signal is sent sends nothing: status::cancelled, also for a target that doesn't
 * exist. An invalid argument is said first.
 * Owns the C object; move-only. Keep it alive while a call uses it. Throws wk::error (system) if it
 * can't be made.
 */
class cancel {
public:
    cancel() : handle_(wk_cancel_create()) {
        if (handle_ == nullptr) {
            wk::result r;
            r.status = wk::status::system;
#if defined(_WIN32)
            r.win32_error = GetLastError(); /* wk_cancel_create's */
#endif
            throw error(r);
        }
    }
    ~cancel() {
        if (handle_ != nullptr) {
            wk_cancel_free(handle_);
        }
    }
    cancel(const cancel&) = delete;
    cancel& operator=(const cancel&) = delete;
    cancel(cancel&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    cancel& operator=(cancel&& other) noexcept {
        if (this != &other) {
            if (handle_ != nullptr) {
                wk_cancel_free(handle_);
            }
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    void set() const noexcept { wk_cancel_set(handle_); }
    [[nodiscard]] wk_cancel* get() const noexcept { return handle_; }

private:
    wk_cancel* handle_;
};

namespace detail {

inline wk_wait_options to_c(const wait_options& w) noexcept {
    return wk_wait_options{static_cast<std::uint32_t>(sizeof(wk_wait_options)), w.wait_ms, w.force_after_ms,
                           w.tree_flags};
}

inline wk_process_result empty_c_process_result() noexcept {
    wk_process_result r{};
    r.struct_size = static_cast<std::uint32_t>(sizeof(wk_process_result));
    return r;
}

inline process_result from_c(const wk_process_result& r) noexcept {
    process_result out;
    static_cast<result&>(out) = result{static_cast<wk::status>(r.status), static_cast<wk::method>(r.method_used),
                                       r.win32_error, static_cast<wk::reason>(r.reason), r.notes};
    out.pid = r.pid;
    out.exited = r.exited;
    out.forced = r.forced != 0;
    out.skipped = r.skipped != 0;
    return out;
}

inline wk_cancel* to_c(const cancel* c) noexcept {
    return c != nullptr ? c->get() : nullptr;
}

inline process_result checked(const process_result& r) {
    if (!r.succeeded()) {
        throw process_error(r);
    }
    return r;
}

} // namespace detail

/* Sends, then waits (wk_send_wait). Never throws, so check the result. cancel may be null. */
[[nodiscard]] inline process_result try_send_wait(std::uint32_t pid, signal sig, const options& opts = {},
                                                  const wait_options& wait = {},
                                                  const cancel* cancel_by = nullptr) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    const wk_wait_options c_wait = detail::to_c(wait);
    wk_process_result r = detail::empty_c_process_result();
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_send_wait(pid, static_cast<wk_signal>(sig), &c_opts, &c_wait, detail::to_c(cancel_by), &r));
    return detail::from_c(r);
}

/* Like try_send_wait, but throws wk::process_error unless the send was ok or requested. */
inline process_result send_wait(std::uint32_t pid, signal sig, const options& opts = {}, const wait_options& wait = {},
                                const cancel* cancel_by = nullptr) {
    return detail::checked(try_send_wait(pid, sig, opts, wait, cancel_by));
}

/* try_send_wait for a process handle you hold (not closed), as wk_send_wait_handle. */
[[nodiscard]] inline process_result try_send_wait_handle(void* process, signal sig, const options& opts = {},
                                                         const wait_options& wait = {},
                                                         const cancel* cancel_by = nullptr) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    const wk_wait_options c_wait = detail::to_c(wait);
    wk_process_result r = detail::empty_c_process_result();
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(
        wk_send_wait_handle(process, static_cast<wk_signal>(sig), &c_opts, &c_wait, detail::to_c(cancel_by), &r));
    return detail::from_c(r);
}

/* Like try_send_wait_handle, but throws wk::process_error unless the send was ok or requested. */
inline process_result send_wait_handle(void* process, signal sig, const options& opts = {},
                                       const wait_options& wait = {}, const cancel* cancel_by = nullptr) {
    return detail::checked(try_send_wait_handle(process, sig, opts, wait, cancel_by));
}

namespace detail {

/* What send_tree and send_tree_handle share: `send` is the C call, given the arguments after the root's. */
template <typename Send>
tree_result tree_send(signal sig, const options& opts, const wait_options& wait, const cancel* cancel_by, Send send) {
    const wk_options c_opts = detail::to_c(opts);
    const wk_wait_options c_wait = detail::to_c(wait);
    wk_tree_result c_tree{};
    c_tree.struct_size = static_cast<std::uint32_t>(sizeof(wk_tree_result));
    c_tree.entry_size = static_cast<std::uint32_t>(sizeof(wk_process_result));
    wk_process_result* c_entries = nullptr;
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(
        send(static_cast<wk_signal>(sig), &c_opts, &c_wait, detail::to_c(cancel_by), &c_entries, &c_tree));
    /* Freed however this ends, a bad_alloc below included. */
    const std::unique_ptr<wk_process_result, void (*)(wk_process_result*)> owned(c_entries, wk_free_results);
    if (c_tree.status != WK_OK) {
        wk::result r;
        r.status = static_cast<wk::status>(c_tree.status);
        r.win32_error = c_tree.win32_error;
        throw error(r);
    }
    tree_result out;
    out.unopened = c_tree.unopened;
    out.ok = c_tree.ok != 0;
    out.entries.reserve(c_tree.count);
    for (std::uint32_t i = 0; i < c_tree.count; ++i) {
        out.entries.push_back(detail::from_c(c_entries[i]));
    }
    return out;
}

} // namespace detail

/*
 * Sends to a process tree (wk_send_tree). Throws wk::error when the tree can't be listed (nothing was sent
 * then); each process's own outcome is in its entry, so check them.
 */
inline tree_result send_tree(std::uint32_t pid, signal sig, const options& opts = {}, const wait_options& wait = {},
                             const cancel* cancel_by = nullptr) {
    return detail::tree_send(sig, opts, wait, cancel_by, [pid](auto... rest) {
        return wk_send_tree(pid, rest...);
    });
}

/*
 * send_tree for a root given by a process handle you hold (not closed), as wk_send_tree_handle: also for one that has
 * exited and left children running. Added in 4.0.0-beta.22.
 */
inline tree_result send_tree_handle(void* process, signal sig, const options& opts = {}, const wait_options& wait = {},
                                    const cancel* cancel_by = nullptr) {
    return detail::tree_send(sig, opts, wait, cancel_by, [process](auto... rest) {
        return wk_send_tree_handle(process, rest...);
    });
}

/* Stops a Windows service by its service name (wk_stop_service). Never throws, so check the result. */
[[nodiscard]] inline process_result try_stop_service(const wchar_t* name, const options& opts = {},
                                                     const wait_options& wait = {},
                                                     const cancel* cancel_by = nullptr) noexcept {
    const wk_options c_opts = detail::to_c(opts);
    const wk_wait_options c_wait = detail::to_c(wait);
    wk_process_result r = detail::empty_c_process_result();
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_stop_service(name, &c_opts, &c_wait, detail::to_c(cancel_by), &r));
    return detail::from_c(r);
}

/* Like try_stop_service, but throws wk::process_error unless the stop was requested. */
inline process_result stop_service(const wchar_t* name, const options& opts = {}, const wait_options& wait = {},
                                   const cancel* cancel_by = nullptr) {
    return detail::checked(try_stop_service(name, opts, wait, cancel_by));
}

/*
 * Where the helper executables are (wk_set_helper_dir): an absolute path, or null or "" for the library's
 * own folder. Throws wk::error (invalid_argument) for anything else; nothing changes then.
 */
inline void set_helper_dir(const wchar_t* directory) {
    const wk_status status = wk_set_helper_dir(directory);
    if (status != WK_OK) {
        wk::result r;
        r.status = static_cast<wk::status>(status);
        throw error(r);
    }
}

/*
 * How long a send waits for a helper (wk_set_helper_timeout), in milliseconds: 0 for the default 10000, at most
 * WK_CLOSE_END_MS_MAX. Throws wk::error (invalid_argument) above it; nothing changes then.
 */
inline void set_helper_timeout(std::uint32_t ms) {
    const wk_status status = wk_set_helper_timeout(ms);
    if (status != WK_OK) {
        wk::result r;
        r.status = static_cast<wk::status>(status);
        throw error(r);
    }
}

/* What a traced attempt came to (wk_trace_outcome). */
enum class trace_outcome : int {
    delivered = WK_TRACE_DELIVERED,
    not_attempted = WK_TRACE_NOT_ATTEMPTED,
    failed = WK_TRACE_FAILED,
    requested = WK_TRACE_REQUESTED,
    unknown = WK_TRACE_UNKNOWN,
};

/* One line of the debug trace (wk_trace_event, which says what each field holds for each kind of line). */
struct trace_event {
    std::uint32_t pid = 0;
    std::optional<wk::signal> signal; /* empty: a service stop, which sends none */
    wk::method method = wk::method::none;
    trace_outcome outcome = trace_outcome::delivered;
    std::uint32_t win32_error = 0;
    std::uint32_t notes = 0;
    const char* text = ""; /* the line, without its end; valid only until the callback returns */
};

using trace_callback = std::function<void(const trace_event&)>;

namespace detail {

struct trace_state {
    std::mutex lock;
    std::shared_ptr<const trace_callback> callback;
};

/* Never destroyed: another thread may still send while the program ends. */
inline trace_state& the_trace() {
    static trace_state& state = *new trace_state;
    return state;
}

/* What the library calls. No exception leaves it: its caller is the library, in the middle of a send. */
inline void WK_CALL on_trace(const wk_trace_event* c, void* context) noexcept {
    try {
        trace_state& state = *static_cast<trace_state*>(context);
        std::shared_ptr<const trace_callback> callback;
        {
            const std::lock_guard<std::mutex> locked(state.lock);
            callback = state.callback; /* keeps it alive for this call, whatever set_trace does meanwhile */
        }
        if (callback == nullptr) {
            return; /* taken away since this line began */
        }
        trace_event e;
        e.pid = c->pid;
        if (c->signal != 0) {
            e.signal = static_cast<wk::signal>(c->signal);
        }
        e.method = static_cast<wk::method>(c->method);
        e.outcome = static_cast<trace_outcome>(c->outcome);
        e.win32_error = c->win32_error;
        e.notes = c->notes;
        e.text = c->text;
        (*callback)(e);
    } catch (...) { // NOLINT(bugprone-empty-catch): dropped, as set_trace says
    }
}

} // namespace detail

/*
 * Sets the function that gets the debug trace's lines instead of stderr (wk_set_trace, whose rules on threads and on
 * calling the library hold here too). An empty one, or nullptr, goes back to stderr. Added in 4.0.0-beta.22.
 *
 *   - An exception the function throws is caught and dropped: that line is lost, and the send goes on as without it.
 *   - The function object is kept until its last call has returned, so replacing it is safe at any time. What it only
 *     refers to (a captured reference or pointer) isn't: a send that was running already may still call the former
 *     function after set_trace returns. Let the function own what it uses (a captured shared_ptr), or keep that alive.
 *   - Its destructor may run on a thread that sends.
 *   - A line under way while the function is taken away can be lost.
 *
 * Throws std::bad_alloc, or what copying the function throws; nothing changes then.
 */
inline void set_trace(trace_callback callback) {
    std::shared_ptr<const trace_callback> next;
    if (callback) {
        next = std::make_shared<const trace_callback>(std::move(callback));
    }
    detail::trace_state& state = detail::the_trace();
    const std::lock_guard<std::mutex> locked(state.lock); /* both together, or two calls at once could mix */
    state.callback.swap(next);
    wk_set_trace(state.callback != nullptr ? detail::on_trace : nullptr, &state);
}

class descendants;
namespace detail {
template <typename Open> descendants open_descendants(Open open);
} // namespace detail

/*
 * A process's descendants as open process handles (Windows HANDLEs with
 * PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE), deepest first, from open_descendants() or
 * open_descendants_handle(). It owns them: they are closed when it is destroyed, so their PIDs can't
 * be reused while it lives. Move-only. See wk_open_descendants in windows_kill.h for which processes
 * are found, and for skipping a cmd.exe that runs a batch file when sending Ctrl+C or Ctrl+Break.
 */
class descendants {
public:
    descendants() noexcept = default;
    ~descendants() { close(); }
    descendants(const descendants&) = delete;
    descendants& operator=(const descendants&) = delete;
    descendants(descendants&& other) noexcept
        : handles_(std::exchange(other.handles_, {})), unopened_(std::exchange(other.unopened_, 0)) {}
    descendants& operator=(descendants&& other) noexcept {
        if (this != &other) {
            close();
            handles_ = std::exchange(other.handles_, {});
            unopened_ = std::exchange(other.unopened_, 0);
        }
        return *this;
    }

    [[nodiscard]] std::size_t size() const noexcept { return handles_.size(); }
    [[nodiscard]] bool empty() const noexcept { return handles_.empty(); }
    [[nodiscard]] void* operator[](std::size_t i) const noexcept { return handles_[i]; }
    [[nodiscard]] std::vector<void*>::const_iterator begin() const noexcept { return handles_.begin(); }
    [[nodiscard]] std::vector<void*>::const_iterator end() const noexcept { return handles_.end(); }
    /* Descendants found but not openable by this process (an elevated one, say); not in the list. */
    [[nodiscard]] std::uint32_t unopened() const noexcept { return unopened_; }

    /* Gives up ownership: the caller closes the returned handles (wk_close_handles or CloseHandle). */
    [[nodiscard]] std::vector<void*> release() noexcept {
        unopened_ = 0;
        return std::exchange(handles_, {});
    }

private:
    template <typename Open> friend descendants detail::open_descendants(Open open);

    void close() noexcept {
        wk_close_handles(handles_.data(), static_cast<std::uint32_t>(handles_.size()));
        handles_.clear();
    }

    std::vector<void*> handles_;
    std::uint32_t unopened_ = 0;
};

namespace detail {

/* Lists with room for most trees, and asks again with the count needed while the tree is larger. */
template <typename Open> descendants open_descendants(Open open) {
    std::vector<void*> buffer(64, nullptr);
    for (int attempt = 0;; ++attempt) {
        std::uint32_t count = 0;
        std::uint32_t unopened = 0;
        const wk_status status = open(buffer.data(), static_cast<std::uint32_t>(buffer.size()), &count, &unopened);
        if (status == WK_OK) {
            buffer.resize(count); /* only drops empty slots */
            descendants found;
            found.handles_ = std::move(buffer);
            found.unopened_ = unopened;
            return found;
        }
        if (status != WK_ERR_BUFFER_TOO_SMALL || attempt == 4) {
            wk::result r;
            r.status = static_cast<wk::status>(status);
            throw error(r);
        }
        buffer.assign(static_cast<std::size_t>(count) + 16, nullptr);
    }
}

} // namespace detail

/* The descendants of process `pid`, deepest first. Throws wk::error (no_such_process, permission, ...). */
[[nodiscard]] inline descendants open_descendants(std::uint32_t pid) {
    return detail::open_descendants(
        [pid](void** handles, std::uint32_t capacity, std::uint32_t* count, std::uint32_t* unopened) {
            return wk_open_descendants(pid, handles, capacity, count, unopened);
        });
}

/*
 * The descendants of the process a handle you hold refers to (needs PROCESS_QUERY_LIMITED_INFORMATION;
 * not closed; not INVALID_HANDLE_VALUE or GetCurrentProcess()). Throws wk::error.
 */
[[nodiscard]] inline descendants open_descendants_handle(void* process) {
    return detail::open_descendants(
        [process](void** handles, std::uint32_t capacity, std::uint32_t* count, std::uint32_t* unopened) {
            return wk_open_descendants_handle(process, handles, capacity, count, unopened);
        });
}

/* Handles from open_matching: the same owner as open_descendants', in the order found. */
using matches = descendants;

/*
 * What open_matching looks for: every field that is set must match (see wk_match in windows_kill.h). Empty strings and
 * port 0 are "any"; at least one must be set.
 */
struct match {
    std::wstring name;                    /* the program's file name, exactly, case ignored: L"node.exe" */
    std::wstring path;                    /* its full path, exactly */
    std::wstring directory;               /* a folder it is in, at any depth */
    std::wstring command_line;            /* text its command line contains, case ignored */
    std::wstring env_name;                /* a variable in its environment, case ignored (wk_match.env_name) */
    std::wstring env_value;               /* ...with exactly this value; empty: any */
    std::uint32_t port = 0;               /* a TCP port it listens on */
    bool all = false;                     /* WK_MATCH_ALL: every match; without it, several are several_matches */
    bool allow_unknown_ancestors = false; /* WK_MATCH_ALLOW_UNKNOWN_ANCESTORS */
    bool allow_critical = false; /* WK_MATCH_ALLOW_CRITICAL; send_matching takes flag::allow_critical instead */
};

namespace detail {

/* `m` as the C struct, which points into m's strings: keep m alive while it is used. */
inline wk_match to_c(const match& m) noexcept {
    const auto text = [](const std::wstring& value) {
        return value.empty() ? nullptr : value.c_str();
    };
    wk_match c{};
    c.struct_size = sizeof(c);
    c.flags = (m.all ? WK_MATCH_ALL : 0u) | (m.allow_unknown_ancestors ? WK_MATCH_ALLOW_UNKNOWN_ANCESTORS : 0u) |
              (m.allow_critical ? WK_MATCH_ALLOW_CRITICAL : 0u);
    c.port = m.port;
    c.name = text(m.name);
    c.path = text(m.path);
    c.directory = text(m.directory);
    c.command_line = text(m.command_line);
    c.env_name = text(m.env_name);
    c.env_value = text(m.env_value);
    return c;
}

} // namespace detail

/*
 * The processes that match, as held handles; none is an empty list. Never this process or its ancestors, nor a critical
 * system process without m.allow_critical: if one of them matches, it throws wk::error with status::protected_match,
 * and with status::ancestors_unknown when they can't be told (Git Bash). More than one without m.all throws
 * status::several_matches (since 4.0.0-beta.24). Throws wk::error for the other errors too.
 */
[[nodiscard]] inline matches open_matching(const match& m) {
    const wk_match c = detail::to_c(m);
    return detail::open_descendants(
        [&c](void** handles, std::uint32_t capacity, std::uint32_t* count, std::uint32_t* unopened) {
            return wk_open_matching(&c, handles, capacity, count, unopened);
        });
}

/*
 * The processes that match, each sent `sig` (wk_send_matching): one entry per match, in the order found, and unopened
 * the matches this process can't open. Throws wk::error when nothing was sent: no match (no_such_process, or permission
 * if only unopened ones), several without m.all (several_matches), and open_matching's errors. Each process's own
 * outcome is in its entry, so check them. Added in 4.0.0-beta.24.
 */
inline tree_result send_matching(const match& m, signal sig, const options& opts = {}, const wait_options& wait = {},
                                 const cancel* cancel_by = nullptr) {
    const wk_match c = detail::to_c(m);
    return detail::tree_send(sig, opts, wait, cancel_by, [&c](auto... rest) {
        return wk_send_matching(&c, rest...);
    });
}

/*
 * Process `pid`, held (wk_open_process): one handle, [0], closed when the owner is destroyed. For wait_handles,
 * send_handle and the other calls that take a handle; nothing is sent. Throws wk::error (no_such_process, permission,
 * ...). Added in 4.0.0-beta.26.
 */
[[nodiscard]] inline descendants open_process(std::uint32_t pid) {
    return detail::open_descendants([pid](void** handles, std::uint32_t, std::uint32_t* count, std::uint32_t*) {
        *count = 1;
        wk_result r = detail::empty_c_result();
        if (wk_open_process(pid, handles, &r) != WK_OK) {
            throw error(detail::from_c(r)); /* here, for its win32_error and reason */
        }
        return WK_OK;
    });
}

/*
 * Waits up to `wait_ms` for all of these processes together to exit (wk_wait_handles; not closed), and sends nothing.
 * One answer per handle, in order: 1 exited, 0 still running, -1 for a null handle. A cancel ends the wait early, with
 * the answers as they are then. For open_descendants' or open_matching's: wait_handles({d.begin(), d.end()}, 5000).
 * Throws wk::error for a handle or wait_ms it refuses (invalid_argument), and off Windows (system). Added in
 * 4.0.0-beta.26.
 */
inline std::vector<std::int32_t> wait_handles(const std::vector<void*>& handles, std::uint32_t wait_ms,
                                              const cancel* cancel_by = nullptr) {
    std::vector<std::int32_t> exited(handles.size(), -1);
    const wk_status status = wk_wait_handles(handles.data(), static_cast<std::uint32_t>(handles.size()), wait_ms,
                                             detail::to_c(cancel_by), exited.data());
    if (status != WK_OK && status != WK_ERR_CANCELLED) {
        wk::result r;
        r.status = static_cast<wk::status>(status);
        throw error(r);
    }
    return exited;
}

/* One step of escalate: a signal, then how long the processes have to exit before the next. Added in 4.0.0-beta.26. */
struct step {
    signal sig;
    std::uint32_t wait_ms;
};

/* What one step did to one process. Added in 4.0.0-beta.26. */
struct step_result : process_result {
    std::size_t step = 0; /* its index in the steps */
};

/* What escalate did. Added in 4.0.0-beta.26. */
struct escalation_result {
    /* One list per process, of the steps that were run for it, in order: the last one is its outcome (exited 1: it
       exited after that step). Never empty. */
    std::vector<std::vector<step_result>> processes;
    std::uint32_t unopened = 0; /* as in tree_result */
    bool ok = false;            /* every process has exited, and none is unopened */
};

/*
 * Several signals in turn to the same held processes, each with its wait (wk_escalate; not closed):
 *   auto p = wk::open_process(pid);
 *   wk::escalate({p[0]}, {{wk::signal::sigint, 2000}, {wk::signal::sigbreak, 3000}, {wk::signal::sigkill, 5000}},
 *                {wk::method::defaults, wk::flag::allow_terminate});
 * With `trees`, to the tree of each; tree_flags as in wait_options. Throws wk::error when nothing was sent. A send that
 * failed is in its step's result, so check them. Added in 4.0.0-beta.26.
 */
inline escalation_result escalate(const std::vector<void*>& handles, const std::vector<step>& steps,
                                  const options& opts = {}, bool trees = false, std::uint32_t tree_flags = 0,
                                  const cancel* cancel_by = nullptr) {
    std::vector<wk_step> c_steps;
    c_steps.reserve(steps.size());
    for (const step& s : steps) {
        c_steps.push_back({static_cast<wk_signal>(s.sig), s.wait_ms});
    }
    const wk_options c_opts = detail::to_c(opts);
    wk_tree_result c_tree{};
    c_tree.struct_size = static_cast<std::uint32_t>(sizeof(wk_tree_result));
    c_tree.entry_size = static_cast<std::uint32_t>(sizeof(wk_process_result));
    wk_process_result* c_entries = nullptr;
    /* Its status is in the result as well, which is read below. */
    static_cast<void>(wk_escalate(handles.data(), static_cast<std::uint32_t>(handles.size()), c_steps.data(),
                                  static_cast<std::uint32_t>(c_steps.size()), &c_opts,
                                  trees ? WK_FOR_TREE : WK_FOR_SEND, tree_flags, detail::to_c(cancel_by), &c_entries,
                                  &c_tree));
    const std::unique_ptr<wk_process_result, void (*)(wk_process_result*)> owned(c_entries, wk_free_results);
    if (c_tree.status != WK_OK) {
        wk::result r;
        r.status = static_cast<wk::status>(c_tree.status);
        r.win32_error = c_tree.win32_error;
        throw error(r);
    }
    escalation_result out;
    out.unopened = c_tree.unopened;
    out.ok = c_tree.ok != 0;
    out.processes.resize(c_tree.count);
    for (std::size_t i = 0; i < out.processes.size(); ++i) {
        for (std::size_t s = 0; s < steps.size(); ++s) {
            const wk_process_result& c = c_entries[i * steps.size() + s];
            if (c.struct_size != 0) {
                step_result r;
                static_cast<process_result&>(r) = detail::from_c(c);
                r.step = s;
                out.processes[i].push_back(r);
            }
        }
    }
    return out;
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

/* The loaded library's full version as text, pre-release label included ("4.0.0-beta.27"). */
inline const char* version_string() noexcept {
    return wk_version_string();
}

} // namespace wk

#endif /* WINDOWS_KILL_HPP */
