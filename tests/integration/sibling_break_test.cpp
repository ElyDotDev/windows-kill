/*
 * Ctrl+Break targeting experiment. Windows only.
 *
 * A host runs a target and a sibling on one console. The target is started in its own process group
 * when mode is "group". This test sends CTRL_BREAK_EVENT from outside the console, either to the whole
 * console (group id 0) or only to the target's group (group id = target PID), and reports which
 * children received it. It fails unless only the target got it in "group" mode, and both did otherwise.
 *
 * Usage: wk_sibling_break_test.exe <wk_sibling_host.exe> <wk_ctrl_child.exe> <scratch dir> <all|group>
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "test_support.hpp"

using namespace wk_test;

namespace {

BOOL WINAPI swallow(DWORD) {
    return TRUE;
}

/* Attaches to the console of `pid`, generates CTRL_BREAK for `group`, then detaches. */
bool send_break(DWORD pid, DWORD group) {
    FreeConsole();
    if (!AttachConsole(pid)) {
        return false;
    }
    SetConsoleCtrlHandler(swallow, TRUE);
    const bool ok = GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, group) != 0;
    Sleep(200);
    FreeConsole();
    return ok;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 5) {
        std::fprintf(
            stderr,
            "usage: wk_sibling_break_test <wk_sibling_host.exe> <wk_ctrl_child.exe> <scratch dir> <all|group>\n");
        return 2;
    }
    const std::wstring host_exe = argv[1];
    const std::wstring child_exe = argv[2];
    const std::wstring dir = argv[3];
    const std::wstring mode_arg = argv[4];
    /* "group": target has its own group, signaled by group id. "targeted": no own group, but still signaled by group
     * id. "all": group id 0. */
    const bool own_group = mode_arg == L"group";
    const bool targeted = own_group || mode_arg == L"targeted";

    const std::wstring target_marker = dir + L"\\break-target.txt";
    const std::wstring target_ready = dir + L"\\break-target-ready.txt";
    const std::wstring sibling_marker = dir + L"\\break-sibling.txt";
    const std::wstring sibling_ready = dir + L"\\break-sibling-ready.txt";
    for (const std::wstring* path : {&target_marker, &target_ready, &sibling_marker, &sibling_ready}) {
        DeleteFileW(path->c_str());
    }

    Child host;
    const std::wstring host_args = L"\"" + child_exe + L"\" \"" + target_marker + L"\" \"" + target_ready + L"\" \"" +
                                   sibling_marker + L"\" \"" + sibling_ready + L"\" " +
                                   (own_group ? L"group" : L"nogroup");
    if (!launch(host_exe, host_args, CREATE_NEW_CONSOLE, host)) {
        std::fprintf(stderr, "could not start the host\n");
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

    const DWORD group = targeted ? target_pid : 0;
    const bool sent = send_break(target_pid, group);
    Sleep(kSettleMs / 2);

    const bool target_got = GetFileAttributesW(target_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool sibling_got = GetFileAttributesW(sibling_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    /* stdout is detached from the console by send_break, so the result goes to a file. */
    const std::wstring result_path = dir + L"\\break-result-" + mode_arg + L".txt";
    std::FILE* out = nullptr;
    if (_wfopen_s(&out, result_path.c_str(), L"w") == 0 && out != nullptr) {
        /* The mode is "all" or "group": plain ASCII, so a narrowing copy is exact. */
        std::string mode_name;
        for (const wchar_t c : mode_arg) {
            mode_name += static_cast<char>(c);
        }
        std::fprintf(out, "mode=%s send=%s target=%s sibling=%s\n", mode_name.c_str(), sent ? "ok" : "failed",
                     target_got ? "yes" : "no", sibling_got ? "yes" : "no");
        std::fclose(out);
    }
    /* As cli_break_test: a target in its own group gets it alone; group 0, or a non-leader's ID, reaches both. */
    CHECK(sent);
    CHECK(target_got);
    CHECK(sibling_got == !own_group);

    for (DWORD pid : {target_pid, sibling_pid}) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (p != nullptr) {
            TerminateProcess(p, 1);
            CloseHandle(p);
        }
    }
    TerminateProcess(host.info.hProcess, 1);
    release(host);
    return failures == 0 ? 0 : 1;
}
