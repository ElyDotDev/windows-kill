/*
 * Integration test for wk_send_wait, wk_send_tree, their _handle forms and wk_cancel. Windows only.
 *
 * Usage: send_wait_test.exe <wk_gui_child.exe> <wk_tree_node.exe> <scratch directory>
 */
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "windows_kill.h"
#include "send_helpers.hpp"
#include "test_support.hpp"

using namespace wk_test;

namespace {

std::wstring g_gui;
std::wstring g_node;
std::wstring g_sync; /* wk_sync_target.exe */
std::wstring g_dir;

bool start_gui(const std::wstring& name, bool refuse, Child& child, DWORD& pid) {
    const std::wstring marker = g_dir + L"\\" + name + L".marker";
    const std::wstring ready = g_dir + L"\\" + name + L".ready";
    DeleteFileW(marker.c_str());
    DeleteFileW((marker + L".refused").c_str());
    DeleteFileW(ready.c_str());
    if (!launch(g_gui, L"\"" + marker + L"\" \"" + ready + L"\"" + (refuse ? L" refuse" : L""), 0, child)) {
        return false;
    }
    if (!read_pid(ready, kReadyTimeoutMs, pid)) { /* started, never ready: don't leave it running */
        TerminateProcess(child.info.hProcess, 1);
        WaitForSingleObject(child.info.hProcess, 5000);
        release(child);
        return false;
    }
    return true;
}

void end(Child& child) {
    TerminateProcess(child.info.hProcess, 1);
    WaitForSingleObject(child.info.hProcess, 5000);
    release(child);
}

wk_wait_options waiting(uint32_t wait_ms, uint32_t force_ms = WK_NO_FORCE, uint32_t tree_flags = 0) {
    return wk_wait_options{sizeof(wk_wait_options), wait_ms, force_ms, tree_flags};
}

/* Prints the processes that name one of `parents` as their parent and that this one can't open: PID and name. */
void print_unopened(const std::vector<DWORD>& parents) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == 0 ||
            std::find(parents.begin(), parents.end(), entry.th32ParentProcessID) == parents.end()) {
            continue;
        }
        const HANDLE opened = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID);
        if (opened != nullptr) {
            CloseHandle(opened);
        } else {
            std::printf("  couldn't open pid=%lu name=%ls parent=%lu win32_error=%lu\n", entry.th32ProcessID,
                        entry.szExeFile, entry.th32ParentProcessID, GetLastError());
        }
    }
    if (snapshot != INVALID_HANDLE_VALUE) {
        CloseHandle(snapshot);
    }
}

/* Whether a tree send could open every process; if not, prints the ones it couldn't. */
bool all_opened(const wk_tree_result& t, const wk_process_result* entries, DWORD root) {
    if (t.unopened == 0) {
        return true;
    }
    std::vector<DWORD> parents{root};
    const std::size_t stride = t.entry_size != 0 ? t.entry_size : WK_PROCESS_RESULT_SIZE_4_0;
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        parents.push_back(
            reinterpret_cast<const wk_process_result*>(reinterpret_cast<const char*>(entries) + i * stride)->pid);
    }
    print_unopened(parents);
    return false;
}

/* The tree of `root`, by its handle or by its PID. */
wk_status send_root(const Child& root, bool by_handle, wk_signal sig, const wk_options* opts, const wk_wait_options& w,
                    wk_process_result*& entries, wk_tree_result& t) {
    return by_handle ? wk_send_tree_handle(root.info.hProcess, sig, opts, &w, nullptr, &entries, &t)
                     : wk_send_tree(root.info.dwProcessId, sig, opts, &w, nullptr, &entries, &t);
}

/* A window app that closes when asked: the wait sees it exit, nothing forced. */
void test_exits() {
    Child child;
    DWORD pid = 0;
    if (!start_gui(L"sw-normal", false, child, pid)) {
        std::fprintf(stderr, "could not start the GUI child\n");
        ++failures;
        return;
    }
    const wk_wait_options w = waiting(5000);
    wk_process_result r{};
    CHECK(wk_send_wait(pid, WK_SIGTERM, nullptr, &w, nullptr, &r) == WK_REQUESTED);
    CHECK(r.exited == 1 && r.forced == 0 && r.pid == pid && r.method_used == WK_METHOD_WINDOW_CLOSE);
    std::printf("exits: status=%d exited=%d forced=%u\n", r.status, r.exited, r.forced);
    end(child);
}

/* One that refuses: still running after the wait; with force_after, ended then. */
void test_refuses_then_forced() {
    Child child;
    DWORD pid = 0;
    if (!start_gui(L"sw-refuse", true, child, pid)) {
        std::fprintf(stderr, "could not start the refusing GUI child\n");
        ++failures;
        return;
    }
    const wk_wait_options short_wait = waiting(500);
    wk_process_result r{};
    CHECK(wk_send_wait(pid, WK_SIGTERM, nullptr, &short_wait, nullptr, &r) == WK_REQUESTED);
    CHECK(r.exited == 0 && r.forced == 0);

    const ULONGLONG began = GetTickCount64();
    const wk_wait_options forcing = waiting(WK_NO_WAIT, 300);
    const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
    {
        const TraceLog trace;
        CHECK(wk_send_wait(pid, WK_SIGTERM, &traced, &forcing, nullptr, &r) == WK_REQUESTED);
        CHECK(trace.has_one("[windows-kill] method=window-close attempt=3 ", pid, WK_SIGTERM, WK_METHOD_WINDOW_CLOSE,
                            WK_TRACE_REQUESTED));
        CHECK(trace.has_one("[windows-kill] method=terminate (force_after) status=0 win32_error=0", pid, WK_SIGKILL,
                            WK_METHOD_TERMINATE, WK_TRACE_DELIVERED));
    }
    const ULONGLONG took = GetTickCount64() - began;
    CHECK(r.exited == 1 && r.forced == 1);
    CHECK(took < 3000);
    DWORD code = 0;
    CHECK(GetExitCodeProcess(child.info.hProcess, &code) && code == 1);
    std::printf("forced: exited=%d forced=%u took=%llums code=%lu\n", r.exited, r.forced, took, code);
    end(child);

    /* WK_FLAG_CTRL_C_EXIT_CODE: forced with Ctrl+C's exit code. */
    Child again;
    if (!start_gui(L"sw-refuse-cc", true, again, pid)) {
        ++failures;
        return;
    }
    const wk_options cc{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_CTRL_C_EXIT_CODE, 0};
    CHECK(wk_send_wait(pid, WK_SIGTERM, &cc, &forcing, nullptr, &r) == WK_REQUESTED);
    CHECK(r.exited == 1 && r.forced == 1);
    CHECK(GetExitCodeProcess(again.info.hProcess, &code) && code == static_cast<DWORD>(STATUS_CONTROL_C_EXIT));
    std::printf("forced, Ctrl+C's code: exited=%d forced=%u code=0x%lx\n", r.exited, r.forced, code);
    end(again);
}

/* The caller's own handle: forced through it. */
void test_handle() {
    Child child;
    DWORD pid = 0;
    if (!start_gui(L"sw-handle", true, child, pid)) {
        std::fprintf(stderr, "could not start the GUI child for the handle test\n");
        ++failures;
        return;
    }
    const wk_wait_options forcing = waiting(2000, 300);
    wk_process_result r{};
    CHECK(wk_send_wait_handle(child.info.hProcess, WK_SIGTERM, nullptr, &forcing, nullptr, &r) == WK_REQUESTED);
    CHECK(r.exited == 1 && r.forced == 1 && r.pid == pid);
    std::printf("handle: exited=%d forced=%u\n", r.exited, r.forced);
    end(child);
}

struct CancelOn {
    wk_cancel* cancel;
    std::wstring file;
};

/* Sets the cancel once the file is there, which the target writes as it gets the signal: sooner would send nothing. */
DWORD WINAPI cancel_once_signaled(void* param) {
    const CancelOn& on = *static_cast<CancelOn*>(param);
    for (DWORD waited = 0; waited < kReadyTimeoutMs && GetFileAttributesW(on.file.c_str()) == INVALID_FILE_ATTRIBUTES;
         waited += 10) {
        Sleep(10);
    }
    wk_cancel_set(on.cancel);
    return 0;
}

