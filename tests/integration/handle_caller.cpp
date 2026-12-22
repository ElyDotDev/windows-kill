/*
 * A caller with a handle another process gave it (e2e 1.14), for the standard-user VM pass: run as a standard user,
 * it can't open an elevated target by PID, but a broker running as administrator can open the target and duplicate
 * that handle into it, and wk_send_handle uses the handle's own access.
 *
 * Usage: wk_handle_caller.exe <handle_file>
 *   Writes its PID to <handle_file>.pid, waits up to 60 s for <handle_file> to hold the handle's value (decimal),
 *   then sends SIGBREAK by PID (refused) and by the handle (delivered), and prints both results. Ctrl+Break, as
 *   Ctrl+C may be ignored: a process started from an SSH session inherits that.
 *   Exit code 0 when the send by PID is WK_ERR_PERMISSION and the one by the handle WK_OK; else 1 (2: usage).
 */
#include "windows_kill.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: wk_handle_caller <handle_file>\n");
        return 2;
    }
    const std::wstring file = argv[1];
    FILE* out = _wfopen((file + L".pid").c_str(), L"w");
    if (out == nullptr) {
        return 1;
    }
    std::fprintf(out, "%lu", GetCurrentProcessId());
    std::fclose(out);

    unsigned long long value = 0;
    for (int i = 0; i < 600 && value == 0; ++i) {
        FILE* in = _wfopen(file.c_str(), L"r");
        if (in != nullptr) {
            char text[32] = {};
            if (std::fgets(text, sizeof(text), in) != nullptr) {
                value = std::strtoull(text, nullptr, 10); /* 0 if not a number yet */
            }
            std::fclose(in);
        }
        if (value == 0) {
            Sleep(100);
        }
    }
    if (value == 0) {
        std::printf("no handle came\n");
        return 1;
    }
    HANDLE process = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(value));
    const DWORD pid = GetProcessId(process);

    wk_result by_pid{};
    by_pid.struct_size = sizeof(by_pid);
    wk_send(pid, WK_SIGBREAK, nullptr, &by_pid);
    std::printf("by PID %lu: status=%d win32_error=%u\n", pid, by_pid.status, by_pid.win32_error);
    wk_result by_handle{};
    by_handle.struct_size = sizeof(by_handle);
    wk_send_handle(process, WK_SIGBREAK, nullptr, &by_handle);
    std::printf("by the broker's handle: status=%d method=%u win32_error=%u notes=0x%x\n", by_handle.status,
                by_handle.method_used, by_handle.win32_error, by_handle.notes);
    return by_pid.status == WK_ERR_PERMISSION && by_handle.status == WK_OK ? 0 : 1;
}
