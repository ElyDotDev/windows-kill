/*
 * windows-kill.exe in a process with Win32k turned off, as an mxc sandbox runs it. Windows only.
 *
 * The CLI is started with the Win32k system call disable policy, so it can't load user32.dll:
 *
 *   - --version runs. A user32 import would stop it before main (0xC0000142).
 *   - -SIGTERM to a console program is still its close event: no window is needed for that.
 *   - -SIGTERM to a GUI program is no-window, with the error from loading user32: its windows can't be reached.
 *
 * Every target is a child of this test, in a job that ends whatever is left.
 *
 * Usage: wk_win32k_off_test.exe <windows-kill.exe> <wk_ctrl_child.exe> <wk_gui_child.exe> <scratch dir>
 */
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "test_support.hpp"

using namespace wk_test;

namespace {

/* run_cli_to_file, with Win32k turned off in the CLI. Returns its exit code, -1 on a timeout, -2 if it can't start. */
long run_without_win32k(const std::wstring& exe, const std::wstring& args, const std::wstring& out) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE file = CreateFileW(out.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return -2;
    }
    SIZE_T size = 0;
    (void)InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> list(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    DWORD64 policy = PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON;
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size) ||
        !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &policy, sizeof(policy),
                                   nullptr, nullptr)) {
        std::fprintf(stderr, "could not set the mitigation policy (error %lu)\n", GetLastError());
        CloseHandle(file);
        return -2;
    }
    std::wstring command = L"\"" + exe + L"\" " + args;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = file;
    startup.StartupInfo.hStdError = file;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION info{};
    const BOOL started =
        CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(attributes);
    CloseHandle(file);
    if (!started) {
        return -2;
    }
    DWORD code = 0;
    const bool exited = WaitForSingleObject(info.hProcess, kExitTimeoutMs) == WAIT_OBJECT_0;
    if (!exited) {
        (void)TerminateProcess(info.hProcess, 1);
    }
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return exited ? static_cast<long>(code) : -1;
}

/* Starts `exe` <marker> <ready> in the job and reads its PID. */
bool start_target(const Job& job, const std::wstring& exe, const std::wstring& dir, const wchar_t* name, DWORD flags,
                  Child& child, DWORD& pid, std::wstring& marker) {
    marker = dir + L"\\" + name + L"-marker.txt";
    const std::wstring ready = dir + L"\\" + name + L"-ready.txt";
    DeleteFileW(marker.c_str());
    DeleteFileW(ready.c_str());
    if (!job.start(exe, L"\"" + marker + L"\" \"" + ready + L"\"", flags, child)) {
        std::fprintf(stderr, "could not start %ls\n", exe.c_str());
        return false;
    }
    if (!read_pid(ready, kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "%ls did not start\n", exe.c_str());
        return false;
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 5) {
        std::fprintf(stderr,
                     "usage: wk_win32k_off_test <windows-kill.exe> <wk_ctrl_child.exe> <wk_gui_child.exe> <scratch>\n");
        return 2;
    }
    const std::wstring cli = argv[1];
    const std::wstring dir = argv[4];
    const std::wstring out = dir + L"\\win32k-off-out.txt";
    const Job job;

    const long version = run_without_win32k(cli, L"--version", out);
    std::printf("--version: exit=0x%lX %s", static_cast<unsigned long>(version), take_text(out).c_str());
    CHECK(version == 0);

    /* A console program: the close event, through kernel32, which needs no Win32k. */
    Child console;
    DWORD console_pid = 0;
    std::wstring console_marker;
    if (start_target(job, argv[2], dir, L"win32k-off-console", CREATE_NEW_CONSOLE, console, console_pid,
                     console_marker)) {
        const long code = run_without_win32k(cli, L"-SIGTERM " + std::to_wstring(console_pid), out);
        const std::string text = take_text(out);
        const long child_exit = wait_for_exit(console, kExitTimeoutMs);
        const bool signaled = GetFileAttributesW(console_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
        std::printf("-SIGTERM to a console program: exit=%ld, child exit=%ld, signaled=%s, output: %s", code,
                    child_exit, signaled ? "yes" : "no", text.c_str());
        CHECK(code == 0);
        CHECK(signaled);
        CHECK(text.find("method: window") != std::string::npos);
    } else {
        CHECK(false);
    }
    release(console);

    /* A GUI program: its windows are out of reach, so nothing is sent (exit 6), and win32_error says why. */
    Child gui;
    DWORD gui_pid = 0;
    std::wstring gui_marker;
    if (start_target(job, argv[3], dir, L"win32k-off-gui", 0, gui, gui_pid, gui_marker)) {
        const long code = run_without_win32k(cli, L"--json -SIGTERM " + std::to_wstring(gui_pid), out);
        const std::string text = take_text(out);
        std::printf("-SIGTERM to a GUI program: exit=%ld, output: %s", code, text.c_str());
        CHECK(code == 6);
        CHECK(text.find("\"reason\":\"no-window\"") != std::string::npos);
        CHECK(text.find("\"win32_error\":0,") == std::string::npos);
        CHECK(WaitForSingleObject(gui.info.hProcess, 0) == WAIT_TIMEOUT); /* still running: nothing reached it */
        CHECK(GetFileAttributesW(gui_marker.c_str()) == INVALID_FILE_ATTRIBUTES);
    } else {
        CHECK(false);
    }
    release(gui); /* ended with the job */

    std::printf("%s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
