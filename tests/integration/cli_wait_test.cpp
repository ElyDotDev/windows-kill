/*
 * Integration test for the CLI's --wait option. Windows only.
 *
 * Usage: wk_cli_wait_test.exe <windows-kill.exe> <wk_gui_child.exe> <scratch dir>
 *
 * Both GUI children are started with CreateProcess, the same way wk_gui_test starts them. Starting
 * them through a shell (cmd start, PowerShell Start-Process) made a refusing child exit on WM_CLOSE
 * on several VMs, so the shell path is not used here.
 *
 *   1. A refusing child: the CLI reports "still running" (exit 8) and the child keeps running.
 *   2. A normal child: the CLI reports "exited" (exit 0) and the child exits.
 *   3. A child that no one may open by PID (an empty DACL), as another account's process refuses this one:
 *      - the debug privilege held but off, as in an elevated cmd.exe: the library is refused and leaves the
 *        privilege off; the CLI turns it on and reaches the child. Skipped without administrator rights.
 *      - without the privilege: refused before sending (exit 4), with only the usual message, the child untouched.
 *   4. --wait=0 checks at once: a refusing child is still running (exit 8).
 *   5. --json: a normal child's result as one JSON object on stdout.
 *   6. --force-after: the refusing child is ended once the time is up (exit 0); with --ctrl-c-exit-code, by
 *      Ctrl+C's exit code.
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "test_support.hpp"
#include "windows_kill.h"

using namespace wk_test;

namespace {

/* Starts the GUI child, waits for its PID, and returns it. */
bool start_gui(const std::wstring& gui_exe, const std::wstring& marker, const std::wstring& ready, bool refuse,
               Child& child, DWORD& pid, SECURITY_ATTRIBUTES* process_attributes = nullptr) {
    DeleteFileW(marker.c_str());
    DeleteFileW(ready.c_str());
    const std::wstring args = L"\"" + marker + L"\" \"" + ready + L"\"" + (refuse ? L" refuse" : L"");
    if (!launch(gui_exe, args, 0, child, process_attributes)) {
        return false;
    }
    if (!read_pid(ready, kReadyTimeoutMs, pid)) { /* started, never ready: don't leave it running */
        TerminateProcess(child.info.hProcess, 1);
        WaitForSingleObject(child.info.hProcess, 5000);
        release(child);
        return false;
    }
    return true;
}

/* Runs the CLI with `args` in its own console and returns its exit code, or -1 on failure. */
long run_cli(const std::wstring& cli_exe, const std::wstring& args) {
    Child cli;
    if (!launch(cli_exe, args, CREATE_NEW_CONSOLE, cli)) {
        return -1;
    }
    const long code = wait_for_exit(cli, kExitTimeoutMs + 10000);
    release(cli);
    return code;
}

/* Runs the CLI as run_cli does, and gives its stdout and stderr, without the last line's end. cmd redirects them. */
long run_cli_output(const std::wstring& cli_exe, const std::wstring& args, const std::wstring& out, std::string& text) {
    DeleteFileW(out.c_str());
    wchar_t cmd[MAX_PATH] = {0};
    GetEnvironmentVariableW(L"ComSpec", cmd, MAX_PATH);
    const long code = run_cli(cmd, L"/d /c \"\"" + cli_exe + L"\" " + args + L" > \"" + out + L"\" 2>&1\"");
    text.clear();
    const HANDLE file = CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        char buffer[1024];
        DWORD read = 0;
        if (ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) {
            text.assign(buffer, read);
        }
        CloseHandle(file);
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back(); /* stdout in text mode ends a line with \r\n */
    }
    return code;
}

/*
 * The debug privilege in this process's token, which the processes it starts inherit: 0 turns it off, and
 * SE_PRIVILEGE_REMOVED takes it away for good. False if this process doesn't have it.
 */
