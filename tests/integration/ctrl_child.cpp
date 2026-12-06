/*
 * Test child for the integration tests. Installs a Ctrl handler, waits for a
 * CTRL_C or CTRL_BREAK, records it in a marker file, and exits with 0.
 * Exits with 3 if no signal arrives within the timeout.
 *
 * Usage: ctrl_child.exe [--stay] <marker_file> [ready_file]
 *   --stay: after the signal, keep running until the timeout (then exit 0), as a program whose
 *   handler returns TRUE and does not exit by itself would. Used to see whether the process is ended.
 *   ready_file (optional): written with this process's PID once the handler is installed,
 *   so a test can find the child regardless of how it was launched.
 */
#include <windows.h>

#include <cstdio>
#include <cwchar>

namespace {

volatile LONG g_signal_seen = 0;
wchar_t g_marker[MAX_PATH];

BOOL WINAPI on_ctrl(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT) {
        HANDLE file = CreateFileW(g_marker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            const char text[] = "signal";
            DWORD written = 0;
            WriteFile(file, text, sizeof(text) - 1, &written, nullptr);
            CloseHandle(file);
        }
        InterlockedExchange(&g_signal_seen, 1);
        return TRUE;
    }
    return FALSE;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    bool stay = false;
    if (argc >= 2 && std::wcscmp(argv[1], L"--stay") == 0) {
        stay = true;
        --argc;
        ++argv;
    }
    if (argc < 2 || argc > 3) {
        return 2;
    }
    lstrcpynW(g_marker, argv[1], MAX_PATH);

    if (!SetConsoleCtrlHandler(on_ctrl, TRUE)) {
        return 4;
    }

    if (argc == 3) {
        HANDLE ready = CreateFileW(argv[2], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
        if (ready != INVALID_HANDLE_VALUE) {
            char text[32];
            const int length = std::snprintf(text, sizeof(text), "%lu", GetCurrentProcessId());
            DWORD written = 0;
            WriteFile(ready, text, static_cast<DWORD>(length), &written, nullptr);
            CloseHandle(ready);
        }
    }

    for (int waited_ms = 0; waited_ms < 15000; waited_ms += 50) {
        if (!stay && InterlockedCompareExchange(&g_signal_seen, 0, 0) != 0) {
            return 0;
        }
        Sleep(50);
    }
    return InterlockedCompareExchange(&g_signal_seen, 0, 0) != 0 ? 0 : 3;
}