/* Cancelling ends the wait at once, and nothing is forced after it. */
void test_cancel() {
    Child child;
    DWORD pid = 0;
    if (!start_gui(L"sw-cancel", true, child, pid)) {
        std::fprintf(stderr, "could not start the GUI child for the cancel test\n");
        ++failures;
        return;
    }
    wk_cancel* cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    CancelOn on{cancel, g_dir + L"\\sw-cancel.marker.refused"};
    const HANDLE thread = CreateThread(nullptr, 0, cancel_once_signaled, &on, 0, nullptr);
    const ULONGLONG began = GetTickCount64();
    const wk_wait_options forcing = waiting(10000, 1000);
    wk_process_result r{};
    CHECK(wk_send_wait(pid, WK_SIGTERM, nullptr, &forcing, cancel, &r) == WK_REQUESTED);
    const ULONGLONG took = GetTickCount64() - began;
    CHECK(r.exited == 0 && r.forced == 0);
    CHECK(took < 900);
    CHECK(alive_after(child.info.hProcess, 1500)); /* past force_after: not forced */
    std::printf("cancel: exited=%d forced=%u took=%llums\n", r.exited, r.forced, took);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);

    /* Still set: the next calls send nothing, with a wait or without. The child would write its file again. */
    CHECK(DeleteFileW(on.file.c_str()));
    CHECK(wk_send_wait(pid, WK_SIGTERM, nullptr, nullptr, cancel, &r) == WK_ERR_CANCELLED);
    CHECK(wk_send_wait_handle(child.info.hProcess, WK_SIGTERM, nullptr, nullptr, cancel, &r) == WK_ERR_CANCELLED);
    CHECK(wk_send_wait(pid, WK_SIGTERM, nullptr, &forcing, cancel, &r) == WK_ERR_CANCELLED);
    CHECK(r.pid == pid && r.method_used == 0 && r.exited == -1 && r.forced == 0);
    CHECK(wk_send_wait_handle(child.info.hProcess, WK_SIGTERM, nullptr, &forcing, cancel, &r) == WK_ERR_CANCELLED);
    CHECK(r.pid == pid && r.method_used == 0 && r.exited == -1 && r.forced == 0);
    CHECK(alive_after(child.info.hProcess, 1500));
    CHECK(GetFileAttributesW(on.file.c_str()) == INVALID_FILE_ATTRIBUTES);
    /* A handle that isn't a process's: seen only once it is looked at, after the cancel. */
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(event != nullptr);
    CHECK(wk_send_wait_handle(event, WK_SIGTERM, nullptr, &forcing, cancel, &r) == WK_ERR_CANCELLED && r.pid == 0);
    CHECK(wk_send_wait_handle(event, WK_SIGTERM, nullptr, &forcing, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CloseHandle(event);
    wk_cancel_free(cancel);
    end(child);
}

/* A tree: every node signaled, deepest first, and seen to exit. */
void test_tree() {
    const std::wstring names[3] = {L"swt", L"swtc", L"swtcc"};
    for (const std::wstring& name : names) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
        DeleteFileW((g_dir + L"\\" + name + L".signals").c_str());
    }
    Child root;
    if (!launch(g_node, L"\"" + g_dir + L"\" swt 2", CREATE_NEW_CONSOLE, root)) {
        std::fprintf(stderr, "could not start the tree\n");
        ++failures;
        return;
    }
    DWORD pids[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        CHECK(read_pid(g_dir + L"\\" + names[i] + L".ready", kReadyTimeoutMs, pids[i]));
    }

    /* Descendants only, of the leaf: none, so no such process, and nothing sent (it gets one Ctrl+C below). */
    const wk_wait_options leaf_only{sizeof(wk_wait_options), WK_NO_WAIT, WK_NO_FORCE, WK_TREE_DESCENDANTS_ONLY};
    wk_process_result* none = nullptr;
    wk_tree_result empty{};
    CHECK(wk_send_tree(pids[2], WK_SIGINT, nullptr, &leaf_only, nullptr, &none, &empty) == WK_ERR_NO_SUCH_PROCESS);
    CHECK(empty.status == WK_ERR_NO_SUCH_PROCESS && empty.count == 0 && empty.unopened == 0 && none == nullptr);
    wk_free_results(none);

    const wk_wait_options w = waiting(10000);
    wk_process_result* entries = nullptr;
    /* As a caller whose header has a field more: the entries are its distance apart, that field left 0. */
    struct Larger {
        wk_process_result r;
        uint32_t added;
    };
    wk_tree_result t{};
    t.struct_size = sizeof(wk_tree_result); /* with ok */
    t.entry_size = sizeof(Larger);
    CHECK(wk_send_tree(pids[0], WK_SIGINT, nullptr, &w, nullptr, &entries, &t) == WK_OK);
    CHECK(all_opened(t, entries, pids[0]) && t.count == 3 && t.entry_size == sizeof(Larger) && entries != nullptr);
    CHECK(t.struct_size == sizeof(wk_tree_result) && t.ok == 1); /* each got it and exited within the wait */
    if (entries != nullptr && t.count == 3) {
        const Larger* const larger = reinterpret_cast<const Larger*>(entries);
        for (uint32_t i = 0; i < t.count; ++i) {
            const wk_process_result& r = larger[i].r;
            CHECK(r.pid == pids[2 - i]); /* deepest first */
            CHECK(r.status == WK_OK && r.exited == 1 && r.forced == 0 && r.skipped == 0);
            CHECK(r.struct_size == sizeof(wk_process_result) && larger[i].added == 0);
            std::printf("tree: pid=%u status=%d exited=%d\n", r.pid, r.status, r.exited);
        }
    }
    wk_free_results(entries);
    CHECK(wait_for_exit(root, 5000) == 0);
    release(root);

    /*
     * The leaf has exited and nothing holds it: a gone PID gets one answer, no such process and no error code, from
     * the send as from the wait. SIGKILL without its flag, so nothing is sent should the PID be reused meanwhile.
     */
    wk_result gone{};
    wk_process_result gone_waited{};
    const wk_wait_options brief = waiting(100);
    const wk_status sent = wk_send(pids[2], WK_SIGKILL, nullptr, &gone);
    const wk_status waited = wk_send_wait(pids[2], WK_SIGKILL, nullptr, &brief, nullptr, &gone_waited);
    std::printf("gone pid: send status=%d win32=%u, wait status=%d win32=%u\n", sent, gone.win32_error, waited,
                gone_waited.win32_error);
    wk_result now{};
    const bool reused = (sent != WK_ERR_NO_SUCH_PROCESS || waited != WK_ERR_NO_SUCH_PROCESS) &&
                        (wk_process_exists(pids[2], &now) == WK_OK || now.status == WK_ERR_PERMISSION);
    if (reused) { /* the PID is running again; any other answer is checked below */
        std::printf("pid %lu went to another process: gone pid check skipped\n", pids[2]);
        return;
    }
    CHECK(sent == WK_ERR_NO_SUCH_PROCESS && waited == WK_ERR_NO_SUCH_PROCESS);
    CHECK(gone.win32_error == 0 && gone_waited.win32_error == 0);
}

/*
 * A cancel set before the call: no process gets the signal. One set during the wait: every process still says
 * whether it exited, none is left "not waited for".
 */
void test_tree_cancelled() {
    const std::wstring names[3] = {L"swx", L"swxc", L"swxcc"};
    for (const std::wstring& name : names) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
        DeleteFileW((g_dir + L"\\" + name + L".signals").c_str());
    }
    Child root;
    if (!launch(g_node, L"\"" + g_dir + L"\" swx 2", CREATE_NEW_CONSOLE, root)) {
        std::fprintf(stderr, "could not start the tree\n");
        ++failures;
        return;
    }
    DWORD pid = 0;
    CHECK(read_pid(g_dir + L"\\swx.ready", kReadyTimeoutMs, pid));
    for (int i = 1; i < 3; ++i) {
        DWORD other = 0;
        CHECK(read_pid(g_dir + L"\\" + names[i] + L".ready", kReadyTimeoutMs, other));
    }

    wk_cancel* cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    wk_cancel_set(cancel);
    const wk_wait_options w = waiting(10000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &w, cancel, &entries, &t) == WK_ERR_CANCELLED);
    CHECK(t.status == WK_ERR_CANCELLED && t.count == 0 && entries == nullptr);
    CHECK(alive_after(root.info.hProcess, 2500)); /* the fixture exits ~1.5 s after a Ctrl+C: it got none */
    wk_cancel_free(cancel);

    cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    CancelOn on{cancel, g_dir + L"\\swx.signals"}; /* the root's: it is signaled last */
    const HANDLE thread = CreateThread(nullptr, 0, cancel_once_signaled, &on, 0, nullptr);
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &w, cancel, &entries, &t) == WK_OK);
    CHECK(t.count == 3 && entries != nullptr);
    bool any_running = false; /* the fixture exits ~1.5 s after Ctrl+C: a wait the cancel didn't end sees it exit */
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        CHECK(entries[i].status == WK_OK && (entries[i].exited == 0 || entries[i].exited == 1));
        any_running = any_running || entries[i].exited == 0;
        std::printf("cancelled tree: pid=%u exited=%d\n", entries[i].pid, entries[i].exited);
    }
    CHECK(any_running);
    wk_free_results(entries);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    wk_cancel_free(cancel);
    CHECK(wait_for_exit(root, 5000) == 0);
    release(root);
}

} // namespace

/*
 * Ctrl+C to ping in a process group of its own on this console: delivered, but ignored, and the result
 * says so. The same ping without the group ends, with no note. (With a console of its own, a new group
 * doesn't turn Ctrl+C off: Windows sets the flag only for a group that shares its parent's console.)
 */
