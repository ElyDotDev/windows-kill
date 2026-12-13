/*
 * Sibling host. Starts two children that inherit this process's console, then waits.
 *
 * Usage: wk_sibling_host.exe <wk_ctrl_child.exe> <target marker> <target ready>
 *                            <sibling marker> <sibling ready>
 *
 * The children are started directly, not through a shell, so they don't inherit a shell's
 * Ctrl-handling state.
 */
#include <windows.h>

#include <string>

namespace {

bool start_in_this_console(const std::wstring& exe, const std::wstring& marker, const std::wstring& ready,
                           DWORD flags = 0) {
    std::wstring command = L"\"" + exe + L"\" \"" + marker + L"\" \"" + ready + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup,
                        &info)) {
        return false;
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return true;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 6 && argc != 7) {
        return 2;
    }
    /* Optional 7th argument "group": the target gets its own process group, so it can be signaled alone.
       "ignore": both children inherit Ctrl+C turned off (not group leaders, so a Ctrl+Break is console-wide).
       "ignore-alone": only the target, with Ctrl+C turned off; then this host exits, so the target is alone on
       the console (the sibling arguments are ignored). */
    const DWORD target_flags = (argc == 7 && lstrcmpW(argv[6], L"group") == 0) ? CREATE_NEW_PROCESS_GROUP : 0;
    const bool alone = argc == 7 && lstrcmpW(argv[6], L"ignore-alone") == 0;
    if (alone || (argc == 7 && lstrcmpW(argv[6], L"ignore") == 0)) {
        SetConsoleCtrlHandler(nullptr, TRUE);
    }
    if (alone) {
        return start_in_this_console(argv[1], argv[2], argv[3]) ? 0 : 3;
    }
    if (!start_in_this_console(argv[1], argv[2], argv[3], target_flags) ||
        !start_in_this_console(argv[1], argv[4], argv[5])) {
        return 3;
    }
    Sleep(INFINITE);
    return 0;
}
