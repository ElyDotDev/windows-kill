/*
 * Checks wk-helper's CtrlRoutine finder (KERNEL32_LOOKUP's fallback where CtrlRoutine isn't
 * exported) against the CtrlRoutine export:
 * on Windows builds that export it, both must give the same address. That shows the finder works
 * without the export, since it never looks the name up.
 *
 * The finder raises Ctrl+Break on its own console and refuses a shared one, so the probe starts a
 * copy of itself with a console and process group of its own (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, as the
 * library starts the helper) and returns that copy's exit code: 0 on a match.
 */
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../src/helper/ctrl_routine_finder.hpp"

namespace {

constexpr DWORD kShared = 0xFFFF0001u;
constexpr DWORD kMismatch = 0xFFFF0010u;
constexpr DWORD kNoExport = 0xFFFF0011u;

std::uintptr_t exported_ctrl_routine() {
    for (const wchar_t* name : {L"kernelbase.dll", L"kernel32.dll"}) {
        if (const HMODULE dll = GetModuleHandleW(name)) {
            if (const FARPROC proc = GetProcAddress(dll, "CtrlRoutine")) {
                std::uintptr_t address = 0;
                std::memcpy(&address, &proc, sizeof(address));
                return address;
            }
        }
    }
    return 0;
}

DWORD run_probe() {
    std::uintptr_t found = 0;
    const DWORD error = wk::helper::find_ctrl_routine(found, kShared);
    if (error != 0) {
        return error;
    }
    const std::uintptr_t exported = exported_ctrl_routine();
    if (exported == 0) {
        return kNoExport;
    }
    return found == exported ? 0 : kMismatch;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && std::wcscmp(argv[1], L"--child") == 0) {
        return static_cast<int>(run_probe());
    }

    wchar_t path[MAX_PATH];
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) {
        return 1;
    }
    std::wstring command = L"\"" + std::wstring(path) + L"\" --child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                        nullptr, nullptr, &startup, &info)) {
        std::fprintf(stderr, "could not start the probe: %lu\n", GetLastError());
        return 1;
    }
    DWORD exit_code = 1;
    if (WaitForSingleObject(info.hProcess, 15000) != WAIT_OBJECT_0) {
        TerminateProcess(info.hProcess, 1);
    } else {
        GetExitCodeProcess(info.hProcess, &exit_code);
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);

    if (exit_code == kNoExport) {
        std::printf("CtrlRoutine is not exported here: comparison skipped\n");
        return 0;
    }
    if (exit_code != 0) {
        std::fprintf(stderr, "CtrlRoutine finder failed: 0x%08lX\n", exit_code);
        return 1;
    }
    std::printf("CtrlRoutine finder matches the export\n");
    return 0;
}
