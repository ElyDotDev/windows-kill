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
 * The cases. Plain: SIGINT with the default methods reaches the target alone. In the others both children
 * ignore Ctrl+C and don't lead a group:
 *   Wide: --break-if-ignored --allow-console-wide through the helper would need a console-wide Ctrl+Break,
 *         which would end the sibling too, so it is refused and nothing is sent.
 *   Fallback: --break-if-ignored with the default methods reaches the target alone; the CLI's line names
 *         SIGBREAK, and a note says why.
 *   Ignored: no flag; the Ctrl+C reaches no handler, and the warning names --break-if-ignored.
 */
enum class Mode { Plain, Wide, Fallback, Ignored };

std::string read_text(const std::wstring& path) {
    std::string text;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        char buffer[4096];
        DWORD read = 0;
        while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read != 0) {
            text.append(buffer, read);
        }
        CloseHandle(file);
    }
    return text;
}

void run_case(const std::wstring& host_exe, const std::wstring& child_exe, const std::wstring& cli_exe,
              const std::wstring& dir, Mode mode) {
    const bool ignoring = mode != Mode::Plain;
    const wchar_t* tags[] = {L"sibling", L"sibling-wide", L"sibling-fb", L"sibling-ign"};
    const std::wstring tag = tags[static_cast<int>(mode)];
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
        L"\" \"" + sibling_marker + L"\" \"" + sibling_ready + L"\"" + (ignoring ? L" ignore" : L"");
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

    /* The CLI runs on its own console, so it is not on the shared console; cmd keeps its output in files. */
    const std::wstring out = dir + L"\\" + tag + L"-out.txt";
    const std::wstring err = dir + L"\\" + tag + L"-err.txt";
    const wchar_t* options[] = {L"-SIGINT ", L"-SIGINT --break-if-ignored --allow-console-wide --method=helper ",
                                L"-SIGINT --break-if-ignored ", L"-SIGINT "};
    const std::wstring args = L"/d /c \"\"" + cli_exe + L"\" " + options[static_cast<int>(mode)] +
                              std::to_wstring(target_pid) + L" > \"" + out + L"\" 2> \"" + err + L"\"\"";
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    Child sender;
    if (!launch(std::wstring(system) + L"\\cmd.exe", args, CREATE_NEW_CONSOLE, sender)) {
        std::fprintf(stderr, "could not start the CLI\n");
        ++failures;
        TerminateProcess(host.info.hProcess, 1);
        release(host);
        return;
    }
    const long sender_exit = wait_for_exit(sender, kExitTimeoutMs); /* -1 if it hung: no case expects that */
    if (sender_exit == -1) {
        TerminateProcess(sender.info.hProcess, 1);
    }
    release(sender);
    Sleep(kSettleMs / 2);

    const bool target_got = GetFileAttributesW(target_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool sibling_got = GetFileAttributesW(sibling_marker.c_str()) != INVALID_FILE_ATTRIBUTES;
    const std::string said = read_text(out);
    const std::string warned = read_text(err);
    switch (mode) {
        case Mode::Plain:
            CHECK(sender_exit == 0 && target_got);
            CHECK(said.find("type: SIGINT") != std::string::npos);
            break;
        case Mode::Wide: /* the CLI's "method unavailable": the Ctrl+Break would have reached the sibling */
            CHECK(sender_exit == 6 && !target_got);
            break;
        case Mode::Fallback:
            CHECK(sender_exit == 0 && target_got);
            CHECK(said.find("type: SIGBREAK") != std::string::npos);
            CHECK(warned.find("Ctrl+Break was sent instead") != std::string::npos);
            break;
        case Mode::Ignored:
            CHECK(sender_exit == 0 && !target_got);
            CHECK(said.find("type: SIGINT") != std::string::npos);
            CHECK(warned.find("--break-if-ignored reaches it") != std::string::npos);
            break;
    }
    CHECK(!sibling_got);
    std::printf("%ls: CLI exit=%ld, target signaled: %s, sibling on the same console signaled: %s\n", tag.c_str(),
                sender_exit, target_got ? "yes" : "no", sibling_got ? "yes" : "no");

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
    for (const Mode mode : {Mode::Plain, Mode::Wide, Mode::Fallback, Mode::Ignored}) {
        run_case(argv[1], argv[2], argv[3], argv[4], mode);
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("sibling test finished\n");
    return 0;
}
