/*
 * windows-kill Node-API addon: the glue between the JavaScript package (src/native.ts) and the C API.
 *
 * It links the library statically, so the library's helpers (wk-helper-*.exe) are looked for next to
 * this .node file. Every function has a blocking form and a Promise form; the Promise form runs the
 * same work on a thread of its own (see start_job), since a send can take seconds.
 *
 * No C++ exception leaves this file, as none leaves the C library: one that can only come from running
 * out of memory (a vector growing) becomes WK_ERR_SYSTEM with ERROR_NOT_ENOUGH_MEMORY (run_safely).
 *
 *   send(pid, signal, methods, flags, closeEndMs, waitMs, forceAfterMs, async)
 *       -> { status, method, win32Error, reason, notes, exited, forced, cancelled }
 *   tree(pid, signal, methods, flags, includeRoot, waitMs, forceAfterMs, async)
 *       -> { status, win32Error, unopened, cancelled, entries: [{ pid, skipped, status, method, win32Error,
 *            reason, notes, exited, forced, cancelled }] }
 *   version() -> "4.0.0-beta.8"
 *
 * waitMs is -1 for no wait. exited is -1 (not waited for), 0 (still running) or 1 (exited).
 * forceAfterMs is -1, or how long after the signal a process still running is sent SIGKILL (forced);
 * it needs a wait at least that long. The Promise form's promise has a cancel() method: it ends the wait
 * at once (cancelled), and nothing is forced after it. The JavaScript layer checks the arguments; this
 * file only refuses what it can't convert.
 */
#ifndef NAPI_VERSION
#  define NAPI_VERSION 8
#endif
#include <node_api.h>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <vector>

#include "windows_kill.h"

