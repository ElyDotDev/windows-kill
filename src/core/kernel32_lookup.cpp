/*
 * KERNEL32_LOOKUP delivery method (Windows only).
 *
 * Starts a thread at kernelbase!CtrlRoutine in the target, passing the Ctrl event type as its
 * parameter. CtrlRoutine's address is only valid for the target's bitness, so:
 *   - same bitness as the caller: resolve CtrlRoutine here and inject directly. Where Windows
 *     doesn't export CtrlRoutine, the native helper finds it (the start address of the thread that
 *     runs a Ctrl event on the helper's own console) and injects;
 *   - 64-bit caller, 32-bit (WOW64) target: launch the 32-bit helper, which resolves CtrlRoutine
 *     in its own process and injects;
 *   - anything else (e.g. 32-bit caller, 64-bit target): not attempted. Only the 32-bit helper is
 *     shipped for another machine type, and only with the 64-bit library.
 *
 * Only the target process is signaled; other processes on the same console are not affected.
 *
 * WK_SIGCLOSE passes CTRL_CLOSE_EVENT, so the target's handlers run as for a console close. Windows
 * does not end the process after a handler returns TRUE here (it does on a real console close), so
 * with wk_options.close_end_ms set the handler gets that long and the process is then ended if it
 * is still running. Measured the same on Windows 10, 11 and Server 2016 to 2025, on
 * classic and pseudo (ConPTY) consoles. WK_SIGSHUTDOWN passes CTRL_SHUTDOWN_EVENT, nothing more.
 */
#include "strategies.hpp"

#include "helper_outcome.hpp"
#include "process_util.hpp"

#include "../common/ctrl_thread.hpp"
#include "../common/helper_codes.hpp"
#include "../common/unique_handle.hpp"

#if defined(_WIN32)

#  include <windows.h>

#  include <cstdint>

