#ifndef WK_HELPER_CTRL_ROUTINE_FINDER_HPP
#define WK_HELPER_CTRL_ROUTINE_FINDER_HPP

/*
 * Finds the start address of kernelbase!CtrlRoutine without GetProcAddress, for wk-helper's
 * kernel32 mode on Windows builds that don't export CtrlRoutine by name.
 *
 * Windows delivers a Ctrl event by starting a new thread at CtrlRoutine, which then calls the
 * handlers. So inside a handler, the current thread's start address (NtQueryInformationThread with
 * ThreadQuerySetWin32StartAddress) is CtrlRoutine itself. No symbols or export names are needed.
 *
 * The event is raised on the helper's own console, so this runs only in wk-helper, never in the
 * caller's process: the event goes to every process on the console.
 */
#include <windows.h>

#include <cstdint>

namespace wk::helper {

/*
 * Raises Ctrl+Break in this process's console and returns CtrlRoutine's start address in
 * `address`. Returns 0, or a Win32 error (ERROR_PROC_NOT_FOUND if the handler thread's start
 * address is not in kernelbase.dll or kernel32.dll). Refuses with `shared_console_code` if another
 * process is on this console, since it would be signaled too.
 */
DWORD find_ctrl_routine(std::uintptr_t& address, DWORD shared_console_code);

} // namespace wk::helper

#endif