namespace {

/* One send's outcome, as the library reports it, plus whether the process exited during the wait. */
struct SendOutcome {
    uint32_t pid = 0;
    bool skipped = false;
    wk_result result{};
    int32_t exited = -1;
    bool forced = false;    /* sent SIGKILL after force_after_ms, and that succeeded */
    bool cancelled = false; /* the wait was cancelled */
};

/* A Promise job's cancel event, set by the promise's cancel(); null in the blocking form. */
struct Cancel {
    HANDLE event = nullptr;
    std::mutex lock;        /* held by cancel() and by a force: never a force after a cancel */
    bool cancelled = false;
    Cancel() : event(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Cancel() {
        if (event != nullptr) {
            CloseHandle(event);
        }
    }
    Cancel(const Cancel&) = delete;
    Cancel& operator=(const Cancel&) = delete;
};

struct SendRequest {
    uint32_t pid = 0;
    wk_signal sig = 0;
    wk_options opts{};
    int64_t wait_ms = -1;
    int64_t force_after_ms = -1;
    std::shared_ptr<Cancel> cancel;
};

struct TreeRequest {
    uint32_t pid = 0;
    wk_signal sig = 0;
    wk_options opts{};
    bool include_root = true;
    int64_t wait_ms = -1;
    int64_t force_after_ms = -1;
    std::shared_ptr<Cancel> cancel;
};

struct TreeOutcome {
    wk_status status = WK_OK; /* of opening the target and listing its descendants */
    uint32_t win32_error = 0;
    uint32_t unopened = 0;
    bool cancelled = false;
    std::vector<SendOutcome> entries;
};

wk_status status_for_open_error(DWORD error) {
    return error == ERROR_INVALID_PARAMETER ? WK_ERR_NO_SUCH_PROCESS
           : error == ERROR_ACCESS_DENIED   ? WK_ERR_PERMISSION
                                            : WK_ERR_SYSTEM;
}

DWORD wait_ms_dword(int64_t ms) {
    return ms >= static_cast<int64_t>(INFINITE) ? INFINITE - 1 : static_cast<DWORD>(ms);
}

enum class Waited { exited, timeout, cancelled };

/* Waits up to ms for the process to exit, or for the cancel event (when there is one). */
Waited wait_for(HANDLE process, const std::shared_ptr<Cancel>& cancel, int64_t ms) {
    const HANDLE handles[2] = {process, cancel ? cancel->event : nullptr};
    const DWORD r = WaitForMultipleObjects(cancel ? 2 : 1, handles, FALSE, wait_ms_dword(ms));
    return r == WAIT_OBJECT_0 ? Waited::exited : r == WAIT_OBJECT_0 + 1 ? Waited::cancelled : Waited::timeout;
}

/* SIGKILL (TerminateProcess) through the held handle, with the request's trace flag; never once cancelled. */
bool force(HANDLE process, const wk_options& given, const std::shared_ptr<Cancel>& cancel) {
    std::unique_lock<std::mutex> held;
    if (cancel) {
        held = std::unique_lock<std::mutex>(cancel->lock);
        if (cancel->cancelled) {
            return false;
        }
    }
    wk_options opts = given;
    opts.methods = WK_METHOD_TERMINATE;
    opts.flags = (given.flags & WK_FLAG_DEBUG_TRACE) | WK_FLAG_ALLOW_TERMINATE;
    wk_result result{};
    result.struct_size = sizeof(wk_result);
    return wk_succeeded(wk_send_handle(process, WK_SIGKILL, &opts, &result));
}

/* Ticks left until deadline, 0 once it has passed. */
int64_t left_until(ULONGLONG deadline) {
    const ULONGLONG now = GetTickCount64();
    return now < deadline ? static_cast<int64_t>(deadline - now) : 0;
}

/* TerminateProcess returns before the process has ended: after a force, wait at least this long for it. */
constexpr int64_t kForceGraceMs = 1000;

/*
 * The wait after a successful send: until the process exits, up to wait_ms; with force_after_ms, a process
 * still running by then is sent SIGKILL first (and then waited for at least kForceGraceMs). One deadline:
 * started is when the wait began.
 */
void wait_after_send(HANDLE process, ULONGLONG started, int64_t wait_ms, int64_t force_after_ms,
                     const std::shared_ptr<Cancel>& cancel, const wk_options& opts, SendOutcome& out) {
    const ULONGLONG deadline = started + static_cast<ULONGLONG>(wait_ms);
    if (force_after_ms >= 0) {
        const Waited first = wait_for(process, cancel, left_until(started + static_cast<ULONGLONG>(force_after_ms)));
        if (first != Waited::timeout) {
            out.exited = first == Waited::exited ? 1 : 0;
            out.cancelled = first == Waited::cancelled;
            return;
        }
        out.forced = force(process, opts, cancel);
    }
    const int64_t left = left_until(deadline);
    /* (std::max): windows.h defines a max macro. */
    const Waited waited = wait_for(process, cancel, out.forced ? (std::max)(left, kForceGraceMs) : left);
    out.exited = waited == Waited::exited ? 1 : 0;
    out.cancelled = waited == Waited::cancelled;
}

/*
 * As in the library: OpenProcess ignores a PID's two low bits, so 1233 would open process 1232. The
 * library refuses such a PID in wk_send and wk_open_descendants; this file opens processes by PID
 * itself and hands the handles on, so it refuses them too.
 */
constexpr uint32_t kPidIgnoredBits = 3;

/*
 * The handle held across a send and its wait. To force it, with PROCESS_TERMINATE too, so the SIGKILL goes
 * to this same process; a process that refuses that right is held without it (forcing it then fails).
 */
HANDLE open_held(uint32_t pid, bool to_force) {
    const DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    if (to_force) {
        const HANDLE process = OpenProcess(access | PROCESS_TERMINATE, FALSE, pid);
        if (process != nullptr || GetLastError() != ERROR_ACCESS_DENIED) {
            return process;
        }
    }
    return OpenProcess(access, FALSE, pid);
}

SendOutcome run_send(const SendRequest& request) {
    SendOutcome out;
    out.pid = request.pid;
    out.result.struct_size = sizeof(wk_result);
    if (request.wait_ms < 0) {
        wk_send(request.pid, request.sig, &request.opts, &out.result);
        return out;
    }
    if ((request.pid & kPidIgnoredBits) != 0) {
        out.result.status = WK_ERR_INVALID_ARGUMENT;
        return out;
    }
    /*
     * With a wait, hold the process from before the send and wait on that same handle: opening it
     * again afterwards could find a new process given the PID after the target exited.
     */
    const HANDLE held = open_held(request.pid, request.force_after_ms >= 0);
    if (held == nullptr) {
        const DWORD error = GetLastError();
        out.result.status = status_for_open_error(error);
        out.result.win32_error = error;
        return out;
    }
    wk_send_handle(held, request.sig, &request.opts, &out.result);
    if (wk_succeeded(out.result.status)) {
        wait_after_send(held, GetTickCount64(), request.wait_ms, request.force_after_ms, request.cancel, request.opts,
                        out);
    }
    CloseHandle(held);
    return out;
}

/* Closes the handles it holds, however the run ends. */
struct HeldHandles {
    std::vector<void*> handles;
    HeldHandles() = default;
    ~HeldHandles() { wk_close_handles(handles.data(), static_cast<uint32_t>(handles.size())); }
    HeldHandles(const HeldHandles&) = delete;
    HeldHandles& operator=(const HeldHandles&) = delete;
};

/*
 * True for a cmd.exe that has child processes. Sent Ctrl+C or Ctrl+Break while it runs a batch file,
 * cmd.exe asks "Terminate batch job (Y/N)?" once the child exits, and waits for an answer nobody
 * gives. Left alone, it goes on when its children exit. The same rule as the CLI's --tree.
 */
bool is_cmd_with_children(void* process) {
    wchar_t path[MAX_PATH] = {0};
    DWORD size = MAX_PATH;
    if (!QueryFullProcessImageNameW(static_cast<HANDLE>(process), 0, path, &size)) {
        return false;
    }
    const wchar_t* name = path;
    for (const wchar_t* c = path; *c != L'\0'; ++c) {
        if (*c == L'\\' || *c == L'/') {
            name = c + 1;
        }
    }
    if (_wcsicmp(name, L"cmd.exe") != 0) {
        return false;
    }
    uint32_t children = 0;
    uint32_t unopened = 0;
    return wk_open_descendants_handle(process, nullptr, 0, &children, &unopened) == WK_OK &&
           (children != 0 || unopened != 0);
}

/*
 * The process's descendants, deepest first, then (include_root) the process, each signaled on its own
 * through a handle held from before the sends. Mirrors the CLI's --tree and --children.
 */
TreeOutcome run_tree(const TreeRequest& request) {
    TreeOutcome out;
    if ((request.pid & kPidIgnoredBits) != 0) {
        out.status = WK_ERR_INVALID_ARGUMENT;
        return out;
    }
    HeldHandles held;
    const HANDLE target = open_held(request.pid, request.force_after_ms >= 0);
    if (target == nullptr) {
        const DWORD error = GetLastError();
        out.status = status_for_open_error(error);
        out.win32_error = error;
        return out;
    }

    uint32_t count = 0;
    wk_status status = WK_ERR_BUFFER_TOO_SMALL;
    std::size_t capacity = 64;
    for (int attempt = 0; attempt < 5 && status == WK_ERR_BUFFER_TOO_SMALL; ++attempt) {
        try {
            held.handles.assign(capacity, nullptr);
        } catch (...) {
            CloseHandle(target);
            throw;
        }
        status = wk_open_descendants_handle(target, held.handles.data(), static_cast<uint32_t>(held.handles.size()),
                                            &count, &out.unopened);
        capacity = static_cast<std::size_t>(count) + 16;
    }
    if (status != WK_OK) {
        held.handles.clear();
        CloseHandle(target);
        out.status = status;
        return out;
    }
    held.handles.resize(count);
    if (request.include_root) {
        try {
            held.handles.push_back(target); /* closed with the rest */
        } catch (...) {
            CloseHandle(target);
            throw;
        }
    } else {
        CloseHandle(target);
    }

    /* Decided before anything is sent: once its children have exited, a cmd.exe has none left to tell by. */
    std::vector<bool> skip(held.handles.size(), false);
    if (request.sig == WK_SIGINT || request.sig == WK_SIGBREAK) {
        for (std::size_t i = 0; i < held.handles.size(); ++i) {
            skip[i] = is_cmd_with_children(held.handles[i]);
        }
    }

    std::vector<std::size_t> waited; /* entries to wait for: signaled or skipped */
    /* Every allocation before the first send: from there on nothing can throw, so a result never
       loses the record of what was sent. */
    waited.reserve(held.handles.size());
    out.entries.resize(held.handles.size());
    for (std::size_t i = 0; i < held.handles.size(); ++i) {
        SendOutcome& entry = out.entries[i];
        entry.pid = GetProcessId(static_cast<HANDLE>(held.handles[i]));
        entry.result.struct_size = sizeof(wk_result);
        if (skip[i]) {
            entry.skipped = true;
            waited.push_back(i);
            continue;
        }
        wk_send_handle(held.handles[i], request.sig, &request.opts, &entry.result);
        if (wk_succeeded(entry.result.status)) {
            waited.push_back(i);
        }
    }

    if (request.wait_ms >= 0) {
        /*
         * Two passes, so a process that outlives its wait (a skipped cmd.exe still running its batch file,
         * or one that couldn't be forced) can't hold up the others: first force every process still running
         * at the one force deadline, then wait for them all by the one overall deadline.
         */
        const ULONGLONG started = GetTickCount64();
        ULONGLONG deadline = started + static_cast<ULONGLONG>(request.wait_ms);
        if (request.force_after_ms >= 0) {
            bool forced_any = false;
            const ULONGLONG force_at = started + static_cast<ULONGLONG>(request.force_after_ms);
            for (const std::size_t i : waited) {
                SendOutcome& entry = out.entries[i];
                if (entry.skipped) {
                    continue; /* never forced: it ends when its children do */
                }
                const HANDLE process = static_cast<HANDLE>(held.handles[i]);
                const Waited waited_for = wait_for(process, request.cancel, left_until(force_at));
                if (waited_for == Waited::cancelled) {
                    entry.cancelled = out.cancelled = true;
                    return out;
                }
                if (waited_for == Waited::timeout) {
                    entry.forced = force(process, request.opts, request.cancel);
                    forced_any = forced_any || entry.forced;
                }
            }
            /* One grace for all the forced processes, from when the last one was forced. (std::max):
               windows.h defines a max macro. */
            if (forced_any) {
                deadline = (std::max)(deadline, GetTickCount64() + static_cast<ULONGLONG>(kForceGraceMs));
            }
        }
        for (const std::size_t i : waited) {
            SendOutcome& entry = out.entries[i];
            const Waited waited_for = wait_for(static_cast<HANDLE>(held.handles[i]), request.cancel,
                                               left_until(deadline));
            entry.exited = waited_for == Waited::exited ? 1 : 0;
            if (waited_for == Waited::cancelled) {
                entry.cancelled = out.cancelled = true;
                break;
            }
        }
    }
    return out;
}

/* The outcome of a run that threw: only std::bad_alloc can, so it is reported as the library would. */
void set_system_error(SendOutcome& out, uint32_t error) {
    out.result.struct_size = sizeof(wk_result);
    out.result.status = WK_ERR_SYSTEM;
    out.result.win32_error = error;
}

void set_system_error(TreeOutcome& out, uint32_t error) {
    out.status = WK_ERR_SYSTEM;
    out.win32_error = error;
}

/* run(request), with any exception turned into WK_ERR_SYSTEM (ERROR_NOT_ENOUGH_MEMORY). */
template <typename Outcome, typename Request>
Outcome run_safely(Outcome (*run)(const Request&), const Request& request) noexcept {
    try {
        return run(request);
    } catch (...) {
        Outcome out{};
        if constexpr (std::is_same_v<Outcome, SendOutcome>) {
            out.pid = request.pid;
        }
        set_system_error(out, ERROR_NOT_ENOUGH_MEMORY);
        return out;
    }
}

/* ---- JavaScript conversions ---------------------------------------------------------------- */

/* Returns from the calling function with nullptr (a pending exception) when a Node-API call fails. */
#define WK_NAPI(call)                                                                                  \
    do {                                                                                               \
        if ((call) != napi_ok) {                                                                       \
            return nullptr;                                                                            \
        }                                                                                              \
    } while (0)

napi_value throw_type_error(napi_env env, const char* message) {
    napi_throw_type_error(env, "ERR_INVALID_ARG_TYPE", message);
    return nullptr;
}

bool set_number(napi_env env, napi_value object, const char* name, double value) {
    napi_value v;
    return napi_create_double(env, value, &v) == napi_ok && napi_set_named_property(env, object, name, v) == napi_ok;
}

bool set_bool(napi_env env, napi_value object, const char* name, bool value) {
    napi_value v;
    return napi_get_boolean(env, value, &v) == napi_ok && napi_set_named_property(env, object, name, v) == napi_ok;
}

napi_value outcome_to_js(napi_env env, const SendOutcome& o) {
    napi_value object;
    WK_NAPI(napi_create_object(env, &object));
    if (!set_number(env, object, "pid", o.pid) || !set_bool(env, object, "skipped", o.skipped) ||
        !set_number(env, object, "status", o.result.status) ||
        !set_number(env, object, "method", o.result.method_used) ||
        !set_number(env, object, "win32Error", o.result.win32_error) ||
        !set_number(env, object, "reason", o.result.reason) || !set_number(env, object, "notes", o.result.notes) ||
        !set_number(env, object, "exited", o.exited) || !set_bool(env, object, "forced", o.forced) ||
        !set_bool(env, object, "cancelled", o.cancelled)) {
        return nullptr;
    }
    return object;
}

napi_value tree_to_js(napi_env env, const TreeOutcome& t) {
    napi_value object;
    napi_value entries;
    WK_NAPI(napi_create_object(env, &object));
    WK_NAPI(napi_create_array_with_length(env, t.entries.size(), &entries));
    for (std::size_t i = 0; i < t.entries.size(); ++i) {
        napi_value entry = outcome_to_js(env, t.entries[i]);
        if (entry == nullptr) {
            return nullptr;
        }
        WK_NAPI(napi_set_element(env, entries, static_cast<uint32_t>(i), entry));
    }
    if (!set_number(env, object, "status", t.status) || !set_number(env, object, "win32Error", t.win32_error) ||
        !set_number(env, object, "unopened", t.unopened) || !set_bool(env, object, "cancelled", t.cancelled)) {
        return nullptr;
    }
    WK_NAPI(napi_set_named_property(env, object, "entries", entries));
    return object;
}

bool get_uint32(napi_env env, napi_value value, uint32_t* out) {
    double d = 0;
    if (napi_get_value_double(env, value, &d) != napi_ok || !(d >= 0 && d <= 4294967295.0) ||
        d != static_cast<double>(static_cast<uint32_t>(d))) {
        return false;
    }
    *out = static_cast<uint32_t>(d);
    return true;
}

bool get_wait(napi_env env, napi_value value, int64_t* out) {
    double d = 0;
    if (napi_get_value_double(env, value, &d) != napi_ok || !(d >= -1 && d <= 4294967294.0)) {
        return false;
    }
    *out = d < 0 ? -1 : static_cast<int64_t>(d);
    return true;
}

bool get_bool(napi_env env, napi_value value, bool* out) {
    return napi_get_value_bool(env, value, out) == napi_ok;
}

/* ---- Promise forms ------------------------------------------------------------------------- */

/*
 * Each Promise job runs on a thread of its own, not on libuv's thread pool: a send can take seconds and
 * a wait as long as asked, and the pool's few threads also serve fs, dns and crypto, which would stall
 * behind them. The result comes back to JavaScript through a threadsafe function, which also keeps the
 * event loop alive until it has.
 *
 * A Worker can end while a job runs. Node then frees the threadsafe function in the Worker's cleanup,
 * whether or not a thread still holds it, so the thread must not touch it afterwards. A cleanup hook,
 * added after the threadsafe function so that it runs before the function is freed (hooks run in
 * reverse order), marks the link closed under its mutex; the thread checks that, under the same mutex,
 * before it calls or releases the function.
 */
struct Link {
    std::mutex mutex;
    bool alive = true;
    napi_threadsafe_function tsfn = nullptr;
};

/* The cleanup hook's argument: its own reference to the link. */
using LinkRef = std::shared_ptr<Link>;

void link_closing(void* arg) {
    std::unique_ptr<LinkRef> ref(static_cast<LinkRef*>(arg));
    const std::lock_guard<std::mutex> lock((*ref)->mutex);
    (*ref)->alive = false;
}

template <typename Request, typename Outcome>
struct Job {
    Request request;
    Outcome outcome;
    napi_deferred deferred = nullptr;
    std::shared_ptr<Link> link;
    LinkRef* hook_arg = nullptr; /* freed by link_closing, or by call_js with the hook removed */
};

void reject_with(napi_env env, napi_deferred deferred, const char* text) {
    napi_value message;
    napi_value error = nullptr;
    if (napi_create_string_utf8(env, text, NAPI_AUTO_LENGTH, &message) == napi_ok) {
        napi_create_error(env, nullptr, message, &error);
    }
    napi_reject_deferred(env, deferred, error);
}

/*
 * promise.cancel(): sets the job's cancel event. It holds the event, so a call after the job is harmless. Under
 * the force lock: a force under way finishes first, and none starts after.
 */
napi_value js_cancel(napi_env env, napi_callback_info info) {
    void* data = nullptr;
    WK_NAPI(napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data));
    Cancel& cancel = **static_cast<std::shared_ptr<Cancel>*>(data);
    const std::lock_guard<std::mutex> held(cancel.lock);
    cancel.cancelled = true;
    SetEvent(cancel.event);
    return nullptr;
}

void finalize_cancel(napi_env, void* data, void*) {
    delete static_cast<std::shared_ptr<Cancel>*>(data);
}

template <typename Request, typename Outcome, Outcome (*Run)(const Request&),
          napi_value (*ToJs)(napi_env, const Outcome&)>
napi_value start_job(napi_env env, const Request& request, const char* name) {
    using JobT = Job<Request, Outcome>;
    std::unique_ptr<JobT> job;
    try {
        job.reset(new JobT());
        job->link = std::make_shared<Link>();
        job->hook_arg = new LinkRef(job->link);
    } catch (...) {
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return nullptr;
    }
    std::unique_ptr<LinkRef> hook_arg(job->hook_arg); /* until the hook is added */
    job->request = request;
    napi_value promise;
    napi_value resource_name;
    WK_NAPI(napi_create_promise(env, &job->deferred, &promise));
    WK_NAPI(napi_create_string_utf8(env, name, NAPI_AUTO_LENGTH, &resource_name));
    {
        std::unique_ptr<std::shared_ptr<Cancel>> cancel_ref(new (std::nothrow) std::shared_ptr<Cancel>(request.cancel));
        napi_value cancel;
        if (cancel_ref == nullptr) {
            napi_throw_error(env, nullptr, "windows-kill: out of memory");
            return nullptr;
        }
        WK_NAPI(napi_create_function(env, "cancel", NAPI_AUTO_LENGTH, js_cancel, cancel_ref.get(), &cancel));
        WK_NAPI(napi_add_finalizer(env, cancel, cancel_ref.get(), finalize_cancel, nullptr, nullptr));
        cancel_ref.release(); /* finalize_cancel frees it */
        WK_NAPI(napi_set_named_property(env, promise, "cancel", cancel));
    }

    /* On the JavaScript thread, with the job the thread finished. env is null when the environment is
       going away (a Worker ending) with the job still queued: link_closing has run, so only the job is
       freed. */
    const auto call_js = [](napi_env env, napi_value, void*, void* data) {
        std::unique_ptr<JobT> j(static_cast<JobT*>(data));
        if (env == nullptr) {
            return;
        }
        napi_remove_env_cleanup_hook(env, link_closing, j->hook_arg);
        delete j->hook_arg;
        napi_value value = ToJs(env, j->outcome);
        if (value != nullptr) {
            napi_resolve_deferred(env, j->deferred, value);
            return;
        }
        napi_value error = nullptr;
        bool pending = false;
        if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
            napi_get_and_clear_last_exception(env, &error);
            napi_reject_deferred(env, j->deferred, error);
            return;
        }
        reject_with(env, j->deferred, "windows-kill: the operation could not complete");
    };
    WK_NAPI(napi_create_threadsafe_function(env, nullptr, nullptr, resource_name, 0, 1, nullptr, nullptr, nullptr,
                                            call_js, &job->link->tsfn));
    if (napi_add_env_cleanup_hook(env, link_closing, job->hook_arg) != napi_ok) {
        napi_release_threadsafe_function(job->link->tsfn, napi_tsfn_abort);
        napi_throw_error(env, nullptr, "windows-kill: could not register a cleanup hook");
        return nullptr;
    }
    hook_arg.release(); /* link_closing or call_js frees it now */

