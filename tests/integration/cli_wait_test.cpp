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
 *   3. A child the CLI can't open to wait for: refused before sending (exit 4), the child untouched.
 *   4. --wait=0 checks at once: a refusing child is still running (exit 8).
 *   5. --json: a normal child's result as one JSON object on stdout.
 *   6. --force-after: the refusing child is ended once the time is up (exit 0); with --ctrl-c-exit-code, by
 *      Ctrl+C's exit code.
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "test_support.hpp"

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

    /* 5. --json: the result alone, as JSON, on stdout. cmd redirects it to a file. */
    {
        Child child;
        DWORD pid = 0;
        const std::wstring out = dir + L"\\wait-json.txt";
        DeleteFileW(out.c_str());
        if (start_gui(gui_exe, dir + L"\\wait-json-marker.txt", dir + L"\\wait-json-ready.txt", false, child, pid)) {
            wchar_t cmd[MAX_PATH] = {0};
            GetEnvironmentVariableW(L"ComSpec", cmd, MAX_PATH);
            const long cli_code = run_cli(cmd, L"/d /c \"\"" + cli_exe + L"\" -SIGTERM " + std::to_wstring(pid) +
                                                   L" --wait=5000 --json > \"" + out + L"\"\"");
            std::string json;
            const HANDLE file =
                CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                char buffer[1024];
                DWORD read = 0;
                if (ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) {
                    json.assign(buffer, read);
                }
                CloseHandle(file);
            }
            while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) {
                json.pop_back(); /* one line; stdout in text mode ends it with \r\n */
            }
            const std::string expected = "{\"ok\":true,\"requested\":true,\"pid\":" + std::to_string(pid) +
                                         ",\"signal\":\"SIGTERM\",\"method\":\"window\",\"status\":\"requested\","
                                         "\"reason\":null,\"win32_error\":0,\"others_may_have_received\":false,"
                                         "\"process_not_ended\":false,\"ctrl_c_ignored\":false,\"sent_break\":false,"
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
     * 3. A child that denies every open by PID (an empty DACL): --wait can't hold it, so the CLI
     *    refuses before sending. WM_CLOSE needs no process handle, so sending first would have
     *    closed it and then reported a failure.
     */
    {
        SECURITY_DESCRIPTOR sd{};
        ACL empty_dacl{};
        InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
        InitializeAcl(&empty_dacl, sizeof(empty_dacl), ACL_REVISION);
        SetSecurityDescriptorDacl(&sd, TRUE, &empty_dacl, FALSE);
        SECURITY_ATTRIBUTES locked{sizeof(locked), &sd, FALSE};
        Child child;
        DWORD pid = 0;
        const std::wstring marker = dir + L"\\wait-locked-marker.txt";
        if (start_gui(gui_exe, marker, dir + L"\\wait-locked-ready.txt", false, child, pid, &locked)) {
            const HANDLE probe = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (probe != nullptr) {
                CloseHandle(probe);
                std::printf("locked child: skipped, this process may open any process\n");
            } else {
                const long cli_code = run_cli(cli_exe, L"-SIGTERM " + std::to_wstring(pid) + L" --wait=3000");
                CHECK(cli_code == 4);
                CHECK(alive_after(child.info.hProcess, 1000));
                CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
                std::printf("locked child: cli exit=%ld\n", cli_code);
            }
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
