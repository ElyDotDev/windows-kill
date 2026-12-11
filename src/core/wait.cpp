/*
 * wk_send_wait, wk_send_wait_handle, wk_send_tree and wk_cancel: a send, then the wait for the process to
 * exit, an optional forced end, and cancelling the wait from another thread. Built on the public API.
 */
#include "windows_kill.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#include "dispatch.hpp"

#if defined(_WIN32)
#include <windows.h>
#include <tlhelp32.h>
#endif

struct wk_cancel {
#if defined(_WIN32)
    SRWLOCK lock = SRWLOCK_INIT;
    HANDLE event = nullptr; /* manual reset, waited on beside the process */
#endif
    std::atomic<bool> set{false}; /* atomic: off Windows it is set with no lock, maybe from two threads */
};

namespace {

/* wait_ms when only force_after_ms is given. */
constexpr std::uint32_t kWaitPastForceMs = 5000;
constexpr std::uint32_t kPidIgnoredBits = 3;

static_assert(sizeof(wk_wait_options) == 16 && sizeof(wk_process_result) == 40 && sizeof(wk_tree_result) == 24,
              "these layouts are ABI");

struct Wait {
    std::uint32_t wait_ms = WK_NO_WAIT;
    std::uint32_t force_ms = WK_NO_FORCE;
    std::uint32_t tree_flags = 0;
};

/* A caller's struct size: 0 (this header's), or at least this library's and made of whole fields. */
bool size_ok(std::uint32_t size, std::size_t own) {
    return size == 0 || (size >= own && size % 4 == 0);
}

/* Fields of a newer caller's larger options that this library doesn't know must be 0, as for wk_options. */
bool tail_is_zero(const void* data, std::uint32_t size, std::size_t own) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = own; i < size && i < 4096; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return size <= 4096;
}

bool resolve_wait(const wk_wait_options* in, wk_signal sig, Wait& out) {
    out = Wait{};
    if (in == nullptr) {
        return true;
    }
    if (!size_ok(in->struct_size, sizeof(*in)) || !tail_is_zero(in, in->struct_size, sizeof(*in))) {
        return false;
    }
    out.wait_ms = in->wait_ms;
    out.force_ms = in->force_after_ms;
    out.tree_flags = in->tree_flags;
    if ((out.tree_flags & ~WK_TREE_DESCENDANTS_ONLY) != 0) {
        return false;
    }
    if (out.force_ms != WK_NO_FORCE) {
        if (sig == WK_SIGKILL || out.force_ms > WK_MAX_WAIT) {
            return false;
        }
        if (out.wait_ms == WK_NO_WAIT) {
            out.wait_ms = out.force_ms > WK_MAX_WAIT - kWaitPastForceMs ? WK_MAX_WAIT : out.force_ms + kWaitPastForceMs;
        } else if (out.wait_ms < out.force_ms) {
            return false;
        }
    }
    return true;
}

/* The options' flags (for the trace flag), and whether they suit a tree; false if they are invalid. */
bool check_options(const wk_options* opts, bool tree, std::uint32_t& flags) {
    std::uint32_t methods = 0;
    std::uint32_t close_end_ms = 0;
    if (!wk::core::resolve_options(opts, methods, flags, close_end_ms)) {
        return false;
    }
    return !tree || (close_end_ms == 0 && (flags & WK_FLAG_ALLOW_CONSOLE_WIDE) == 0);
}

wk_process_result with_status(wk_status status, std::uint32_t pid = 0) {
    wk_process_result r{};
    r.pid = pid;
    r.status = status;
    r.reason = WK_REASON_NONE;
    r.exited = -1;
    return r;
}

wk_process_result from_send(const wk_result& sent, std::uint32_t pid) {
    wk_process_result r = with_status(sent.status, pid);
    r.method_used = sent.method_used;
    r.win32_error = sent.win32_error;
    r.reason = sent.reason;
    r.notes = sent.notes;
    return r;
}

/* Copies r out as far as both sides know it, with struct_size the bytes filled. */
void copy_out(const wk_process_result& r, void* out, std::uint32_t asked) {
    const std::uint32_t own = sizeof(wk_process_result);
    const std::uint32_t filled = asked == 0 || asked > own ? own : asked;
    wk_process_result copy = r;
    copy.struct_size = filled;
    std::memcpy(out, &copy, filled);
}

