/*
 * wk-helper.exe - sends a console Ctrl event to a process by attaching to its console.
 *
 * Usage: wk-helper.exe <protocol> <mode> <target_pid> <ctrl_event> <caller_pid> [close_end_ms]
 *   protocol:   the library/helper protocol version (kHelperProtocol). Any other value, or none,
 *               exits with 0xFFFF0004 (kHelperProtocolMismatch) before anything else is done.
 *   mode:       console  - attach to the target's console and generate the event, only if no
 *                          process but the target is on that console (exit 0xFFFF0005 otherwise)
 *               console-wide - the same, for every process on the target's console
 *               kernel32 - start a thread at CtrlRoutine in the target (same bitness as this helper).
 *                          CtrlRoutine comes from its export, or where it isn't exported, from a
 *                          Ctrl event raised on this helper's own console (ctrl_routine_finder.hpp)
 *   ctrl_event: 0 = CTRL_C_EVENT, 1 = CTRL_BREAK_EVENT; kernel32 mode also takes 2 = CTRL_CLOSE_EVENT
 *               and 3 = CTRL_CLOSE_EVENT, then wait up to close_end_ms for the handler and end the process,
 *               and 4 = CTRL_SHUTDOWN_EVENT
 *
 * Bad arguments exit with helper_error_code(ERROR_INVALID_PARAMETER) and send nothing: a number
 * that isn't plain decimal digits, a PID of 0, a ctrl_event the mode doesn't take, or kernel32 code 3
 * without a close_end_ms from 1 to WK_CLOSE_END_MS_MAX (the library's own limit; a larger value
 * could reach INFINITE and wait forever).
 *
 * Exit codes: only the helper's own, listed in helper_codes.hpp. Every path ends in one of them,
 * so any other code (0, 1, a crash) tells the library the helper didn't finish on its own.
 *   sent:            kHelperSent; kHelperSentOthersJoined in console mode when a process joined the
 *                    console during the send; helper_end_failure_code(err) for a close that was
 *                    sent when the process could not be ended afterwards
 *   nothing sent:    helper_error_code(err), helper_attach_failure_code(err), kHelperSharedConsole,
 *                    kHelperOthersOnConsole, kHelperRoutineMismatch, kHelperProtocolMismatch
 *
 * Runs as a separate process so the caller's own console is never attached or detached. The code
 * is in helper_main (wk_helper.hpp): wk-helper-*.exe runs it from wmain (wk_helper_main.cpp), and
 * windows-kill.exe from main when its first argument is --wk-helper, so the command-line tool can be
 * its own native helper.
 */
#include "wk_helper.hpp"

#include <windows.h>

#include "../../include/windows_kill.h" /* WK_CLOSE_END_MS_MAX only; the helper doesn't link the library */
#include "../common/helper_codes.hpp"
#include "../common/close_wait.hpp"
#include "../common/console_join.hpp"
#include "../common/function_cast.hpp"
#include "../common/routine_check.hpp"
#include "../common/unique_handle.hpp"
#include "ctrl_routine_finder.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <exception>
#include <vector>