    /* A plain Win32 thread: nothing to catch if it can't start. */
    const auto work = [](void* data) -> DWORD {
        auto* j = static_cast<JobT*>(data);
        j->outcome = run_safely(Run, j->request);
        const std::shared_ptr<Link> link = j->link; /* j may be gone once handed over */
        const std::lock_guard<std::mutex> lock(link->mutex);
        if (!link->alive) {
            delete j; /* the environment is gone, and the threadsafe function with it */
            return 0;
        }
        if (napi_call_threadsafe_function(link->tsfn, j, napi_tsfn_nonblocking) != napi_ok) {
            delete j; /* closing: call_js won't run with it */
        }
        napi_release_threadsafe_function(link->tsfn, napi_tsfn_release);
        return 0;
    };
    /* A 256 KB stack, reserved: plenty for this code and the library (their largest buffers are a few hundred bytes), and one call
       per process in a large Promise.all doesn't use up a 32-bit address space. */
    const HANDLE thread = CreateThread(nullptr, 256 * 1024, work, job.get(), STACK_SIZE_PARAM_IS_A_RESERVATION,
                                       nullptr);
    if (thread == nullptr) {
        napi_remove_env_cleanup_hook(env, link_closing, job->hook_arg);
        delete job->hook_arg;
        napi_release_threadsafe_function(job->link->tsfn, napi_tsfn_abort);
        reject_with(env, job->deferred, "windows-kill: could not start a thread");
        return promise;
    }
    CloseHandle(thread);
    job.release(); /* the thread and then call_js own it now */
    return promise;
}