wk_status deliver(const wk_process_result& r, wk_process_result* out) {
    if (out != nullptr && size_ok(out->struct_size, sizeof(*out))) { /* a layout it refused is left alone */
        copy_out(r, out, out->struct_size);
    }
    return r.status;
}

#if defined(_WIN32)

/* After a forced end, how long the process gets to be seen exiting, past wait_ms if need be. */
constexpr std::uint32_t kForceGraceMs = 1000;

enum class Waited { Exited, Timeout, Cancelled };

/* Waits up to ms for the process to exit; a cancel ends it at once. An exit seen first wins. */
Waited wait_for(HANDLE process, wk_cancel* cancel, DWORD ms) {
    if (cancel == nullptr) {
        return WaitForSingleObject(process, ms) == WAIT_OBJECT_0 ? Waited::Exited : Waited::Timeout;
    }
    const HANDLE handles[2] = {process, cancel->event};
    const DWORD r = WaitForMultipleObjects(2, handles, FALSE, ms);
    return r == WAIT_OBJECT_0 ? Waited::Exited : r == WAIT_OBJECT_0 + 1 ? Waited::Cancelled : Waited::Timeout;
}

/* TerminateProcess through the held handle, with the caller's trace flag. Never once cancelled. */
bool force(HANDLE process, std::uint32_t flags, wk_cancel* cancel) {
    if (cancel != nullptr) {
        AcquireSRWLockExclusive(&cancel->lock); /* wk_cancel_set takes it too: a force and a cancel never cross */
    }
    bool forced = false;
    bool tried = false;
    wk_result r{};
    if (cancel == nullptr || !cancel->set) {
        /* No trace under the lock: a write to a full stderr pipe would hold up wk_cancel_set. */
        const wk_options opts{sizeof(wk_options), WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE, 0};
        forced = wk_succeeded(wk_send_handle(process, WK_SIGKILL, &opts, &r)); /* not if it has exited */
        tried = true;
    }
    if (cancel != nullptr) {
        ReleaseSRWLockExclusive(&cancel->lock);
    }
    if (tried && (flags & WK_FLAG_DEBUG_TRACE) != 0) {
        std::fprintf(stderr, "[windows-kill] method=terminate (force_after) status=%d win32_error=%lu\n",
                     static_cast<int>(r.status), static_cast<unsigned long>(r.win32_error));
    }
    return forced;
}

DWORD left_until(ULONGLONG deadline) {
    const ULONGLONG now = GetTickCount64();
    return now >= deadline ? 0 : static_cast<DWORD>(deadline - now < WK_MAX_WAIT ? deadline - now : WK_MAX_WAIT);
}

/* The wait after a send that went through: force at force_ms if need be, then wait out the rest. */
void wait_one(HANDLE process, std::uint32_t flags, const Wait& wait, wk_cancel* cancel, wk_process_result& r) {
    if (!wk_succeeded(r.status) || wait.wait_ms == WK_NO_WAIT) {
        return;
    }
    const ULONGLONG deadline = GetTickCount64() + wait.wait_ms;
    if (wait.force_ms != WK_NO_FORCE) {
        const Waited first = wait_for(process, cancel, wait.force_ms);
        if (first != Waited::Timeout) {
            r.exited = first == Waited::Exited ? 1 : 0;
            return;
        }
        r.forced = force(process, flags, cancel) ? 1 : 0;
    }
    DWORD left = left_until(deadline);
    if (r.forced != 0 && left < kForceGraceMs) {
        left = kForceGraceMs;
    }
    r.exited = wait_for(process, cancel, left) == Waited::Exited ? 1 : 0;
}

/* OpenProcess to wait on; to force, with PROCESS_TERMINATE too, or without it if that is refused. */
HANDLE open_held(std::uint32_t pid, bool to_force, DWORD& error) {
    const DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    if (to_force) {
        if (const HANDLE h = OpenProcess(access | PROCESS_TERMINATE, FALSE, pid)) {
            return h;
        }
        error = GetLastError();
        if (error != ERROR_ACCESS_DENIED) {
            return nullptr;
        }
    }
    const HANDLE h = OpenProcess(access, FALSE, pid);
    error = h == nullptr ? GetLastError() : 0;
    return h;
}

/* As wk_send reports a target it can't open. */
wk_process_result open_failed(DWORD error, std::uint32_t pid) {
    if (error == ERROR_INVALID_PARAMETER) {
        wk_process_result r = with_status(WK_ERR_NO_SUCH_PROCESS, pid);
        r.win32_error = error;
        return r;
    }
    wk_process_result r = with_status(error == ERROR_ACCESS_DENIED ? WK_ERR_PERMISSION : WK_ERR_SYSTEM, pid);
    r.win32_error = error;
    return r;
}

