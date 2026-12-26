/*
 * The target of the tests in tests/isolation: a console program that uses kernel32 only, so it also starts where
 * Win32k is turned off (an mxc process container's default, which a program that loads user32 may not survive).
 *
 * Usage: wk_isolation_probe.exe run <log> [seconds]
 *   Writes "ready <pid>" to <log> once its handler is in place. On a console event it writes "event <n>" and exits
 *   with 100 + n: 100 Ctrl+C, 101 Ctrl+Break, 102 close, 105 logoff, 106 shutdown. Ends by itself with 3 after
 *   [seconds], 60 by default.
 * Usage: wk_isolation_probe.exe inside <log> <windows-kill.exe> <its arguments, without the PID>
 *   Starts "run <log>.child 30" in a console of its own (CREATE_NO_WINDOW), waits until it is ready, runs windows-kill
 *   on that child's PID with its output in <log>.wk, waits up to 5 s for the child, ends it if it still runs, and
 *   writes "wk-exit <code>" and "child-exit <code or running>" to <log>. It signals only the child it started.
 */
#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>

namespace {

std::wstring g_log;

void log_line(const char* text) {
    const HANDLE file = CreateFileW(g_log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::string line = std::string(text) + "\n";
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}

void log_number(const char* name, unsigned long value) {
    char text[64];
    std::snprintf(text, sizeof(text), "%s %lu", name, value);
    log_line(text);
}

BOOL WINAPI on_event(DWORD event) {
    log_number("event", event);
    ExitProcess(100 + event);
}

int run(unsigned long seconds) {
    SetConsoleCtrlHandler(nullptr, FALSE); /* Ctrl+C on, whatever the parent had */
    SetConsoleCtrlHandler(on_event, TRUE);
    log_number("ready", GetCurrentProcessId());
    Sleep(seconds * 1000);
    return 3;
}

int inside(int argc, wchar_t* argv[]) {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring child_log = g_log + L".child";
    std::wstring command = L"\"" + std::wstring(self) + L"\" run \"" + child_log + L"\" 30";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                        &child)) {
        log_number("child-not-started", GetLastError());
        return 1;
    }
    CloseHandle(child.hThread);
    /* The child writes its log only once its handler is in place. */
    for (int i = 0; i < 100 && GetFileAttributesW(child_log.c_str()) == INVALID_FILE_ATTRIBUTES; ++i) {
        if (WaitForSingleObject(child.hProcess, 100) == WAIT_OBJECT_0) {
            break;
        }
    }
    if (GetFileAttributesW(child_log.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log_line("child-not-ready");
        TerminateProcess(child.hProcess, 1);
        CloseHandle(child.hProcess);
        return 1;
    }

    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE out = CreateFileW((g_log + L".wk").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    std::wstring wk = L"\"" + std::wstring(argv[3]) + L"\"";
    for (int i = 4; i < argc; ++i) {
        wk += L" " + std::wstring(argv[i]);
    }
    wk += L" " + std::to_wstring(child.dwProcessId);
    STARTUPINFOW wk_startup{};
    wk_startup.cb = sizeof(wk_startup);
    wk_startup.dwFlags = STARTF_USESTDHANDLES;
    wk_startup.hStdOutput = out;
    wk_startup.hStdError = out;
    PROCESS_INFORMATION sender{};
    if (out == INVALID_HANDLE_VALUE || !CreateProcessW(argv[3], wk.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                                       nullptr, nullptr, &wk_startup, &sender)) {
        log_number("wk-not-started", GetLastError());
    } else {
        DWORD code = 0;
        if (WaitForSingleObject(sender.hProcess, 30000) != WAIT_OBJECT_0) {
            TerminateProcess(sender.hProcess, 1);
            log_line("wk-exit timed-out");
        } else if (GetExitCodeProcess(sender.hProcess, &code)) {
            log_number("wk-exit", code);
        }
        CloseHandle(sender.hThread);
        CloseHandle(sender.hProcess);
    }
    if (out != INVALID_HANDLE_VALUE) {
        CloseHandle(out);
    }

    DWORD code = 0;
    if (WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &code)) {
        log_number("child-exit", code);
    } else {
        log_line("child-exit running");
        TerminateProcess(child.hProcess, 1);
    }
    CloseHandle(child.hProcess);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc >= 3 && std::wcscmp(argv[1], L"run") == 0) {
        g_log = argv[2];
        return run(argc >= 4 ? std::wcstoul(argv[3], nullptr, 10) : 60);
    }
    if (argc >= 4 && std::wcscmp(argv[1], L"inside") == 0) {
        g_log = argv[2];
        return inside(argc, argv);
    }
    return 2;
}
