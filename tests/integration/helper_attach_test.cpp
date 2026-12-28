/*
 * Integration test for the HELPER_ATTACH method. Windows only.
 *
 * Usage: helper_attach_test.exe <path to ctrl_child.exe> <scratch directory>
 *
 * For each signal it starts ctrl_child in its own console, sends the signal with
 * only HELPER_ATTACH enabled, and checks that the child saw it and exited 0.
 */
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include "windows_kill.h"
#include "windows_kill.hpp"
#include "../../src/common/helper_codes.hpp"
#include "send_helpers.hpp"
#include "test_support.hpp"

using namespace wk_test;

namespace {

/*
 * A child in its own console, so it can't share the test driver's console. Returns once the child
 * has installed its Ctrl handler (it writes a ready file then), so a signal can't beat the handler.
 */
bool start_child(const std::wstring& child_exe, const std::wstring& marker, Child& child, bool stay = false) {
    const std::wstring ready = marker + L".ready";
    DeleteFileW(ready.c_str());
    const std::wstring args = std::wstring(stay ? L"--stay " : L"") + L"\"" + marker + L"\" \"" + ready + L"\"";
    if (!launch(child_exe, args, CREATE_NEW_CONSOLE, child)) {
        return false;
    }
    DWORD pid = 0;
    const bool ready_ok = read_pid(ready, kReadyTimeoutMs, pid);
    DeleteFileW(ready.c_str());
    if (!ready_ok) {
        std::fprintf(stderr, "child did not report ready\n");
        TerminateProcess(child.info.hProcess, 1);
        release(child);
        return false;
    }
    return true;
}

/*
 * KERNEL32_LOOKUP works for same-bitness targets, and for 32-bit (WOW64) targets from a 64-bit
 * caller (via the 32-bit helper). A 32-bit caller can't reach a 64-bit target.
 */
bool kernel32_supported(HANDLE target) {
    const bool caller_wow64 = is_wow64(GetCurrentProcess());
    const bool target_wow64 = is_wow64(target);
    return caller_wow64 == target_wow64 || (!caller_wow64 && target_wow64);
}

void test_signal(const std::wstring& child_exe, const std::wstring& dir, wk_signal sig, wk_method method,
                 const char* name) {
    const std::wstring marker = dir + L"\\marker-" + std::to_wstring(GetTickCount64()) + L".txt";
    DeleteFileW(marker.c_str());

    Child child;
    if (!start_child(child_exe, marker, child)) {
        std::fprintf(stderr, "could not start child for %s (error %lu)\n", name, GetLastError());
        ++failures;
        return;
    }

    /* If the child already exited, a failed attach means nothing about the console. Say so. */
    if (WaitForSingleObject(child.info.hProcess, 0) != WAIT_TIMEOUT) {
        std::fprintf(stderr, "%s: child already exited before the send (exit %ld)\n", name, wait_for_exit(child, 0));
    }

    if (method == WK_METHOD_KERNEL32_LOOKUP && !kernel32_supported(child.info.hProcess)) {
        /* Unsupported pair: must skip (not crash the target) and leave the child running. */
        wk_options skip_opts{sizeof(wk_options), method, 0, 0};
        wk_result skipped = send_pid(static_cast<uint32_t>(child.info.dwProcessId), sig, &skip_opts);
        CHECK(skipped.status == WK_ERR_METHOD_UNAVAILABLE);
        CHECK(skipped.method_used == 0);
        CHECK(WaitForSingleObject(child.info.hProcess, 1000) == WAIT_TIMEOUT);
        CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
        TerminateProcess(child.info.hProcess, 1);
        release(child);
        DeleteFileW(marker.c_str());
        return;
    }

    wk_options opts{sizeof(wk_options), method, 0, 0};
    wk_result result = send_pid(static_cast<uint32_t>(child.info.dwProcessId), sig, &opts);

    CHECK(result.status == WK_OK);
    CHECK(result.method_used == method);
    CHECK(result.notes == 0); /* the child is alone on its console and nothing joins it */
    if (result.status != WK_OK) {
        std::fprintf(stderr, "%s: status=%d win32_error=%u reason=%d (%s)\n", name, result.status, result.win32_error,
                     result.reason, wk_reason_string(result.reason));
    }

    const long exit_code = wait_for_exit(child, 10000);
    CHECK(exit_code == 0);
    if (exit_code != 0) {
        std::fprintf(stderr, "%s: child exit code %ld\n", name, exit_code);
    }

    CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
    release(child);
    DeleteFileW(marker.c_str());
}

/*
 * An allow flag alone enables its method with the default method list, and does not override a
 * narrowed list. Checked with SIGKILL, whose method (terminate) is not in the default list.
 */
void test_allow_flag_alone(const std::wstring& child_exe, const std::wstring& dir) {
    const std::wstring marker = dir + L"\\marker-flag.txt";
    Child child;
    if (!start_child(child_exe, marker, child)) {
        std::fprintf(stderr, "could not start child for the allow-flag test\n");
        ++failures;
        return;
    }
    const uint32_t pid = static_cast<uint32_t>(child.info.dwProcessId);

    /* Narrowed to helper: the flag does not add terminate, so nothing runs and the child lives. */
    wk_options narrowed{sizeof(wk_options), WK_METHOD_HELPER_ATTACH, WK_FLAG_ALLOW_TERMINATE, 0};
    const wk_result refused = send_pid(pid, WK_SIGKILL, &narrowed);
    CHECK(refused.status == WK_ERR_METHOD_UNAVAILABLE);
    /* Without the flag the reason is the same, as adding it doesn't help. */
    narrowed.flags = 0;
    const wk_result no_flag = send_pid(pid, WK_SIGKILL, &narrowed);
    CHECK(refused.reason == WK_REASON_NOT_SUPPORTED && no_flag.reason == WK_REASON_NOT_SUPPORTED);
    CHECK(WaitForSingleObject(child.info.hProcess, 500) == WAIT_TIMEOUT);

    /* Terminate is for SIGKILL only: SIGINT through it alone is refused, and the child lives. */
    wk_options terminate_only{sizeof(wk_options), WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE, 0};
    CHECK(send_pid(pid, WK_SIGINT, &terminate_only).status == WK_ERR_METHOD_UNAVAILABLE);
    CHECK(WaitForSingleObject(child.info.hProcess, 500) == WAIT_TIMEOUT);

    /* Default list plus the flag: terminate runs. */
    wk_options flag_only{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    const wk_result killed = send_pid(pid, WK_SIGKILL, &flag_only);
    CHECK(killed.status == WK_OK);
    CHECK(killed.method_used == WK_METHOD_TERMINATE);
    CHECK(WaitForSingleObject(child.info.hProcess, 5000) == WAIT_OBJECT_0);

    TerminateProcess(child.info.hProcess, 1);
    release(child);
    DeleteFileW(marker.c_str());
}

/*
 * SIGCLOSE through KERNEL32_LOOKUP: CTRL_CLOSE_EVENT reaches the target's handler. The child's
 * handler returns TRUE and the child keeps running (--stay), so:
 *   - by default the close is delivered and the child is still running afterwards;
 *   - with close_end_ms it is ended after the handler, with STATUS_CONTROL_C_EXIT.
 * A caller that can't reach the target this way (32-bit caller, 64-bit target) gets no method, nor for SIGSHUTDOWN.
 */
void test_close_event(const std::wstring& child_exe, const std::wstring& dir) {
    for (const bool end_process : {false, true}) {
        const std::wstring marker = dir + L"\\marker-close-event.txt";
        DeleteFileW(marker.c_str());
        Child child;
        if (!start_child(child_exe, marker, child, true)) {
            std::fprintf(stderr, "could not start child for the close event\n");
            ++failures;
            return;
        }
        const uint32_t pid = static_cast<uint32_t>(child.info.dwProcessId);
        wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, 0, end_process ? 5000u : 0u};
        const ULONGLONG start = GetTickCount64();
        const wk_result result = send_pid(pid, WK_SIGCLOSE, &opts);
        const ULONGLONG took = GetTickCount64() - start;
        std::printf("close event (ends_process=%d): status=%d method=%u win32=%u reason=%d took=%llums\n",
                    end_process ? 1 : 0, result.status, result.method_used, result.win32_error, result.reason, took);

        if (!kernel32_supported(child.info.hProcess)) {
            CHECK(result.status == WK_ERR_METHOD_UNAVAILABLE);
            /* SIGSHUTDOWN is kernel32's alone too: refused the same way. */
            CHECK(send_pid(pid, WK_SIGSHUTDOWN, nullptr).status == WK_ERR_METHOD_UNAVAILABLE);
            CHECK(WaitForSingleObject(child.info.hProcess, 1000) == WAIT_TIMEOUT);
        } else {
            CHECK(result.status == WK_OK);
            CHECK(result.method_used == WK_METHOD_KERNEL32_LOOKUP);
            CHECK(result.win32_error == 0);
            if (end_process) {
                /* Ended within the handler wait (5 s), with the exit code of a console close. */
                CHECK(static_cast<DWORD>(wait_for_exit(child, 2000)) == 0xC000013Au);
                CHECK(took < 7000);
            } else {
                Sleep(1500);
                CHECK(WaitForSingleObject(child.info.hProcess, 0) == WAIT_TIMEOUT);
                CHECK(took < 2000);
            }
            CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
        }
        TerminateProcess(child.info.hProcess, 1);
        release(child);
        DeleteFileW(marker.c_str());
    }
}

/* A real send through the C++ wrapper: delivered, then a stale PID throws wk::error. */
void test_cpp_wrapper(const std::wstring& child_exe, const std::wstring& dir) {
    const std::wstring marker = dir + L"\\marker-cpp.txt";
    DeleteFileW(marker.c_str());
    Child child;
    if (!start_child(child_exe, marker, child)) {
        std::fprintf(stderr, "could not start child for the C++ wrapper test\n");
        ++failures;
        return;
    }
    const auto pid = static_cast<std::uint32_t>(child.info.dwProcessId);
    try {
        /* Traced to a function that throws: the send isn't disturbed. */
        int traced = 0;
        wk::set_trace([&traced, pid](const wk::trace_event& e) {
            traced += e.pid == pid && e.signal == wk::signal::sigint && e.method == wk::method::helper_attach &&
                              e.outcome == wk::trace_outcome::delivered
                          ? 1
                          : 0;
            throw std::runtime_error("from the trace's callback");
        });
        const wk::result r = wk::try_send(pid, wk::signal::sigint, {wk::method::helper_attach, wk::flag::debug_trace});
        wk::set_trace(nullptr);
        CHECK(r.status == wk::status::ok);
        CHECK(r.method_used == wk::method::helper_attach);
        CHECK(traced == 1);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "the traced send threw: %s\n", e.what());
        ++failures;
    }
    CHECK(wait_for_exit(child, 10000) == 0);
    CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
    release(child);
    DeleteFileW(marker.c_str());

