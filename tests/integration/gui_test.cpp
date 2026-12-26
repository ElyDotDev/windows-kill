/*
 * Integration tests for SIGTERM (graceful close) and SIGKILL (forced kill). Windows only.
 *
 * Usage: wk_gui_test.exe <wk_gui_child.exe> <wk_ctrl_child.exe> <scratch dir>
 */
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "windows_kill.h"
#include "send_helpers.hpp"
#include "test_support.hpp"

using namespace wk_test;

namespace {

/* Starts a GUI child (optionally refusing WM_CLOSE) and returns its PID and handle. */
bool start_gui(const std::wstring& gui_exe, const std::wstring& dir, bool refuse, Child& child, DWORD& pid,
               std::wstring& marker, const wchar_t* mode = nullptr) {
    const std::wstring tag = std::to_wstring(GetTickCount64());
    marker = dir + L"\\gui-marker-" + tag + L".txt";
    const std::wstring ready = dir + L"\\gui-ready-" + tag + L".txt";
    DeleteFileW(marker.c_str());
    DeleteFileW(ready.c_str());
    std::wstring args = L"\"" + marker + L"\" \"" + ready + L"\"" + (refuse ? L" refuse" : L"");
    if (mode != nullptr) {
        args += std::wstring(L" ") + mode;
    }
    if (!launch(gui_exe, args, 0, child)) {
        return false;
    }
    if (!read_pid(ready, kReadyTimeoutMs, pid)) {
        TerminateProcess(child.info.hProcess, 1); /* started, but never ready: not left running */
        release(child);
        return false;
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: wk_gui_test <wk_gui_child.exe> <wk_ctrl_child.exe> <scratch dir>\n");
        return 2;
    }
    const std::wstring gui_exe = argv[1];
    const std::wstring ctrl_exe = argv[2];
    const std::wstring dir = argv[3];

    /* 1. SIGTERM, default methods: the window closes and the process exits 0. */
    {
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, false, child, pid, marker)) {
            wk_result r = send_pid(pid, WK_SIGTERM, nullptr);
            CHECK(r.status == WK_REQUESTED);
            CHECK(r.method_used == WK_METHOD_WINDOW_CLOSE);
            CHECK(WaitForSingleObject(child.info.hProcess, 10000) == WAIT_OBJECT_0);
            DWORD code = 99;
            GetExitCodeProcess(child.info.hProcess, &code);
            CHECK(code == 0);
            CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start GUI child\n");
            ++failures;
        }
    }

    /* 2. SIGTERM to an app that refuses: the request is posted (OK) but the app keeps running. */
    {
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, true, child, pid, marker)) {
            wk_result r = send_pid(pid, WK_SIGTERM, nullptr);
            CHECK(r.status == WK_REQUESTED);
            CHECK(r.method_used == WK_METHOD_WINDOW_CLOSE);
            CHECK(alive_after(child.info.hProcess, 2000));
            CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        } else {
            std::fprintf(stderr, "could not start refusing GUI child\n");
            ++failures;
        }
    }

    /*
     * 3. SIGTERM to a console app with no window: a target-only close event instead. The child's
     *    close handler records it and exits 0. A 32-bit caller can't start a thread in a 64-bit
     *    target, so there KERNEL32_LOOKUP's reason comes back (NOT_SUPPORTED, not NO_WINDOW) and the
     *    child keeps running. The x86 build of this test runs against the 64-bit children for that.
     */
    {
        Child child;
        const std::wstring marker = dir + L"\\ctrl-term.txt";
        const std::wstring ready = dir + L"\\ctrl-term-ready.txt";
        DeleteFileW(marker.c_str());
        DeleteFileW(ready.c_str());
        if (launch(ctrl_exe, L"\"" + marker + L"\" \"" + ready + L"\"", CREATE_NEW_CONSOLE, child)) {
            DWORD pid = 0;
            if (read_pid(ready, kReadyTimeoutMs, pid)) {
                wk_result r = send_pid(pid, WK_SIGTERM, nullptr);
                const bool unreachable = is_wow64(GetCurrentProcess()) && !is_wow64(child.info.hProcess);
                std::printf("SIGTERM to console app%s: status=%d method=%u win32=%u reason=%d\n",
                            unreachable ? " (32-bit caller, 64-bit target)" : "", r.status, r.method_used,
                            r.win32_error, r.reason);
                if (unreachable) {
                    CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
                    CHECK(r.method_used == 0);
                    CHECK(r.reason == WK_REASON_NOT_SUPPORTED);
                    CHECK(alive_after(child.info.hProcess, 1000));
                    CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
                } else {
                    CHECK(r.status == WK_REQUESTED);
                    CHECK(r.method_used == WK_METHOD_WINDOW_CLOSE);
                    CHECK(wait_for_exit(child, 10000) == 0);
                    CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
                }
            } else {
                ++failures;
            }
            TerminateProcess(child.info.hProcess, 1); /* ready or not: never left running */
            release(child);
            DeleteFileW(marker.c_str());
            DeleteFileW(ready.c_str());
        } else {
            ++failures;
        }
    }

    /*
     * 3b. The same with only WINDOW_CLOSE enabled: the close event would start a thread in the
     *     target, which KERNEL32_LOOKUP covers, so nothing is sent and the child keeps running.
     */
    {
        Child child;
        const std::wstring marker = dir + L"\\ctrl-term-narrow.txt";
        const std::wstring ready = dir + L"\\ctrl-term-narrow-ready.txt";
        DeleteFileW(marker.c_str());
        DeleteFileW(ready.c_str());
        if (launch(ctrl_exe, L"\"" + marker + L"\" \"" + ready + L"\"", CREATE_NEW_CONSOLE, child)) {
            DWORD pid = 0;
            if (read_pid(ready, kReadyTimeoutMs, pid)) {
                wk_options opts{sizeof(wk_options), WK_METHOD_WINDOW_CLOSE, 0, 0};
                const wk_result r = send_pid(pid, WK_SIGTERM, &opts);
                CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
                CHECK(r.method_used == 0);
                CHECK(r.reason == WK_REASON_NO_WINDOW);
                CHECK(alive_after(child.info.hProcess, 1000));
                CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
            } else {
                ++failures;
            }
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
            DeleteFileW(ready.c_str());
        } else {
            ++failures;
        }
    }

    /*
     * 3c. SIGTERM to a GUI app whose only window is hidden (a tray app): without WK_FLAG_ALLOW_END_SESSION
     *     nothing is sent and the flag is named; with it, the end-session messages, and the app exits. One
     *     that answers FALSE to WM_QUERYENDSESSION stays.
     */
    {
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"hidden")) {
            wk_result r = send_pid(pid, WK_SIGTERM, nullptr);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_FLAG_REQUIRED);
            CHECK(alive_after(child.info.hProcess, 500));
            wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_END_SESSION, 0};
            r = send_pid(pid, WK_SIGTERM, &opts);
            std::printf("SIGTERM to a hidden-window app: status=%d method=%u reason=%d\n", r.status, r.method_used,
                        r.reason);
            CHECK(r.status == WK_REQUESTED && r.method_used == WK_METHOD_WINDOW_CLOSE);
            CHECK(WaitForSingleObject(child.info.hProcess, 10000) == WAIT_OBJECT_0);
            CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start the hidden GUI child\n");
            ++failures;
        }
        /* A message-only window isn't a window: as with none, no-window, and --allow-thread-quit posts WM_QUIT. */
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"message-only")) {
            wk_result r = send_pid(pid, WK_SIGTERM, nullptr);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_NO_WINDOW);
            CHECK(alive_after(child.info.hProcess, 500));
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_THREAD_QUIT, 0};
            r = send_pid(pid, WK_SIGTERM, &opts);
            std::printf("SIGTERM to an app with only a message-only window: status=%d reason=%d\n", r.status, r.reason);
            CHECK(r.status == WK_REQUESTED && r.method_used == WK_METHOD_WINDOW_CLOSE);
            CHECK(WaitForSingleObject(child.info.hProcess, 10000) == WAIT_OBJECT_0);
            CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start the message-only GUI child\n");
            ++failures;
        }
        /* --allow-thread-quit is never used on an app with windows: a hidden-window app still needs end-session. */
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"hidden")) {
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_THREAD_QUIT, 0};
            const wk_result r = send_pid(pid, WK_SIGTERM, &opts);
            std::printf("SIGTERM --allow-thread-quit to a hidden-window app: status=%d reason=%d\n", r.status,
                        r.reason);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_FLAG_REQUIRED);
            CHECK(alive_after(child.info.hProcess, 500));
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start the hidden GUI child\n");
            ++failures;
        }
        /* Only an owned window visible (a lone dialog): WM_CLOSE skips owned windows, and end-session is for apps with
           only hidden ones, so nothing is asked, even with the flag. */
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"owned")) {
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_END_SESSION, 0};
            const wk_result r = send_pid(pid, WK_SIGTERM, &opts);
            std::printf("SIGTERM to an app with only an owned window: status=%d reason=%d\n", r.status, r.reason);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_NO_WINDOW);
            CHECK(alive_after(child.info.hProcess, 500));
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start the owned-window GUI child\n");
            ++failures;
        }
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"hidden-refuse")) {
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_END_SESSION, 0};
            const wk_result r = send_pid(pid, WK_SIGTERM, &opts);
            CHECK(r.status == WK_REQUESTED);
            CHECK(alive_after(child.info.hProcess, 1000));
            CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        } else {
            std::fprintf(stderr, "could not start the refusing hidden GUI child\n");
            ++failures;
        }
        /* One window agrees, one answers too late: that's a no, so the agreeing one isn't told to close, and
           the whole send keeps within its 5 s per round however the windows answer. */
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"hidden-slow")) {
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_END_SESSION, 0};
            const ULONGLONG start = GetTickCount64();
            const wk_result r = send_pid(pid, WK_SIGTERM, &opts);
            const ULONGLONG took = GetTickCount64() - start;
            std::printf("SIGTERM to a hidden app with a slow window: status=%d took=%llu ms\n", r.status, took);
            /* Requested if the agreeing window was asked first; if the slow one was, it used up the round and the
               send failed. Either way nothing closed. */
            CHECK(r.status == WK_REQUESTED || !wk_succeeded(r.status));
            CHECK(took < 11000);
            CHECK(alive_after(child.info.hProcess, 1000));
            CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        } else {
            std::fprintf(stderr, "could not start the slow hidden GUI child\n");
            ++failures;
        }
    }

    /*
     * 3d. SIGTERM to a GUI program with no window, only a message loop: WK_REASON_NO_WINDOW, and with
     *     WK_FLAG_ALLOW_THREAD_QUIT, WM_QUIT to its thread: the loop ends and it exits on its own.
     */
    {
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"windowless")) {
            wk_result r = send_pid(pid, WK_SIGTERM, nullptr);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_NO_WINDOW);
            CHECK(alive_after(child.info.hProcess, 500));
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_THREAD_QUIT, 0};
            r = send_pid(pid, WK_SIGTERM, &opts);
            std::printf("SIGTERM to a windowless app: status=%d method=%u reason=%d\n", r.status, r.method_used,
                        r.reason);
            CHECK(r.status == WK_REQUESTED && r.method_used == WK_METHOD_WINDOW_CLOSE);
            CHECK(WaitForSingleObject(child.info.hProcess, 10000) == WAIT_OBJECT_0);
            CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            std::fprintf(stderr, "could not start the windowless GUI child\n");
            ++failures;
        }
        /* A window that refuses WM_CLOSE: the flag changes nothing, WM_QUIT is never sent to it. */
        if (start_gui(gui_exe, dir, false, child, pid, marker, L"refuse")) {
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_THREAD_QUIT, 0};
            const wk_result r = send_pid(pid, WK_SIGTERM, &opts);
            CHECK(r.status == WK_REQUESTED);
            CHECK(alive_after(child.info.hProcess, 1000));
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        } else {
            std::fprintf(stderr, "could not start the refusing GUI child\n");
            ++failures;
        }
    }

    /*
     * A console event to a GUI program is delivered, with WK_NOTE_GUI_PROGRAM. With a Ctrl handler of its own, as a
     * Python signal handler has, the handler runs and it exits cleanly; without one, Windows ends it at
     * once (0xC000013A), with no WM_CLOSE: its window refuses that here, so the end can't come from one. Only
     * KERNEL32_LOOKUP reaches a program without a console, and a 32-bit caller can't start a thread in a 64-bit one:
     * there the helper finds no console to attach to, WK_ERR_NOT_ATTACHED (a close event has no helper to try:
     * WK_ERR_METHOD_UNAVAILABLE), and nothing is sent. SIGCLOSE with close_end_ms returns once the program has ended:
     * the note is there all the same.
     */
    const auto console_event = [&](bool handler, wk_signal sig) {
        const char* const name = sig == WK_SIGCLOSE ? "SIGCLOSE with close_end_ms" : "SIGBREAK";
        const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, 0, sig == WK_SIGCLOSE ? 5000u : 0u};
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, !handler, child, pid, marker, handler ? L"ctrl-handler" : nullptr)) {
            wk_result r = send_pid(pid, sig, &opts);
            const bool unreachable = is_wow64(GetCurrentProcess()) && !is_wow64(child.info.hProcess);
            if (unreachable) {
                std::printf("%s to a GUI program %s a Ctrl handler (32-bit caller, 64-bit target): status=%d "
                            "notes=0x%x\n",
                            name, handler ? "with" : "without", r.status, r.notes);
                CHECK(r.status == (sig == WK_SIGCLOSE ? WK_ERR_METHOD_UNAVAILABLE : WK_ERR_NOT_ATTACHED));
                CHECK(r.notes == 0);
                CHECK(alive_after(child.info.hProcess, 1000));
                TerminateProcess(child.info.hProcess, 1);
                release(child);
                DeleteFileW(marker.c_str());
                return;
            }
            CHECK(WaitForSingleObject(child.info.hProcess, 10000) == WAIT_OBJECT_0);
            DWORD code = 99;
            GetExitCodeProcess(child.info.hProcess, &code);
            const bool marked = GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
            std::printf("%s to a GUI program %s a Ctrl handler: status=%d notes=0x%x exit=0x%lX marker=%d\n", name,
                        handler ? "with" : "without", r.status, r.notes, code, marked ? 1 : 0);
            CHECK(r.status == WK_OK && (r.notes & WK_NOTE_GUI_PROGRAM) != 0);
            CHECK(handler ? code == 0 && marked : code == 0xC000013A && !marked);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            ++failures;
        }
    };
    for (const wk_signal sig : {WK_SIGBREAK, WK_SIGCLOSE}) {
        console_event(true, sig);
        console_event(false, sig);
    }

    /* 4. SIGKILL without the opt-in flag: refused, process keeps running. */
    {
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, false, child, pid, marker)) {
            wk_options plain{sizeof(wk_options), WK_METHOD_DEFAULT, 0, 0};
            wk_result r = send_pid(pid, WK_SIGKILL, &plain);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
            CHECK(alive_after(child.info.hProcess, 1000));
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            ++failures;
        }
    }

    /* 5. SIGKILL with the flag: the process is terminated with exit code 1. */
    {
        Child child;
        DWORD pid = 0;
        std::wstring marker;
        if (start_gui(gui_exe, dir, true, child, pid, marker)) {
            wk_options flagged{sizeof(wk_options), WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE, 0};
            wk_result r = send_pid(pid, WK_SIGKILL, &flagged);
            CHECK(r.status == WK_OK);
            CHECK(r.method_used == WK_METHOD_TERMINATE);
            CHECK(WaitForSingleObject(child.info.hProcess, 5000) == WAIT_OBJECT_0);
            DWORD code = 99;
            GetExitCodeProcess(child.info.hProcess, &code);
            CHECK(code == 1);
            release(child);
            DeleteFileW(marker.c_str());
        } else {
            ++failures;
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("graceful and forced termination tests passed\n");
    return 0;
}
