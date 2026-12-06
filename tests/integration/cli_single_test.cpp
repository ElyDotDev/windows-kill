/*
 * Single-file CLI test. Windows only.
 *
 * Copies windows-kill.exe alone into an empty folder (no windows_kill.dll, no wk-helper-*.exe) and
 * checks that it runs there and is its own native helper:
 *
 *   - --version runs: the library is built in.
 *   - The helper mode refuses a missing or wrong protocol version (kHelperProtocolMismatch).
 *   - -SIGINT --method=helper reaches a child alone on its console: only the helper mode can do that.
 *   - In a 64-bit x64 build, a 32-bit target: --method=kernel32 needs wk-helper-x86.exe, which isn't
 *     there, so nothing is sent (exit 6); the default methods reach it through the helper mode.
 *
 * Usage: wk_cli_single_test.exe <windows-kill.exe> <wk_ctrl_child.exe> <scratch dir>
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "../../src/common/helper_codes.hpp"
#include "test_support.hpp"

using namespace wk_test;

namespace {

/* Runs the CLI with `args` on a console of its own and returns its exit code (-1 on a timeout). */
long run_cli(const std::wstring& exe, const std::wstring& args) {
    Child cli;
    if (!launch(exe, args, CREATE_NEW_CONSOLE, cli)) {
        std::fprintf(stderr, "could not start %ls\n", exe.c_str());
        return -2;
    }
    const long code = wait_for_exit(cli, kExitTimeoutMs);
    if (code == -1) {
        TerminateProcess(cli.info.hProcess, 1);
    }
    release(cli);
    return code;
}

void end_process(DWORD pid) {
    if (HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
        TerminateProcess(p, 1);
        CloseHandle(p);
    }
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: wk_cli_single_test <windows-kill.exe> <wk_ctrl_child.exe> <scratch dir>\n");
        return 2;
    }
    const std::wstring built_cli = argv[1];
    const std::wstring child_exe = argv[2];
    const std::wstring dir = std::wstring(argv[3]) + L"\\single-exe";

    /* An empty folder with only the CLI in it. */
    CreateDirectoryW(dir.c_str(), nullptr);
    for (const wchar_t* name : {L"windows_kill.dll", L"wk-helper-x86.exe", L"wk-helper-x64.exe",
                                L"wk-helper-arm64.exe"}) {
        DeleteFileW((dir + L"\\" + name).c_str());
    }
    const std::wstring cli = dir + L"\\windows-kill.exe";
    if (!CopyFileW(built_cli.c_str(), cli.c_str(), FALSE)) {
        std::fprintf(stderr, "could not copy the CLI (error %lu)\n", GetLastError());
        return 1;
    }

    /* The library is built in. */
    const long version_exit = run_cli(cli, L"--version");
    std::printf("--version exit=%ld\n", version_exit);
    CHECK(version_exit == 0);

    /* The helper mode checks the protocol version first, as wk-helper-*.exe does. */
    const long expected_mismatch = static_cast<long>(wk::common::kHelperProtocolMismatch);
    const long no_protocol = run_cli(cli, L"--wk-helper");
    const long wrong_protocol = run_cli(cli, L"--wk-helper 0 console 4 0 4");
    std::printf("helper mode without protocol exit=0x%lX, wrong protocol exit=0x%lX\n",
                static_cast<unsigned long>(no_protocol), static_cast<unsigned long>(wrong_protocol));
    CHECK(no_protocol == expected_mismatch);
    CHECK(wrong_protocol == expected_mismatch);

    /* Ctrl+C through the console method, which runs the helper: the CLI itself, in helper mode. */
    const std::wstring marker = dir + L"\\child-signaled.txt";
    const std::wstring ready = dir + L"\\child-ready.txt";
    DeleteFileW(marker.c_str());
    DeleteFileW(ready.c_str());
    Child child;
    if (!launch(child_exe, L"\"" + marker + L"\" \"" + ready + L"\"", CREATE_NEW_CONSOLE, child)) {
        std::fprintf(stderr, "could not start the child\n");
        return 1;
    }
    DWORD child_pid = 0;
    if (!read_pid(ready, kReadyTimeoutMs, child_pid)) {
        std::fprintf(stderr, "the child did not start\n");
        TerminateProcess(child.info.hProcess, 1);
        release(child);
        return 1;
    }
    Sleep(kSettleMs);
    const long helper_exit = run_cli(cli, L"-SIGINT " + std::to_wstring(child_pid) + L" --method=helper");
    const long child_exit = wait_for_exit(child, kExitTimeoutMs);
    const bool child_got = GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::printf("--method=helper exit=%ld child exit=%ld signaled=%s\n", helper_exit, child_exit,
                child_got ? "yes" : "no");
    CHECK(helper_exit == 0);
    CHECK(child_got);
    if (child_exit == -1) {
        TerminateProcess(child.info.hProcess, 1);
    }
    release(child);

#if defined(_M_X64) || defined(__x86_64__)
    /* A 32-bit target. wk-helper-x86.exe isn't in the folder, so the kernel32 method can't run. */
    wchar_t windows[MAX_PATH] = {0};
    GetWindowsDirectoryW(windows, MAX_PATH);
    const std::wstring cmd32 = std::wstring(windows) + L"\\SysWOW64\\cmd.exe";
    if (GetFileAttributesW(cmd32.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("no SysWOW64\\cmd.exe: 32-bit target checks skipped\n");
    } else {
        Child target;
        if (!launch(cmd32, L"/k", CREATE_NEW_CONSOLE, target)) {
            std::fprintf(stderr, "could not start the 32-bit cmd.exe\n");
            return 1;
        }
        Sleep(kSettleMs);
        const std::wstring pid = std::to_wstring(target.info.dwProcessId);
        const long kernel32_exit = run_cli(cli, L"-SIGINT " + pid + L" --method=kernel32");
        const bool alive = alive_after(target.info.hProcess, 0);
        /* cmd.exe /k at its prompt keeps running after Ctrl+C, so the default send leaves it running too. */
        const long default_exit = run_cli(cli, L"-SIGINT " + pid);
        std::printf("32-bit target: --method=kernel32 exit=%ld (alive=%s), default methods exit=%ld\n",
                    kernel32_exit, alive ? "yes" : "no", default_exit);
        CHECK(kernel32_exit == 6);
        CHECK(alive);
        CHECK(default_exit == 0);
        end_process(target.info.dwProcessId);
        release(target);
    }
#endif

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("single-file cli test passed\n");
    return 0;
}
