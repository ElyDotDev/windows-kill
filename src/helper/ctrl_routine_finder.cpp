#include "ctrl_routine_finder.hpp"

#include "../common/function_cast.hpp"

#include <atomic>
#include <cstring>
#include <exception>
#include <vector>

namespace wk::helper {

namespace {

/* NtQueryInformationThread and its ThreadQuerySetWin32StartAddress class, from ntdll. */
using NtQueryInformationThreadFn = LONG(WINAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
constexpr int kThreadQuerySetWin32StartAddress = 9;

HANDLE g_found = nullptr;
std::atomic<std::uintptr_t> g_address{0};

NtQueryInformationThreadFn load_query_thread() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        return nullptr;
    }
    return wk::common::function_cast<NtQueryInformationThreadFn>(GetProcAddress(ntdll, "NtQueryInformationThread"));
}

/* The start address of the current thread, or 0. */
std::uintptr_t current_thread_start() {
    const NtQueryInformationThreadFn query = load_query_thread();
    if (query == nullptr) {
        return 0;
    }
    PVOID start = nullptr;
    if (query(GetCurrentThread(), kThreadQuerySetWin32StartAddress, static_cast<PVOID>(&start), sizeof(start),
              nullptr) != 0) {
        return 0;
    }
    return reinterpret_cast<std::uintptr_t>(start);
}

/*
 * Whether `address` lies in kernelbase.dll or kernel32.dll, where CtrlRoutine lives. Guards
 * against a Windows build that starts the handler thread somewhere else: injecting such an address
 * into the target could run anything.
 */
bool in_ctrl_routine_module(std::uintptr_t address) {
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &owner)) {
        return false;
    }
    return owner == GetModuleHandleW(L"kernelbase.dll") || owner == GetModuleHandleW(L"kernel32.dll");
}

/* Runs on the thread Windows starts at CtrlRoutine for the event raised below. */
BOOL WINAPI on_ctrl(DWORD ctrl_type) {
    if (ctrl_type != CTRL_BREAK_EVENT) {
        return TRUE; /* not ours; still swallowed so the helper survives */
    }
    const std::uintptr_t start = current_thread_start();
    g_address.store(start != 0 && in_ctrl_routine_module(start) ? start : 0);
    SetEvent(g_found);
    return TRUE;
}

/*
 * Number of processes on this console, or 0 with `error` set (never 0). The error is read before the
 * list is freed: a heap call may change the thread's last error.
 */
DWORD console_process_count(DWORD& error) {
    try { /* out of memory is an error like any other: no exception leaves the helper (Coverity 1693195) */
        std::vector<DWORD> list(8);
        for (;;) {
            const DWORD count = GetConsoleProcessList(list.data(), static_cast<DWORD>(list.size()));
            if (count == 0) {
                error = GetLastError();
                if (error == 0) {
                    error = ERROR_GEN_FAILURE;
                }
                return 0;
            }
            if (count <= list.size()) {
                return count;
            }
            list.resize(count);
        }
    } catch (const std::exception&) { /* bad_alloc (bad_array_new_length too), or length_error */
        error = ERROR_NOT_ENOUGH_MEMORY;
        return 0;
    }
}

} // namespace

DWORD find_ctrl_routine(std::uintptr_t& address, DWORD shared_console_code) {
    address = 0;
    /*
     * The library starts the helper with CREATE_NO_WINDOW, which gives it a console of its own, and
     * CREATE_NEW_PROCESS_GROUP, so the event below goes to the helper's group alone: a process that
     * attaches to this console after the check isn't in it. Raise the event only if the console is
     * the helper's alone: on a shared console, the other processes would get it too.
     */
    DWORD count_error = 0;
    const DWORD on_console = console_process_count(count_error);
    if (on_console == 0) {
        return count_error;
    }
    if (on_console != 1) {
        return shared_console_code;
    }

    g_found = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_found == nullptr) {
        return GetLastError();
    }
    if (!SetConsoleCtrlHandler(on_ctrl, TRUE)) {
        const DWORD error = GetLastError();
        CloseHandle(g_found);
        g_found = nullptr;
        return error;
    }
    /* Ctrl+Break, not Ctrl+C: a Ctrl+C ignore flag inherited from the caller would block Ctrl+C. */
    if (!GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, GetCurrentProcessId())) {
        const DWORD error = GetLastError();
        /* No event was raised, so no handler is running: remove it before closing what it uses. */
        SetConsoleCtrlHandler(on_ctrl, FALSE);
        CloseHandle(g_found);
        g_found = nullptr;
        return error;
    }
    const DWORD wait = WaitForSingleObject(g_found, 5000);
    if (wait != WAIT_OBJECT_0) {
        /*
         * The handler stays installed and the event open: a handler still running after the timeout
         * must not find them gone. The helper exits right after this.
         */
        return ERROR_TIMEOUT;
    }
    /*
     * The handler stays installed and the event open (closed when the helper exits; this runs once
     * per helper): a later Ctrl+Break, while the helper waits up to close_end_ms for the target, is
     * swallowed instead of ending a helper that has already sent.
     */
    address = g_address.load();
    return address != 0 ? 0 : ERROR_PROC_NOT_FOUND;
}

} // namespace wk::helper
