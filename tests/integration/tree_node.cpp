/*
 * Test process tree for the --tree / --descendants-only tests: each node starts the next one on the same
 * console, so a tree of depth 2 is root -> child -> grandchild, all sharing one console.
 *
 * Usage: wk_tree_node.exe <dir> <name> <depth> [ctrl-c-exit | ignore-ctrl-c | late-on-signal[=<n>] |
 *                                                 late-locked | late-on-exit=<n> | late-then-exit=<n>]
 *
 * Each node installs a Ctrl handler, starts its child (if depth > 0, named <name>c, depth - 1), and
 * then writes its PID to <dir>\<name>.ready. Every Ctrl+C, Ctrl+Break or close event it gets adds a
 * line to <dir>\<name>.signals (a shutdown event too), so a test can check that it got exactly one; the first also
 * writes GetTickCount64() to <dir>\<name>.at, so a test can see when it came. After the first, it stays a moment longer
 * (to record a second one, if sent) and exits with 0, or with ctrl-c-exit, with STATUS_CONTROL_C_EXIT, as a program
 * ended by Ctrl+C does. Without a signal, it exits with 3 after 30 seconds. With ignore-ctrl-c it ignores Ctrl+C
 * (SetConsoleCtrlHandler(NULL, TRUE)), as a detached process does.
 *
 * The others start processes later, for the tests of a forced end, and but for the last don't exit by themselves
 * before the 30 seconds:
 *   late-on-signal[=<n>]: at its first signal, a node <name>l with a chain of n (default 1) below it (<name>lc, ...).
 *   late-locked: at its first signal, a node <name>l that no one may open by PID (an empty DACL).
 *   late-on-exit=<n>: once its child has exited, n nodes <name>l0, <name>l1, ... one right after the other.
 *   late-then-exit=<n>: the same, and then it exits with 0.
 */
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace {

volatile LONG g_signals = 0;
std::wstring g_signals_file;
std::wstring g_at_file;

BOOL WINAPI on_ctrl(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT ||
        ctrl_type == CTRL_SHUTDOWN_EVENT) {
        HANDLE file = CreateFileW(g_signals_file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            /* A line per signal; the shutdown event says so, for the test that sends it. */
            const char* line = ctrl_type == CTRL_SHUTDOWN_EVENT ? "shutdown\n" : "signal\n";
            DWORD written = 0;
            WriteFile(file, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
            CloseHandle(file);
        }
        if (InterlockedIncrement(&g_signals) == 1) {
            const HANDLE at = CreateFileW(g_at_file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                          FILE_ATTRIBUTE_NORMAL, nullptr);
            if (at != INVALID_HANDLE_VALUE) {
                char text[32];
                const int length = std::snprintf(text, sizeof(text), "%llu", GetTickCount64());
                DWORD written = 0;
                WriteFile(at, text, static_cast<DWORD>(length), &written, nullptr);
                CloseHandle(at);
            }
        }
        return TRUE;
    }
    return FALSE;
}

void write_pid(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        char text[32];
        const int length = std::snprintf(text, sizeof(text), "%lu", GetCurrentProcessId());
        DWORD written = 0;
        WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
        CloseHandle(file);
    }
}

/* Starts a node of this program on this console; its process handle, or nullptr. */
HANDLE start_node(const std::wstring& dir, const std::wstring& name, int depth,
                  SECURITY_ATTRIBUTES* security = nullptr) {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(self) + L"\" \"" + dir + L"\" " + name + L" " + std::to_wstring(depth);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    /* No flags: the child shares this console. */
    if (!CreateProcessW(self, command.data(), security, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info)) {
        return nullptr;
    }
    CloseHandle(info.hThread);
    return info.hProcess;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4 && argc != 5) {
        return 2;
    }
    const std::wstring dir = argv[1];
    const std::wstring name = argv[2];
    const int depth = _wtoi(argv[3]);
    g_signals_file = dir + L"\\" + name + L".signals";
    g_at_file = dir + L"\\" + name + L".at";

    const bool ignore_ctrl_c = argc == 5 && std::wcscmp(argv[4], L"ignore-ctrl-c") == 0;
    /* Ctrl+C on even when started with it off (`start /b`), unless asked to ignore it. */
    if (!SetConsoleCtrlHandler(on_ctrl, TRUE) || !SetConsoleCtrlHandler(nullptr, ignore_ctrl_c ? TRUE : FALSE)) {
        return 4;
    }

    const std::wstring mode = argc == 5 ? argv[4] : L"";
    const bool locked = mode == L"late-locked";
    const bool late_on_signal = mode.rfind(L"late-on-signal", 0) == 0 || locked;
    const std::size_t value = mode.find(L'=');
    const int late_depth = locked ? 0 : value != std::wstring::npos ? _wtoi(mode.c_str() + value + 1) : 1;
    const bool then_exit = mode.rfind(L"late-then-exit=", 0) == 0;
    const bool late_on_exit = mode.rfind(L"late-on-exit=", 0) == 0 || then_exit;
    int late = late_on_signal ? 1 : late_on_exit ? late_depth : 0;

    HANDLE child = nullptr;
    if (depth > 0) {
        child = start_node(dir, name + L"c", depth - 1);
        if (child == nullptr) {
            return 5;
        }
    }
    write_pid(dir + L"\\" + name + L".ready");

    for (int waited_ms = 0; waited_ms < 30000; waited_ms += 50) {
        const bool signaled = InterlockedCompareExchange(&g_signals, 0, 0) != 0;
        if (late_on_signal || late_on_exit) {
            if (late > 0 && late_on_signal && signaled) {
                late = 0;
                SECURITY_DESCRIPTOR sd{};
                ACL empty_dacl{};
                SECURITY_ATTRIBUTES no_one{sizeof(no_one), &sd, FALSE};
                if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
                    !InitializeAcl(&empty_dacl, sizeof(empty_dacl), ACL_REVISION) ||
                    !SetSecurityDescriptorDacl(&sd, TRUE, &empty_dacl, FALSE)) {
                    return 6;
                }
                start_node(dir, name + L"l", late_depth, locked ? &no_one : nullptr);
            } else if (late > 0 && late_on_exit && WaitForSingleObject(child, 0) == WAIT_OBJECT_0) {
                for (int i = 0; i < late; ++i) {
                    start_node(dir, name + L"l" + std::to_wstring(i), 0);
                }
                late = 0;
                if (then_exit) {
                    return 0;
                }
            }
        } else if (signaled) {
            Sleep(1500);
            return argc == 5 && !ignore_ctrl_c ? static_cast<int>(STATUS_CONTROL_C_EXIT) : 0;
        }
        Sleep(50);
    }
    return 3;
}