void test_ctrl_c_ignored() {
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring ping = std::wstring(system) + L"\\PING.EXE";
    for (const bool group : {true, false}) {
        Child child;
        if (!launch(ping, L"-n 30 127.0.0.1", group ? CREATE_NEW_PROCESS_GROUP : CREATE_NEW_CONSOLE, child)) {
            std::fprintf(stderr, "could not start ping\n");
            ++failures;
            return;
        }
        Sleep(kSettleMs);
        const wk_wait_options w = waiting(group ? 1500 : 5000);
        wk_process_result r{};
        CHECK(wk_send_wait(child.info.dwProcessId, WK_SIGINT, nullptr, &w, nullptr, &r) == WK_OK);
        if (group) {
            CHECK((r.notes & WK_NOTE_CTRL_C_IGNORED) != 0 && r.exited == 0);
        } else {
            CHECK((r.notes & WK_NOTE_CTRL_C_IGNORED) == 0 && r.exited == 1);
        }
        std::printf("ctrl+c %s group: notes=0x%x exited=%d\n", group ? "in its own" : "without a", r.notes, r.exited);
        end(child);
    }
#if defined(_M_X64) || defined(__x86_64__)
    /* A 32-bit target of this x64 process: its 32-bit PEB. Reaching it needs wk-helper-x86.exe. (ARM64 has
       no helper for x86 targets: the library doesn't reach them.) */
    wchar_t wow64[MAX_PATH] = {0};
    if (GetSystemWow64DirectoryW(wow64, MAX_PATH) == 0) {
        return; /* no WOW64 on this Windows */
    }
    Child child;
    if (!launch(std::wstring(wow64) + L"\\PING.EXE", L"-n 30 127.0.0.1", CREATE_NEW_PROCESS_GROUP, child)) {
        std::fprintf(stderr, "could not start the 32-bit ping\n");
        ++failures;
        return;
    }
    Sleep(kSettleMs);
    const wk_wait_options w = waiting(1500);
    wk_process_result r{};
    const wk_status status = wk_send_wait(child.info.dwProcessId, WK_SIGINT, nullptr, &w, nullptr, &r);
    if (status == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_HELPER_MISSING) {
        std::printf("no wk-helper-x86.exe: 32-bit ctrl+c ignored check skipped\n");
    } else {
        CHECK(status == WK_OK && (r.notes & WK_NOTE_CTRL_C_IGNORED) != 0 && r.exited == 0);
        std::printf("ctrl+c to a 32-bit process in its own group: status=%d notes=0x%x exited=%d\n", status, r.notes,
                    r.exited);
    }
    end(child);
#endif
}

/*
 * WK_FLAG_BREAK_IF_CTRL_C_IGNORED: a tree_node in a process group of its own on this console ignores Ctrl+C,
 * so Ctrl+Break goes out instead and its handler runs (its .signals file) and it exits; both notes are set.
 * Without the flag, only the Ctrl+C note, and it keeps running. (With WK_FLAG_ALLOW_CONSOLE_WIDE too: sibling_test.)
 */
/* WK_SIGSHUTDOWN: CTRL_SHUTDOWN_EVENT through kernel32 reaches the target's handler, which then exits. */
void test_shutdown() {
    const std::wstring ready = g_dir + L"\\shut.ready";
    const std::wstring signals = g_dir + L"\\shut.signals";
    DeleteFileW(ready.c_str());
    DeleteFileW(signals.c_str());
    Child child;
    if (!launch(g_node, L"\"" + g_dir + L"\" shut 0", CREATE_NEW_CONSOLE, child)) {
        std::fprintf(stderr, "could not start tree_node\n");
        ++failures;
        return;
    }
    DWORD pid = 0;
    CHECK(read_pid(ready, kReadyTimeoutMs, pid));
    const wk_wait_options w = waiting(5000);
    wk_process_result r{};
    const wk_status status = wk_send_wait(child.info.dwProcessId, WK_SIGSHUTDOWN, nullptr, &w, nullptr, &r);
    /* The handler writes "shutdown" for CTRL_SHUTDOWN_EVENT only, so another event can't pass for it. */
    char logged[16] = {0};
    DWORD read = 0;
    const HANDLE file = CreateFileW(signals.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        ReadFile(file, logged, sizeof(logged) - 1, &read, nullptr);
        CloseHandle(file);
    }
    const bool handled = std::strcmp(logged, "shutdown\n") == 0;
    CHECK(status == WK_OK && r.method_used == WK_METHOD_KERNEL32_LOOKUP && r.exited == 1 && handled);
    std::printf("shutdown event: status=%d method=0x%x exited=%d handler=%s\n", status, r.method_used, r.exited,
                handled ? "yes" : "no");
    end(child);
}

void test_break_if_ctrl_c_ignored() {
    enum class Case { Flagged, NoFlag, Unsendable }; /* Unsendable: only the helper, which can't send it alone */
    for (const Case c : {Case::Flagged, Case::NoFlag, Case::Unsendable}) {
        const wchar_t* name = c == Case::Flagged ? L"brk" : c == Case::NoFlag ? L"nobrk" : L"unsent";
        const std::wstring ready = g_dir + L"\\" + name + L".ready";
        const std::wstring signals = g_dir + L"\\" + name + L".signals";
        DeleteFileW(ready.c_str());
        DeleteFileW(signals.c_str());
        Child child;
        if (!launch(g_node, L"\"" + g_dir + L"\" " + name + L" 0 ignore-ctrl-c", CREATE_NEW_PROCESS_GROUP, child)) {
            std::fprintf(stderr, "could not start tree_node\n");
            ++failures;
            return;
        }
        DWORD pid = 0;
        CHECK(read_pid(ready, kReadyTimeoutMs, pid)); /* written once its handler is installed */
        const std::uint32_t flags = c != Case::NoFlag ? WK_FLAG_BREAK_IF_CTRL_C_IGNORED : 0u;
        const wk_options opts{sizeof(wk_options), c == Case::Unsendable ? WK_METHOD_HELPER_ATTACH : WK_METHOD_DEFAULT,
                              flags, 0};
        const wk_wait_options w = waiting(c == Case::Flagged ? 5000 : 1500);
        wk_process_result r{};
        const wk_status status = wk_send_wait(child.info.dwProcessId, WK_SIGINT, &opts, &w, nullptr, &r);
        const bool handled = GetFileAttributesW(signals.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (c == Case::Flagged) {
            CHECK(status == WK_OK && (r.notes & WK_NOTE_CTRL_C_IGNORED) != 0);
            CHECK((r.notes & WK_NOTE_SENT_BREAK) != 0 && r.exited == 1 && handled);
        } else if (c == Case::Unsendable) {
            /* Nothing sent, but the note says why Ctrl+Break was tried. */
            CHECK(status == WK_ERR_METHOD_UNAVAILABLE && r.notes == WK_NOTE_CTRL_C_IGNORED && !handled);
        } else {
            CHECK(status == WK_OK && (r.notes & WK_NOTE_CTRL_C_IGNORED) != 0);
            CHECK((r.notes & WK_NOTE_SENT_BREAK) == 0 && r.exited == 0 && !handled);
        }
        std::printf("ctrl+c ignored, %ls: status=%d reason=%d notes=0x%x exited=%d handler=%s\n", name, status,
                    r.reason, r.notes, r.exited, handled ? "yes" : "no");
        end(child);
    }
}

/*
 * A tree decides the Ctrl+Break fallback for each process: the root ignores Ctrl+C (ignore-ctrl-c), its child turns it
 * back on. With WK_FLAG_BREAK_IF_CTRL_C_IGNORED the child gets Ctrl+C and the root Ctrl+Break; both handle it and exit.
 */
void test_tree_break_per_process() {
    const std::wstring names[2] = {L"tbrk", L"tbrkc"};
    for (const std::wstring& name : names) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
        DeleteFileW((g_dir + L"\\" + name + L".signals").c_str());
    }
    Child root;
    if (!launch(g_node, L"\"" + g_dir + L"\" tbrk 1 ignore-ctrl-c", CREATE_NEW_PROCESS_GROUP, root)) {
        std::fprintf(stderr, "could not start the tree\n");
        ++failures;
        return;
    }
    DWORD pids[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        CHECK(read_pid(g_dir + L"\\" + names[i] + L".ready", kReadyTimeoutMs, pids[i]));
    }
    const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_BREAK_IF_CTRL_C_IGNORED | WK_FLAG_DEBUG_TRACE,
                          0};
    const wk_wait_options w = waiting(10000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    {
        const TraceLog trace; /* each entry's line has its own PID, and the signal that went to it */
        CHECK(wk_send_tree(pids[0], WK_SIGINT, &opts, &w, nullptr, &entries, &t) == WK_OK);
        CHECK(trace.has_one("[windows-kill] method=kernel32-lookup attempt=0 ", pids[1], WK_SIGINT,
                            WK_METHOD_KERNEL32_LOOKUP, WK_TRACE_DELIVERED));
        CHECK(trace.has_one("[windows-kill] method=kernel32-lookup attempt=0 ", pids[0], WK_SIGBREAK,
                            WK_METHOD_KERNEL32_LOOKUP, WK_TRACE_DELIVERED));
    }
    CHECK(t.count == 2 && entries != nullptr);
    if (entries != nullptr && t.count == 2) {
        const wk_process_result& child = entries[0];
        const wk_process_result& top = entries[1];
        std::printf("tree fallback: child notes=0x%x exited=%d, root notes=0x%x exited=%d\n", child.notes, child.exited,
                    top.notes, top.exited);
        CHECK(child.pid == pids[1] && top.pid == pids[0]);
        CHECK(child.status == WK_OK && (child.notes & (WK_NOTE_CTRL_C_IGNORED | WK_NOTE_SENT_BREAK)) == 0);
        CHECK(top.status == WK_OK && (top.notes & WK_NOTE_CTRL_C_IGNORED) != 0 &&
              (top.notes & WK_NOTE_SENT_BREAK) != 0);
        CHECK(child.exited == 1 && top.exited == 1);
    }
    wk_free_results(entries);
    for (const std::wstring& name : names) {
        CHECK(GetFileAttributesW((g_dir + L"\\" + name + L".signals").c_str()) != INVALID_FILE_ATTRIBUTES);
    }
    end(root);
}

/*
 * A tree of more than 64 processes (a chain of 70 on one console; WaitForMultipleObjects takes 64 at most): every one
 * gets exactly one Ctrl+C, deepest first, and all exit. Listed and signaled within a generous time.
 */
