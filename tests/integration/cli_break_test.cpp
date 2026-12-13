/*
 * CLI Ctrl+Break sibling test. Windows only.
 *
 * A host process on its own console starts a target and a sibling on that console. The target is
 * started in its own process group when mode is "group". This test runs the CLI with -SIGBREAK
 * --method=helper against the target and checks which children got the event:
 *
 *   group:   --allow-console-wide; only the target (the group leader's group gets CTRL_BREAK).
 *   none:    --allow-console-wide; target and sibling (a target without its own group gets it
 *            console-wide).
 *   refused: no --allow-console-wide; the sibling shares the console, so nothing is sent and the
 *            CLI exits 6 (no method).
 *
 * Usage: wk_cli_break_test.exe <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> <scratch dir>
 * <group|none|refused>
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "test_support.hpp"

using namespace wk_test;

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 6) {
        std::fprintf(stderr, "usage: wk_cli_break_test <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> "
                             "<scratch dir> <group|none>\n");
        return 2;
    }
    const std::wstring host_exe = argv[1];
    const std::wstring child_exe = argv[2];
    const std::wstring cli_exe = argv[3];
    const std::wstring dir = argv[4];
    const std::wstring mode = argv[5];
    const bool own_group = mode == L"group";
    const bool refused = mode == L"refused";
    if (!own_group && !refused && mode != L"none") {
        std::fprintf(stderr, "mode must be group, none or refused\n");
        return 2;
    }

    const std::wstring target_marker = dir + L"\\cli-break-" + mode + L"-target.txt";
    const std::wstring target_ready = dir + L"\\cli-break-" + mode + L"-target-ready.txt";
    const std::wstring sibling_marker = dir + L"\\cli-break-" + mode + L"-sibling.txt";
    const std::wstring sibling_ready = dir + L"\\cli-break-" + mode + L"-sibling-ready.txt";
    for (const std::wstring* path : {&target_marker, &target_ready, &sibling_marker, &sibling_ready}) {
        DeleteFileW(path->c_str());
    }

    /* The host gets its own console; the target and sibling share it. The CLI runs on another console. */
    std::wstring host_args = L"\"" + child_exe + L"\" \"" + target_marker + L"\" \"" + target_ready + L"\" \"" +
                             sibling_marker + L"\" \"" + sibling_ready + L"\"";
    if (own_group) {
        host_args += L" group";
    }
    Child host;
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

    Child cli;
    const std::wstring cli_args =
        L"-SIGBREAK " + std::to_wstring(target_pid) + L" --method=helper" + (refused ? L"" : L" --allow-console-wide");
    if (!launch(cli_exe, cli_args, CREATE_NEW_CONSOLE, cli)) {
        std::fprintf(stderr, "could not start the CLI\n");
        return 1;
    }
    const long cli_exit = wait_for_exit(cli, kExitTimeoutMs);
    release(cli);
    Sleep(kSettleMs / 2);

    const bool target_got = GetFileAttributesW(target_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool sibling_got = GetFileAttributesW(sibling_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::printf("mode=%ls cli exit=%ld target=%s sibling=%s\n", mode.c_str(), cli_exit, target_got ? "yes" : "no",
                sibling_got ? "yes" : "no");

    if (refused) {
        CHECK(cli_exit == 6);
        CHECK(!target_got);
        CHECK(!sibling_got);
    } else {
        CHECK(cli_exit == 0);
        CHECK(target_got);
        CHECK(sibling_got == !own_group);
    }

    /* End the children and the host. The target and sibling may already have exited. */
    for (DWORD pid : {target_pid, sibling_pid}) {
        if (HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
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
    std::printf("cli ctrl+break test (%ls) passed\n", mode.c_str());
    return 0;
}