    /* The child has exited and its PID is no longer valid (or was reused); the send must not succeed. */
    bool thrown = false;
    try {
        wk::send(0x7FFFFFF0u, wk::signal::sigint, {wk::method::helper_attach});
    } catch (const wk::error& e) {
        thrown = true;
        CHECK(e.status() != wk::status::ok);
    }
    CHECK(thrown);
}

void test_nonexistent_pid() {
    /* PID 0 is always rejected by the API before any method runs. */
    wk_options opts{sizeof(wk_options), WK_METHOD_HELPER_ATTACH, 0, 0};
    wk_result result = send_pid(0, WK_SIGINT, &opts);
    CHECK(result.status == WK_ERR_INVALID_ARGUMENT);

    /* A PID that doesn't exist must not report success. */
    wk_result missing = send_pid(0x7FFFFFF0u, WK_SIGINT, &opts);
    CHECK(missing.status != WK_OK);
}

} // namespace

/*
 * wk_send_handle takes the caller's handle: it signals the process behind it, reports an exited
 * process as gone (the handle keeps its PID from being reused), and leaves the handle open.
 */
void test_send_handle(const std::wstring& child_exe, const std::wstring& dir) {
    const std::wstring marker = dir + L"\\marker-handle.txt";
    DeleteFileW(marker.c_str());
    Child child;
    if (!start_child(child_exe, marker, child)) {
        std::fprintf(stderr, "could not start child for send_handle\n");
        ++failures;
        return;
    }
    wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, 0, 0};
    const wk_result sent = send_handle(child.info.hProcess, WK_SIGINT, &opts);
    std::printf("send_handle: status=%d method=%u win32=%u\n", sent.status, sent.method_used, sent.win32_error);
    CHECK(sent.status == WK_OK);
    CHECK(wait_for_exit(child, 10000) == 0);
    CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);

    /* The process has exited, but the handle is still open: gone, not someone else's PID. */
    CHECK(send_handle(child.info.hProcess, WK_SIGINT, &opts).status == WK_ERR_NO_SUCH_PROCESS);
    DWORD flags = 0;
    CHECK(GetHandleInformation(child.info.hProcess, &flags) != FALSE); /* not closed by the library */
    CHECK(send_handle(nullptr, WK_SIGINT, &opts).status == WK_ERR_INVALID_ARGUMENT);
    release(child);
    DeleteFileW(marker.c_str());
}

