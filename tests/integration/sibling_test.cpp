/*
 * Sibling test. Windows only.
 *
 * A host process on its own console starts two children, a target and a sibling, so both share
 * that console. This test process stays on its own console. A separate CLI process sends SIGINT to
 * the target with the default methods. Only the target may receive it: the default reaches the
 * target alone (only WK_FLAG_ALLOW_CONSOLE_WIDE reaches the whole console), although the sibling shares its console. The test
 * process itself is not on that console, so it must survive.
 *
 * Usage: wk_sibling_test.exe <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> <scratch dir>
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "test_support.hpp"
#include "windows_kill.h"

using namespace wk_test;

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: wk_sibling_test <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> <scratch dir>\n");
        return 2;
    }
    const std::wstring host_exe = argv[1];
    const std::wstring child_exe = argv[2];
    const std::wstring cli_exe = argv[3];
    const std::wstring dir = argv[4];

    const std::wstring target_marker = dir + L"\\sibling-target.txt";
    const std::wstring target_ready = dir + L"\\sibling-target-ready.txt";
    const std::wstring sibling_marker = dir + L"\\sibling-sibling.txt";
    const std::wstring sibling_ready = dir + L"\\sibling-sibling-ready.txt";
    for (const std::wstring* path : {&target_marker, &target_ready, &sibling_marker, &sibling_ready}) {
        DeleteFileW(path->c_str());
    }

    /*
     * The host runs on a new console. `start /b` runs each child in the host's console without a
     * new window, so the target and sibling share it. `ping` keeps the host alive until we end it.
     */
    Child host;
    const std::wstring host_args = L"\"" + child_exe + L"\" \"" + target_marker + L"\" \"" + target_ready +
        L"\" \"" + sibling_marker + L"\" \"" + sibling_ready + L"\"";
    if (!launch(host_exe, host_args, CREATE_NEW_CONSOLE, host)) {
        std::fprintf(stderr, "could not start the host console\n");
        return 1;
    }

    DWORD target_pid = 0;
    DWORD sibling_pid = 0;
    if (!read_pid(target_ready, kReadyTimeoutMs, target_pid) ||
        !read_pid(sibling_ready, kReadyTimeoutMs, sibling_pid)) {
        std::fprintf(stderr, "target or sibling did not start\n");
        TerminateProcess(host.info.hProcess, 1);
        release(host);
        return 1;
    }
    Sleep(kSettleMs);

    /* The CLI runs on its own console, so it is not on the shared console. */
    Child sender;
    const std::wstring args = L"-SIGINT " + std::to_wstring(target_pid);
    if (!launch(cli_exe, args, CREATE_NEW_CONSOLE, sender)) {
        std::fprintf(stderr, "could not start the CLI\n");
        return 1;
    }
    const long sender_exit = wait_for_exit(sender, kExitTimeoutMs);
    release(sender);
    std::printf("CLI exit=%ld\n", sender_exit);
    Sleep(kSettleMs / 2);

    const bool target_got = GetFileAttributesW(target_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool sibling_got = GetFileAttributesW(sibling_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    CHECK(sender_exit == 0);
    CHECK(target_got);
    CHECK(!sibling_got);
    std::printf("target received SIGINT: %s\n", target_got ? "yes" : "no");
    std::printf("sibling on the same console received SIGINT: %s\n", sibling_got ? "yes" : "no");

    /* End the children and the host. The sibling and target may already have exited. */
    HANDLE pids[] = {nullptr, nullptr};
    pids[0] = OpenProcess(PROCESS_TERMINATE, FALSE, target_pid);
    pids[1] = OpenProcess(PROCESS_TERMINATE, FALSE, sibling_pid);
    for (HANDLE p : pids) {
        if (p != nullptr) {
            TerminateProcess(p, 1);
            CloseHandle(p);
        }
    }
    TerminateProcess(host.info.hProcess, 1);
    release(host);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("sibling test finished\n");
    return 0;
}
