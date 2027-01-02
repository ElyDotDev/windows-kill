#include "dispatch.hpp"

#include <array>
#include <cstdio>
#include <vector>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <mutex>
#endif

#include "process_util.hpp"
#include "strategies.hpp"

#include "../common/helper_codes.hpp"

namespace wk::core {

namespace {

constexpr std::uint32_t kQueryAndRead = 0x1000 | 0x0010; /* PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ */

constexpr std::array<Strategy, 4> kStrategies{{
    {WK_METHOD_KERNEL32_LOOKUP, "kernel32-lookup", kernel32_lookup, kernel32_lookup_check},
    {WK_METHOD_HELPER_ATTACH, "helper-attach", helper_attach, helper_attach_check},
    {WK_METHOD_WINDOW_CLOSE, "window-close", window_close, window_close_check},
    {WK_METHOD_TERMINATE, "terminate", terminate, terminate_check},
}};

/* The event's numbers are the ones the text has after attempt=. */
static_assert(static_cast<int>(Attempt::Delivered) == WK_TRACE_DELIVERED &&
              static_cast<int>(Attempt::NotAttempted) == WK_TRACE_NOT_ATTEMPTED &&
              static_cast<int>(Attempt::Failed) == WK_TRACE_FAILED &&
              static_cast<int>(Attempt::Requested) == WK_TRACE_REQUESTED &&
              static_cast<int>(Attempt::Unknown) == WK_TRACE_UNKNOWN);

void trace_attempt(const Request& request, const Strategy& strategy, const Outcome& outcome) {
    if ((request.flags & WK_FLAG_DEBUG_TRACE) == 0) {
        return;
    }
    char text[kTraceText];
    std::snprintf(text, sizeof(text), "[windows-kill] method=%s attempt=%d win32_error=%lu notes=0x%lx", strategy.name,
                  static_cast<int>(outcome.attempt), static_cast<unsigned long>(outcome.win32_error),
                  static_cast<unsigned long>(outcome.notes));
    trace({0, request.pid, request.sig, strategy.method, static_cast<wk_trace_outcome>(outcome.attempt),
           outcome.win32_error, outcome.notes, text});
}

/* wk_set_trace's function and its context, read and written together under the lock. */
struct TraceTarget {
    wk_trace_fn fn = nullptr;
    void* context = nullptr;
};
TraceTarget g_trace;
#if defined(_WIN32)
SRWLOCK g_trace_lock = SRWLOCK_INIT;
#else
std::mutex g_trace_lock;
#endif

/* Puts `next` in place of the trace's target, or with nullptr only reads it. */
TraceTarget trace_target(const TraceTarget* next) {
#if defined(_WIN32)
    AcquireSRWLockExclusive(&g_trace_lock);
#else
    const std::lock_guard<std::mutex> lock(g_trace_lock);
#endif
    const TraceTarget target = g_trace;
    if (next != nullptr) {
        g_trace = *next;
    }
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&g_trace_lock);
#endif
    return target;
}

/*
 * What is settled before any method runs: the methods in the request, and with WK_FLAG_BREAK_IF_CTRL_C_IGNORED the
 * signal. Returns the notes on Ctrl+C, read before anything is sent.
 */
std::uint32_t prepare(Request& request, std::uint32_t methods) {
    /* A method that reuses another's mechanism checks this list, so a narrowed list holds. */
    request.methods = methods;
    if (request.sig != WK_SIGINT || !target_ignores_ctrl_c(request).value_or(false)) {
        return 0;
    }
    if ((request.flags & WK_FLAG_BREAK_IF_CTRL_C_IGNORED) == 0) {
        return WK_NOTE_CTRL_C_IGNORED;
    }
    request.sig = WK_SIGBREAK; /* Ctrl+C would do nothing; the caller asked for Ctrl+Break then */
    /*
     * Only to the target: others on its console didn't ignore the Ctrl+C they would have got. Only
     * KERNEL32_LOOKUP addresses the target alone; the helper's Ctrl+Break can reach the whole console (a
     * target that doesn't lead a group), so a process joining between its check and its send would get it.
     */
    request.flags &= ~WK_FLAG_ALLOW_CONSOLE_WIDE;
    request.methods &= WK_METHOD_KERNEL32_LOOKUP;
    return WK_NOTE_CTRL_C_IGNORED | WK_NOTE_SENT_BREAK;
}

} // namespace

void trace(wk_trace_event event) noexcept {
    /* Not sizeof: a 4-byte field after the pointer would leave padding, and the next one would then not change it. */
    event.struct_size = offsetof(wk_trace_event, text) + sizeof(event.text);
    const TraceTarget target = trace_target(nullptr);
    if (target.fn != nullptr) {
        target.fn(&event, target.context);
    } else {
        std::fprintf(stderr, "%s\n", event.text);
        /* Each line now: MinGW's printf on msvcrt.dll gives a redirected stderr a 4 KB buffer, written at exit. */
        std::fflush(stderr);
    }
}