void test_big_tree() {
    constexpr int kDepth = 149; /* 150 processes: each name is its parent's plus a letter */
    /* The leaf's "<dir>\\big<149 c>.signals" must fit in MAX_PATH, or its node can't write it and the tree never
       looks started. */
    if (g_dir.size() + 1 + 3 + kDepth + 8 >= MAX_PATH) {
        std::fprintf(stderr, "the scratch folder's path is too long for the big tree (%zu characters)\n", g_dir.size());
        ++failures;
        return;
    }
    std::wstring name = L"big";
    std::wstring names[kDepth + 1];
    for (int i = 0; i <= kDepth; ++i) {
        names[i] = name;
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
        DeleteFileW((g_dir + L"\\" + name + L".signals").c_str());
        name += L'c';
    }
    Child root;
    if (!launch(g_node, L"\"" + g_dir + L"\" big " + std::to_wstring(kDepth), CREATE_NEW_CONSOLE, root)) {
        std::fprintf(stderr, "could not start the big tree\n");
        ++failures;
        return;
    }
    DWORD leaf = 0;
    if (!read_pid(g_dir + L"\\" + names[kDepth] + L".ready", 120000, leaf)) {
        std::fprintf(stderr, "the big tree did not start\n");
        ++failures;
        end(root);
        return;
    }
    /* The walk alone: 150 processes found and opened (beta.11 made trees fast; this keeps them so). */
    std::vector<void*> handles(kDepth + 8, nullptr);
    uint32_t found = 0;
    uint32_t unopened = 0;
    const ULONGLONG walk_began = GetTickCount64();
    const wk_status listed = wk_open_descendants(root.info.dwProcessId, handles.data(),
                                                 static_cast<uint32_t>(handles.size()), &found, &unopened);
    const ULONGLONG walk = GetTickCount64() - walk_began;
    std::printf("big tree walk: status=%d found=%u unopened=%u took=%llu ms\n", listed, found, unopened, walk);
    if (unopened != 0) {
        std::vector<DWORD> parents{root.info.dwProcessId};
        for (uint32_t i = 0; i < found && i < handles.size(); ++i) {
            parents.push_back(GetProcessId(handles[i]));
        }
        print_unopened(parents);
    }
    wk_close_handles(handles.data(), found);
    CHECK(listed == WK_OK && found == kDepth && unopened == 0);
    CHECK(walk < 5000);

    const wk_wait_options w = waiting(60000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    const ULONGLONG started = GetTickCount64();
    const wk_status status = wk_send_tree(root.info.dwProcessId, WK_SIGINT, nullptr, &w, nullptr, &entries, &t);
    const ULONGLONG took = GetTickCount64() - started;
    std::printf("big tree: status=%d count=%u took=%llu ms\n", status, t.count, took);
    CHECK(all_opened(t, entries, root.info.dwProcessId) && status == WK_OK && t.count == kDepth + 1 &&
          entries != nullptr);
    if (entries != nullptr && t.count == kDepth + 1) {
        CHECK(entries[0].pid == leaf && entries[kDepth].pid == root.info.dwProcessId); /* deepest first */
        for (uint32_t i = 0; i < t.count; ++i) {
            CHECK(entries[i].status == WK_OK && entries[i].exited == 1);
        }
    }
    wk_free_results(entries);
    int once = 0;
    for (const std::wstring& n : names) {
        once += lines_in(g_dir + L"\\" + n + L".signals") == 1 ? 1 : 0;
    }
    CHECK(once == kDepth + 1);
    CHECK(took < 60000); /* each node exits 1.5 s after its signal; the walk and sends must not add much */
    end(root);
}

/*
 * A forced end finds what was started after the listing. The root, at its Ctrl+C (so after the listing), starts a
 * node, which starts another. force_after ends the root, then both, in two looks: they weren't signaled, but have
 * their entries. Before 4.0.0-beta.22 the call returned one entry, and both went on.
 */
void test_late_children() {
    for (const wchar_t* name : {L"swl", L"swll", L"swllc"}) {
        for (const wchar_t* end : {L".ready", L".signals"}) {
            DeleteFileW((g_dir + L"\\" + name + end).c_str());
        }
    }
    const Job job;
    Child root;
    DWORD pid = 0;
    if (!job.start(g_node, L"\"" + g_dir + L"\" swl 0 late-on-signal", CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\swl.ready", kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "could not start the late tree\n");
        ++failures;
        release(root);
        return;
    }
    const wk_wait_options w = waiting(15000, 5000); /* time for both to start */
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &w, nullptr, &entries, &t) == WK_OK);
    DWORD late[2] = {0, 0};
    CHECK(read_pid(g_dir + L"\\swll.ready", 1000, late[0]) && read_pid(g_dir + L"\\swllc.ready", 1000, late[1]));
    std::printf("late children: count=%u unopened=%u\n", t.count, t.unopened);
    CHECK(all_opened(t, entries, pid) && t.count == 3);
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        const wk_process_result& r = entries[i];
        std::printf("  pid=%u status=%d method=%u exited=%d forced=%u\n", r.pid, r.status, r.method_used, r.exited,
                    r.forced);
        CHECK(r.pid == (i == 0 ? pid : i < 3 ? late[i - 1] : 0));
        CHECK(r.status == WK_OK && r.exited == 1 && r.forced == 1 && r.skipped == 0);
        CHECK((r.method_used == WK_METHOD_TERMINATE) == (i != 0));
    }
    wk_free_results(entries);
    CHECK(lines_in(g_dir + L"\\swll.signals") == 0 && lines_in(g_dir + L"\\swllc.signals") == 0);
    CHECK(job.empties(5000));
    release(root);
}

/*
 * WK_TREE_DESCENDANTS_ONLY: the root isn't ended, so what it starts once its child is gone is its own business: not
 * ended, and not in the results.
 */
void test_late_children_of_root() {
    for (const wchar_t* name : {L"swr", L"swrc", L"swrl0"}) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
    }
    const Job job;
    Child root;
    DWORD pid = 0;
    DWORD child = 0;
    if (!job.start(g_node, L"\"" + g_dir + L"\" swr 1 late-on-exit=20", CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\swr.ready", kReadyTimeoutMs, pid) ||
        !read_pid(g_dir + L"\\swrc.ready", kReadyTimeoutMs, child)) {
        std::fprintf(stderr, "could not start the late root's tree\n");
        ++failures;
        release(root);
        return;
    }
    const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    const wk_wait_options w = waiting(10000, WK_NO_FORCE, WK_TREE_DESCENDANTS_ONLY);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(wk_send_tree(pid, WK_SIGKILL, &opts, &w, nullptr, &entries, &t) == WK_OK);
    CHECK(all_opened(t, entries, pid) && t.count == 1 && entries != nullptr && entries[0].pid == child &&
          entries[0].exited == 1);
    wk_free_results(entries);
    DWORD late = 0;
    CHECK(read_pid(g_dir + L"\\swrl0.ready", kReadyTimeoutMs, late));
    CHECK(alive_after(root.info.hProcess, 0));
    const HANDLE first = OpenProcess(SYNCHRONIZE, FALSE, late);
    CHECK(first != nullptr && alive_after(first, 0));
    if (first != nullptr) {
        CloseHandle(first);
    }
    release(root);
}

/* A cmd.exe in `job` running a batch file with `lines`, each the arguments of a node to run. */
bool start_batch(const Job& job, const std::vector<std::wstring>& lines, Child& cmd) {
    const std::wstring script = g_dir + L"\\sw-late.cmd";
    std::wstring wide = L"@echo off\r\n";
    for (const std::wstring& line : lines) {
        wide += L"\"" + g_node + L"\" \"" + g_dir + L"\" " + line + L"\r\n";
    }
    std::string text; /* the paths are ASCII */
    for (const wchar_t c : wide) {
        text.push_back(static_cast<char>(c));
    }
    const HANDLE file =
        CreateFileW(script.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool saved = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE;
    CloseHandle(file);
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    return saved && job.start(std::wstring(system) + L"\\cmd.exe", L"/c \"" + script + L"\"", CREATE_NEW_CONSOLE, cmd);
}

/*
 * A skipped cmd.exe goes on with its batch file once its child is ended by force: the next command is no leftover.
 */
void test_late_batch_command() {
    for (const wchar_t* name : {L"swb1", L"swb2"}) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
    }
    const Job job;
    Child cmd;
    DWORD first = 0;
    if (!start_batch(job, {L"swb1 0 ignore-ctrl-c", L"swb2 0"}, cmd) ||
        !read_pid(g_dir + L"\\swb1.ready", kReadyTimeoutMs, first)) {
        std::fprintf(stderr, "could not start the batch file\n");
        ++failures;
        release(cmd);
        return;
    }
    const wk_wait_options w = waiting(1000, 500);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(wk_send_tree(cmd.info.dwProcessId, WK_SIGINT, nullptr, &w, nullptr, &entries, &t) == WK_OK);
    CHECK(t.count == 2 && entries != nullptr && entries[0].pid == first && entries[0].forced == 1 &&
          entries[1].skipped == 1 && entries[1].forced == 0);
    wk_free_results(entries);
    DWORD next = 0;
    CHECK(read_pid(g_dir + L"\\swb2.ready", kReadyTimeoutMs, next));
    CHECK(alive_after(cmd.info.hProcess, 200)); /* it waits for swb2, which runs for 30 s */
    release(cmd);
}

/*
 * Holds back the exit of a process of this test, so that a test needn't time it. It debugs the process: one that has
 * been ended counts as running until its debugger has answered its last event. That answer is given once `may_exit`
 * says so, or when this goes out of scope, which ends the process if it still runs. `on_end` is called at the last
 * event. Both run on this object's own thread, the only one that can debug it.
 */
