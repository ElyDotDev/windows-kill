/*
 * Leaks and threads. Thousands of calls to every entry point leave the process's handle count, thread count and
 * private memory where they were; many threads sending, waiting and cancelling at once all get an answer, and
 * nothing crashes.
 *
 * Usage: wk_stress_test <wk_ctrl_child.exe> <scratch dir>
 */
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "windows_kill.h"
#include "test_support.hpp"

using namespace wk_test;

namespace {

constexpr uint32_t kNoSuchPid = 0xFFFFFFFCu; /* the largest PID with its low bits clear: no process has it */

std::wstring g_child_exe;
std::wstring g_dir;

struct Usage {
    DWORD handles = 0;
    DWORD threads = 0;
    std::size_t private_bytes = 0; /* SIZE_T is unsigned long on 32-bit MinGW, which %zu doesn't take */
};

Usage usage() {
    Usage u;
    GetProcessHandleCount(GetCurrentProcess(), &u.handles);
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        u.threads += entry.th32OwnerProcessID == GetCurrentProcessId() ? 1 : 0;
    }
    CloseHandle(snapshot);
    PROCESS_MEMORY_COUNTERS_EX memory{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    u.private_bytes = memory.PrivateUsage;
    return u;
}

/* A child that stays after each signal (until 15 s), so it can take many. */
bool start_staying(const std::wstring& name, Child& child) {
    const std::wstring marker = g_dir + L"\\" + name + L".txt";
    const std::wstring ready = marker + L".ready";
    DeleteFileW(ready.c_str());
    DWORD pid = 0;
    if (!launch(g_child_exe, L"--stay \"" + marker + L"\" \"" + ready + L"\"", CREATE_NEW_CONSOLE, child) ||
        !read_pid(ready, kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "could not start the child %ls\n", name.c_str());
        ++failures;
        if (child.started) {
            TerminateProcess(child.info.hProcess, 1);
            release(child);
        }
        return false;
    }
    return true;
}

void end(Child& child) {
    TerminateProcess(child.info.hProcess, 1);
    WaitForSingleObject(child.info.hProcess, 5000);
    release(child);
}

/* One of each call that finds nothing to signal: argument checks, lookups, a wait, a tree, a cancel. */
void calls_without_a_target() {
    wk_result r{};
    wk_send(kNoSuchPid, WK_SIGINT, nullptr, &r);
    wk_process_exists(GetCurrentProcessId(), &r);
    wk_status_string(WK_ERR_SYSTEM);
    wk_reason_string(WK_REASON_NO_WINDOW);
    wk_version_string();
    void* handles[16] = {};
    uint32_t count = 0;
    uint32_t unopened = 0;
    wk_open_descendants(GetCurrentProcessId(), handles, 16, &count, &unopened);
    wk_close_handles(handles, count);
    const wk_wait_options wait{sizeof(wk_wait_options), 10, WK_NO_FORCE, 0};
    wk_cancel* cancel = wk_cancel_create();
    wk_process_result pr{};
    wk_send_wait(kNoSuchPid, WK_SIGINT, nullptr, &wait, cancel, &pr);
    wk_cancel_set(cancel);
    wk_cancel_free(cancel);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    wk_send_tree(kNoSuchPid, WK_SIGINT, nullptr, &wait, nullptr, &entries, &t);
    wk_free_results(entries);
    wk_stop_service(L"wk-no-such-service-here", nullptr, nullptr, nullptr, &pr);
}

/* Real sends to a staying child: through the helper, kernel32, and with a short wait (it's still running). */
void sends_to(uint32_t pid, int times) {
    const wk_options helper{sizeof(wk_options), WK_METHOD_HELPER_ATTACH, 0, 0};
    const wk_options kernel32{sizeof(wk_options), WK_METHOD_KERNEL32_LOOKUP, 0, 0};
    const wk_wait_options wait{sizeof(wk_wait_options), 1, WK_NO_FORCE, 0};
    for (int i = 0; i < times; ++i) {
        wk_result r{};
        const ULONGLONG began = GetTickCount64();
        CHECK(wk_send(pid, WK_SIGBREAK, i % 2 == 0 ? &helper : &kernel32, &r) == WK_OK);
        CHECK(GetTickCount64() - began < 5000); /* one send's latency: tens of ms; the limit catches a hang */
        wk_process_result pr{};
        CHECK(wk_send_wait(pid, WK_SIGBREAK, &kernel32, &wait, nullptr, &pr) == WK_OK && pr.exited == 0);
    }
}

void test_no_leaks() {
    Child child;
    if (!start_staying(L"stress-leak-warm", child)) {
        return;
    }
    sends_to(child.info.dwProcessId, 2);
    end(child);
    for (int i = 0; i < 500; ++i) { /* warm-up: first-use allocations and the heap's own growth aren't leaks */
        calls_without_a_target();
    }

    const ULONGLONG began = GetTickCount64();
    const Usage before = usage();
    for (int i = 0; i < 1000; ++i) {
        calls_without_a_target();
    }
    for (int round = 0; round < 3; ++round) { /* each child stays 15 s: a fresh one per 40 sends */
        Child target;
        if (!start_staying(L"stress-leak-" + std::to_wstring(round), target)) {
            return;
        }
        sends_to(target.info.dwProcessId, 20);
        end(target);
    }
    const Usage after = usage();
    std::printf("after 1000 rounds of calls and 120 real sends (%llu ms): handles %lu -> %lu, threads %lu -> %lu, "
                "private %zu KB -> %zu KB\n",
                GetTickCount64() - began, before.handles, after.handles, before.threads, after.threads,
                before.private_bytes / 1024, after.private_bytes / 1024);
    /* A handle a call would be +1000. A few come and go with Windows' pool threads, and the service manager's client
       caches memory by the 100 KB (the same with OpenSCManagerW alone, measured): leaks of 1 KB a round show. */
    CHECK(after.handles <= before.handles + 8);
    CHECK(after.threads <= before.threads + 4);
#if !defined(__SANITIZE_ADDRESS__) /* AddressSanitizer keeps freed memory aside (its quarantine): not a leak */
    CHECK(after.private_bytes <= before.private_bytes + std::size_t{1024} * 1024);
#endif
}

void test_threads() {
    Child child;
    if (!start_staying(L"stress-threads", child)) {
        return;
    }
    const uint32_t pid = child.info.dwProcessId;
    const ULONGLONG began = GetTickCount64();
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    threads.reserve(16);
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&wrong] {
            for (int i = 0; i < 50; ++i) {
                calls_without_a_target();
            }
            wk_result r{};
            wrong += wk_send(kNoSuchPid, WK_SIGINT, nullptr, &r) == WK_ERR_NO_SUCH_PROCESS ? 0 : 1;
        });
    }
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&wrong, pid, t] {
            const wk_options opts{sizeof(wk_options), t % 2 == 0 ? WK_METHOD_HELPER_ATTACH : WK_METHOD_KERNEL32_LOOKUP,
                                  0, 0};
            for (int i = 0; i < 10; ++i) {
                wk_result r{};
                const wk_status status = wk_send(pid, WK_SIGBREAK, &opts, &r);
                /*
                 * Two helpers on the child's console at once: one sees the other there and refuses, or the other's
                 * event ends it before it can ignore events (reported as may-have-sent, see wk_helper.cpp). Never
                 * sent to a process that wasn't asked for. kernel32 attaches nothing: always sent.
                 */
                const bool helper_race =
                    t % 2 == 0 && ((status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_OTHERS_ON_CONSOLE) ||
                                   (status == WK_ERR_SYSTEM && r.win32_error == 0xC000013Au));
                wrong += status == WK_OK || helper_race ? 0 : 1;
            }
        });
    }
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&wrong, pid, t] {
            const wk_options opts{sizeof(wk_options), WK_METHOD_KERNEL32_LOOKUP, 0, 0};
            const wk_wait_options wait{sizeof(wk_wait_options), 10000, WK_NO_FORCE, 0};
            for (int i = 0; i < 10; ++i) {
                wk_cancel* cancel = wk_cancel_create();
                std::thread canceller([cancel, i, t] {
                    Sleep(static_cast<DWORD>((i * 7 + t * 3) % 20));
                    wk_cancel_set(cancel);
                });
                const ULONGLONG began = GetTickCount64();
                wk_process_result r{};
                const wk_status status = wk_send_wait(pid, WK_SIGBREAK, &opts, &wait, cancel, &r);
                canceller.join();
                wk_cancel_free(cancel);
                /* Sent, and still running when the cancel ended the wait; or cancelled first, and nothing sent. */
                const bool right = (status == WK_OK && r.exited == 0) || (status == WK_ERR_CANCELLED && r.exited == -1);
                wrong += right && GetTickCount64() - began < 5000 ? 0 : 1;
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    std::printf("16 threads at once (%llu ms; the child stays 15 s): %d wrong answers, the child %s\n",
                GetTickCount64() - began, wrong.load(),
                WaitForSingleObject(child.info.hProcess, 0) == WAIT_TIMEOUT ? "still running" : "gone");
    CHECK(wrong == 0);
    CHECK(WaitForSingleObject(child.info.hProcess, 0) == WAIT_TIMEOUT);
    end(child);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: wk_stress_test <wk_ctrl_child.exe> <scratch dir>\n");
        return 2;
    }
    g_child_exe = argv[1];
    g_dir = argv[2];

    test_no_leaks();
    test_threads();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("stress tests passed\n");
    return 0;
}