void set_trace(wk_trace_fn fn, void* context) noexcept {
    const TraceTarget next{fn, context};
    trace_target(&next);
}

std::optional<bool> target_ignores_ctrl_c(const Request& request) {
    if (request.process == nullptr) {
        return std::nullopt;
    }
    std::uint32_t error = 0;
    void* readable = open_for(request.pid, request.process, kQueryAndRead, error);
    if (readable == nullptr) {
        return std::nullopt;
    }
    const std::optional<bool> ignored = ignores_ctrl_c(readable);
    close_target(readable);
    return ignored;
}

std::uint32_t enabled_methods(std::uint32_t methods, std::uint32_t flags, wk_signal sig) {
    if ((methods & WK_METHOD_DEFAULT) == 0) {
        return methods; /* narrowed by the caller: used as given */
    }
    std::uint32_t enabled = (methods & ~WK_METHOD_DEFAULT) | kDefaultMethods;
    if ((flags & WK_FLAG_ALLOW_TERMINATE) != 0 || sig == WK_SIGKILL) {
        enabled |= WK_METHOD_TERMINATE;
    }
    return enabled;
}

const Strategy* strategies(std::size_t& count) {
    count = kStrategies.size();
    return kStrategies.data();
}

int reason_rank(wk_reason reason) {
    switch (reason) {
        case WK_REASON_FLAG_REQUIRED:
            return 6;
        case WK_REASON_HELPER_MISSING:
            return 5;
        case WK_REASON_HELPER_MISMATCH:
            return 5;
        case WK_REASON_ROUTINE_MISMATCH:
            return 5;
        case WK_REASON_SHARED_CONSOLE:
            return 4;
        case WK_REASON_OTHERS_ON_CONSOLE:
            return 4;
        case WK_REASON_NO_WINDOW:
            return 3;
        case WK_REASON_OTHER_SESSION:
            return 3;
        case WK_REASON_NOT_SUPPORTED:
            return 1;
        default:
            return 0;
    }
}

wk_result dispatch_send(const Request& request, std::uint32_t methods) {
    std::size_t count = 0;
    const Strategy* table = strategies(count);
    return dispatch_send_with(request, methods, table, count);
}

