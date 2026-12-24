/*
 * Single-file CLI test. Windows only.
 *
 * Copies windows-kill.exe alone into an empty folder (no windows_kill.dll, no wk-helper-*.exe) and
 * checks that it runs there and is its own native helper:
 *
 *   - --version runs: the library is built in. An argument with an unpaired surrogate is a usage error (1).
 *   - It carries the app icon (icon group 1), as Explorer shows it.
 *   - The helper mode refuses a missing or wrong protocol version (kHelperProtocolMismatch).
 *   - -SIGINT --method=helper reaches a child alone on its console: only the helper mode can do that.
 *   - In a 64-bit x64 build, a 32-bit target: --method=kernel32 needs wk-helper-x86.exe, which isn't
 *     there, so nothing is sent (exit 6); the default methods reach it through the helper mode.
 *   - In a 64-bit x64 build, -SIGCLOSE --close-ends-process when the process couldn't be ended (a stand-in for
 *     wk-helper-x86.exe says so): exit 8 and an error while it runs, exit 0 and no error once it has exited.
 *   - In a 64-bit x64 build, through a symbolic link to the built CLI (as winget makes), the
 *     kernel32 method still finds wk-helper-x86.exe next to the real file. Skipped where this account
 *     can't create a link (no administrator rights or Developer Mode), or without that helper.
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

/* Runs the CLI with its stdout in `out` (a file), with no console; returns its exit code (-1 on a timeout). */
long run_cli_to_file(const std::wstring& exe, const std::wstring& args, const std::wstring& out) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE file = CreateFileW(out.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return -2;
    }
    std::wstring command = L"\"" + exe + L"\" " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = file;
    startup.hStdError = file;
    PROCESS_INFORMATION info{};
    const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                        nullptr, &startup, &info);
    CloseHandle(file);
    if (!started) {
        return -2;
    }
    DWORD code = 0;
    const bool exited = WaitForSingleObject(info.hProcess, kExitTimeoutMs) == WAIT_OBJECT_0;
    if (!exited) {
        TerminateProcess(info.hProcess, 1);
    }
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return exited ? static_cast<long>(code) : -1;
}

/* The start of a file (up to 1023 bytes), which is then deleted; empty if it can't be read. */
std::string take_text(const std::wstring& path) {
    char text[1024] = {0};
    DWORD read = 0;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        ReadFile(file, text, sizeof(text) - 1, &read, nullptr);
        CloseHandle(file);
    }
    DeleteFileW(path.c_str());
    return std::string(text, read);
}

#if defined(_M_X64) || defined(__x86_64__)
/*
 * Starts cmd.exe /k (32-bit) on a console of its own and returns once it has run a command, by then with
 * its own Ctrl+C handler in place. Ctrl+C sent sooner, while it still starts, meets Windows' default
 * handler, which ends it: a fixed wait was not always long enough on a loaded CI machine.
 */