/* ---- Exported functions -------------------------------------------------------------------- */

/* The Promise form's cancel event; false (an exception pending) if it can't be made. */
template <typename Request>
bool make_cancel(napi_env env, Request& request) {
    try {
        request.cancel = std::make_shared<Cancel>();
    } catch (...) {
    }
    if (!request.cancel || request.cancel->event == nullptr) {
        napi_throw_error(env, nullptr, "windows-kill: could not create an event");
        return false;
    }
    return true;
}

napi_value js_send(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value argv[8];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    SendRequest request;
    uint32_t sig = 0;
    bool async = false;
    request.opts.struct_size = sizeof(wk_options);
    if (argc != 8 || !get_uint32(env, argv[0], &request.pid) || !get_uint32(env, argv[1], &sig) ||
        !get_uint32(env, argv[2], &request.opts.methods) || !get_uint32(env, argv[3], &request.opts.flags) ||
        !get_uint32(env, argv[4], &request.opts.close_end_ms) || !get_wait(env, argv[5], &request.wait_ms) ||
        !get_wait(env, argv[6], &request.force_after_ms) || !get_bool(env, argv[7], &async)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native send");
    }
    request.sig = static_cast<wk_signal>(sig);
    if (async) {
        if (!make_cancel(env, request)) {
            return nullptr;
        }
        return start_job<SendRequest, SendOutcome, run_send, outcome_to_js>(env, request, "windows-kill:send");
    }
    return outcome_to_js(env, run_safely(run_send, request));
}

