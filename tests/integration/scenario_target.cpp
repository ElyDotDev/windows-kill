/*
 * The target of the shared scenarios (tests/vectors/scenarios.json), which the CLI and every package run.
 *
 * Usage: wk_scenario_target.exe <mode>
 *   Starts a copy of itself in <mode> in a console of its own (so the result doesn't depend on how the caller's
 *   language starts processes), waits until it's ready, prints its PID and exits 0.
 *   Modes: exit-on-ctrl (Ctrl+C, Ctrl+Break and close end it, Windows' default), ignore-ctrl-c (Ctrl+C is ignored,
 *   Ctrl+Break ends it), ignore-all (a handler takes every console event and stays), tree (exit-on-ctrl, with one
 *   exit-on-ctrl child on its console), gone (exits at once: the PID printed is of a process that has exited).
 * Every target ends by itself after 60 seconds, with exit code 3.
 */
#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>

namespace {

BOOL WINAPI stay(DWORD) {
    return TRUE;
}

/* Starts this program as `run <mode> <ready event name>` and waits for the event. 0 if it didn't get ready. Nothing
   is inherited: a caller reading this program's output through a pipe would otherwise wait for the target too. */
DWORD start(const std::wstring& mode, DWORD flags) {
    /* A name no other event has: a launcher may get the PID of one before it, whose target still holds its event
       (signaled). Opening that one would return before this target is ready. */
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const std::wstring name = L"Local\\wk-scenario-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(now.QuadPart) + L"-" + mode;
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    if (ready != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(ready);
        return 0;
    }
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(self) + L"\" run " + mode + L" " + name;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWMINNOACTIVE;
    PROCESS_INFORMATION info{};
    if (ready == nullptr ||
        !CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup, &info)) {
        if (ready != nullptr) {
            CloseHandle(ready);
        }
        return 0;
    }
    const HANDLE waits[2] = {ready, info.hProcess};
    const DWORD which = WaitForMultipleObjects(2, waits, FALSE, 30000);
    const DWORD pid = mode == L"gone" ? (which == WAIT_OBJECT_0 + 1 ? info.dwProcessId : 0)
                                      : (which == WAIT_OBJECT_0 ? info.dwProcessId : 0);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    CloseHandle(ready);
    return pid;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 2) {
        const DWORD pid = start(argv[1], CREATE_NEW_CONSOLE);
        if (pid == 0) {
            std::fprintf(stderr, "the target (%ls) did not start\n", argv[1]);
            return 1;
        }
        std::printf("%lu\n", pid);
        return 0;
    }
    if (argc != 4 || std::wcscmp(argv[1], L"run") != 0) {
        return 2;
    }
    const std::wstring mode = argv[2];
    const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[3]);
    if (mode == L"gone") {
        return 0;
    }
    /* Ctrl+C on, whatever the caller had (a process started from SSH, say, inherits it off). */
    SetConsoleCtrlHandler(nullptr, mode == L"ignore-ctrl-c" ? TRUE : FALSE);
    if (mode == L"ignore-all") {
        SetConsoleCtrlHandler(stay, TRUE);
    }
    if (mode == L"tree" && start(L"exit-on-ctrl", 0) == 0) {
        return 4;
    }
    if (ready != nullptr) {
        SetEvent(ready);
        CloseHandle(ready);
    }
    Sleep(60000);
    return 3;
}