bool set_debug_privilege(DWORD attributes) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
        return false;
    }
    TOKEN_PRIVILEGES debug{};
    debug.PrivilegeCount = 1;
    debug.Privileges[0].Attributes = attributes;
    const bool set = LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &debug.Privileges[0].Luid) &&
                     AdjustTokenPrivileges(token, FALSE, &debug, 0, nullptr, nullptr) &&
                     GetLastError() == ERROR_SUCCESS; /* ERROR_NOT_ALL_ASSIGNED: not in the token */
    CloseHandle(token);
    return set;
}

bool can_open(DWORD pid) {
    const HANDLE probe = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (probe != nullptr) {
        CloseHandle(probe);
    }
    return probe != nullptr;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: wk_cli_wait_test <windows-kill.exe> <wk_gui_child.exe> <scratch dir>\n");
        return 2;
    }
    const std::wstring cli_exe = argv[1];
    const std::wstring gui_exe = argv[2];
    const std::wstring dir = argv[3];

    /* 1. Refusing child: --wait gives up after 3 s and reports still running (exit 8). */
    {
        Child child;
        DWORD pid = 0;
        if (start_gui(gui_exe, dir + L"\\wait-refuse-marker.txt", dir + L"\\wait-refuse-ready.txt", true, child, pid)) {
            const long cli_code = run_cli(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --wait=3000");
            CHECK(cli_code == 8);
            CHECK(alive_after(child.info.hProcess, 500));
            /* 4. --wait=0 is a wait too, of no time: still running is exit 8, not 0. */
            const long poll_code = run_cli(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --wait=0");
            CHECK(poll_code == 8);
            std::printf("refusing child, --wait=0: cli exit=%ld\n", poll_code);
            std::printf("refusing child: cli exit=%ld, child still running=%s\n", cli_code,
                        alive_after(child.info.hProcess, 0) ? "yes" : "no");
            /* 6. --force-after: still running after 500 ms, so it's ended, and the wait sees it exit. */
            const ULONGLONG began = GetTickCount64();
            const long force_code =
                run_cli(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --force-after=500 --ctrl-c-exit-code");
            CHECK(force_code == 0);
            CHECK(WaitForSingleObject(child.info.hProcess, 0) == WAIT_OBJECT_0);
            CHECK(GetTickCount64() - began < 4000);
            DWORD code = 0;
            CHECK(GetExitCodeProcess(child.info.hProcess, &code) && code == 0xC000013Au);
            std::printf("refusing child, --force-after=500 --ctrl-c-exit-code: cli exit=%ld, child exit=0x%lx\n",
                        force_code, code);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        } else {
            std::fprintf(stderr, "could not start refusing GUI child\n");
            ++failures;
        }
    }

    /* 2. Normal child: it closes on WM_CLOSE, and --wait reports exited (exit 0). */
    {
        Child child;
        DWORD pid = 0;
        const std::wstring marker = dir + L"\\wait-close-marker.txt";
        if (start_gui(gui_exe, marker, dir + L"\\wait-close-ready.txt", false, child, pid)) {
            const long cli_code = run_cli(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --wait=5000");
            CHECK(cli_code == 0);
            CHECK(WaitForSingleObject(child.info.hProcess, 1000) == WAIT_OBJECT_0);
            CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
            std::printf("normal child: cli exit=%ld\n", cli_code);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start normal GUI child\n");
            ++failures;
        }
    }

    /* 5. --json: the result alone, as JSON, with nothing on stderr. */
    {
        Child child;
        DWORD pid = 0;
        const std::wstring out = dir + L"\\wait-json.txt";
        if (start_gui(gui_exe, dir + L"\\wait-json-marker.txt", dir + L"\\wait-json-ready.txt", false, child, pid)) {
            std::string json;
            const long cli_code =
                run_cli_output(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --wait=5000 --json", out, json);
            const std::string expected =
                "{\"ok\":true,\"requested\":true,\"pid\":" + std::to_string(pid) +
                ",\"signal\":\"SIGTERM\",\"method\":\"window\",\"status\":\"requested\","
                "\"reason\":null,\"win32_error\":0,\"others_may_have_received\":false,"
                "\"process_not_ended\":false,\"ctrl_c_ignored\":false,\"sent_break\":false,\"gui_program\":false,"
                "\"exited\":true,\"forced\":false}";
            CHECK(cli_code == 0);
            CHECK(json == expected);
            std::printf("json: cli exit=%ld, output %s\n", cli_code, json.c_str());
            if (WaitForSingleObject(child.info.hProcess, 1000) == WAIT_TIMEOUT) {
                TerminateProcess(child.info.hProcess, 1); /* the CLI failed before closing it: don't leave it */
            }
            release(child);
        } else {
            std::fprintf(stderr, "could not start JSON GUI child\n");
            ++failures;
        }
    }

    /*
     * 3. A child that denies every open by PID (an empty DACL). Last: it gives up this process's debug privilege.
     */
    {
        SECURITY_DESCRIPTOR sd{};
        ACL empty_dacl{};
        InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
        InitializeAcl(&empty_dacl, sizeof(empty_dacl), ACL_REVISION);
        SetSecurityDescriptorDacl(&sd, TRUE, &empty_dacl, FALSE);
        SECURITY_ATTRIBUTES locked{sizeof(locked), &sd, FALSE};
        const std::wstring marker = dir + L"\\wait-locked-marker.txt";
        const std::wstring ready = dir + L"\\wait-locked-ready.txt";

        /* A window close, which needs only the open that holds the target, and a thread started in it. */
        const bool held = set_debug_privilege(0);
        if (!held) {
            std::printf("locked child, debug privilege off: skipped, this process doesn't have the privilege\n");
            CHECK(GetEnvironmentVariableW(L"CI", nullptr, 0) == 0); /* CI runs elevated: not to be skipped there */
        }
        for (const wchar_t* send : {L"-SIGTERM ", L"-SIGBREAK --method=kernel32 "}) {
            if (!held) {
                break;
            }
            Child child;
            DWORD pid = 0;
            if (!start_gui(gui_exe, marker, ready, false, child, pid, &locked)) {
                std::fprintf(stderr, "could not start locked GUI child\n");
                ++failures;
                break;
            }
            CHECK(!can_open(pid));
            wk_result r{};
            CHECK(wk_send(pid, WK_SIGTERM, nullptr, &r) == WK_ERR_PERMISSION);
            CHECK(!can_open(pid)); /* the library left the privilege off */
            const long cli_code = run_cli(cli_exe, send + std::to_wstring(pid) + L" --wait=5000");
            CHECK(cli_code == 0);
            CHECK(WaitForSingleObject(child.info.hProcess, 0) == WAIT_OBJECT_0);
            std::printf("locked child, debug privilege off, %ls: library status=%d, cli exit=%ld\n", send, r.status,
                        cli_code);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        }

        /*
         * Without the privilege, --wait can't hold the child, so the CLI refuses before sending. WM_CLOSE needs no
         * process handle, so sending first would have closed it and then reported a failure.
         */
        set_debug_privilege(SE_PRIVILEGE_REMOVED);
        Child child;
        DWORD pid = 0;
        if (start_gui(gui_exe, marker, ready, false, child, pid, &locked)) {
            CHECK(!can_open(pid));
            const long cli_code = run_cli(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --wait=3000");
            CHECK(cli_code == 4);
            std::string text;
            const long text_code =
                run_cli_output(cli_exe, L"-SIGTERM " + std::to_wstring(pid), dir + L"\\wait-locked.txt", text);
            CHECK(text_code == 4);
            CHECK(text == "Not enough permission to send the signal.");
            CHECK(alive_after(child.info.hProcess, 1000));
            CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
            std::printf("locked child, no debug privilege: cli exit=%ld, output %s\n", cli_code, text.c_str());
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start locked GUI child\n");
            ++failures;
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("cli --wait tests passed\n");
    return 0;
}
