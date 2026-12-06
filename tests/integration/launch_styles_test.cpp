/*
 * Launch-style integration test. Windows only.
 *
 * Usage: wk_launch_test.exe <path to ctrl_child.exe> <scratch directory>
 *
 * Starts ctrl_child in different ways, finds its PID through its ready file, and sends
 * a signal with one method at a time:
 *   shared    - child inherits this process's console (cmd /c, batch file, plain launch)
 *   cmd-start - child started with `cmd /c start`, so it has its own console
 *   detached  - child has no console at all (informational only; expectations not yet known)
 */
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "windows_kill.h"
#include "send_helpers.hpp"
#include "test_support.hpp"

using namespace wk_test;

namespace {


enum class Style { Shared, CmdStart, Detached };

const char* style_name(Style style) {
    switch (style) {
        case Style::Shared:    return "shared-console";
        case Style::CmdStart:  return "cmd-start";
        case Style::Detached:  return "detached";
    }
    return "?";
}

/* Reads the child's PID from its ready file, waiting up to timeout_ms. */

/* Starts the child in the given style. Returns false if the launch itself failed. */
bool launch(Style style, const std::wstring& child_exe, const std::wstring& marker,
            const std::wstring& ready) {
    std::wstring args = L"\"" + child_exe + L"\" \"" + marker + L"\" \"" + ready + L"\"";

    if (style == Style::CmdStart) {
        std::wstring command = L"cmd.exe /c start \"\" /min " + args;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                            &startup, &info)) {
            return false;
        }
        WaitForSingleObject(info.hProcess, 10000); /* cmd exits right after starting the child */
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        return true;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    const DWORD flags = (style == Style::Detached) ? DETACHED_PROCESS : 0;
    std::wstring command = args;
    if (!CreateProcessW(child_exe.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr,
                        nullptr, &startup, &info)) {
        return false;
    }
    /* The child's own process is tracked through the ready file. Keep the handles closed here. */
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return true;
}

/* What each (style, method) pair should do. Detached is informational only. */
enum class Expect { Delivered, Refused, Unknown };

Expect expectation(Style style, wk_method method) {
    if (style == Style::Detached) {
        return Expect::Unknown;
    }
    if (style == Style::Shared && method == WK_METHOD_HELPER_ATTACH) {
        /* The helper refuses to signal a console its caller shares. */
        return Expect::Refused;
    }
    return Expect::Delivered;
}

void run_case(Style style, const std::wstring& child_exe, const std::wstring& dir, wk_signal sig,
              wk_method method) {
    const std::wstring tag = std::to_wstring(GetTickCount64());
    const std::wstring marker = dir + L"\\marker-" + tag + L".txt";
    const std::wstring ready = dir + L"\\ready-" + tag + L".txt";
    DeleteFileW(marker.c_str());
    DeleteFileW(ready.c_str());

    const char* name = style_name(style);
    const Expect expect = expectation(style, method);

    if (!launch(style, child_exe, marker, ready)) {
        std::fprintf(stderr, "%s: could not launch child (error %lu)\n", name, GetLastError());
        ++failures;
        return;
    }

    DWORD pid = 0;
    if (!read_pid(ready, 15000, pid)) {
        std::fprintf(stderr, "%s: child never reported its PID\n", name);
        ++failures;
        return;
    }

    HANDLE child = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE,
                               FALSE, pid);
    if (child == nullptr) {
        std::fprintf(stderr, "%s: could not open child %lu (error %lu)\n", name, pid, GetLastError());
        ++failures;
        return;
    }

    Sleep(kSettleMs); /* let the child install its handler */

    wk_options opts{sizeof(wk_options), method, 0, 0};
    wk_result result = send_pid(pid, sig, &opts);

    if (expect == Expect::Delivered) {
        CHECK(result.status == WK_OK);
        CHECK(result.method_used == method);
        const DWORD wait = WaitForSingleObject(child, 10000);
        DWORD code = 0;
        GetExitCodeProcess(child, &code);
        CHECK(wait == WAIT_OBJECT_0 && code == 0);
        CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
        std::printf("%-15s %-8s %-12s status=%d exit=%lu marker=%s\n", name,
                    method == WK_METHOD_HELPER_ATTACH ? "helper" : "kernel32",
                    sig == WK_SIGBREAK ? "SIGBREAK" : "SIGINT", result.status, code,
                    GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES ? "yes" : "no");
    } else if (expect == Expect::Refused) {
        CHECK(result.status == WK_ERR_METHOD_UNAVAILABLE);
        CHECK(result.method_used == 0);
        CHECK(WaitForSingleObject(child, 1000) == WAIT_TIMEOUT);
        CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
        std::printf("%-15s %-8s %-12s refused as expected (status=%d)\n", name,
                    "helper", sig == WK_SIGBREAK ? "SIGBREAK" : "SIGINT", result.status);
    } else {
        /* Informational: give the child a few seconds, then report whether it actually handled the signal. */
        const bool exited = WaitForSingleObject(child, 3000) == WAIT_OBJECT_0;
        const bool marked = GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
        std::printf("%-15s %-8s %-12s INFO status=%d child_exited=%s marker=%s (not asserted)\n",
                    name, method == WK_METHOD_HELPER_ATTACH ? "helper" : "kernel32",
                    sig == WK_SIGBREAK ? "SIGBREAK" : "SIGINT", result.status,
                    exited ? "yes" : "no", marked ? "yes" : "no");
    }

    TerminateProcess(child, 1);
    CloseHandle(child);
    DeleteFileW(marker.c_str());
    DeleteFileW(ready.c_str());
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: wk_launch_test <ctrl_child.exe> <scratch dir>\n");
        return 2;
    }

    /* The shared-console case needs a console. Under WSL interop this process has none. */
    if (GetConsoleWindow() == nullptr) {
        AllocConsole();
    }

    const std::wstring child_exe = argv[1];
    const std::wstring dir = argv[2];

    const Style styles[] = {Style::Shared, Style::CmdStart, Style::Detached};
    const wk_method methods[] = {WK_METHOD_HELPER_ATTACH, WK_METHOD_KERNEL32_LOOKUP};
    const wk_signal signals[] = {WK_SIGINT, WK_SIGBREAK};

    for (Style style : styles) {
        for (wk_method method : methods) {
            for (wk_signal sig : signals) {
                run_case(style, child_exe, dir, sig, method);
            }
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("launch-style tests passed\n");
    return 0;
}