class ExitHolder {
public:
    ExitHolder(
        DWORD pid, std::function<bool()> may_exit, std::function<void()> on_end = [] {})
        : pid_(pid), may_exit_(std::move(may_exit)), on_end_(std::move(on_end)),
          ready_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          thread_(ready_ != nullptr ? CreateThread(nullptr, 0, run, this, 0, nullptr) : nullptr) {
        CHECK(thread_ != nullptr);
        if (thread_ != nullptr) {
            WaitForSingleObject(ready_, INFINITE);
            CHECK(attached_);
        }
    }
    ~ExitHolder() {
        stop_ = true;
        if (thread_ != nullptr) {
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
        }
        if (ready_ != nullptr) {
            CloseHandle(ready_);
        }
    }
    ExitHolder(const ExitHolder&) = delete;
    ExitHolder& operator=(const ExitHolder&) = delete;

private:
    static DWORD WINAPI run(void* self) {
        static_cast<ExitHolder*>(self)->debug();
        return 0;
    }

    void debug() {
        attached_ = DebugActiveProcess(pid_) != FALSE;
        SetEvent(ready_);
        DWORD held = 0; /* the thread of the last event, not answered yet */
        while (attached_) {
            const bool stop = stop_;
            if (held != 0 && (stop || may_exit_())) {
                ContinueDebugEvent(pid_, held, DBG_CONTINUE);
                held = 0;
            }
            if (stop) {
                return; /* a process still debugged by this thread ends with it, Windows' default */
            }
            DEBUG_EVENT event{};
            if (!WaitForDebugEvent(&event, 10)) {
                continue;
            }
            DWORD answer = DBG_CONTINUE;
            if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT && event.dwProcessId == pid_) {
                held = event.dwThreadId;
                on_end_();
                continue;
            }
            if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
                /* The breakpoint is the debugger's own; a Ctrl+C comes here first, and goes on to the program. */
                const DWORD code = event.u.Exception.ExceptionRecord.ExceptionCode;
                answer = code == static_cast<DWORD>(EXCEPTION_BREAKPOINT)
                             ? static_cast<DWORD>(DBG_CONTINUE)
                             : static_cast<DWORD>(DBG_EXCEPTION_NOT_HANDLED);
            } else if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT &&
                       event.u.CreateProcessInfo.hFile != nullptr) {
                CloseHandle(event.u.CreateProcessInfo.hFile);
            } else if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && event.u.LoadDll.hFile != nullptr) {
                CloseHandle(event.u.LoadDll.hFile);
            }
            ContinueDebugEvent(event.dwProcessId, event.dwThreadId, answer);
        }
    }

    DWORD pid_;
    std::function<bool()> may_exit_;
    std::function<void()> on_end_;
    bool attached_ = false;
    std::atomic<bool> stop_{false};
    HANDLE ready_;
    HANDLE thread_; /* last: it uses the others */
};

/*
 * A cancel while force_after's look for later children still waits for the ended process to exit: nobody has looked, so
 * an entry says that some may be left. Before, there was none, and all entries could be fine. The process can't exit
 * here, and the cancel is set once it has been ended. That has the 1000 ms of that wait to happen in: a machine that
 * stalls for longer gets another try.
 */
void test_cancelled_search() {
    for (int tries = 1;; ++tries) {
        DeleteFileW((g_dir + L"\\swz.ready").c_str());
        const Job job;
        Child root;
        DWORD pid = 0;
        if (!job.start(g_node, L"\"" + g_dir + L"\" swz 0 ignore-ctrl-c", CREATE_NEW_CONSOLE, root) ||
            !read_pid(g_dir + L"\\swz.ready", kReadyTimeoutMs, pid)) {
            std::fprintf(stderr, "could not start the process for the cancelled search\n");
            ++failures;
            release(root);
            return;
        }
        wk_cancel* const cancel = wk_cancel_create();
        CHECK(cancel != nullptr);
        const wk_wait_options w = waiting(10000, 300);
        wk_process_result* entries = nullptr;
        wk_tree_result t{};
        {
            const ExitHolder holder(
                pid,
                [] {
                    return false;
                },
                [cancel] {
                    wk_cancel_set(cancel);
                });
            CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &w, cancel, &entries, &t) == WK_OK);
        }
        wk_cancel_free(cancel);
        release(root);
        std::printf("cancelled search, try %d: count=%u\n", tries, t.count);
        if (t.count == 1 && tries < 3) {
            wk_free_results(entries);
            continue;
        }
        CHECK(t.count == 2 && entries != nullptr);
        if (entries != nullptr && t.count == 2) {
            CHECK(entries[0].pid == pid && entries[0].status == WK_OK);
            CHECK(entries[0].forced == 1 && entries[0].exited == 0);
            CHECK(entries[1].pid == 0 && entries[1].status == WK_ERR_SYSTEM);
            CHECK(entries[1].win32_error == ERROR_CANCELLED && entries[1].method_used == 0);
            CHECK(entries[1].exited == -1 && entries[1].forced == 0);
        }
        wk_free_results(entries);
        return;
    }
}

/*
 * SIGKILL to a process that is exiting already, which Windows refuses with the error of one that may not be ended. If
 * it finishes soon it is gone, like one that exited just before its turn; if not, the refusal stands. It can't finish
 * here before the call has run for 300 ms, and then has 700 ms more: a machine that stalls for longer gets another try.
 */
void test_kill_an_exiting_process(bool by_tree, bool finishes) {
    for (int tries = 1;; ++tries) {
        DeleteFileW((g_dir + L"\\swy.ready").c_str());
        const Job job;
        Child root;
        DWORD pid = 0;
        if (!job.start(g_node, L"\"" + g_dir + L"\" swy 0", CREATE_NEW_CONSOLE, root) ||
            !read_pid(g_dir + L"\\swy.ready", kReadyTimeoutMs, pid)) {
            std::fprintf(stderr, "could not start the process that is to be exiting\n");
            ++failures;
            release(root);
            return;
        }
        const HANDLE exiting = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(exiting != nullptr);
        std::atomic<ULONGLONG> began{0};
        wk_status status = WK_OK;
        uint32_t error = 0;
        {
            const ExitHolder holder(
                pid,
                [&began, finishes] {
                    return finishes && began != 0 && GetTickCount64() >= began + 300;
                },
                [exiting] {
                    SetEvent(exiting);
                });
            CHECK(TerminateProcess(root.info.hProcess, 1));
            CHECK(WaitForSingleObject(exiting, kExitTimeoutMs) == WAIT_OBJECT_0);
            CHECK(alive_after(root.info.hProcess, 0));
            const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
            began = GetTickCount64();
            if (by_tree) {
                const wk_wait_options none = waiting(WK_NO_WAIT);
                wk_process_result* entries = nullptr;
                wk_tree_result t{};
                CHECK(send_root(root, true, WK_SIGKILL, &opts, none, entries, t) == WK_OK);
                CHECK(all_opened(t, entries, pid) && t.count == 1 && entries != nullptr);
                if (entries != nullptr) {
                    status = entries[0].status;
                    error = entries[0].win32_error;
                }
                wk_free_results(entries);
            } else {
                wk_result r{};
                status = wk_send_handle(root.info.hProcess, WK_SIGKILL, &opts, &r);
                error = r.win32_error;
            }
        }
        CloseHandle(exiting);
        release(root);
        std::printf("kill an exiting process%s that %s, try %d: status=%d win32=%u\n", by_tree ? "'s tree" : "",
                    finishes ? "finishes" : "doesn't finish", tries, status, error);
        if (finishes && status == WK_ERR_PERMISSION && tries < 3) {
            continue;
        }
        CHECK(status == (finishes ? WK_ERR_NO_SUCH_PROCESS : WK_ERR_PERMISSION));
        CHECK(error == (finishes ? 0u : static_cast<uint32_t>(ERROR_ACCESS_DENIED)));
        return;
    }
}

/*
 * A later child that is exiting already when force_after's look finds it, so the call waits for it. It has been ended
 * here before the look (the root can't exit, nor the look begin, until then) and can't finish by itself. 300 ms after
 * the root was let go:
 *   - by a cancel: that ends the wait, and the child is reported as left by a cancel. wk_cancel_set waiting for the
 *     call instead would only set it once the 1000 ms are over, and the child would be "permission denied".
 *   - or it finishes: it is gone.
 * A machine that stalls so that the 300 ms end before the wait begins, or after it is over, gets another try.
 */