namespace {

constexpr DWORD kSharedConsole = wk::common::kHelperSharedConsole;

DWORD usage() {
    return wk::common::helper_error_code(ERROR_INVALID_PARAMETER);
}

/* An error before anything was sent, as the helper reports it. */
DWORD error_exit(DWORD win32_error) {
    return wk::common::helper_error_code(win32_error);
}

/*
 * Parses a whole decimal argument: digits only (no sign, space or trailing text), at most `max`.
 * The library always passes valid numbers; this makes a bad hand-typed one fail instead of
 * becoming 0 (a caller PID of 0 would skip the shared-console check).
 */
bool parse_number(const wchar_t* text, unsigned long max, DWORD& out) {
    if (text[0] < L'0' || text[0] > L'9') {
        return false;
    }
    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long value = std::wcstoul(text, &end, 10);
    if (*end != L'\0' || errno == ERANGE || value > max) {
        return false;
    }
    out = static_cast<DWORD>(value);
    return true;
}

/* Returns TRUE for every control event so the helper survives its own signal. */
BOOL WINAPI swallow_ctrl(DWORD /*ctrl_type*/) {
    return TRUE;
}

/*
 * Starts a thread at `routine` (this process's CtrlRoutine, valid in a target of the same bitness)
 * in the target, with the event type as its parameter. With `end_after_ms` (a close event), waits
 * that long for the handler and ends the process if it is still running.
 */
DWORD inject_ctrl_routine(DWORD target_pid, std::uintptr_t routine, DWORD event, DWORD end_after_ms) {
    const DWORD access = PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                         PROCESS_VM_WRITE | PROCESS_VM_READ |
                         (end_after_ms != 0 ? SYNCHRONIZE | PROCESS_TERMINATE : 0);
    const wk::common::UniqueHandle process{OpenProcess(access, FALSE, target_pid)};
    if (!process) {
        return error_exit(GetLastError());
    }

    DWORD read_error = 0;
    switch (wk::common::check_routine_in_target(process.get(), routine, &read_error)) {
        case wk::common::RoutineCheck::Same:
            break;
        case wk::common::RoutineCheck::Different:
            return wk::common::kHelperRoutineMismatch;
        case wk::common::RoutineCheck::Unreadable:
            return error_exit(read_error);
    }

    const auto start = wk::common::function_cast<LPTHREAD_START_ROUTINE>(routine);
    const wk::common::UniqueHandle thread{
        CreateRemoteThread(process.get(), nullptr, 0, start,
                           reinterpret_cast<LPVOID>(static_cast<uintptr_t>(event)), 0, nullptr)};
    if (!thread) {
        return error_exit(GetLastError());
    }

    /* The event is delivered either way; a failure to end the process is still reported. */
    const DWORD end_error =
        end_after_ms != 0 ? wk::common::wait_for_close_handler_then_end(process.get(), thread.get(), end_after_ms)
                          : 0;
    return end_error == 0 ? wk::common::kHelperSent : wk::common::helper_end_failure_code(end_error);
}

/*
 * kernel32 mode: start a thread at this process's kernelbase!CtrlRoutine in the target.
 * Run by a helper of the target's bitness, so the address matches the target.
 *
 * The address comes from the CtrlRoutine export. On a Windows build that doesn't export it, the
 * helper finds it as the start address of the thread that runs a Ctrl event raised on its own
 * console (see ctrl_routine_finder.hpp); the library starts the helper with a console of its own.
 */
DWORD run_kernel32(DWORD target_pid, DWORD event, DWORD end_after_ms) {
    HMODULE dll = GetModuleHandleA("kernelbase.dll");
    FARPROC routine = dll ? GetProcAddress(dll, "CtrlRoutine") : nullptr;
    if (routine == nullptr) {
        dll = GetModuleHandleA("kernel32.dll");
        routine = dll ? GetProcAddress(dll, "CtrlRoutine") : nullptr;
    }
    std::uintptr_t address = 0;
    if (routine != nullptr) {
        address = wk::common::function_cast<std::uintptr_t>(routine);
    } else {
        const DWORD error = wk::helper::find_ctrl_routine(address, kSharedConsole);
        if (error == kSharedConsole) {
            return error;
        }
        if (error != 0) {
            return error_exit(error);
        }
    }
    if (address == 0) {
        return error_exit(ERROR_PROC_NOT_FOUND); /* never inject (or even read) address 0 */
    }
    return inject_ctrl_routine(target_pid, address, event, end_after_ms);
}

/*
 * The processes on the console this process is attached to, or false with `error` set. The buffer
 * grows to the real count, so a busy console can't hide a process.
 */
bool console_processes(std::vector<DWORD>& list, DWORD& error) {
    try { /* out of memory is an error like any other: no exception leaves the helper (Coverity 1693195) */
        list.assign(64, 0);
        for (;;) {
            const DWORD count = GetConsoleProcessList(list.data(), static_cast<DWORD>(list.size()));
            if (count == 0) {
                error = GetLastError();
                return false;
            }
            if (count <= list.size()) {
                list.resize(count);
                return true;
            }
            list.resize(count);
        }
    } catch (const std::exception&) { /* bad_alloc (bad_array_new_length too), or length_error */
        error = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

} // namespace

namespace wk::helper {

int helper_main(int argc, wchar_t* argv[]) {
    /* Checked before anything else: another version may mean anything by the other arguments. */
    DWORD protocol = 0;
    if (argc < 2 || !parse_number(argv[1], 0xFFFFul, protocol) || protocol != wk::common::kHelperProtocol) {
        return static_cast<int>(wk::common::kHelperProtocolMismatch);
    }
    /* From here on, argv is the version-1 argument list, shifted past the protocol. */
    --argc;
    ++argv;
    if (argc != 5 && argc != 6) {
        return static_cast<int>(usage());
    }

    const wchar_t* const mode = argv[1];
    DWORD target_pid = 0;
    DWORD ctrl_event = 0;
    DWORD caller_pid = 0;
    if (!parse_number(argv[2], 0xFFFFFFFFul, target_pid) || target_pid == 0 ||
        !parse_number(argv[3], 0xFFFFul, ctrl_event) ||
        !parse_number(argv[4], 0xFFFFFFFFul, caller_pid) || caller_pid == 0) {
        return static_cast<int>(usage());
    }

    /*
     * An event code this helper doesn't know means the library and helper disagree on the protocol.
     * Fail with the usage error rather than guess (a guess would send the wrong event).
     */
    const bool ctrl_c_or_break =
        ctrl_event == wk::common::kHelperEventCtrlC || ctrl_event == wk::common::kHelperEventBreak;
    const DWORD event = (ctrl_event == wk::common::kHelperEventBreak) ? CTRL_BREAK_EVENT : CTRL_C_EVENT;

    if (std::wcscmp(mode, L"kernel32") == 0) {
        if (ctrl_event == wk::common::kHelperEventClose) {
            return static_cast<int>(run_kernel32(target_pid, CTRL_CLOSE_EVENT, 0));
        }
        if (ctrl_event == wk::common::kHelperEventShutdown) {
            return static_cast<int>(run_kernel32(target_pid, CTRL_SHUTDOWN_EVENT, 0));
        }
        if (ctrl_event == wk::common::kHelperEventCloseAndEnd) {
            DWORD end_ms = 0;
            if (argc != 6 || !parse_number(argv[5], WK_CLOSE_END_MS_MAX, end_ms) || end_ms == 0) {
                return static_cast<int>(usage());
            }
            return static_cast<int>(run_kernel32(target_pid, CTRL_CLOSE_EVENT, end_ms));
        }
        if (!ctrl_c_or_break) {
            return static_cast<int>(usage());
        }
        return static_cast<int>(run_kernel32(target_pid, event, 0));
    }
    /*
     * console:      target only. Refused when any other process is on the target's console, since
     *               the event would reach it too: only the target is signaled unless the caller
     *               sets WK_FLAG_ALLOW_CONSOLE_WIDE.
     * console-wide: every process on the target's console (WK_FLAG_ALLOW_CONSOLE_WIDE).
     */
    const bool console_wide = std::wcscmp(mode, L"console-wide") == 0;
    if ((std::wcscmp(mode, L"console") != 0 && !console_wide) || !ctrl_c_or_break) {
        return static_cast<int>(usage());
    }

    /* A new helper may have inherited a console; drop it before attaching. */
    FreeConsole();

    if (!AttachConsole(target_pid)) {
        return static_cast<int>(wk::common::helper_attach_failure_code(GetLastError()));
    }

    /*
     * Ignore Ctrl events in this helper, at once: from AttachConsole on, any event on that console
     * (another helper's, a keypress) reaches it, and the default handler would end it with an exit
     * code the library must read as "may have sent". It can't be installed earlier: measured on
     * Windows 11, a handler installed before AttachConsole (before or after FreeConsole) no longer
     * runs after it. So an event in the instant between the two calls can still end the helper; the
     * library then reports WK_ERR_SYSTEM, never a second send. SetConsoleCtrlHandler(NULL, TRUE)
     * only covers CTRL_C, so a handler that swallows both CTRL_C and CTRL_BREAK is installed instead.
     */
    if (!SetConsoleCtrlHandler(swallow_ctrl, TRUE)) {
        const DWORD error = GetLastError();
        FreeConsole();
        return static_cast<int>(error_exit(error));
    }

    DWORD error = 0;
    std::vector<DWORD> on_console;
    if (!console_processes(on_console, error)) {
        FreeConsole();
        return static_cast<int>(error_exit(error));
    }
    /* If the caller is on this console, the event would reach it. Refuse, even console-wide. */
    bool others = false;
    bool target_present = false;
    for (const DWORD pid : on_console) {
        if (pid == caller_pid) {
            FreeConsole();
            return static_cast<int>(kSharedConsole);
        }
        if (pid == target_pid) {
            target_present = true;
        } else if (pid != GetCurrentProcessId()) {
            others = true;
        }
    }
    /*
     * The target exited or left its console after AttachConsole: an event now would reach only this
     * helper (or the others), and "sent" would be false. Reported as an attach failure, nothing sent.
     */
    if (!target_present) {
        FreeConsole();
        return static_cast<int>(wk::common::helper_attach_failure_code(ERROR_INVALID_HANDLE));
    }
    if (others && !console_wide) {
        FreeConsole();
        return static_cast<int>(wk::common::kHelperOthersOnConsole);
    }

    /*
     * CTRL_BREAK with the target's PID as the group. For a target that leads a process group
     * (started with CREATE_NEW_PROCESS_GROUP), only that group gets the event. For a target that
     * does not lead one, the measured results differ by how it was started: the call either fails
     * with ERROR_INVALID_PARAMETER (87), when launched from a batch file or launcher on Server 2016
     * and Windows 10, or succeeds and still reaches the whole console, when launched by the sibling
     * host. In both cases the event ends up console-wide, which is also what group 0 gives, so the
     * fallback below is needed only where the call fails. CTRL_C must use group 0.
     */
    bool sent = false;
    if (event == CTRL_BREAK_EVENT) {
        sent = GenerateConsoleCtrlEvent(event, target_pid);
        /* Not a group leader (error 87): send console-wide, as group 0 does. */
        if (!sent && GetLastError() == ERROR_INVALID_PARAMETER) {
            sent = GenerateConsoleCtrlEvent(event, 0);
        }
    } else {
        sent = GenerateConsoleCtrlEvent(event, 0);
    }
    if (!sent) {
        error = GetLastError();
        FreeConsole();
        return static_cast<int>(error_exit(error));
    }

    /* The event is delivered asynchronously. Keep attached briefly so it isn't dropped. */
    Sleep(wk::common::kEventDeliveryMs);

    /*
     * Target-only mode checked that the target was alone, but a process may have joined between that
     * check and the end of the delivery wait, and the event may have reached it. List the console
     * again now, before detaching, and report any newcomer. The signal was sent either way. If the
     * list can't be read, assume someone joined: the note errs toward a warning.
     */
    std::uint32_t exit_code = wk::common::kHelperSent;
    if (!console_wide) {
        std::vector<DWORD> after;
        if (!console_processes(after, error) || wk::common::others_joined(on_console, after)) {
            exit_code = wk::common::kHelperSentOthersJoined;
        }
    }
    FreeConsole();
    return static_cast<int>(exit_code);
}

} // namespace wk::helper
