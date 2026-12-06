#ifndef WK_COMMON_CLOSE_WAIT_HPP
#define WK_COMMON_CLOSE_WAIT_HPP

#if defined(_WIN32)

#include <windows.h>

#include "helper_codes.hpp"

namespace wk::common {

/* How long to let a process that is already exiting finish before calling it a failure. */
constexpr DWORD kExitingGraceMs = 2000;

/*
 * After a CTRL_CLOSE_EVENT thread was started in `process`: wait for the handler (the thread) for
 * up to `wait_ms`, then end the process if it is still running, as Windows does on a real console
 * close. `process` needs SYNCHRONIZE and PROCESS_TERMINATE. Returns 0, or the Win32 error
 * of TerminateProcess.
 *
 * A process may be exiting on its own at that moment: CtrlRoutine calls ExitProcess when no handler
 * keeps it, and a handler may exit itself. While it exits, its process object is not yet signaled
 * and TerminateProcess fails with access denied. So that case is given time to finish instead of
 * being reported as a failure.
 */
inline DWORD wait_for_close_handler_then_end(HANDLE process, HANDLE thread, DWORD wait_ms) {
    const DWORD thread_wait = WaitForSingleObject(thread, wait_ms);
    if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) {
        return 0; /* already gone: no handler, a handler that returned FALSE, or it exited itself */
    }
    DWORD thread_exit = 0;
    if (thread_wait == WAIT_OBJECT_0 && GetExitCodeThread(thread, &thread_exit) &&
        thread_exit == kStatusControlCExit) {
        /* The thread was ended by CtrlRoutine's own ExitProcess: the process is on its way out. */
        if (WaitForSingleObject(process, kExitingGraceMs) == WAIT_OBJECT_0) {
            return 0;
        }
    }
    if (!TerminateProcess(process, kStatusControlCExit)) {
        const DWORD error = GetLastError();
        /* It may be exiting on its own (TerminateProcess then fails); give it time to finish. */
        return WaitForSingleObject(process, kExitingGraceMs) == WAIT_OBJECT_0 ? 0 : error;
    }
    return 0;
}

} // namespace wk::common

#endif // _WIN32

#endif
