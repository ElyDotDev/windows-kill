#ifndef WK_COMMON_CTRL_THREAD_HPP
#define WK_COMMON_CTRL_THREAD_HPP

/*
 * Starting a thread at CtrlRoutine in a target: shared by the library (KERNEL32_LOOKUP, same machine type) and the
 * helper (a 32-bit target, or a Windows that doesn't export CtrlRoutine), so the two can't drift.
 */

#if defined(_WIN32)

#  include <windows.h>

#  include <cstdint>

#  include "close_wait.hpp"
#  include "function_cast.hpp"
#  include "routine_check.hpp"
#  include "unique_handle.hpp"

namespace wk::common {

/* CtrlRoutine's address in this process: kernelbase.dll's export, or kernel32's on older builds; 0 if neither. */
inline std::uintptr_t exported_ctrl_routine() {
    for (const char* name : {"kernelbase.dll", "kernel32.dll"}) {
        if (const HMODULE dll = GetModuleHandleA(name)) {
            if (const FARPROC proc = GetProcAddress(dll, "CtrlRoutine")) {
                return function_cast<std::uintptr_t>(proc);
            }
        }
    }
    return 0;
}

enum class CtrlThread {
    Started, /* the thread runs in the target: the event is delivered; `error` is set if the end after a close failed */
    Mismatch, /* the target has other code at that address: nothing started */
    Failed,   /* the code couldn't be read, or the thread couldn't start (`error` says why): nothing started */
};

/*
 * Starts a thread at `address` (CtrlRoutine, valid for this process's machine type) in `process`, with the Ctrl event
 * as its parameter, after checking the target has the same code there. With `end_after_ms` (a close event), waits that
 * long for the handler, then ends the process if it still runs; `process` then needs SYNCHRONIZE and PROCESS_TERMINATE.
 */
inline CtrlThread start_ctrl_thread(HANDLE process, std::uintptr_t address, DWORD event, DWORD end_after_ms,
                                    DWORD& error) {
    error = 0;
    switch (check_routine_in_target(process, address, &error)) {
        case RoutineCheck::Same:
            break;
        case RoutineCheck::Different:
            return CtrlThread::Mismatch;
        case RoutineCheck::Unreadable:
            return CtrlThread::Failed;
    }
    const UniqueHandle thread{CreateRemoteThread(process, nullptr, 0, function_cast<LPTHREAD_START_ROUTINE>(address),
                                                 reinterpret_cast<LPVOID>(static_cast<std::uintptr_t>(event)), 0,
                                                 nullptr)};
    if (!thread) {
        error = GetLastError();
        return CtrlThread::Failed;
    }
    /* Running in the target: the signal may be under way, so no caller falls back from here (it could send twice). */
    if (end_after_ms != 0) {
        error = wait_for_close_handler_then_end(process, thread.get(), end_after_ms);
    }
    return CtrlThread::Started;
}

} // namespace wk::common

#endif // _WIN32

#endif