ULONGLONG created(HANDLE process) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process, &creation, &exit, &kernel, &user)) {
        return 0;
    }
    return (static_cast<ULONGLONG>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
}

/* Whether `process` is this process's parent: the descendant walk leaves this process out, but it is still a
   child. Started after this process, it is a later process given the parent's PID, not the parent. */
bool is_parent_of_self(HANDLE process) {
    const DWORD pid = GetProcessId(process);
    if (created(process) > created(GetCurrentProcess())) {
        return false;
    }
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return true; /* unknown: counted as a child, so the shell is skipped (the safe side) */
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool parent = false;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId()) {
            parent = entry.th32ParentProcessID == pid;
            break;
        }
    }
    CloseHandle(snapshot);
    return parent;
}

/* A cmd.exe with children: sent Ctrl+C or Ctrl+Break, it asks "Terminate batch job (Y/N)?" (see the header). */
bool is_cmd_with_children(HANDLE process) {
    std::vector<wchar_t> path(32768);
    DWORD size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &size)) {
        return false;
    }
    const wchar_t* name = path.data();
    for (DWORD i = 0; i < size; ++i) {
        if (path[i] == L'\\' || path[i] == L'/') {
            name = path.data() + i + 1;
        }
    }
    if (CompareStringOrdinal(name, -1, L"cmd.exe", -1, TRUE) != CSTR_EQUAL) {
        return false;
    }
    uint32_t children = 0;
    uint32_t unopened = 0;
    /* A failed lookup counts as having children: skipping a shell is safe, signaling one at its prompt is not. */
    return wk_open_descendants_handle(process, nullptr, 0, &children, &unopened) != WK_OK || children != 0 ||
           unopened != 0 || is_parent_of_self(process);
}

/* Handles closed however the call ends. */
struct Held {
    std::vector<void*> handles;
    ~Held() {
        if (!handles.empty()) {
            wk_close_handles(handles.data(), static_cast<uint32_t>(handles.size()));
        }
    }
};