/* Runs the native helper next to this test with `args`; returns its exit code, or 1 if it didn't run. */
DWORD run_native_helper(const std::wstring& args) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring path = self;
    path = path.substr(0, path.find_last_of(L'\\') + 1);
#if defined(_M_ARM64) || defined(__aarch64__)
    path += L"wk-helper-arm64.exe";
#elif defined(_WIN64)
    path += L"wk-helper-x64.exe";
#else
    path += L"wk-helper-x86.exe";
#endif
    std::wstring command = L"\"" + path + L"\" " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &info)) {
        return 1;
    }
    DWORD code = 1;
    if (WaitForSingleObject(info.hProcess, 10000) == WAIT_OBJECT_0) {
        GetExitCodeProcess(info.hProcess, &code);
    } else {
        TerminateProcess(info.hProcess, 1);
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return code;
}

/*
 * The helper checks the protocol version before anything else. Another version, or v1-style
 * arguments with no version, exit with kHelperProtocolMismatch (0xFFFF0004). The target PID here is
 * this process, so a helper that went ahead would show up as a Ctrl event or a different code.
 */
void test_helper_protocol() {
    const std::wstring self = std::to_wstring(GetCurrentProcessId());
    const std::wstring current = std::to_wstring(wk::common::kHelperProtocol);
    const std::wstring next = std::to_wstring(wk::common::kHelperProtocol + 1);
    CHECK(run_native_helper(next + L" console " + self + L" 0 " + self) == wk::common::kHelperProtocolMismatch);
    CHECK(run_native_helper(L"1 console " + self + L" 0 " + self) ==
          wk::common::kHelperProtocolMismatch); /* the previous version */
    CHECK(run_native_helper(L"console " + self + L" 0 " + self) == wk::common::kHelperProtocolMismatch);
    CHECK(run_native_helper(L"") == wk::common::kHelperProtocolMismatch);
    /* The right version gets past the check: bad arguments after it are the usage error, marked. */
    CHECK(run_native_helper(current + L" console 0 0 " + self) == wk::common::helper_error_code(87));
    /* PID 4, or one 4 doesn't divide; a sixth argument for anything but kernel32's close-and-end. */
    CHECK(run_native_helper(current + L" console 4 0 " + self) == wk::common::helper_error_code(87));
    CHECK(run_native_helper(current + L" console 5 0 " + self) == wk::common::helper_error_code(87));
    CHECK(run_native_helper(current + L" console " + self + L" 0 " + self + L" 5000") ==
          wk::common::helper_error_code(87));
    CHECK(run_native_helper(current + L" kernel32 " + self + L" 0 " + self + L" 5000") ==
          wk::common::helper_error_code(87));
}

