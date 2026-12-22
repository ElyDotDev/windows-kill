/*
 * Sibling test. Windows only.
 *
 * A host process on its own console starts two children, a target and a sibling, so both share
 * that console. This test process stays on its own console. A separate CLI process sends SIGINT to
 * the target with the default methods. Only the target may receive it: the default reaches the
 * target alone (only WK_FLAG_ALLOW_CONSOLE_WIDE reaches the whole console), although the sibling shares its console.
 * The test process itself is not on that console, so it must survive.
 *
 * Usage: wk_sibling_test.exe <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> <scratch dir>
 */
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "test_support.hpp"
#include "windows_kill.h"

using namespace wk_test;

namespace {

/*
 * The cases. Plain: SIGINT with the default methods reaches the target alone. In the others both children
 * ignore Ctrl+C and don't lead a group:
 *   Wide: --break-if-ctrl-c-ignored --allow-console-wide through the helper would need a console-wide Ctrl+Break,
 *         which would end the sibling too, so it is refused and nothing is sent.
 *   Fallback: --break-if-ctrl-c-ignored with the default methods reaches the target alone; the CLI's line names
 *         SIGBREAK, and a note says why.
 *   Ignored: no flag; the Ctrl+C reaches no handler, and the warning names --break-if-ctrl-c-ignored.
 *   Alone: the target only, alone on its console, ignoring Ctrl+C. --break-if-ctrl-c-ignored --method=helper: the
 *         helper would send the Ctrl+Break console-wide, so a process joining at that moment could get it.
 *         The substituted Ctrl+Break uses only methods that address the target, so nothing is sent (exit 6).
 */
enum class Mode { Plain, Wide, Fallback, Ignored, Alone };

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

/* An inheritable handle to a new file at path, for a child's stdout or stderr. */
HANDLE create_capture(const std::wstring& path) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    return CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, 0, nullptr);
}

/*
 * The CLI on a new console (minimized, as launch() does), with its stdout and stderr in files. Started
 * directly, not through cmd /c, so nothing in a path is expanded, and a timeout can end the CLI itself.
 * Only the two file handles are inherited.
 */
bool launch_capturing(const std::wstring& exe, const std::wstring& args, HANDLE out, HANDLE err, Child& child) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> buffer(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) {
        return false;
    }
    HANDLE inherited[] = {out, err};
    bool started = false;
    if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                                  nullptr, nullptr)) {
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow = SW_SHOWMINNOACTIVE;
        startup.StartupInfo.hStdOutput = out;
        startup.StartupInfo.hStdError = err;
        std::wstring command = L"\"" + exe + L"\" " + args;
        started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                 CREATE_NEW_CONSOLE | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                 &startup.StartupInfo, &child.info) != 0;
        child.started = started;
    }
    DeleteProcThreadAttributeList(attributes);
    return started;
}

void run_case(const std::wstring& host_exe, const std::wstring& child_exe, const std::wstring& cli_exe,
              const std::wstring& dir, Mode mode) {
    const bool ignoring = mode != Mode::Plain;
    const bool alone = mode == Mode::Alone;
    const wchar_t* tags[] = {L"sibling", L"sibling-wide", L"sibling-fb", L"sibling-ign", L"sibling-alone"};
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
    const std::wstring host_args = L"\"" + child_exe + L"\" \"" + target_marker + L"\" \"" + target_ready + L"\" \"" +
                                   sibling_marker + L"\" \"" + sibling_ready + L"\"" +
                                   (alone      ? L" ignore-alone"
                                    : ignoring ? L" ignore"
                                               : L"");
    if (!launch(host_exe, host_args, CREATE_NEW_CONSOLE, host)) {
        std::fprintf(stderr, "could not start the host console\n");
        ++failures;
        return;
    }

    DWORD target_pid = 0;
    DWORD sibling_pid = 0;
    if (!read_pid(target_ready, kReadyTimeoutMs, target_pid) ||
        (!alone && !read_pid(sibling_ready, kReadyTimeoutMs, sibling_pid))) {
        std::fprintf(stderr, "target or sibling did not start\n");
        ++failures;
        TerminateProcess(host.info.hProcess, 1);
        release(host);
        return;
    }
    if (alone) {
        CHECK(wait_for_exit(host, kExitTimeoutMs) == 0); /* the host leaves; the target is alone on the console */
    }

    /* The CLI runs on its own console, so it is not on the shared console. */
    const std::wstring out = dir + L"\\" + tag + L"-out.txt";
    const std::wstring err = dir + L"\\" + tag + L"-err.txt";
    const wchar_t* options[] = {L"-SIGINT ", L"-SIGINT --break-if-ctrl-c-ignored --allow-console-wide --method=helper ",
                                L"-SIGINT --break-if-ctrl-c-ignored ", L"-SIGINT ",
                                L"-SIGINT --break-if-ctrl-c-ignored --method=helper "};
    const std::wstring args = options[static_cast<int>(mode)] + std::to_wstring(target_pid);
    HANDLE out_file = create_capture(out);
    HANDLE err_file = create_capture(err);
    Child sender;
    const bool launched = out_file != INVALID_HANDLE_VALUE && err_file != INVALID_HANDLE_VALUE &&
                          launch_capturing(cli_exe, args, out_file, err_file, sender);
    const DWORD launch_error = launched ? 0 : GetLastError(); /* before CloseHandle can change it */
    for (HANDLE file : {out_file, err_file}) {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file); /* the CLI holds its own copies */
        }
    }
    if (!launched) {
        std::fprintf(stderr, "could not start the CLI (error %lu)\n", launch_error);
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
            CHECK(warned.find("--break-if-ctrl-c-ignored reaches it") != std::string::npos);
            break;
        case Mode::Alone: /* the helper is the only method given, and the fallback can't use it */
            CHECK(sender_exit == 6 && !target_got);
            break;
    }
    CHECK(!sibling_got);
    std::printf("%ls: CLI exit=%ld, target signaled: %s, sibling on the same console signaled: %s\n", tag.c_str(),
                sender_exit, target_got ? "yes" : "no", sibling_got ? "yes" : "no");

    /* End the children and the host. The sibling and target may already have exited. */
    for (const DWORD pid : {target_pid, sibling_pid}) {
        if (pid == 0) {
            continue;
        }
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
        std::fprintf(
            stderr,
            "usage: wk_sibling_test <wk_sibling_host.exe> <wk_ctrl_child.exe> <windows-kill.exe> <scratch dir>\n");
        return 2;
    }
    for (const Mode mode : {Mode::Plain, Mode::Wide, Mode::Fallback, Mode::Ignored, Mode::Alone}) {
        run_case(argv[1], argv[2], argv[3], argv[4], mode);
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("sibling test finished\n");
    return 0;
}