namespace {

/*
 * Walks the enabled strategies in order, for a prepared request. `attempt` gives the outcome of the strategy with that
 * index: of its send, or for an explanation of its check.
 */
template <typename Attempted>
wk_result walk(const Request& request, std::uint32_t ctrl_c_note, const Strategy* table, std::size_t count,
               Attempted attempt) {
    wk_result result{};
    result.status = WK_ERR_METHOD_UNAVAILABLE;
    result.reason = WK_REASON_NOT_SUPPORTED;
    wk_reason best = WK_REASON_NONE;
    bool saw_no_console = false;
    bool helper_error = false; /* result.win32_error is a helper's launch error, not the target's */

    for (std::size_t i = 0; i < count; ++i) {
        const Strategy& strategy = table[i];
        if ((request.methods & static_cast<std::uint32_t>(strategy.method)) == 0) {
            continue;
        }

        /* The console methods: a GUI program with a console of its own gets the helper's event too. Asked before the
           send, which can end the target: the image of a process that has exited can't be read. */
        const bool to_gui_program =
            (strategy.method == WK_METHOD_KERNEL32_LOOKUP || strategy.method == WK_METHOD_HELPER_ATTACH) &&
            request.process != nullptr && is_gui_program(request.process);
        const Outcome outcome = attempt(i);

        if (outcome.attempt == Attempt::Unknown) {
            /* The helper's outcome is unknown. It may already have sent the signal, so no other method runs. */
            result.status = WK_ERR_SYSTEM;
            result.method_used = static_cast<std::uint32_t>(strategy.method);
            result.win32_error = outcome.win32_error != 0 ? outcome.win32_error : wk::common::kWinErrorTimeout;
            result.reason = WK_REASON_NONE;
            return result;
        }
        if (outcome.attempt == Attempt::Delivered || outcome.attempt == Attempt::Requested) {
            result.status = outcome.attempt == Attempt::Requested ? WK_REQUESTED : WK_OK;
            result.method_used = static_cast<std::uint32_t>(strategy.method);
            /* The delivering method's own error (normally 0), not one left by an earlier failed method. */
            result.win32_error = outcome.win32_error;
            result.reason = WK_REASON_NONE;
            result.notes = outcome.notes | ctrl_c_note;
            if (to_gui_program) {
                result.notes |= WK_NOTE_GUI_PROGRAM;
            }
            return result;
        }
        if (reason_rank(outcome.reason) > reason_rank(best)) {
            best = outcome.reason;
        }
        /* A target that refused access stays the answer: a later helper's launch error doesn't hide it. */
        const bool target_denied = result.win32_error == wk::common::kWinErrorAccessDenied && !helper_error;
        if (outcome.win32_error != 0 && !target_denied) {
            result.win32_error = outcome.win32_error;
            helper_error = outcome.reason == WK_REASON_HELPER_MISSING;
        }
        if (outcome.not_attached) {
            saw_no_console = true;
        }
    }

    /* Nothing succeeded. Say why, as far as the attempts can tell. */
    if (request.process != nullptr && target_exited(request.process)) { /* api.cpp always holds one on Windows */
        result.status = WK_ERR_NO_SUCH_PROCESS;
    } else if (result.win32_error == wk::common::kWinErrorAccessDenied && !helper_error) {
        result.status = WK_ERR_PERMISSION;
    } else if (saw_no_console) {
        result.status = WK_ERR_NOT_ATTACHED;
    }
    if (result.status == WK_ERR_METHOD_UNAVAILABLE) {
        result.reason = best == WK_REASON_NONE ? WK_REASON_NOT_SUPPORTED : best;
    } else {
        result.reason = WK_REASON_NONE;
    }
    /* Why Ctrl+Break was tried (WK_FLAG_BREAK_IF_CTRL_C_IGNORED), though it couldn't be sent. */
    result.notes = ctrl_c_note & WK_NOTE_CTRL_C_IGNORED;
    return result;
}

/* The answer for a critical process without WK_FLAG_ALLOW_CRITICAL, whatever the signal: most end one with no handler.
 */
std::optional<wk_result> critical_refusal(const Request& request) {
    wk_result result{};
    if ((request.flags & WK_FLAG_ALLOW_CRITICAL) != 0 || !refused_as_critical(request.process, result.win32_error)) {
        return std::nullopt;
    }
    result.status = WK_ERR_PROTECTED_MATCH;
    return result;
}

/* Where an explanation has a method's check. */
wk_method_check& check_of(wk_explanation& explanation, wk_method method) {
    switch (method) {
        case WK_METHOD_KERNEL32_LOOKUP:
            return explanation.kernel32;
        case WK_METHOD_HELPER_ATTACH:
            return explanation.helper;
        case WK_METHOD_WINDOW_CLOSE:
            return explanation.window;
        default:
            return explanation.terminate;
    }
}

wk_method_check to_check(const Outcome& outcome) {
    if (outcome.attempt == Attempt::Delivered || outcome.attempt == Attempt::Requested) {
        return {outcome.unsure ? WK_CHECK_UNSURE : WK_CHECK_PASSED, WK_REASON_NONE, 0};
    }
    return {WK_CHECK_REFUSED, outcome.reason, outcome.win32_error};
}

} // namespace

wk_result dispatch_send_with(const Request& caller_request, std::uint32_t methods, const Strategy* table,
                             std::size_t count) {
    if (const std::optional<wk_result> refused = critical_refusal(caller_request)) {
        return *refused;
    }
    Request request = caller_request;
    const std::uint32_t ctrl_c_note = prepare(request, methods);
    return walk(request, ctrl_c_note, table, count, [&](std::size_t i) {
        const Outcome outcome = table[i].run(request);
        trace_attempt(request, table[i], outcome);
        return outcome;
    });
}

void dispatch_explain(const Request& request, std::uint32_t methods, wk_explanation& explanation) {
    std::size_t count = 0;
    const Strategy* table = strategies(count);
    dispatch_explain_with(request, methods, table, count, explanation);
}

void dispatch_explain_with(const Request& caller_request, std::uint32_t methods, const Strategy* table,
                           std::size_t count, wk_explanation& explanation) {
    if (const std::optional<wk_result> refused = critical_refusal(caller_request)) {
        explanation.status = refused->status;
        explanation.win32_error = refused->win32_error;
        return;
    }
    Request request = caller_request;
    const std::uint32_t ctrl_c_note = prepare(request, methods);
    /* All of them, also those after the first that would send: a send gets there if that one fails. */
    std::vector<Outcome> checks(count);
    for (std::size_t i = 0; i < count; ++i) {
        if ((request.methods & table[i].method) != 0) {
            checks[i] = table[i].check(request);
            check_of(explanation, table[i].method) = to_check(checks[i]);
        }
    }
    const wk_result would = walk(request, ctrl_c_note, table, count, [&](std::size_t i) {
        return checks[i];
    });
    explanation.status = would.status;
    explanation.method = would.method_used;
    explanation.win32_error = would.win32_error;
    explanation.reason = would.reason;
    explanation.notes = would.notes;
}

} // namespace wk::core