void test_late_child_exiting(bool by_cancel) {
    const std::wstring late = g_dir + L"\\swxl.ready";
    for (int tries = 1;; ++tries) {
        DeleteFileW((g_dir + L"\\swx.ready").c_str());
        DeleteFileW(late.c_str());
        const Job job;
        Child root;
        DWORD pid = 0;
        if (!job.start(g_node, L"\"" + g_dir + L"\" swx 0 late-on-signal=0", CREATE_NEW_CONSOLE, root) ||
            !read_pid(g_dir + L"\\swx.ready", kReadyTimeoutMs, pid)) {
            std::fprintf(stderr, "could not start the root of the exiting child\n");
            ++failures;
            release(root);
            return;
        }
        wk_cancel* const cancel = wk_cancel_create();
        CHECK(cancel != nullptr);
        std::atomic<ULONGLONG> let_go{0};
        DWORD child = 0;
        std::unique_ptr<ExitHolder> child_holder;
        const auto child_may_exit = [&let_go, cancel, by_cancel] {
            if (let_go == 0 || GetTickCount64() < let_go + 300) {
                return false;
            }
            if (by_cancel) {
                wk_cancel_set(cancel);
            }
            return !by_cancel;
        };
        const auto root_may_exit = [&] { /* asked once the root has been ended */
                                         if (read_pid(late, kReadyTimeoutMs, child)) {
                                             child_holder = std::make_unique<ExitHolder>(child, child_may_exit);
                                             const HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, child);
                                             CHECK(process != nullptr && TerminateProcess(process, 1));
                                             if (process != nullptr) {
                                                 CloseHandle(process);
                                             }
                                         }
                                         let_go = GetTickCount64();
                                         return true;
        };
        const wk_wait_options w = waiting(10000, 2000);
        wk_process_result* entries = nullptr;
        wk_tree_result t{};
        {
            const ExitHolder holder(pid, root_may_exit);
            CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &w, cancel, &entries, &t) == WK_OK);
        }
        child_holder.reset();
        wk_cancel_free(cancel);
        release(root);
        CHECK(t.count == 2 && entries != nullptr);
        if (entries == nullptr || t.count != 2) {
            wk_free_results(entries);
            return;
        }
        const wk_process_result first = entries[0];
        const wk_process_result second = entries[1];
        wk_free_results(entries);
        std::printf("late child exiting, %s, try %d: pid=%u status=%d win32=%u\n", by_cancel ? "cancelled" : "finishes",
                    tries, second.pid, second.status, second.win32_error);
        if ((second.pid == 0 || second.status == WK_ERR_PERMISSION) && tries < 3) {
            continue;
        }
        CHECK(first.pid == pid && first.status == WK_OK && first.forced == 1 && first.exited == 1);
        CHECK(second.pid == child && second.forced == 0 && second.method_used == 0 && second.exited == -1);
        CHECK(second.status == (by_cancel ? WK_ERR_SYSTEM : WK_ERR_NO_SUCH_PROCESS));
        CHECK(second.win32_error == (by_cancel ? static_cast<uint32_t>(ERROR_CANCELLED) : 0u));
        return;
    }
}

/*
 * The look for later children and WK_TREE_END_BATCH_PROMPT. A batch file's node starts a chain of six at its Ctrl+C.
 * force_after ends the node, which can't exit until the last of the six has been ended: so the look waits its 1000 ms
 * for the node, and then takes a round for each of the six.
 *   - It waits for the node once. With 1000 ms in every round, the six wouldn't fit in the 5000 ms.
 *   - Only 900 ms of the wait are left at force_after, less than the look takes, but they are left for the batch
 * prompt: its cmd.exe is ended. With wait_ms equal to force_after_ms nothing is left, and it isn't: the time given to
 * the ended ones to exit starts no other end.
 */
void test_batch_prompt_after_search(bool time_left) {
    constexpr uint32_t kChain = 6;
    std::wstring last = g_dir + L"\\swpl";
    DeleteFileW((g_dir + L"\\swp.ready").c_str());
    for (uint32_t i = 0; i < kChain; ++i) {
        last += i == 0 ? L"" : L"c";
        DeleteFileW((last + L".ready").c_str());
    }
    const Job job;
    Child cmd;
    DWORD node = 0;
    if (!start_batch(job, {L"swp 0 late-on-signal=" + std::to_wstring(kChain - 1)}, cmd) ||
        !read_pid(g_dir + L"\\swp.ready", kReadyTimeoutMs, node)) {
        std::fprintf(stderr, "could not start the batch file for the search\n");
        ++failures;
        release(cmd);
        return;
    }
    const auto last_ended = [&last] {
        DWORD pid = 0;
        if (!read_pid(last + L".ready", 1, pid)) {
            return false;
        }
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid); /* the call holds it once it is ended */
        const bool ended = process == nullptr || WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
        if (process != nullptr) {
            CloseHandle(process);
        }
        return ended;
    };
    const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_CTRL_C_EXIT_CODE, 0};
    const wk_wait_options w = waiting(time_left ? 5900 : 5000, 5000, WK_TREE_END_BATCH_PROMPT);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    {
        const ExitHolder holder(node, last_ended);
        CHECK(wk_send_tree(cmd.info.dwProcessId, WK_SIGINT, &opts, &w, nullptr, &entries, &t) == WK_OK);
    }
    std::printf("batch prompt after a search, %s: count=%u unopened=%u\n", time_left ? "time left" : "no time left",
                t.count, t.unopened);
    CHECK(all_opened(t, entries, cmd.info.dwProcessId) && t.count == 2 + kChain && entries != nullptr);
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        const wk_process_result& r = entries[i];
        std::printf("  pid=%u status=%d win32=%u exited=%d forced=%u skipped=%u\n", r.pid, r.status, r.win32_error,
                    r.exited, r.forced, r.skipped);
        const bool ended = i != 1 || time_left; /* 1: the cmd.exe */
        CHECK(r.status == WK_OK && r.skipped == (i == 1 ? 1u : 0u));
        CHECK(r.forced == (ended ? 1u : 0u) && r.exited == (ended ? 1 : 0));
    }
    wk_free_results(entries);
    release(cmd);
}

/*
 * WK_TREE_END_BATCH_PROMPT without a wait: a cmd.exe that was ended but not seen to exit, which it can't here, is "not
 * waited for". It was "still running", which npm and Python report as a wait that timed out.
 */
void test_batch_prompt_without_a_wait() {
    DeleteFileW((g_dir + L"\\swn.ready").c_str());
    const Job job;
    Child cmd;
    DWORD node = 0;
    if (!start_batch(job, {L"swn 0 ctrl-c-exit"}, cmd) || !read_pid(g_dir + L"\\swn.ready", kReadyTimeoutMs, node)) {
        std::fprintf(stderr, "could not start the batch file without a wait\n");
        ++failures;
        release(cmd);
        return;
    }
    const wk_wait_options w = waiting(WK_NO_WAIT, WK_NO_FORCE, WK_TREE_END_BATCH_PROMPT);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    {
        const ExitHolder holder(cmd.info.dwProcessId, [] {
            return false;
        });
        const TraceLog trace;
        const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
        CHECK(wk_send_tree(cmd.info.dwProcessId, WK_SIGINT, &traced, &w, nullptr, &entries, &t) == WK_OK);
        CHECK(trace.has_one("[windows-kill] end batch prompt pid=" + std::to_string(cmd.info.dwProcessId) +
                                " ended=1 win32_error=0",
                            cmd.info.dwProcessId, WK_SIGKILL, WK_METHOD_TERMINATE, WK_TRACE_DELIVERED));
    }
    CHECK(all_opened(t, entries, cmd.info.dwProcessId) && t.count == 2 && entries != nullptr);
    if (entries != nullptr && t.count == 2) {
        std::printf("batch prompt without a wait: forced=%u exited=%d\n", entries[1].forced, entries[1].exited);
        CHECK(entries[0].pid == node && entries[0].status == WK_OK && entries[0].exited == -1);
        CHECK(entries[1].pid == cmd.info.dwProcessId && entries[1].skipped == 1 && entries[1].forced == 1);
        CHECK(entries[1].exited == -1);
    }
    wk_free_results(entries);
    release(cmd);
}

/*
 * A root that has exited with two children left running, its handle still held in `root`: `<name>` with a child that
 * is ended here, after which it starts `<name>l0` and `<name>l1` and exits by itself.
 */
bool start_exited_root(const Job& job, const std::wstring& name, Child& root, DWORD (&left)[2]) {
    for (const wchar_t* suffix : {L"", L"c", L"l0", L"l1"}) {
        for (const wchar_t* end : {L".ready", L".signals"}) {
            DeleteFileW((g_dir + L"\\" + name + suffix + end).c_str());
        }
    }
    DWORD child = 0;
    if (!job.start(g_node, L"\"" + g_dir + L"\" " + name + L" 1 late-then-exit=2", CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\" + name + L"c.ready", kReadyTimeoutMs, child)) {
        return false;
    }
    const HANDLE first = OpenProcess(PROCESS_TERMINATE, FALSE, child); /* the root holds it: the PID is still its own */
    if (first == nullptr) {
        return false;
    }
    TerminateProcess(first, 1);
    CloseHandle(first);
    return wait_for_exit(root, kExitTimeoutMs) == 0 &&
           read_pid(g_dir + L"\\" + name + L"l0.ready", kReadyTimeoutMs, left[0]) &&
           read_pid(g_dir + L"\\" + name + L"l1.ready", kReadyTimeoutMs, left[1]);
}

/* The entries of a tree whose root had exited: its two children, in either order, then the root itself. */
void check_exited_root(const wk_process_result* entries, const wk_tree_result& t, DWORD root, const DWORD (&left)[2]) {
    std::printf("exited root: count=%u unopened=%u\n", t.count, t.unopened);
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        std::printf("  pid=%u status=%d method=%u exited=%d forced=%u skipped=%u\n", entries[i].pid, entries[i].status,
                    entries[i].method_used, entries[i].exited, entries[i].forced, entries[i].skipped);
    }
    CHECK(all_opened(t, entries, root) && t.status == WK_OK && t.count == 3 && entries != nullptr);
    if (entries == nullptr || t.count != 3) {
        return;
    }
    CHECK((entries[0].pid == left[0] && entries[1].pid == left[1]) ||
          (entries[0].pid == left[1] && entries[1].pid == left[0]));
    CHECK(entries[0].status == WK_OK && entries[0].exited == 1 && entries[1].status == WK_OK && entries[1].exited == 1);
    CHECK(entries[2].pid == root && entries[2].status == WK_ERR_NO_SUCH_PROCESS && entries[2].method_used == 0);
    CHECK(entries[2].exited == -1 && entries[2].forced == 0 && entries[2].skipped == 0);
}