bool start_cmd32(const std::wstring& cmd32, const std::wstring& ready, Child& target) {
    DeleteFileW(ready.c_str());
    if (!launch(cmd32, L"/d /k echo ready>\"" + ready + L"\"", CREATE_NEW_CONSOLE, target)) {
        return false;
    }
    const ULONGLONG deadline = GetTickCount64() + kReadyTimeoutMs;
    while (GetFileAttributesW(ready.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (GetTickCount64() > deadline || WaitForSingleObject(target.info.hProcess, 0) == WAIT_OBJECT_0) {
            TerminateProcess(target.info.hProcess, 1);
            release(target);
            return false;
        }
        Sleep(50);
    }
    Sleep(kSettleMs); /* and back at its prompt */
    return true;
}

void end_process(DWORD pid) {
    if (HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
        TerminateProcess(p, 1);
        CloseHandle(p);
    }
}
#endif

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: wk_cli_single_test <windows-kill.exe> <wk_ctrl_child.exe> <scratch dir>\n");
        return 2;
    }
    /* CTest passes C:/...; a symbolic link's target needs backslashes. */
    std::wstring built_cli = argv[1];
    for (wchar_t& c : built_cli) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    const std::wstring child_exe = argv[2];
    const std::wstring dir = std::wstring(argv[3]) + L"\\single-exe";

    /* An empty folder with only the CLI in it. */
    CreateDirectoryW(dir.c_str(), nullptr);
    for (const wchar_t* name :
         {L"windows_kill.dll", L"wk-helper-x86.exe", L"wk-helper-x64.exe", L"wk-helper-arm64.exe"}) {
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

    /* An argument that isn't valid UTF-16 (an unpaired surrogate) is a usage error: converted, it would be U+FFFD and
       could name another service. */
    const long surrogate = run_cli(cli, std::wstring(L"--service=wk") + static_cast<wchar_t>(0xD800));
    std::printf("unpaired surrogate exit=%ld\n", surrogate);
    CHECK(surrogate == 1);

    /* --json escapes the caller's text: a service named wk"\é (a name the service manager refuses: invalid, error 123)
     * comes back as wk\u0022\u005c\u00e9. */
    const std::wstring json_out = dir + L"\\cli-json-escaped.txt";
    const long escaped = run_cli_to_file(cli, L"--json \"--service=wk\\\"\\\u00e9\"", json_out);
    const std::string json = take_text(json_out);
    std::printf("--json with an odd service name: exit=%ld %s", escaped, json.c_str());
    CHECK(escaped == 2);
    CHECK(json.starts_with("{\"ok\":false,\"requested\":false,\"service\":\"wk\\u0022\\u005c\\u00e9\","));
    CHECK(json.find("\"status\":\"invalid-argument\",\"win32_error\":123,") != std::string::npos);

    /* The app icon is built in: icon group 1, the one Explorer shows. Read as data, so any bitness loads. */
    bool has_icon = false;
    if (HMODULE image =
            LoadLibraryExW(cli.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {
        has_icon = FindResourceW(image, MAKEINTRESOURCEW(1), RT_GROUP_ICON) != nullptr;
        FreeLibrary(image);
    }
    std::printf("icon=%s\n", has_icon ? "yes" : "no");
    CHECK(has_icon);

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
        const std::wstring ready32 = dir + L"\\cmd32-ready.txt";
        Child target;
        if (!start_cmd32(cmd32, ready32, target)) {
            std::fprintf(stderr, "could not start the 32-bit cmd.exe\n");
            return 1;
        }
        const std::wstring pid = std::to_wstring(target.info.dwProcessId);
        const long kernel32_exit = run_cli(cli, L"-SIGINT " + pid + L" --method=kernel32");
        const bool alive = alive_after(target.info.hProcess, 0);
        /* cmd.exe /k at its prompt keeps running after Ctrl+C, so the default send leaves it running too. */
        const long default_exit = run_cli(cli, L"-SIGINT " + pid);
        const bool alive_after_default = alive_after(target.info.hProcess, 500);
        std::printf("32-bit target: --method=kernel32 exit=%ld (alive=%s), default methods exit=%ld (alive=%s)\n",
                    kernel32_exit, alive ? "yes" : "no", default_exit, alive_after_default ? "yes" : "no");
        CHECK(kernel32_exit == 6);
        CHECK(alive);
        CHECK(default_exit == 0);
        end_process(target.info.dwProcessId);
        release(target);

        /* The close event sent, but the process not ended: the stand-in helper leaves it running with 1, and has ended
           it with 2. */
        const std::wstring built_dir = built_cli.substr(0, built_cli.find_last_of(L"\\/") + 1);
        const std::wstring stand_in = dir + L"\\wk-helper-x86.exe";
        CHECK(CopyFileW((built_dir + L"wk_end_failed_helper.exe").c_str(), stand_in.c_str(), FALSE));
        Child close_target;
        if (!start_cmd32(cmd32, ready32, close_target)) {
            std::fprintf(stderr, "could not start the 32-bit cmd.exe for the close check\n");
            return 1;
        }
        const std::wstring close_out = dir + L"\\cli-close.txt";
        const std::wstring close = L"-SIGCLOSE --method=kernel32 --wait=0 " +
                                   std::to_wstring(close_target.info.dwProcessId) + L" --close-ends-process=";
        const long running_exit = run_cli_to_file(cli, close + L"1", close_out);
        const std::string running = take_text(close_out);
        const long gone_exit = run_cli_to_file(cli, close + L"2", close_out);
        const std::string gone = take_text(close_out);
        std::printf("not ended, still running: exit=%ld\n%snot ended, but exited: exit=%ld\n%s", running_exit,
                    running.c_str(), gone_exit, gone.c_str());
        CHECK(running_exit == 8);
        CHECK(running.find("still running and could not be ended (win32 error 5)") != std::string::npos);
        CHECK(gone_exit == 0);
        CHECK(gone.find("Signal sent successfully.") != std::string::npos);
        CHECK(gone.find("has exited.") != std::string::npos);
        CHECK(gone.find("could not be ended") == std::string::npos);
        end_process(close_target.info.dwProcessId);
        release(close_target);
        DeleteFileW(stand_in.c_str());

        /* A link to the built CLI, whose folder has wk-helper-x86.exe: the helper is found next to the real file.
           On a target of its own, so the check doesn't rest on the one above surviving its Ctrl+C. */
        const std::wstring link_dir = dir + L"-link";
        const std::wstring link = link_dir + L"\\windows-kill.exe";
        CreateDirectoryW(link_dir.c_str(), nullptr);
        DeleteFileW(link.c_str());
        constexpr DWORD kAllowUnprivileged = 0x2; /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE (Developer Mode) */
        if (GetFileAttributesW((built_dir + L"wk-helper-x86.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
            std::printf("no wk-helper-x86.exe next to the built CLI: link check skipped\n");
        } else if (!CreateSymbolicLinkW(link.c_str(), built_cli.c_str(), kAllowUnprivileged) &&
                   /* Windows before 10 1703 (Server 2016) refuses that flag: ask again without it. */
                   !(GetLastError() == ERROR_INVALID_PARAMETER &&
                     CreateSymbolicLinkW(link.c_str(), built_cli.c_str(), 0))) {
            std::printf("can't create a symbolic link (error %lu): link check skipped\n", GetLastError());
        } else {
            Child link_target;
            if (!start_cmd32(cmd32, ready32, link_target)) {
                std::fprintf(stderr, "could not start the 32-bit cmd.exe for the link check\n");
                DeleteFileW(link.c_str());
                return 1;
            }
            const long link_exit =
                run_cli(link, L"-SIGINT " + std::to_wstring(link_target.info.dwProcessId) + L" --method=kernel32");
            std::printf("32-bit target through a link: --method=kernel32 exit=%ld\n", link_exit);
            CHECK(link_exit == 0);
            DeleteFileW(link.c_str());
            end_process(link_target.info.dwProcessId);
            release(link_target);
        }
    }
#endif

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("single-file cli test passed\n");
    return 0;
}