napi_value js_tree(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value argv[8];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    TreeRequest request;
    uint32_t sig = 0;
    bool async = false;
    request.opts.struct_size = sizeof(wk_options);
    if (argc != 8 || !get_uint32(env, argv[0], &request.pid) || !get_uint32(env, argv[1], &sig) ||
        !get_uint32(env, argv[2], &request.opts.methods) || !get_uint32(env, argv[3], &request.opts.flags) ||
        !get_bool(env, argv[4], &request.include_root) || !get_wait(env, argv[5], &request.wait_ms) ||
        !get_wait(env, argv[6], &request.force_after_ms) || !get_bool(env, argv[7], &async)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native tree");
    }
    request.sig = static_cast<wk_signal>(sig);
    if (async) {
        if (!make_cancel(env, request)) {
            return nullptr;
        }
        return start_job<TreeRequest, TreeOutcome, run_tree, tree_to_js>(env, request, "windows-kill:tree");
    }
    return tree_to_js(env, run_safely(run_tree, request));
}

napi_value js_version(napi_env env, napi_callback_info) {
    napi_value v;
    WK_NAPI(napi_create_string_utf8(env, wk_version_string(), NAPI_AUTO_LENGTH, &v));
    return v;
}

} // namespace

NAPI_MODULE_INIT(/* napi_env env, napi_value exports */) {
    /*
     * A Worker unloads the addons it loaded when it ends (FreeLibrary), but a Promise form's thread can
     * outlive it, still running code in this module. Keep the module loaded for the life of the process,
     * as it is when the main thread loads it, which Node never unloads.
     */
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&js_send), &self)) {
        napi_throw_error(env, nullptr, "windows-kill: could not keep the addon loaded");
        return nullptr;
    }
    const napi_property_descriptor properties[] = {
        {"send", nullptr, js_send, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"tree", nullptr, js_tree, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"version", nullptr, js_version, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
    };
    if (napi_define_properties(env, exports, sizeof(properties) / sizeof(properties[0]), properties) != napi_ok) {
        return nullptr;
    }
    return exports;
}