/* The root has exited, but its handle is still held: the children it left get the signal, once each. */
void test_exited_root(bool by_handle) {
    const Job job;
    Child root;
    DWORD left[2] = {0, 0};
    if (!start_exited_root(job, L"swe", root, left)) {
        std::fprintf(stderr, "could not start the exited root's tree\n");
        ++failures;
        release(root);
        return;
    }
    const wk_wait_options w = waiting(10000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(send_root(root, by_handle, WK_SIGINT, nullptr, w, entries, t) == WK_OK);
    check_exited_root(entries, t, root.info.dwProcessId, left);
    wk_free_results(entries);
    CHECK(lines_in(g_dir + L"\\swel0.signals") == 1 && lines_in(g_dir + L"\\swel1.signals") == 1);
    release(root);
}

/* The same with SIGKILL: both are ended, unsignaled, and the search for later children adds nothing. */
void test_exited_root_killed() {
    const Job job;
    Child root;
    DWORD left[2] = {0, 0};
    if (!start_exited_root(job, L"swf", root, left)) {
        std::fprintf(stderr, "could not start the exited root's tree to end\n");
        ++failures;
        release(root);
        return;
    }
    const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    const wk_wait_options w = waiting(10000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(send_root(root, true, WK_SIGKILL, &opts, w, entries, t) == WK_OK);
    check_exited_root(entries, t, root.info.dwProcessId, left);
    wk_free_results(entries);
    CHECK(lines_in(g_dir + L"\\swfl0.signals") == 0 && lines_in(g_dir + L"\\swfl1.signals") == 0);
    CHECK(job.empties(5000));
    release(root);
}

/* A cmd.exe that starts a node on its console, with `/b`, and exits while the node runs. Its handle stays in `cmd`. */
bool start_exited_cmd(const Job& job, const std::wstring& name, const std::wstring& mode, Child& cmd, DWORD& left) {
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    return job.start(std::wstring(system) + L"\\cmd.exe",
                     L"/c start \"\" /b \"" + g_node + L"\" \"" + g_dir + L"\" " + name + L" 0 " + mode,
                     CREATE_NEW_CONSOLE, cmd) &&
           read_pid(g_dir + L"\\" + name + L".ready", kReadyTimeoutMs, left) &&
           wait_for_exit(cmd, kExitTimeoutMs) != -1;
}

/* The same for a wrapper: a cmd.exe that has exited is no longer one to skip. */
void test_exited_cmd(bool by_handle) {
    for (const wchar_t* end : {L".ready", L".signals"}) {
        DeleteFileW((g_dir + L"\\swq" + end).c_str());
    }
    const Job job;
    Child cmd;
    DWORD left = 0;
    if (!start_exited_cmd(job, L"swq", L"", cmd, left)) {
        std::fprintf(stderr, "could not start the exited cmd.exe's tree\n");
        ++failures;
        release(cmd);
        return;
    }
    const wk_wait_options w = waiting(10000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(send_root(cmd, by_handle, WK_SIGINT, nullptr, w, entries, t) == WK_OK);
    CHECK(all_opened(t, entries, cmd.info.dwProcessId) && t.count == 2 && entries != nullptr);
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        std::printf("exited cmd.exe: pid=%u status=%d exited=%d skipped=%u\n", entries[i].pid, entries[i].status,
                    entries[i].exited, entries[i].skipped);
    }
    if (entries != nullptr && t.count == 2) {
        CHECK(entries[0].pid == left && entries[0].status == WK_OK && entries[0].exited == 1);
        CHECK(entries[1].pid == cmd.info.dwProcessId && entries[1].status == WK_ERR_NO_SUCH_PROCESS &&
              entries[1].skipped == 0);
    }
    wk_free_results(entries);
    CHECK(lines_in(g_dir + L"\\swq.signals") == 1);
    release(cmd);
}

/*
 * A forced end under a root that had exited: what the child it left started at the signal is found and ended, as
 * under a running root (test_late_children). With WK_TREE_DESCENDANTS_ONLY: the exited root has no entry.
 */
void test_exited_root_late_children() {
    for (const wchar_t* name : {L"swg", L"swgl", L"swglc"}) {
        for (const wchar_t* end : {L".ready", L".signals"}) {
            DeleteFileW((g_dir + L"\\" + name + end).c_str());
        }
    }
    const Job job;
    Child cmd;
    DWORD left = 0;
    if (!start_exited_cmd(job, L"swg", L"late-on-signal", cmd, left)) {
        std::fprintf(stderr, "could not start the exited root's late tree\n");
        ++failures;
        release(cmd);
        return;
    }
    const wk_wait_options w = waiting(15000, 5000, WK_TREE_DESCENDANTS_ONLY); /* time for both to start */
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(send_root(cmd, true, WK_SIGINT, nullptr, w, entries, t) == WK_OK);
    DWORD late[2] = {0, 0};
    CHECK(read_pid(g_dir + L"\\swgl.ready", 1000, late[0]) && read_pid(g_dir + L"\\swglc.ready", 1000, late[1]));
    std::printf("exited root, late children: count=%u unopened=%u\n", t.count, t.unopened);
    CHECK(all_opened(t, entries, cmd.info.dwProcessId) && t.count == 3);
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        CHECK(entries[i].pid == (i == 0 ? left : i < 3 ? late[i - 1] : 0));
        CHECK(entries[i].status == WK_OK && entries[i].exited == 1 && entries[i].forced == 1);
    }
    wk_free_results(entries);
    CHECK(lines_in(g_dir + L"\\swg.signals") == 1);
    CHECK(job.empties(5000));
    release(cmd);
}

/* A handle to the process with just `access`, or nullptr. */
HANDLE open_with(const Child& child, DWORD access) {
    return OpenProcess(access, FALSE, child.info.dwProcessId); /* `child` holds it: the PID is its own */
}

/*
 * wk_send_tree_handle on a running tree. The handles it must refuse, and a set cancel, send nothing, not even to the
 * descendants, which come before the root. Then the least access it asks for is enough.
 */
void test_tree_handle() {
    for (const wchar_t* name : {L"swh", L"swhc"}) {
        for (const wchar_t* end : {L".ready", L".signals"}) {
            DeleteFileW((g_dir + L"\\" + name + end).c_str());
        }
    }
    const Job job;
    Child root;
    DWORD pid = 0;
    DWORD child = 0;
    if (!job.start(g_node, L"\"" + g_dir + L"\" swh 1", CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\swh.ready", kReadyTimeoutMs, pid) ||
        !read_pid(g_dir + L"\\swhc.ready", kReadyTimeoutMs, child)) {
        std::fprintf(stderr, "could not start the tree for its handle\n");
        ++failures;
        release(root);
        return;
    }
    const HANDLE no_wait = open_with(root, PROCESS_QUERY_LIMITED_INFORMATION);
    const HANDLE no_query = open_with(root, SYNCHRONIZE);
    const HANDLE enough = open_with(root, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE);
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(no_wait != nullptr && no_query != nullptr && enough != nullptr && event != nullptr);
    wk_cancel* const cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    wk_cancel_set(cancel);

    const wk_wait_options w = waiting(10000);
    const wk_wait_options below = waiting(10000, WK_NO_FORCE, WK_TREE_DESCENDANTS_ONLY);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    for (const wk_wait_options* wait : {&w, &below}) {
        for (const HANDLE refused : {HANDLE{nullptr}, no_wait, no_query, event}) {
            CHECK(wk_send_tree_handle(refused, WK_SIGINT, nullptr, wait, nullptr, &entries, &t) ==
                  WK_ERR_INVALID_ARGUMENT);
            CHECK(t.status == WK_ERR_INVALID_ARGUMENT && t.count == 0 && entries == nullptr);
        }
        for (const HANDLE cancelled : {no_wait, event, enough}) { /* the cancel comes before a look at the handle */
            CHECK(wk_send_tree_handle(cancelled, WK_SIGINT, nullptr, wait, cancel, &entries, &t) == WK_ERR_CANCELLED);
            CHECK(t.status == WK_ERR_CANCELLED && t.count == 0 && entries == nullptr);
        }
    }
    CHECK(wk_send_tree_handle(nullptr, WK_SIGINT, nullptr, &w, cancel, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(alive_after(root.info.hProcess, 2500)); /* the fixture exits ~1.5 s after a Ctrl+C: it got none */
    CHECK(lines_in(g_dir + L"\\swh.signals") == 0 && lines_in(g_dir + L"\\swhc.signals") == 0);

    CHECK(wk_send_tree_handle(enough, WK_SIGINT, nullptr, &w, nullptr, &entries, &t) == WK_OK);
    CHECK(all_opened(t, entries, pid) && t.count == 2 && entries != nullptr);
    for (uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
        std::printf("tree by handle: pid=%u status=%d exited=%d\n", entries[i].pid, entries[i].status,
                    entries[i].exited);
        CHECK(entries[i].pid == (i == 0 ? child : pid) && entries[i].status == WK_OK && entries[i].exited == 1);
    }
    wk_free_results(entries);
    CHECK(lines_in(g_dir + L"\\swh.signals") == 1 && lines_in(g_dir + L"\\swhc.signals") == 1);
    DWORD flags = 0;
    CHECK(GetHandleInformation(enough, &flags)); /* not closed */

    wk_cancel_free(cancel);
    for (const HANDLE handle : {no_wait, no_query, enough, event}) {
        if (handle != nullptr) {
            CloseHandle(handle);
        }
    }
    release(root);
}

/*
 * A handle to this process, real or GetCurrentProcess() (which INVALID_HANDLE_VALUE equals): refused, with nothing
 * sent to the child it started.
 */
void test_tree_handle_to_self() {
    for (const wchar_t* end : {L".ready", L".signals"}) {
        DeleteFileW((g_dir + L"\\sws" + end).c_str());
    }
    const Job job;
    Child child;
    DWORD pid = 0;
    if (!job.start(g_node, L"\"" + g_dir + L"\" sws 0", CREATE_NEW_CONSOLE, child) ||
        !read_pid(g_dir + L"\\sws.ready", kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "could not start this process's child\n");
        ++failures;
        release(child);
        return;
    }
    const HANDLE self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, GetCurrentProcessId());
    CHECK(self != nullptr);
    for (const uint32_t tree_flags : {0u, WK_TREE_DESCENDANTS_ONLY}) {
        const wk_wait_options w = waiting(WK_NO_WAIT, WK_NO_FORCE, tree_flags);
        for (const HANDLE handle : {self, GetCurrentProcess(), INVALID_HANDLE_VALUE}) {
            wk_process_result* entries = nullptr;
            wk_tree_result t{};
            CHECK(wk_send_tree_handle(handle, WK_SIGINT, nullptr, &w, nullptr, &entries, &t) ==
                  WK_ERR_INVALID_ARGUMENT);
            CHECK(t.count == 0 && entries == nullptr);
        }
    }
    if (self != nullptr) {
        CloseHandle(self);
    }
    CHECK(alive_after(child.info.hProcess, 2500) && lines_in(g_dir + L"\\sws.signals") == 0);
    release(child);
}

/*
 * While the root's handle is held, no other process gets its PID, though it has exited: started and ended, up to 300
 * others don't. The send then finds the exited root alone. Without a handle (the control, only printed, as Windows
 * promises no reuse either), a PID comes back.
 */
void test_held_pid_is_not_reused() {
    const Job job;
    const auto run = [&job](Child& child) { /* a node without arguments: it exits at once */
                                            return job.start(g_node, L"", DETACHED_PROCESS, child) &&
                                                   wait_for_exit(child, kExitTimeoutMs) == 2;
    };
    Child root;
    Child control;
    if (!run(root) || !run(control)) {
        std::fprintf(stderr, "could not start the processes for the PID test\n");
        ++failures;
        release(root);
        release(control);
        return;
    }
    const DWORD freed = control.info.dwProcessId;
    release(control);
    int back = 0;
    int started = 0;
    for (; started < 300 && (back == 0 || started < 100); ++started) {
        Child other;
        if (!run(other)) {
            std::fprintf(stderr, "could not start process %d for the PID test\n", started);
            ++failures;
            break;
        }
        CHECK(other.info.dwProcessId != root.info.dwProcessId);
        back = back == 0 && other.info.dwProcessId == freed ? started + 1 : back;
        release(other);
    }
    std::printf("held pid: not reused by %d processes; a freed one came back at %d (0: never)\n", started, back);
    const wk_wait_options w = waiting(1000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(send_root(root, true, WK_SIGINT, nullptr, w, entries, t) == WK_OK);
    CHECK(all_opened(t, entries, root.info.dwProcessId) && t.count == 1 && entries != nullptr &&
          entries[0].pid == root.info.dwProcessId && entries[0].status == WK_ERR_NO_SUCH_PROCESS);
    wk_free_results(entries);
    release(root);
}

/*
 * A child started after the listing that this process can't open: not ended, and counted, so the result isn't ok.
 * Last: it gives up this process's debug privilege, which would open it.
 */
void test_late_locked_child() {
    for (const wchar_t* name : {L"swk", L"swkl"}) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
    }
    set_debug_privilege(SE_PRIVILEGE_REMOVED);
    const Job job;
    Child root;
    DWORD pid = 0;
    if (!job.start(g_node, L"\"" + g_dir + L"\" swk 0 late-locked", CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\swk.ready", kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "could not start the locked child's tree\n");
        ++failures;
        release(root);
        return;
    }
    const wk_wait_options w = waiting(10000, 3000);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &w, nullptr, &entries, &t) == WK_OK);
    DWORD late = 0;
    CHECK(read_pid(g_dir + L"\\swkl.ready", 1000, late));
    std::printf("late locked child: count=%u unopened=%u\n", t.count, t.unopened);
    CHECK(!all_opened(t, entries, pid)); /* prints the locked one */
    CHECK(t.count == 1 && t.unopened == 1 && entries != nullptr && entries[0].pid == pid && entries[0].forced == 1);
    wk_free_results(entries);
    release(root);
}

/*
 * SIGKILL by PID to an exiting process that refuses SYNCHRONIZE: the call's handle can't be waited on, so the call asks
 * every few ms whether it has exited, by its exit code, for up to 1000 ms (before, it gave up at once). The target is
 * held at its exit with `exit_code` while wk_send runs. After test_late_locked_child, which gives up this process's
 * debug privilege: with it, the call's open would get SYNCHRONIZE. False if the target couldn't be started.
 */
bool kill_exiting_without_synchronize(UINT exit_code, wk_result& r, ULONGLONG& took) {
    const std::wstring log = g_dir + L"\\swn.log";
    DeleteFileW(log.c_str());
    const Job job;
    Child target;
    bool ready = false;
    if (job.start(g_sync, L"nosync stay \"" + log + L"\"", CREATE_NEW_CONSOLE, target)) {
        for (DWORD waited = 0; !ready && waited < kReadyTimeoutMs; waited += 50) {
            Sleep(50);
            const HANDLE file = CreateFileW(log.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                            OPEN_EXISTING, 0, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                char text[200] = {0};
                DWORD read = 0;
                ReadFile(file, text, sizeof(text) - 1, &read, nullptr);
                CloseHandle(file);
                ready = std::strstr(text, "check=ok") != nullptr;
            }
        }
    }
    if (!ready) {
        std::fprintf(stderr, "could not start the target that refuses SYNCHRONIZE\n");
        ++failures;
        release(target);
        return false;
    }
    const DWORD pid = target.info.dwProcessId;
    const HANDLE sync = OpenProcess(SYNCHRONIZE, FALSE, pid);
    CHECK(sync == nullptr); /* the path under test needs a handle without it */
    if (sync != nullptr) {
        CloseHandle(sync);
    }
    const HANDLE exiting = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(exiting != nullptr);
    {
        const ExitHolder holder(
            pid,
            [] {
                return false;
            },
            [exiting] {
                SetEvent(exiting);
            });
        CHECK(TerminateProcess(target.info.hProcess, exit_code));
        CHECK(WaitForSingleObject(exiting, kExitTimeoutMs) == WAIT_OBJECT_0);
        const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
        const ULONGLONG began = GetTickCount64();
        wk_send(pid, WK_SIGKILL, &opts, &r);
        took = GetTickCount64() - began;
    }
    CloseHandle(exiting);
    release(target);
    return true;
}

/* Exit code 259 (STILL_ACTIVE) reads as running throughout, so the refusal stands after the whole second. */
void test_kill_an_exiting_process_without_synchronize() {
    wk_result r{};
    ULONGLONG took = 0;
    if (!kill_exiting_without_synchronize(STILL_ACTIVE, r, took)) {
        return;
    }
    std::printf("kill an exiting process without SYNCHRONIZE: status=%d win32=%u took=%llu ms\n", r.status,
                r.win32_error, took);
    CHECK(r.status == WK_ERR_PERMISSION && r.win32_error == static_cast<uint32_t>(ERROR_ACCESS_DENIED));
    CHECK(took >= 900); /* asked for the whole second; the clock ticks in ~16 ms steps */
}

/* Any other exit code shows at the first look: the process is gone, well before the second is up. */
void test_kill_an_exiting_process_without_synchronize_other_code() {
    wk_result r{};
    ULONGLONG took = 0;
    if (!kill_exiting_without_synchronize(7, r, took)) {
        return;
    }
    std::printf("kill an exiting process without SYNCHRONIZE, exit code 7: status=%d win32=%u took=%llu ms\n", r.status,
                r.win32_error, took);
    CHECK(r.status == WK_ERR_NO_SUCH_PROCESS);
    CHECK(took < 500);
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 5) {
        std::fprintf(
            stderr, "usage: send_wait_test <wk_gui_child.exe> <wk_tree_node.exe> <scratch dir> <wk_sync_target.exe>\n");
        return 2;
    }
    g_gui = argv[1];
    g_node = argv[2];
    g_dir = argv[3];
    g_sync = argv[4];

    test_exits();
    test_refuses_then_forced();
    test_handle();
    test_cancel();
    test_tree();
    test_tree_cancelled();
    test_ctrl_c_ignored();
    test_break_if_ctrl_c_ignored();
    test_tree_break_per_process();
    test_big_tree();
    test_late_children();
    test_late_children_of_root();
    test_late_batch_command();
    test_cancelled_search();
    for (const bool time_left : {true, false}) {
        test_batch_prompt_after_search(time_left);
    }
    test_batch_prompt_without_a_wait();
    for (const bool by_tree : {false, true}) {
        test_kill_an_exiting_process(by_tree, true);
        test_kill_an_exiting_process(by_tree, false);
    }
    for (const bool by_cancel : {true, false}) {
        test_late_child_exiting(by_cancel);
    }
    test_tree_handle();
    test_tree_handle_to_self();
    for (const bool by_handle : {false, true}) {
        test_exited_root(by_handle);
        test_exited_cmd(by_handle);
    }
    test_exited_root_killed();
    test_exited_root_late_children();
    test_held_pid_is_not_reused();
    test_shutdown();
    test_late_locked_child();
    test_kill_an_exiting_process_without_synchronize();
    test_kill_an_exiting_process_without_synchronize_other_code();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("send-wait integration tests passed\n");
    return 0;
}
