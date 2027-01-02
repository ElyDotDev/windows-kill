#ifndef WK_CORE_DISPATCH_HPP
#define WK_CORE_DISPATCH_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "windows_kill.h"

namespace wk::core {

/* Outcome of one delivery attempt. Only NotAttempted and Failed allow falling back. */
enum class Attempt {
    Delivered,    /* signal was sent; stop the chain */
    NotAttempted, /* method doesn't apply here (e.g. export missing); try the next one */
    Failed,       /* method tried and failed before sending; try the next one */
    Requested,    /* request posted, but the target may still refuse it; stop the chain */
    Unknown       /* the helper's outcome is unknown (timed out, or exit code unreadable); it may have
                     delivered. Stop the chain, report WK_ERR_SYSTEM */
};

/* Ctrl+C and Ctrl+Break are the only signals delivered through console Ctrl events. */
inline bool is_ctrl_signal(wk_signal sig) {
    return sig == WK_SIGINT || sig == WK_SIGBREAK;
}

struct Request {
    std::uint32_t pid = 0;
    wk_signal sig = 0; /* a WK_SIG* value; 0 is none */
    std::uint32_t flags = 0;
    std::uint32_t close_end_ms = 0; /* wk_options.close_end_ms */
    /*
     * The handle held on the target for the whole call (a HANDLE with at least
     * PROCESS_QUERY_LIMITED_INFORMATION). On Windows wk_send and wk_send_handle always set it, since
     * nothing is sent without one; it is nullptr only off Windows and when a unit test runs a method
     * directly, and a method then opens the target by PID. Methods use it for queries and duplicate
     * it for more access (open_for), opening by PID only when that fails, which is safe while it is held.
     */
    void* process = nullptr;
    /*
     * The enabled methods (set by dispatch). A method that reuses another method's mechanism, as
     * WINDOW_CLOSE uses KERNEL32_LOOKUP's for console programs, does so only if that one is enabled.
     */
    std::uint32_t methods = 0;
    /*
     * TERMINATE, for a caller that holds a lock: set to true if the process can't be ended because it is exiting
     * already, instead of waiting for it here. nullptr: wait.
     */
    bool* exiting = nullptr;
};

struct Outcome {
    Attempt attempt = Attempt::NotAttempted; /* the safe default: lets the dispatcher fall back */
    std::uint32_t win32_error = 0;
    wk_reason reason = WK_REASON_NONE; /* set when a method is NotAttempted, to explain why */
    bool not_attached = false;         /* the console attach failed; win32_error is its error */
    std::uint32_t notes = 0;           /* WK_NOTE_* for a delivered send, copied to wk_result.notes */
    bool unsure = false;               /* a check's only: Delivered, but only the send tells whether it works */
};

using StrategyFn = Outcome (*)(const Request&);

struct Strategy {
    wk_method method;
    const char* name;
    StrategyFn run;
    StrategyFn check = nullptr; /* the checks `run` makes before it sends, alone (strategies.hpp) */
};

/*
 * This library's default set, what WK_METHOD_DEFAULT (a marker bit) expands to when a
 * call runs. Changing it in a 4.x release reaches callers built against 4.0.
 */
constexpr std::uint32_t kDefaultMethods = WK_METHOD_KERNEL32_LOOKUP | WK_METHOD_HELPER_ATTACH | WK_METHOD_WINDOW_CLOSE;

/*
 * The methods to try, from the caller's list and flags. With the default set (the WK_METHOD_DEFAULT
 * marker), the marker is replaced by kDefaultMethods, other bits add to it, and each
 * WK_FLAG_ALLOW_* also adds its method, so the flag alone is enough. WK_SIGKILL adds its one method too, which says
 * itself that the flag is missing. A list without the marker was narrowed by the caller and is used as given: a flag
 * then only permits a method already listed.
 */
std::uint32_t enabled_methods(std::uint32_t methods, std::uint32_t flags, wk_signal sig);

/* One of the six signals. */
bool valid_signal(wk_signal sig);

/*
 * Checks a caller's options (NULL allowed) and fills the methods to try (expanded, never the
 * WK_METHOD_DEFAULT marker), the flags and close_end_ms. False if the options are invalid, or not for `sig`.
 */
bool resolve_options(const wk_options* opts, wk_signal sig, std::uint32_t& methods, std::uint32_t& flags,
                     std::uint32_t& close_end_ms);
/* resolve_options, saying which rule is broken (wk_check_options' WK_OPTION_*): WK_OPTION_OK when it would be true. */
wk_option_problem options_problem(const wk_options* opts, wk_signal sig, std::uint32_t& methods, std::uint32_t& flags,
                                  std::uint32_t& close_end_ms);

/*
 * The last WK_REASON_* value. wk_reason is an integer, not an enum, so no compiler warns about a
 * switch that misses a new reason; a unit test walks 1..kLastReason instead and checks each has a
 * rank and a string. Update it when adding a reason, and tests/vectors/result-names.json, which every
 * package's tests check their names against.
 */
constexpr wk_reason kLastReason = WK_REASON_OTHER_SESSION;

/*
 * How specific a reason is: higher wins when several methods report one, so the most specific
 * reason seen is reported. 0 for WK_REASON_NONE and unknown values; every real reason ranks above 0.
 */
int reason_rank(wk_reason reason);

/* Fixed dispatch order. Methods not enabled in the caller's mask are skipped. */
const Strategy* strategies(std::size_t& count);

/*
 * Walks the enabled strategies in order and returns the result. A critical process (refused_as_critical) is
 * WK_ERR_PROTECTED_MATCH before any of them, unless the flags have WK_FLAG_ALLOW_CRITICAL.
 */
wk_result dispatch_send(const Request& request, std::uint32_t methods);

/* Same as dispatch_send, but with the strategy table given. Unit tests use it to inject strategies. */
wk_result dispatch_send_with(const Request& request, std::uint32_t methods, const Strategy* table, std::size_t count);

/*
 * What dispatch_send would do, with each method's check in place of the method: nothing is sent. Fills the result
 * fields and the methods' checks of `explanation`; the rest is the caller's. May throw std::bad_alloc.
 */
void dispatch_explain(const Request& request, std::uint32_t methods, wk_explanation& explanation);

/* Same as dispatch_explain, but with the strategy table given, for unit tests. */
void dispatch_explain_with(const Request& request, std::uint32_t methods, const Strategy* table, std::size_t count,
                           wk_explanation& explanation);

/* A buffer for a trace line's text: all of them are shorter. */
constexpr std::size_t kTraceText = 160;

/*
 * The one way out for a line of the debug trace: to wk_set_trace's callback, or stderr. The caller has looked at
 * WK_FLAG_DEBUG_TRACE, holds no lock, and fills every field but struct_size. noexcept: the callers' handlers would take
 * an exception out of the callback for a failed allocation, with nothing sent.
 */
void trace(wk_trace_event event) noexcept;

/* wk_set_trace. */
void set_trace(wk_trace_fn fn, void* context) noexcept;

/* Whether the target ignores Ctrl+C; empty if that can't be read. */
std::optional<bool> target_ignores_ctrl_c(const Request& request);

/*
 * wk_send, but for its result struct; may throw std::bad_alloc, with nothing sent. `cancelled` (may be null) is looked
 * at once the target is open, last before the send: WK_ERR_CANCELLED if it is set.
 */
wk_result send_by_pid(std::uint32_t pid, wk_signal sig, const wk_options* opts,
                      const std::atomic<bool>* cancelled = nullptr);

} // namespace wk::core

#endif
