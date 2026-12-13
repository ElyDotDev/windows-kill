#ifndef WK_COMMON_ROUTINE_CHECK_HPP
#define WK_COMMON_ROUTINE_CHECK_HPP

#if defined(_WIN32)

#  include <windows.h>

#  include <cstddef>
#  include <cstdint>
#  include <cstring>

namespace wk::common {

/* How many bytes of the routine are compared. */
constexpr std::size_t kRoutineCheckBytes = 32;

/* Result of comparing the routine in this process with the same address in the target. */
enum class RoutineCheck {
    Same,      /* the target has the same code there: safe to start a thread at it */
    Different, /* other code, or nothing mapped there: the target loads kernelbase.dll elsewhere */
    Unreadable /* ReadProcessMemory failed for another reason; *error has the Win32 error */
};

/*
 * The CtrlRoutine address comes from this process. The target uses it only if it loaded the same
 * kernelbase.dll at the same address, which a matching machine type makes likely but doesn't
 * guarantee (a process-isolated container, for example, has its own system DLLs). A thread started
 * at the wrong address would crash the target while the send reports success, so the first bytes
 * of the routine are read from the target and compared with this process's. `process` needs
 * PROCESS_VM_READ.
 */
inline RoutineCheck check_routine_in_target(HANDLE process, std::uintptr_t address, DWORD* error) {
    *error = 0;
    unsigned char local[kRoutineCheckBytes];
    std::memcpy(local, reinterpret_cast<const void*>(address), sizeof(local));

    unsigned char remote[kRoutineCheckBytes] = {0};
    SIZE_T read = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), remote, sizeof(remote), &read)) {
        const DWORD last = GetLastError();
        /* Nothing (or only part of a page) mapped there in the target: not the same module. */
        if (last == ERROR_PARTIAL_COPY || last == ERROR_NOACCESS) {
            return RoutineCheck::Different;
        }
        *error = last;
        return RoutineCheck::Unreadable;
    }
    if (read != sizeof(remote)) {
        return RoutineCheck::Different;
    }
    return std::memcmp(local, remote, sizeof(local)) == 0 ? RoutineCheck::Same : RoutineCheck::Different;
}

} // namespace wk::common

#endif

#endif
