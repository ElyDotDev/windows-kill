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

namespace {

/*
 * One case. Plain: SIGINT with the default methods reaches the target alone. Fallback: both children ignore
 * Ctrl+C and don't lead a group; SIGINT with --break-if-ignored and --allow-console-wide through the helper
 * would need a console-wide Ctrl+Break, which would end the sibling too, so it is refused and nothing is sent.
 */
void run_case(const std::wstring& host_exe, const std::wstring& child_exe, const std::wstring& cli_exe,
              const std::wstring& dir, bool fallback) {
    const std::wstring tag = fallback ? L"sibling-fb" : L"sibling";
    const std::wstring target_marker = dir + L"\\" + tag + L"-target.txt";
    const std::wstring target_ready = dir + L"\\" + tag + L"-target-ready.txt";
    const std::wstring sibling_marker = dir + L"\\" + tag + L"-sibling.txt";
    const std::wstring sibling_ready = dir + L"\\" + tag + L"-sibling-ready.txt";
    for (const std::wstring* path : {&target_marker, &target_ready, &sibling_marker, &sibling_ready}) {
        DeleteFileW(path->c_str());
    }

    /* The host runs on a new console and starts both children on it. */
    Child host;
    const std::wstring host_args = L"\"" + child_exe + L"\" \"" + target_marker + L"\" \"" + target_ready +
        L"\" \"" + sibling_marker + L"\" \"" + sibling_ready + L"\"" + (fallback ? L" ignore" : L"");
    if (!launch(host_exe, host_args, CREATE_NEW_CONSOLE, host)) {
        std::fprintf(stderr, "could not start the host console\n");
        ++failures;
        return;
    }

    DWORD target_pid = 0;
    DWORD sibling_pid = 0;
    if (!read_pid(target_ready, kReadyTimeoutMs, target_pid) ||
        !read_pid(sibling_ready, kReadyTimeoutMs, sibling_pid)) {
        std::fprintf(stderr, "target or sibling did not start\n");
        ++failures;
        TerminateProcess(host.info.hProcess, 1);
        release(host);
        return;
    }
    Sleep(kSettleMs);

    /* The CLI runs on its own console, so it is not on the shared console. */
    Child sender;
    const std::wstring args = (fallback ? L"-SIGINT --break-if-ignored --allow-console-wide --method=helper "
                                        : L"-SIGINT ") + std::to_wstring(target_pid);
    if (!launch(cli_exe, args, CREATE_NEW_CONSOLE, sender)) {
        std::fprintf(stderr, "could not start the CLI\n");
        ++failures;
        TerminateProcess(host.info.hProcess, 1);
        release(host);
        return;
    }
    const long sender_exit = wait_for_exit(sender, kExitTimeoutMs);
    release(sender);
    Sleep(kSettleMs / 2);

    const bool target_got = GetFileAttributesW(target_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool sibling_got = GetFileAttributesW(sibling_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (fallback) {
        CHECK(sender_exit == 6); /* the CLI's "method unavailable": the Ctrl+Break would have reached the sibling */
        CHECK(!target_got);
    } else {
        CHECK(sender_exit == 0);
        CHECK(target_got);
    }
    CHECK(!sibling_got);
    std::printf("%s: CLI exit=%ld, target signaled: %s, sibling on the same console signaled: %s\n",
                fallback ? "break-if-ignored + console-wide" : "SIGINT", sender_exit, target_got ? "yes" : "no",
                sibling_got ? "yes" : "no");

    /* End the children and the host. The sibling and target may already have exited. */
    for (const DWORD pid : {target_pid, sibling_pid}) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (p != nullptr) {
            TerminateProcess(p, 1);
            CloseHandle(p);
        }
    }
    TerminateProcess(host.info.hProcess, 1);
    release(host);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: wk_sibling_test <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> <scratch dir>\n");
        return 2;
    }
    run_case(argv[1], argv[2], argv[3], argv[4], false);
    run_case(argv[1], argv[2], argv[3], argv[4], true);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("sibling test finished\n");
    return 0;
}