namespace wk::core {

namespace {

/* Looked up once per process, on the first send; 0 where Windows doesn't export it. */
std::uintptr_t resolve_ctrl_routine() {
    static const std::uintptr_t cached = wk::common::exported_ctrl_routine();
    return cached;
}

/* The CtrlRoutine parameter for a signal: CTRL_C_EVENT 0, CTRL_BREAK_EVENT 1, CTRL_CLOSE_EVENT 2,
 * CTRL_SHUTDOWN_EVENT 6. */
DWORD ctrl_event_for(wk_signal sig) {
    switch (sig) {
        case WK_SIGBREAK:
            return CTRL_BREAK_EVENT;
        case WK_SIGCLOSE:
            return CTRL_CLOSE_EVENT;
        case WK_SIGSHUTDOWN:
            return CTRL_SHUTDOWN_EVENT;
        default:
            return CTRL_C_EVENT;
    }
}

/* How long to wait for the close handler before ending the process; 0 = don't end it. */
std::uint32_t close_end_ms(const Request& request) {
    return request.sig == WK_SIGCLOSE ? request.close_end_ms : 0;
}

/* Same-bitness path: a thread at this process's CtrlRoutine address, which check() has compared with the target's. */
Outcome inject_in_process(HANDLE process, DWORD event, std::uint32_t end_after_ms) {
    DWORD error = 0;
    if (!wk::common::start_ctrl_thread(process, resolve_ctrl_routine(), event, end_after_ms, error)) {
        return {Attempt::Failed, error};
    }
    /* Delivered either way; a failure to end the process after a close is reported in win32_error. */
    Outcome delivered{Attempt::Delivered, error};
    if (error != 0) {
        delivered.notes = WK_NOTE_PROCESS_NOT_ENDED;
    }
    return delivered;
}

/* The helper's <ctrl_event> code for a request (see helper_codes.hpp). */
unsigned helper_event_for(const Request& request) {
    switch (request.sig) {
        case WK_SIGBREAK:
            return wk::common::kHelperEventBreak;
        case WK_SIGSHUTDOWN:
            return wk::common::kHelperEventShutdown;
        case WK_SIGCLOSE:
            return close_end_ms(request) != 0 ? wk::common::kHelperEventCloseAndEnd : wk::common::kHelperEventClose;
        default:
            return wk::common::kHelperEventCtrlC;
    }
}

/*
 * Helper path: `helper` (of the target's bitness) does the injection, so the address matches the
 * target. Used for a 32-bit target of a 64-bit caller, and where this process can't find
 * CtrlRoutine because it isn't exported (the helper then finds it another way).
 */
Outcome inject_via_helper(const Request& request, HelperProgram helper) {
    const std::uint32_t end_ms = close_end_ms(request);
    const unsigned helper_event = helper_event_for(request);
    std::wstring args = L"kernel32 " + std::to_wstring(request.pid) + L" " + std::to_wstring(helper_event) + L" " +
                        std::to_wstring(GetCurrentProcessId());
    if (end_ms != 0) {
        args += L" " + std::to_wstring(end_ms);
    }

    /* The helper waits for the close handler itself, so allow that much longer. */
    return helper_run_outcome(run_helper(helper, args, end_ms));
}

/* How check() found the thread can be started: through a helper, or from here with `process`. */
struct Injection {
    bool via_helper = false;
    HelperProgram helper = HelperProgram::Native;
    wk::common::UniqueHandle process;
};

/* What comes before the thread is started, for a send and an explanation. Delivered: nothing is in the way. */
Outcome check(const Request& request, Injection& how) {
    if (!is_ctrl_signal(request.sig) && request.sig != WK_SIGCLOSE && request.sig != WK_SIGSHUTDOWN) {
        return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
    }

    /* request.process: the call holds a handle on the target from before any method runs (api.cpp). */
    const TargetRoute route = route_to_target(request.process);

    /*
     * The address is valid only when both run the same machine code. The one cross case supported,
     * a 32-bit target of a 64-bit caller, goes through the 32-bit helper (see route_to_target).
     */
    switch (route) {
        case TargetRoute::ViaX86Helper:
            how.via_helper = true;
            how.helper = HelperProgram::X86;
            return {Attempt::Delivered, 0};
        case TargetRoute::Unsupported:
            return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
        case TargetRoute::SameMachine:
            break;
    }

    const std::uintptr_t routine = resolve_ctrl_routine();
    if (routine == 0) {
        /* Not exported on this Windows build: the native helper finds CtrlRoutine and injects. */
        how.via_helper = true;
        how.helper = HelperProgram::Native;
        return {Attempt::Delivered, 0};
    }

    std::uint32_t open_error = 0;
    how.process.reset(static_cast<HANDLE>(
        open_for(request.pid, request.process, wk::common::ctrl_thread_access(close_end_ms(request)), open_error)));
    if (!how.process) {
        return {Attempt::Failed, open_error};
    }
    /* A thread at an address where the target has other code would crash it. */
    DWORD error = 0;
    switch (wk::common::check_routine_in_target(how.process.get(), routine, &error)) {
        case wk::common::RoutineCheck::Different:
            return {Attempt::NotAttempted, 0, WK_REASON_ROUTINE_MISMATCH};
        case wk::common::RoutineCheck::Unreadable:
            return {Attempt::Failed, error};
        case wk::common::RoutineCheck::Same:
            break;
    }
    return {Attempt::Delivered, 0};
}

} // namespace

Outcome kernel32_lookup_check(const Request& request) {
    Injection how;
    Outcome checked = check(request, how);
    if (checked.attempt == Attempt::Delivered && how.via_helper) {
        /* The helper makes the checks past here. Two show without starting it: its file, and the access it asks for,
           by PID and with this process's rights, which it inherits. The third, whether the target has the routine at
           the helper's address, doesn't. */
        checked = helper_present(how.helper);
        if (checked.attempt == Attempt::Delivered) {
            std::uint32_t error = 0;
            how.process.reset(static_cast<HANDLE>(
                open_for(request.pid, nullptr, wk::common::ctrl_thread_access(close_end_ms(request)), error)));
            if (!how.process) {
                return {Attempt::Failed, error};
            }
            checked.unsure = true;
        }
    }
    return checked;
}

Outcome kernel32_lookup(const Request& request) {
    Injection how;
    if (const Outcome checked = check(request, how); checked.attempt != Attempt::Delivered) {
        return checked;
    }
    if (how.via_helper) {
        return inject_via_helper(request, how.helper);
    }
    /* CtrlRoutine takes the event type as its parameter. */
    return inject_in_process(how.process.get(), ctrl_event_for(request.sig), close_end_ms(request));
}

} // namespace wk::core

#else

namespace wk::core {

Outcome kernel32_lookup_check(const Request&) {
    return {Attempt::NotAttempted, 0};
}
Outcome kernel32_lookup(const Request&) {
    return {Attempt::NotAttempted, 0};
}

} // namespace wk::core

#endif