wk_status send_tree(std::uint32_t pid, wk_signal sig, const wk_options* opts, std::uint32_t flags, const Wait& wait,
                    wk_cancel* cancel, unsigned char*& entries, std::uint32_t stride,
                    wk_tree_result& t) {
    DWORD error = 0;
    Held root;
    root.handles.reserve(1); /* allocated before the open: a handle is never left without an owner */
    root.handles.push_back(open_held(pid, wait.force_ms != WK_NO_FORCE, error));
    if (root.handles[0] == nullptr) {
        root.handles.clear();
        const wk_process_result failed = open_failed(error, pid);
        t.win32_error = failed.win32_error;
        return t.status = failed.status;
    }

    /* The descendants land in held's own array (closed however the call ends), with a slot kept for the root. */
    Held held;
    uint32_t count = 0;
    wk_status listed = WK_ERR_BUFFER_TOO_SMALL;
    std::size_t room = 64;
    for (int attempt = 0; attempt < 5 && listed == WK_ERR_BUFFER_TOO_SMALL; ++attempt) {
        held.handles.assign(room + 1, nullptr);
        listed = wk_open_descendants_handle(root.handles[0], held.handles.data(), static_cast<uint32_t>(room), &count,
                                           &t.unopened);
        room = static_cast<std::size_t>(count) + 16;
    }
    if (listed != WK_OK) {
        held.handles.clear(); /* nothing left open on failure */
        return t.status = listed;
    }
    held.handles.resize(count); /* shrinking: no allocation; the capacity keeps the root's slot */
    held.handles.erase(std::remove(held.handles.begin(), held.handles.end(), nullptr), held.handles.end());
    if ((wait.tree_flags & WK_TREE_DESCENDANTS_ONLY) == 0) {
        held.handles.push_back(root.handles[0]); /* closed with the rest */
        root.handles.clear();
    }
    const std::size_t n = held.handles.size();
    /* Descendants only, and there are none (none unopened either): nothing to signal, as for a missing process. */
    if (n == 0 && t.unopened == 0) {
        return t.status = WK_ERR_NO_SUCH_PROCESS;
    }
    /* The caller's array, allocated before anything is sent; handed over only at the end. */
    std::unique_ptr<unsigned char, decltype(&std::free)> array(nullptr, &std::free);
    if (n != 0) {
        array.reset(static_cast<unsigned char*>(std::calloc(n, stride)));
        if (!array) {
            t.win32_error = ERROR_NOT_ENOUGH_MEMORY;
            return t.status = WK_ERR_SYSTEM; /* nothing sent */
        }
    }

    /* Decided before anything is sent: once its children have exited, a cmd.exe has none left to tell by. */
    std::vector<wk_process_result> results(n);
    std::vector<std::size_t> waited; /* signaled or skipped */
    waited.reserve(n); /* no allocation once the first signal is sent */
    for (std::size_t i = 0; i < n; ++i) {
        const HANDLE h = held.handles[i];
        results[i] = with_status(WK_OK, GetProcessId(h));
        results[i].skipped = (sig == WK_SIGINT || sig == WK_SIGBREAK) && is_cmd_with_children(h) ? 1 : 0;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (results[i].skipped != 0) {
            waited.push_back(i);
            continue;
        }
        wk_result sent{};
        wk_send_handle(held.handles[i], sig, opts, &sent);
        results[i] = from_send(sent, results[i].pid);
        if (wk_succeeded(sent.status)) {
            waited.push_back(i);
        }
    }

    if (wait.wait_ms != WK_NO_WAIT) {
        /*
         * Two passes, so a process that outlives its wait (a skipped cmd.exe still running its batch file, or
         * one that couldn't be forced) can't hold up the others: first force every process still running at
         * the one force deadline, then wait for them all by the one overall deadline.
         */
        const ULONGLONG started = GetTickCount64();
        ULONGLONG deadline = started + wait.wait_ms;
        bool cancelled = false;
        if (wait.force_ms != WK_NO_FORCE) {
            bool forced_any = false;
            for (const std::size_t i : waited) {
                if (results[i].skipped != 0) {
                    continue; /* never forced: it goes on when its children exit */
                }
                const Waited first = wait_for(held.handles[i], cancel, left_until(started + wait.force_ms));
                if (first == Waited::Cancelled) {
                    cancelled = true;
                    break;
                }
                if (first == Waited::Timeout) {
                    results[i].forced = force(held.handles[i], flags, cancel) ? 1 : 0;
                    forced_any = forced_any || results[i].forced != 0;
                }
            }
            if (forced_any) { /* one grace for all of them, from when the last one was forced */
                const ULONGLONG grace = GetTickCount64() + kForceGraceMs;
                deadline = deadline > grace ? deadline : grace;
            }
        }
        for (std::size_t k = 0; k < waited.size() && !cancelled; ++k) {
            const Waited w = wait_for(held.handles[waited[k]], cancel, left_until(deadline));
            results[waited[k]].exited = w == Waited::Exited ? 1 : 0;
            cancelled = w == Waited::Cancelled;
        }
        /* A cancel ends the wait, not the answer: the ones it didn't reach say whether they have exited. */
        for (const std::size_t i : waited) {
            if (results[i].exited < 0) {
                results[i].exited = WaitForSingleObject(held.handles[i], 0) == WAIT_OBJECT_0 ? 1 : 0;
            }
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        copy_out(results[i], array.get() + i * stride, stride);
    }
    t.count = static_cast<uint32_t>(n);
    entries = array.release();
    return t.status = WK_OK;
}

#endif

} // namespace