/*
 * The native helper's kernel32 mode, run directly: the library uses it only for a 32-bit target of a 64-bit
 * caller, or where CtrlRoutine isn't exported, so the sends above never reach it. Ctrl+C ends the child;
 * close-and-end delivers the close to a child that stays, then ends it as a console close would.
 */
void test_helper_kernel32(const std::wstring& child_exe, const std::wstring& dir) {
    const std::wstring head = std::to_wstring(wk::common::kHelperProtocol) + L" kernel32 ";
    const std::wstring self = std::to_wstring(GetCurrentProcessId());
    for (const bool close_and_end : {false, true}) {
        const std::wstring marker = dir + L"\\marker-helper-kernel32.txt";
        DeleteFileW(marker.c_str());
        Child child;
        if (!start_child(child_exe, marker, child, close_and_end)) {
            std::fprintf(stderr, "could not start child for the helper's kernel32 mode\n");
            ++failures;
            return;
        }
        if (is_wow64(child.info.hProcess) != is_wow64(GetCurrentProcess())) {
            /* The native helper can't reach another architecture's child (the library uses wk-helper-x86.exe). */
            std::printf("helper kernel32: skipped, the child is another architecture\n");
            TerminateProcess(child.info.hProcess, 1);
            release(child);
            DeleteFileW(marker.c_str());
            return;
        }
        const std::wstring pid = std::to_wstring(child.info.dwProcessId);
        const DWORD code =
            close_and_end
                ? run_native_helper(head + pid + L" " + std::to_wstring(wk::common::kHelperEventCloseAndEnd) + L" " +
                                    self + L" 5000")
                : run_native_helper(head + pid + L" " + std::to_wstring(wk::common::kHelperEventCtrlC) + L" " + self);
        const DWORD exit_code = static_cast<DWORD>(wait_for_exit(child, 10000));
        std::printf("helper kernel32 (close_and_end=%d): helper exit 0x%08lX, child exit 0x%08lX\n",
                    close_and_end ? 1 : 0, static_cast<unsigned long>(code), static_cast<unsigned long>(exit_code));
        CHECK(code == wk::common::kHelperSent);
        CHECK(exit_code == (close_and_end ? 0xC000013Au : 0u));
        CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);
        TerminateProcess(child.info.hProcess, 1);
        release(child);
        DeleteFileW(marker.c_str());
    }
}

