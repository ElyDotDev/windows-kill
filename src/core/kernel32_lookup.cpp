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

#include "../common/helper_codes.hpp"
#include "../common/close_wait.hpp"
#include "../common/routine_check.hpp"
#include "../common/function_cast.hpp"
#include "../common/unique_handle.hpp"

#if defined(_WIN32)

#  include <windows.h>

#  include <cstdint>

namespace wk::core {

namespace {

FARPROC resolve_ctrl_routine_uncached() {
    /* kernel32 forwards CtrlRoutine to kernelbase on current Windows builds; try both. */
    const char* modules[] = {"kernelbase.dll", "kernel32.dll"};
    for (const char* name : modules) {
        HMODULE dll = GetModuleHandleA(name);
        if (dll != nullptr) {
            FARPROC proc = GetProcAddress(dll, "CtrlRoutine");
            if (proc != nullptr) {
                return proc;
            }
        }
    }
    return nullptr;
}

/* Looked up once per process, on the first send. */
FARPROC resolve_ctrl_routine() {
    static const FARPROC cached = resolve_ctrl_routine_uncached();
    return cached;
}

constexpr DWORD kAccess =
    PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ;

/* Ending the process after a close needs these as well; asked for only when the flag is set. */
constexpr DWORD kEndAccess = SYNCHRONIZE | PROCESS_TERMINATE;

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

/* Same-bitness path: inject from this process using this process's CtrlRoutine address. */
Outcome inject_in_process(HANDLE process, DWORD event, std::uint32_t end_after_ms) {
    const FARPROC routine = resolve_ctrl_routine();
    if (routine == nullptr) {
        return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
    }
    return inject_at(process, wk::common::function_cast<std::uintptr_t>(routine), event, end_after_ms);
}

} // namespace

/*
 * Starts a thread at `address` (a CtrlRoutine address valid for this process's bitness) in `process`,
 * passing the Ctrl event type as the thread parameter. First checks that the target has the same
 * code at that address (check_routine_in_target); if not, nothing is started.
 */
Outcome inject_at(void* process, std::uintptr_t address, std::uint32_t event, std::uint32_t end_after_ms) {
    DWORD read_error = 0;
    switch (wk::common::check_routine_in_target(static_cast<HANDLE>(process), address, &read_error)) {
        case wk::common::RoutineCheck::Same:
            break;
        case wk::common::RoutineCheck::Different:
            return {Attempt::NotAttempted, 0, WK_REASON_ROUTINE_MISMATCH};
        case wk::common::RoutineCheck::Unreadable:
            return {Attempt::Failed, read_error};
    }

    const auto start = wk::common::function_cast<LPTHREAD_START_ROUTINE>(address);
    const wk::common::UniqueHandle thread{CreateRemoteThread(static_cast<HANDLE>(process), nullptr, 0, start,
                                                             reinterpret_cast<LPVOID>(static_cast<uintptr_t>(event)), 0,
                                                             nullptr)};
    if (!thread) {
        return {Attempt::Failed, GetLastError()};
    }

    /*
     * The thread is running in the target, so the signal may already be in progress.
     * Don't fall back from here (it could send twice); the result is Delivered.
     */
    Outcome delivered{Attempt::Delivered, 0};
    if (end_after_ms != 0) {
        /* The event is delivered either way; a failure to end the process is reported in win32_error. */
        delivered.win32_error =
            wk::common::wait_for_close_handler_then_end(static_cast<HANDLE>(process), thread.get(), end_after_ms);
        if (delivered.win32_error != 0) {
            delivered.notes = WK_NOTE_PROCESS_NOT_ENDED;
        }
    }
    return delivered;
}

namespace {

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

} // namespace

Outcome kernel32_lookup(const Request& request) {
    if (!is_ctrl_signal(request.sig) && request.sig != WK_SIGCLOSE && request.sig != WK_SIGSHUTDOWN) {
        return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
    }
    if (request.process != nullptr && is_gui_program(request.process)) {
        return {Attempt::NotAttempted, 0, WK_REASON_GUI_PROGRAM}; /* no console handler: it would end at once */
    }

    /* CtrlRoutine takes the event type as its parameter. */
    const DWORD event = ctrl_event_for(request.sig);
    const std::uint32_t end_after_ms = close_end_ms(request);

    /* request.process: the call holds a handle on the target from before any method runs (api.cpp). */
    const TargetRoute route = route_to_target(request.process);

    /*
     * The address is valid only when both run the same machine code. The one cross case supported,
     * a 32-bit target of a 64-bit caller, goes through the 32-bit helper (see route_to_target).
     */
    switch (route) {
        case TargetRoute::ViaX86Helper:
            return inject_via_helper(request, HelperProgram::X86);
        case TargetRoute::Unsupported:
            return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
        case TargetRoute::SameMachine:
            break;
    }

    if (resolve_ctrl_routine() == nullptr) {
        /* Not exported on this Windows build: the native helper finds CtrlRoutine and injects. */
        return inject_via_helper(request, HelperProgram::Native);
    }

    std::uint32_t error = 0;
    const wk::common::UniqueHandle process{static_cast<HANDLE>(
        open_for(request.pid, request.process, kAccess | (end_after_ms != 0 ? kEndAccess : 0), error))};
    if (!process) {
        return {Attempt::Failed, error};
    }
    return inject_in_process(process.get(), event, end_after_ms);
}

} // namespace wk::core

#else

namespace wk::core {

Outcome kernel32_lookup(const Request&) {
    return {Attempt::NotAttempted, 0};
}

} // namespace wk::core

#endif
