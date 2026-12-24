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

/*
 * The access a process must grant for the check of the routine and the thread's start; with `end_after_ms` (a close
 * event) also for ending it afterwards.
 */
constexpr DWORD ctrl_thread_access(DWORD end_after_ms) {
    return PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
           PROCESS_VM_READ | (end_after_ms != 0 ? SYNCHRONIZE | PROCESS_TERMINATE : 0);
}

/*
 * Starts a thread at `address` (CtrlRoutine, valid for this process's machine type) in `process`, with the Ctrl event
 * as its parameter. Only after check_routine_in_target said that the target has the same code there. With
 * `end_after_ms` (a close event), waits that long for the handler, then ends the process if it still runs. `process`
 * needs ctrl_thread_access(end_after_ms). False: nothing started, and `error` says why. True: the event is delivered;
 * `error` is set if the end after a close failed.
 */
inline bool start_ctrl_thread(HANDLE process, std::uintptr_t address, DWORD event, DWORD end_after_ms, DWORD& error) {
    error = 0;
    const UniqueHandle thread{CreateRemoteThread(process, nullptr, 0, function_cast<LPTHREAD_START_ROUTINE>(address),
                                                 reinterpret_cast<LPVOID>(static_cast<std::uintptr_t>(event)), 0,
                                                 nullptr)};
    if (!thread) {
        error = GetLastError();
        return false;
    }
    /* Running in the target: the signal may be under way, so no caller falls back from here (it could send twice). */
    if (end_after_ms != 0) {
        error = wait_for_close_handler_then_end(process, thread.get(), end_after_ms);
    }
    return true;
}

} // namespace wk::common

#endif // _WIN32

#endif