extern "C" {

wk_cancel* WK_CALL wk_cancel_create(void) {
    wk_cancel* cancel = new (std::nothrow) wk_cancel;
#if defined(_WIN32)
    if (cancel == nullptr) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    cancel->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (cancel->event == nullptr) {
        const DWORD error = GetLastError();
        delete cancel;
        SetLastError(error);
        return nullptr;
    }
#endif
    return cancel;
}

void WK_CALL wk_cancel_set(wk_cancel* cancel) {
    if (cancel == nullptr) {
        return;
    }
#if defined(_WIN32)
    AcquireSRWLockExclusive(&cancel->lock);
    cancel->set = true;
    SetEvent(cancel->event);
    ReleaseSRWLockExclusive(&cancel->lock);
#else
    cancel->set = true;
#endif
}

void WK_CALL wk_cancel_free(wk_cancel* cancel) {
    if (cancel == nullptr) {
        return;
    }
#if defined(_WIN32)
    CloseHandle(cancel->event);
#endif
    delete cancel;
}

wk_status WK_CALL wk_send_wait(uint32_t pid, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                               [[maybe_unused]] wk_cancel* cancel, wk_process_result* result) {
    try {
        Wait w;
        std::uint32_t flags = 0;
        if ((result != nullptr && !size_ok(result->struct_size, sizeof(*result))) || !resolve_wait(wait, sig, w) ||
            w.tree_flags != 0 || !check_options(opts, false, flags)) {
            return deliver(with_status(WK_ERR_INVALID_ARGUMENT, pid), result);
        }
#if defined(_WIN32)
        if (w.wait_ms != WK_NO_WAIT) {
            if (pid == 0 || (pid & kPidIgnoredBits) != 0 || !wk::core::valid_signal(sig)) {
                return deliver(with_status(WK_ERR_INVALID_ARGUMENT, pid), result);
            }
            DWORD error = 0;
            Held held;
            held.handles.reserve(1); /* allocated before the open: a handle is never left without an owner */
            held.handles.push_back(open_held(pid, w.force_ms != WK_NO_FORCE, error));
            if (held.handles[0] == nullptr) {
                held.handles.clear();
                return deliver(open_failed(error, pid), result);
            }
            wk_result sent{};
            wk_send_handle(held.handles[0], sig, opts, &sent);
            wk_process_result r = from_send(sent, pid);
            wait_one(held.handles[0], flags, w, cancel, r);
            return deliver(r, result);
        }
#endif
        wk_result sent{};
        wk_send(pid, sig, opts, &sent);
        return deliver(from_send(sent, pid), result);
    } catch (...) { /* std::bad_alloc */
        wk_process_result r = with_status(WK_ERR_SYSTEM, pid);
        r.win32_error = 8; /* ERROR_NOT_ENOUGH_MEMORY */
        return deliver(r, result);
    }
}

wk_status WK_CALL wk_send_wait_handle(void* process, wk_signal sig, const wk_options* opts,
                                      const wk_wait_options* wait, [[maybe_unused]] wk_cancel* cancel, wk_process_result* result) {
    Wait w;
    std::uint32_t flags = 0;
    if ((result != nullptr && !size_ok(result->struct_size, sizeof(*result))) || !resolve_wait(wait, sig, w) ||
        w.tree_flags != 0 || !check_options(opts, false, flags)) {
        return deliver(with_status(WK_ERR_INVALID_ARGUMENT), result);
    }
    wk_result sent{};
    wk_send_handle(process, sig, opts, &sent);
#if defined(_WIN32)
    wk_process_result r = from_send(sent, process != nullptr ? GetProcessId(static_cast<HANDLE>(process)) : 0);
    wait_one(static_cast<HANDLE>(process), flags, w, cancel, r);
#else
    wk_process_result r = from_send(sent, 0);
#endif
    return deliver(r, result);
}

wk_status WK_CALL wk_send_tree(uint32_t pid, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                               wk_cancel* cancel, wk_process_result** entries, wk_tree_result* result) {
    if (entries != nullptr) {
        *entries = nullptr;
    }
    if (entries == nullptr || result == nullptr || !size_ok(result->struct_size, sizeof(*result))) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    const std::uint32_t asked = result->struct_size;
    const std::uint32_t stride = result->entry_size == 0 ? sizeof(wk_process_result) : result->entry_size;
    wk_tree_result t{};
    try {
        Wait w;
        std::uint32_t flags = 0;
        if (!resolve_wait(wait, sig, w) || !check_options(opts, true, flags) || pid == 0 ||
            (pid & kPidIgnoredBits) != 0 || !wk::core::valid_signal(sig) || !size_ok(stride, sizeof(wk_process_result)) || stride > 4096) {
            t.status = WK_ERR_INVALID_ARGUMENT;
        } else {
#if defined(_WIN32)
            unsigned char* array = nullptr;
            send_tree(pid, sig, opts, flags, w, cancel, array, stride, t);
            *entries = reinterpret_cast<wk_process_result*>(array);
#else
            (void)cancel;
            t.status = WK_ERR_SYSTEM;
#endif
        }
    } catch (...) { /* std::bad_alloc */
        t.status = WK_ERR_SYSTEM;
        t.win32_error = 8;
    }
    const std::uint32_t own = sizeof(wk_tree_result);
    t.struct_size = asked == 0 || asked > own ? own : asked;
    t.entry_size = stride;
    std::memcpy(result, &t, t.struct_size);
    return t.status;
}

void WK_CALL wk_free_results(wk_process_result* entries) {
    std::free(entries);
}

} // extern "C"