/*
 * wk_set_helper_dir: with an empty folder set, the helper method finds no helper (and the child is left
 * alone); with a folder holding a copy of the helper, it works; NULL goes back to the library's folder.
 */
void test_helper_dir(const std::wstring& child_exe, const std::wstring& dir) {
#if defined(_M_ARM64) || defined(__aarch64__)
    const wchar_t* const helper = L"wk-helper-arm64.exe";
#elif defined(_WIN64)
    const wchar_t* const helper = L"wk-helper-x64.exe";
#else
    const wchar_t* const helper = L"wk-helper-x86.exe";
#endif
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring own = self;
    own.resize(own.find_last_of(L'\\') + 1);
    const std::wstring empty = dir + L"\\helper-dir-empty";
    const std::wstring copied = dir + L"\\helper-dir-copy";
    CreateDirectoryW(empty.c_str(), nullptr);
    CreateDirectoryW(copied.c_str(), nullptr);
    CHECK(CopyFileW((own + helper).c_str(), (copied + L"\\" + helper).c_str(), FALSE));

    const std::wstring marker = dir + L"\\marker-helper-dir.txt";
    DeleteFileW(marker.c_str());
    Child child;
    if (!start_child(child_exe, marker, child)) {
        std::fprintf(stderr, "could not start child for the helper folder test\n");
        ++failures;
        return;
    }
    const uint32_t pid = static_cast<uint32_t>(child.info.dwProcessId);
    const wk_options opts{sizeof(wk_options), WK_METHOD_HELPER_ATTACH, 0, 0};

    CHECK(wk_set_helper_dir(empty.c_str()) == WK_OK);
    const wk_result missing = send_pid(pid, WK_SIGINT, &opts);
    CHECK(missing.status == WK_ERR_METHOD_UNAVAILABLE && missing.reason == WK_REASON_HELPER_MISSING);
    CHECK(WaitForSingleObject(child.info.hProcess, 500) == WAIT_TIMEOUT);

    CHECK(wk_set_helper_dir(copied.c_str()) == WK_OK);
    const wk_result sent = send_pid(pid, WK_SIGINT, &opts);
    CHECK(sent.status == WK_OK && sent.method_used == WK_METHOD_HELPER_ATTACH);
    CHECK(wait_for_exit(child, 10000) == 0);
    std::printf("helper folder: empty status=%d reason=%d, copy status=%d\n", missing.status, missing.reason,
                sent.status);
    release(child);
    DeleteFileW(marker.c_str());
    CHECK(wk_set_helper_dir(nullptr) == WK_OK);

    /*
     * A helper that can't start is missing, with the reason in win32_error: a folder that doesn't exist (3), a damaged
     * file (193, "not a valid Win32 application"). A helper of another version answers with
     * the mismatch code: helper-mismatch. Nothing is sent. Then that helper, planted where a search would find it,
     * isn't run.
     */
    const std::wstring damaged = dir + L"\\helper-dir-damaged";
    const std::wstring old = dir + L"\\helper-dir-old";
    CreateDirectoryW(damaged.c_str(), nullptr);
    CreateDirectoryW(old.c_str(), nullptr);
    /* A file that isn't a program: a DLL. Not a made-up one: Windows takes a file without a valid PE header for a
       16-bit program, and may wait on an error box no one can close (Server 2025 did). */
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    CHECK(CopyFileW((std::wstring(system) + L"\\kernel32.dll").c_str(), (damaged + L"\\" + helper).c_str(), FALSE));
    CHECK(CopyFileW((own + L"wk_old_helper.exe").c_str(), (old + L"\\" + helper).c_str(), FALSE));
    Child target;
    if (start_child(child_exe, marker, target)) {
        const uint32_t target_pid = static_cast<uint32_t>(target.info.dwProcessId);
        struct Case {
            std::wstring folder;
            wk_reason reason;
            uint32_t win32_error;
        };
        const Case cases[] = {{dir + L"\\helper-dir-none", WK_REASON_HELPER_MISSING, ERROR_PATH_NOT_FOUND},
                              {damaged, WK_REASON_HELPER_MISSING, ERROR_BAD_EXE_FORMAT},
                              {old, WK_REASON_HELPER_MISMATCH, 0}};
        for (const Case& c : cases) {
            CHECK(wk_set_helper_dir(c.folder.c_str()) == WK_OK);
            const wk_result r = send_pid(target_pid, WK_SIGINT, &opts);
            std::printf("helper in %ls: status=%d reason=%d win32=%u\n", c.folder.c_str(), r.status, r.reason,
                        r.win32_error);
            CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE && r.reason == c.reason);
            CHECK(c.reason != WK_REASON_HELPER_MISSING || r.win32_error == c.win32_error);
        }
        CHECK(wk_set_helper_dir(nullptr) == WK_OK);
        CHECK(WaitForSingleObject(target.info.hProcess, 500) == WAIT_TIMEOUT); /* never signaled */

        /* A planted helper (the old one) in the current folder and first on PATH is never run: the library's is. */
        wchar_t cwd[MAX_PATH] = {0};
        GetCurrentDirectoryW(MAX_PATH, cwd);
        std::wstring path(32767, L'\0');
        path.resize(GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size())));
        CHECK(SetCurrentDirectoryW(old.c_str()));
        CHECK(SetEnvironmentVariableW(L"PATH", (old + L";" + path).c_str()));
        const wk_result planted = send_pid(target_pid, WK_SIGINT, &opts);
        SetCurrentDirectoryW(cwd);
        SetEnvironmentVariableW(L"PATH", path.c_str());
        std::printf("planted helper in the current folder and PATH: status=%d method=%u\n", planted.status,
                    planted.method_used);
        CHECK(planted.status == WK_OK && planted.method_used == WK_METHOD_HELPER_ATTACH);
        CHECK(wait_for_exit(target, 10000) == 0);
        TerminateProcess(target.info.hProcess, 1);
        release(target);
        DeleteFileW(marker.c_str());
    } else {
        std::fprintf(stderr, "could not start child for the helper start tests\n");
        ++failures;
    }

    /*
     * A helper that never finishes is ended after the helper timeout, and the call reports a system error with
     * ERROR_TIMEOUT: it may have sent the signal, so no other method runs. This one sent nothing. First with
     * wk_set_helper_timeout's 1500 ms, then, after 0 put it back, with the default 10 s.
     */
    const std::wstring stuck = dir + L"\\helper-dir-stuck";
    CreateDirectoryW(stuck.c_str(), nullptr);
    CHECK(CopyFileW((own + L"wk_stuck_helper.exe").c_str(), (stuck + L"\\" + helper).c_str(), FALSE));
    Child alive;
    if (!start_child(child_exe, marker, alive)) {
        std::fprintf(stderr, "could not start child for the stuck helper test\n");
        ++failures;
        return;
    }
    CHECK(wk_set_helper_dir(stuck.c_str()) == WK_OK);
    CHECK(wk_set_helper_timeout(1500) == WK_OK);
    const ULONGLONG short_began = GetTickCount64();
    const wk_result short_out = send_pid(static_cast<uint32_t>(alive.info.dwProcessId), WK_SIGINT, &opts);
    const ULONGLONG short_took = GetTickCount64() - short_began;
    CHECK(wk_set_helper_timeout(0) == WK_OK);
    std::printf("stuck helper, 1500 ms timeout: status=%d win32=%u took=%llums\n", short_out.status,
                short_out.win32_error, short_took);
    CHECK(short_out.status == WK_ERR_SYSTEM && short_out.win32_error == wk::common::kWinErrorTimeout);
    CHECK(short_took >= 1400 && short_took < 8000);
    const ULONGLONG began = GetTickCount64();
    const wk_result timed_out = send_pid(static_cast<uint32_t>(alive.info.dwProcessId), WK_SIGINT, &opts);
    const ULONGLONG took = GetTickCount64() - began;
    CHECK(wk_set_helper_dir(nullptr) == WK_OK);
    std::printf("stuck helper: status=%d method=%u win32=%u took=%llums\n", timed_out.status, timed_out.method_used,
                timed_out.win32_error, took);
    CHECK(timed_out.status == WK_ERR_SYSTEM && timed_out.method_used == WK_METHOD_HELPER_ATTACH);
    CHECK(timed_out.win32_error == wk::common::kWinErrorTimeout);
    CHECK(took >= 9000 && took < 20000);
    CHECK(WaitForSingleObject(alive.info.hProcess, 0) == WAIT_TIMEOUT);
    TerminateProcess(alive.info.hProcess, 1);
    release(alive);
    DeleteFileW(marker.c_str());
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: helper_attach_test <ctrl_child.exe> <scratch dir>\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0); /* a test that times out still shows how far it got */

    const std::wstring child_exe = argv[1];
    const std::wstring dir = argv[2];

    test_signal(child_exe, dir, WK_SIGINT, WK_METHOD_HELPER_ATTACH, "helper SIGINT");
    test_signal(child_exe, dir, WK_SIGBREAK, WK_METHOD_HELPER_ATTACH, "helper SIGBREAK");
    test_signal(child_exe, dir, WK_SIGINT, WK_METHOD_KERNEL32_LOOKUP, "kernel32 SIGINT");
    test_signal(child_exe, dir, WK_SIGBREAK, WK_METHOD_KERNEL32_LOOKUP, "kernel32 SIGBREAK");
    test_close_event(child_exe, dir);
    test_allow_flag_alone(child_exe, dir);
    test_cpp_wrapper(child_exe, dir);
    test_nonexistent_pid();
    test_helper_protocol();
    test_helper_kernel32(child_exe, dir);
    test_send_handle(child_exe, dir);
    test_helper_dir(child_exe, dir);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("helper-attach integration tests passed\n");
    return 0;
}
