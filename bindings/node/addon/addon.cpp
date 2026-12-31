/*
 * windows-kill Node-API addon: the glue between the JavaScript package (src/native.ts) and the C API.
 *
 * It links the library statically, so the library's helpers (wk-helper-*.exe) are looked for next to
 * this .node file. Every function has a blocking form and a Promise form; the Promise form runs the
 * same work on a thread of its own (see start_job), since a send can take seconds.
 *
 * No C++ exception leaves this file, as none leaves the C library: one that can only come from running
 * out of memory becomes WK_ERR_SYSTEM with ERROR_NOT_ENOUGH_MEMORY (run_safely).
 *
 *   send(pid, signal, methods, flags, closeEndMs, waitMs, forceAfterMs, async[, cancelled])
 *       -> { status, method, win32Error, reason, notes, exited, forced }
 *   tree(pid, signal, methods, flags, treeFlags, waitMs, forceAfterMs, async[, cancelled])
 *       -> { status, win32Error, unopened, ok, entries: [{ pid, skipped, status, method, win32Error, reason,
 *            notes, exited, forced }] }
 *   stopService(name, flags, waitMs, forceAfterMs, async)
 *       -> { pid, status, method, win32Error, reason, notes, exited, forced }   (wk_stop_service)
 *   enableTrace()   (wk_set_trace, once: each call's trace lines to the call itself, see on_trace)
 *   setHelperTimeout(ms) -> status   (wk_set_helper_timeout)
 *   version() -> "4.0.0-beta.26"
 *   cli(args) -> exit code   (the command line, cli.cpp: its output goes to this process's stdout and stderr)
 *
 * send, tree and stopService take one more argument, collect (default false): with WK_FLAG_DEBUG_TRACE and enableTrace,
 * the call's trace lines come back in its result as trace: [{ pid, signal, method, outcome, win32Error, notes, text }],
 * in the order they happened, instead of going to stderr.
 * waitMs is -1 for no wait. exited is -1 (not waited for), 0 (still running) or 1 (exited).
 * forceAfterMs is -1, or how long after the signal a process still running is sent SIGKILL (forced);
 * it needs a wait at least that long. The Promise form's promise has a cancel() method: it ends the wait
 * at once (cancelled), and nothing is forced after it. cancelled, which the Promise form needs, sets the cancel
 * before the call: the library then checks the arguments and sends nothing. The JavaScript layer checks the arguments;
 * this file only refuses what it can't convert.
 */
#ifndef NAPI_VERSION
#  define NAPI_VERSION 8
#endif
#include <node_api.h>

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

#include "windows_kill.h"

int wk_node_cli(int argc, wchar_t* argv[]) noexcept; /* cli.cpp */

namespace {

/* One line of the debug trace (wk_trace_event), copied: the library's text lives only during its call. */
struct TraceLine {
    uint32_t pid = 0;
    wk_signal sig = 0;
    uint32_t method = 0;
    wk_trace_outcome outcome = 0;
    uint32_t win32_error = 0;
    uint32_t notes = 0;
    std::string text;
};

/*
 * The lines of the call this thread is making, when the call collects them (run_safely). Never JavaScript from here:
 * the library calls on the thread that sends, which is a Promise form's own thread or, for a blocking form, the
 * JavaScript thread in the middle of a native call. The lines go back with the call's result, and the JavaScript layer
 * gives them to setTrace's function on the JavaScript thread, before the call returns or its promise settles.
 */
thread_local std::vector<TraceLine>* t_trace = nullptr;

/* wk_set_trace's function, once enableTrace has set it. A call that doesn't collect gets stderr, as without one. */
void WK_CALL on_trace(const wk_trace_event* e, void*) noexcept {
    if (t_trace == nullptr) {
        std::fprintf(stderr, "%s\n", e->text);
        std::fflush(stderr);
        return;
    }
    try {
        t_trace->push_back(TraceLine{e->pid, e->signal, e->method, e->outcome, e->win32_error, e->notes, e->text});
    } catch (...) { // NOLINT(bugprone-empty-catch): out of memory, and that line is lost; the send goes on
    }
}

/* One send's outcome, as the library reports it, plus whether the process exited during the wait. */
struct SendOutcome {
    uint32_t pid = 0;
    bool skipped = false;
    wk_result result{};
    int32_t exited = -1;
    bool forced = false; /* sent SIGKILL after force_after_ms, and that succeeded */
    std::vector<TraceLine> trace;
};

/* A Promise job's wk_cancel, set by the promise's cancel(); null in the blocking form. */
struct Cancel {
    wk_cancel* native = wk_cancel_create();
    Cancel() = default;
    ~Cancel() { wk_cancel_free(native); }
    Cancel(const Cancel&) = delete;
    Cancel& operator=(const Cancel&) = delete;
};

struct SendRequest {
    uint32_t pid = 0;
    std::shared_ptr<void> process; /* a find()'s handle, this call's own copy (get_target): sent through it, not pid */
    wk_signal sig = 0;
    wk_options opts{};
    int64_t wait_ms = -1;
    int64_t force_after_ms = -1;
    std::shared_ptr<Cancel> cancel;
    bool collect = false; /* the trace's lines into the outcome */
};

struct TreeRequest {
    uint32_t pid = 0;
    std::shared_ptr<void> process; /* as SendRequest's */
    wk_signal sig = 0;
    wk_options opts{};
    uint32_t tree_flags = 0; /* WK_TREE_* */
    int64_t wait_ms = -1;
    int64_t force_after_ms = -1;
    std::shared_ptr<Cancel> cancel;
    bool collect = false; /* the trace's lines into the outcome */
};

/* wk_send_matching's: the search's texts (empty and not set: NULL, "any"), port and WK_MATCH_* flags. */
struct MatchingRequest : TreeRequest {
    std::wstring texts[6]; /* name, path, directory, command line, environment variable's name and value */
    bool set[6] = {};
    uint32_t port = 0;
    uint32_t match_flags = 0;
};

struct ServiceRequest {
    uint32_t pid = 0; /* run_safely's: the service's process isn't known before */
    std::wstring name;
    wk_options opts{};
    int64_t wait_ms = -1;
    int64_t force_after_ms = -1;
    std::shared_ptr<Cancel> cancel;
    bool collect = false; /* the trace's lines into the outcome */
};

void free_results(wk_process_result* entries) {
    wk_free_results(entries);
}

struct TreeOutcome {
    wk_status status = WK_OK; /* opening the target and listing its descendants */
    uint32_t win32_error = 0;
    uint32_t unopened = 0;
    bool ok = false; /* wk_tree_result.ok */
    /* The library's own array, kept as it is: nothing is allocated once the tree was signaled. */
    std::unique_ptr<wk_process_result, void (*)(wk_process_result*)> entries{nullptr, free_results};
    uint32_t count = 0;
    std::vector<TraceLine> trace;
};

/* -1 (none) or a time in ms, as the library takes it. */
uint32_t library_ms(int64_t ms) {
    return ms < 0 ? WK_NO_WAIT : ms > static_cast<int64_t>(WK_MAX_WAIT) ? WK_MAX_WAIT : static_cast<uint32_t>(ms);
}

wk_wait_options wait_options(int64_t wait_ms, int64_t force_after_ms, uint32_t tree_flags) {
    return wk_wait_options{sizeof(wk_wait_options), library_ms(wait_ms), library_ms(force_after_ms), tree_flags};
}

SendOutcome from_library(const wk_process_result& r) {
    SendOutcome out;
    out.pid = r.pid;
    out.skipped = r.skipped != 0;
    out.result.struct_size = sizeof(wk_result);
    out.result.status = r.status;
    out.result.method_used = r.method_used;
    out.result.win32_error = r.win32_error;
    out.result.reason = r.reason;
    out.result.notes = r.notes;
    out.exited = r.exited;
    out.forced = r.forced != 0;
    return out;
}

/* wk_send_wait (wk_send_wait_handle for a held process): the library holds the process from before the send, waits,
   and forces if asked. */
SendOutcome run_send(const SendRequest& request) {
    const wk_wait_options wait = wait_options(request.wait_ms, request.force_after_ms, 0);
    wk_cancel* cancel = request.cancel ? request.cancel->native : nullptr;
    wk_process_result r{};
    if (request.process) {
        wk_send_wait_handle(request.process.get(), request.sig, &request.opts, &wait, cancel, &r);
    } else {
        wk_send_wait(request.pid, request.sig, &request.opts, &wait, cancel, &r);
    }
    return from_library(r);
}

/* wk_stop_service: the SCM stop, the wait for the service to stop, and the force if asked. */
SendOutcome run_service(const ServiceRequest& request) {
    const wk_wait_options wait = wait_options(request.wait_ms, request.force_after_ms, 0);
    wk_process_result r{};
    wk_stop_service(request.name.c_str(), &request.opts, &wait, request.cancel ? request.cancel->native : nullptr, &r);
    return from_library(r);
}

/* wk_send_tree (wk_send_tree_handle for a held root), which returns an array it allocated (allocated before anything
   is sent). */
TreeOutcome run_tree(const TreeRequest& request) {
    const wk_wait_options wait = wait_options(request.wait_ms, request.force_after_ms, request.tree_flags);
    TreeOutcome out;
    wk_process_result* entries = nullptr;
    wk_tree_result tree{};
    tree.struct_size = sizeof(wk_tree_result);   /* with ok */
    tree.entry_size = sizeof(wk_process_result); /* the array is indexed */
    wk_cancel* cancel = request.cancel ? request.cancel->native : nullptr;
    if (request.process) {
        wk_send_tree_handle(request.process.get(), request.sig, &request.opts, &wait, cancel, &entries, &tree);
    } else {
        wk_send_tree(request.pid, request.sig, &request.opts, &wait, cancel, &entries, &tree);
    }
    out.entries.reset(entries);
    out.status = tree.status;
    out.win32_error = tree.win32_error;
    out.unopened = tree.unopened;
    out.ok = tree.ok != 0;
    if (tree.status == WK_OK && entries != nullptr) {
        out.count = tree.count;
    }
    return out;
}

/* wk_send_matching: the search, then each match sent the signal through the handle it holds; the entries come with
   WK_ERR_SEVERAL_MATCHES too, to say which processes match. */
TreeOutcome run_matching(const MatchingRequest& request) {
    const wk_wait_options wait = wait_options(request.wait_ms, request.force_after_ms, 0);
    wk_match m{};
    m.struct_size = sizeof(wk_match);
    m.flags = request.match_flags;
    m.port = request.port;
    const wchar_t** fields[6] = {&m.name, &m.path, &m.directory, &m.command_line, &m.env_name, &m.env_value};
    for (int i = 0; i < 6; ++i) {
        *fields[i] = request.set[i] ? request.texts[i].c_str() : nullptr;
    }
    TreeOutcome out;
    wk_process_result* entries = nullptr;
    wk_tree_result tree{};
    tree.struct_size = sizeof(wk_tree_result);   /* with ok */
    tree.entry_size = sizeof(wk_process_result); /* the array is indexed */
    wk_send_matching(&m, request.sig, &request.opts, &wait, request.cancel ? request.cancel->native : nullptr, &entries,
                     &tree);
    out.entries.reset(entries);
    out.status = tree.status;
    out.win32_error = tree.win32_error;
    out.unopened = tree.unopened;
    out.ok = tree.ok != 0;
    out.count = entries != nullptr ? tree.count : 0;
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

/* run(request), with any exception turned into WK_ERR_SYSTEM (ERROR_NOT_ENOUGH_MEMORY), and the trace's lines in it if
   the request collects them. */
template <typename Outcome, typename Request>
Outcome run_safely(Outcome (*run)(const Request&), const Request& request) noexcept {
    std::vector<TraceLine> lines;
    t_trace = request.collect ? &lines : nullptr;
    Outcome out{};
    try {
        out = run(request);
    } catch (...) {
        out = Outcome{};
        if constexpr (std::is_same_v<Outcome, SendOutcome>) {
            out.pid = request.pid;
        }
        set_system_error(out, ERROR_NOT_ENOUGH_MEMORY);
    }
    t_trace = nullptr;
    out.trace = std::move(lines);
    return out;
}

/* ---- JavaScript conversions ---------------------------------------------------------------- */

/* Returns from the calling function with nullptr (a pending exception) when a Node-API call fails. */
#define WK_NAPI(call)                                                                                                  \
    do {                                                                                                               \
        if ((call) != napi_ok) {                                                                                       \
            return nullptr;                                                                                            \
        }                                                                                                              \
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

/* The trace's lines as result.trace, if there are any. */
bool set_trace_lines(napi_env env, napi_value object, const std::vector<TraceLine>& lines) {
    if (lines.empty()) {
        return true;
    }
    napi_value array;
    if (napi_create_array_with_length(env, lines.size(), &array) != napi_ok) {
        return false;
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        const TraceLine& l = lines[i];
        napi_value line;
        napi_value text;
        if (napi_create_object(env, &line) != napi_ok || !set_number(env, line, "pid", l.pid) ||
            !set_number(env, line, "signal", l.sig) || !set_number(env, line, "method", l.method) ||
            !set_number(env, line, "outcome", l.outcome) || !set_number(env, line, "win32Error", l.win32_error) ||
            !set_number(env, line, "notes", l.notes) ||
            napi_create_string_utf8(env, l.text.c_str(), l.text.size(), &text) != napi_ok ||
            napi_set_named_property(env, line, "text", text) != napi_ok ||
            napi_set_element(env, array, static_cast<uint32_t>(i), line) != napi_ok) {
            return false;
        }
    }
    return napi_set_named_property(env, object, "trace", array) == napi_ok;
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
        !set_trace_lines(env, object, o.trace)) {
        return nullptr;
    }
    return object;
}

napi_value tree_to_js(napi_env env, const TreeOutcome& t) {
    napi_value object;
    napi_value entries;
    WK_NAPI(napi_create_object(env, &object));
    WK_NAPI(napi_create_array_with_length(env, t.count, &entries));
    for (uint32_t i = 0; i < t.count; ++i) {
        napi_value entry = outcome_to_js(env, from_library(t.entries.get()[i]));
        if (entry == nullptr) {
            return nullptr;
        }
        WK_NAPI(napi_set_element(env, entries, i, entry));
    }
    if (!set_number(env, object, "status", t.status) || !set_number(env, object, "win32Error", t.win32_error) ||
        !set_number(env, object, "unopened", t.unopened) || !set_bool(env, object, "ok", t.ok) ||
        !set_trace_lines(env, object, t.trace)) {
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

/* A handle wk_open_matching opened, held by a JavaScript object: closeMatched closes it, or the GC does. */
struct Held {
    HANDLE process;
};

/*
 * A send's target: a PID, or a find()'s { held }, whose handle is duplicated for the call: a close() or the GC while a
 * Promise form runs can't close it under the library. False with an exception pending if neither.
 */
bool get_target(napi_env env, napi_value value, uint32_t* pid, std::shared_ptr<void>* process) {
    napi_valuetype type = napi_undefined;
    void* data = nullptr;
    if (napi_typeof(env, value, &type) == napi_ok && type != napi_external && get_uint32(env, value, pid)) {
        return true;
    }
    if (type != napi_external || napi_get_value_external(env, value, &data) != napi_ok ||
        static_cast<Held*>(data)->process == nullptr) {
        throw_type_error(env, "windows-kill: bad target for the native send (a PID, or an open match)");
        return false;
    }
    HANDLE copy = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), static_cast<Held*>(data)->process, GetCurrentProcess(), &copy, 0, FALSE,
                        DUPLICATE_SAME_ACCESS) == 0) {
        char text[96];
        std::snprintf(text, sizeof text, "windows-kill: can't hold the process (win32 error %lu)", GetLastError());
        napi_throw_error(env, nullptr, text);
        return false;
    }
    try {
        process->reset(copy, CloseHandle);
    } catch (...) { // reset closed copy
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return false;
    }
    *pid = GetProcessId(copy);
    return true;
}

/* An argument that may be left out: false then. */
bool get_optional_bool(napi_env env, napi_value value, bool* out) {
    napi_valuetype type = napi_undefined;
    if (napi_typeof(env, value, &type) != napi_ok) {
        return false;
    }
    *out = false;
    return type == napi_undefined || get_bool(env, value, out);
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
    std::shared_ptr<Cancel> cancel; /* set as the environment goes: a wait under way ends instead of running on */
};

/* The cleanup hook's argument: its own reference to the link. */
using LinkRef = std::shared_ptr<Link>;

void link_closing(void* arg) {
    std::unique_ptr<LinkRef> ref(static_cast<LinkRef*>(arg));
    const std::lock_guard<std::mutex> lock((*ref)->mutex);
    (*ref)->alive = false;
    if ((*ref)->cancel) {
        wk_cancel_set((*ref)->cancel->native);
    }
}

template <typename Request, typename Outcome> struct Job {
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
    wk_cancel_set(cancel.native); /* the library's lock: a force under way finishes first, none starts after */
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
        job->link->cancel = request.cancel;
        job->hook_arg = new LinkRef(job->link);
        job->request = request; /* a ServiceRequest's name allocates */
    } catch (...) {
        if (job) {
            delete job->hook_arg; /* null, or not yet owned by anything else */
        }
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return nullptr;
    }
    std::unique_ptr<LinkRef> hook_arg(job->hook_arg); /* until the hook is added */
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
    /* A 256 KB stack, reserved: plenty for this code and the library (their largest buffers are a few hundred bytes),
       and one call per process in a large Promise.all doesn't use up a 32-bit address space. */
    const HANDLE thread =
        CreateThread(nullptr, 256 * 1024, work, job.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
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

/* The Promise form's cancel event, set already if `cancelled`; false (an exception pending) if it can't be made. */
template <typename Request> bool make_cancel(napi_env env, Request& request, bool cancelled = false) {
    try {
        request.cancel = std::make_shared<Cancel>();
    } catch (...) {
    }
    if (!request.cancel || request.cancel->native == nullptr) {
        napi_throw_error(env, nullptr, "windows-kill: could not create an event");
        return false;
    }
    if (cancelled) {
        wk_cancel_set(request.cancel->native);
    }
    return true;
}

napi_value js_send(napi_env env, napi_callback_info info) {
    size_t argc = 10;
    napi_value argv[10]; /* filled with undefined past argc */
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    SendRequest request;
    uint32_t sig = 0;
    bool async = false;
    bool cancelled = false;
    request.opts.struct_size = sizeof(wk_options);
    if (!get_target(env, argv[0], &request.pid, &request.process)) {
        return nullptr;
    }
    if (argc < 8 || !get_uint32(env, argv[1], &sig) || !get_uint32(env, argv[2], &request.opts.methods) ||
        !get_uint32(env, argv[3], &request.opts.flags) || !get_uint32(env, argv[4], &request.opts.close_end_ms) ||
        !get_wait(env, argv[5], &request.wait_ms) || !get_wait(env, argv[6], &request.force_after_ms) ||
        !get_bool(env, argv[7], &async) || (async && !get_bool(env, argv[8], &cancelled)) ||
        !get_optional_bool(env, argv[9], &request.collect)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native send");
    }
    request.sig = static_cast<wk_signal>(sig);
    if (async) {
        if (!make_cancel(env, request, cancelled)) {
            return nullptr;
        }
        return start_job<SendRequest, SendOutcome, run_send, outcome_to_js>(env, request, "windows-kill:send");
    }
    return outcome_to_js(env, run_safely(run_send, request));
}

/* wk_process_exists, for signal 0: blocking, as it only opens the process. */
napi_value js_exists(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    SendOutcome o;
    if (argc != 1 || !get_uint32(env, argv[0], &o.pid)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native exists");
    }
    o.result.struct_size = sizeof(wk_result);
    wk_process_exists(o.pid, &o.result);
    return outcome_to_js(env, o);
}

bool set_check(napi_env env, napi_value object, const char* name, const wk_method_check& c) {
    napi_value check;
    return napi_create_object(env, &check) == napi_ok && set_number(env, check, "check", c.check) &&
           set_number(env, check, "reason", c.reason) && set_number(env, check, "win32Error", c.win32_error) &&
           napi_set_named_property(env, object, name, check) == napi_ok;
}

/* wk_explain: what a send would do; nothing is sent. Blocking, as it only opens and reads the process. */
napi_value js_explain(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value argv[5];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    uint32_t pid = 0;
    uint32_t sig = 0;
    wk_options opts{};
    opts.struct_size = sizeof(wk_options);
    if (argc != 5 || !get_uint32(env, argv[0], &pid) || !get_uint32(env, argv[1], &sig) ||
        !get_uint32(env, argv[2], &opts.methods) || !get_uint32(env, argv[3], &opts.flags) ||
        !get_uint32(env, argv[4], &opts.close_end_ms)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native explain");
    }
    wk_explanation e{};
    e.struct_size = sizeof(wk_explanation);
    wk_explain(pid, static_cast<wk_signal>(sig), &opts, &e);
    napi_value object;
    WK_NAPI(napi_create_object(env, &object));
    if (!set_number(env, object, "status", e.status) || !set_number(env, object, "method", e.method) ||
        !set_number(env, object, "win32Error", e.win32_error) || !set_number(env, object, "reason", e.reason) ||
        !set_number(env, object, "notes", e.notes) || !set_number(env, object, "machine", e.machine) ||
        !set_number(env, object, "subsystem", e.subsystem) ||
        !set_number(env, object, "ignoresCtrlC", e.ignores_ctrl_c) ||
        !set_number(env, object, "othersOnConsole", e.others_on_console) ||
        !set_check(env, object, "kernel32", e.kernel32) || !set_check(env, object, "helper", e.helper) ||
        !set_check(env, object, "window", e.window) || !set_check(env, object, "terminate", e.terminate)) {
        return nullptr;
    }
    return object;
}

napi_value js_stop_service(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value argv[6]; /* filled with undefined past argc */
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    ServiceRequest request;
    bool async = false;
    size_t length = 0;
    request.opts.struct_size = sizeof(wk_options);
    request.opts.methods = WK_METHOD_DEFAULT;
    if (argc < 5 || napi_get_value_string_utf16(env, argv[0], nullptr, 0, &length) != napi_ok || length == 0 ||
        !get_uint32(env, argv[1], &request.opts.flags) || !get_wait(env, argv[2], &request.wait_ms) ||
        !get_wait(env, argv[3], &request.force_after_ms) || !get_bool(env, argv[4], &async) ||
        !get_optional_bool(env, argv[5], &request.collect)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native stopService");
    }
    try {
        request.name.resize(length + 1);
    } catch (...) {
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return nullptr;
    }
    WK_NAPI(napi_get_value_string_utf16(env, argv[0], reinterpret_cast<char16_t*>(request.name.data()), length + 1,
                                        &length));
    request.name.resize(length);
    if (async) {
        if (!make_cancel(env, request)) {
            return nullptr;
        }
        return start_job<ServiceRequest, SendOutcome, run_service, outcome_to_js>(env, request,
                                                                                  "windows-kill:stopService");
    }
    return outcome_to_js(env, run_safely(run_service, request));
}

napi_value js_tree(napi_env env, napi_callback_info info) {
    size_t argc = 10;
    napi_value argv[10]; /* filled with undefined past argc */
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    TreeRequest request;
    uint32_t sig = 0;
    bool async = false;
    bool cancelled = false;
    request.opts.struct_size = sizeof(wk_options);
    if (!get_target(env, argv[0], &request.pid, &request.process)) {
        return nullptr;
    }
    if (argc < 8 || !get_uint32(env, argv[1], &sig) || !get_uint32(env, argv[2], &request.opts.methods) ||
        !get_uint32(env, argv[3], &request.opts.flags) || !get_uint32(env, argv[4], &request.tree_flags) ||
        !get_wait(env, argv[5], &request.wait_ms) || !get_wait(env, argv[6], &request.force_after_ms) ||
        !get_bool(env, argv[7], &async) || (async && !get_bool(env, argv[8], &cancelled)) ||
        !get_optional_bool(env, argv[9], &request.collect)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native tree");
    }
    request.sig = static_cast<wk_signal>(sig);
    if (async) {
        if (!make_cancel(env, request, cancelled)) {
            return nullptr;
        }
        return start_job<TreeRequest, TreeOutcome, run_tree, tree_to_js>(env, request, "windows-kill:tree");
    }
    return tree_to_js(env, run_safely(run_tree, request));
}

/* A search's text: an empty `out` for null, so the field is NULL ("any"); false for anything but null or a string. */
bool get_optional_text(napi_env env, napi_value value, std::wstring* out, bool* set) {
    napi_valuetype type = napi_undefined;
    size_t length = 0;
    *set = false;
    if (napi_typeof(env, value, &type) != napi_ok) {
        return false;
    }
    if (type == napi_null) {
        return true;
    }
    if (type != napi_string || napi_get_value_string_utf16(env, value, nullptr, 0, &length) != napi_ok) {
        return false;
    }
    out->resize(length + 1);
    *set = true;
    return napi_get_value_string_utf16(env, value, reinterpret_cast<char16_t*>(out->data()), length + 1, &length) ==
           napi_ok;
}

void finalize_held(napi_env, void* data, void*) {
    auto* held = static_cast<Held*>(data);
    if (held->process != nullptr) {
        CloseHandle(held->process);
    }
    delete held;
}

/*
 * wk_open_matching(name, path, directory, commandLine, envName, envValue, port, flags):
 * { status, unopened, processes: [{ pid, held }] }.
 */
napi_value js_find(napi_env env, napi_callback_info info) {
    size_t argc = 8;
    napi_value argv[8];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    std::wstring texts[6];
    bool set[6] = {};
    wk_match m{};
    m.struct_size = sizeof(wk_match);
    try {
        bool ok = argc == 8 && get_uint32(env, argv[6], &m.port) && get_uint32(env, argv[7], &m.flags);
        for (int i = 0; ok && i < 6; ++i) {
            ok = get_optional_text(env, argv[i], &texts[i], &set[i]);
        }
        if (!ok) {
            return throw_type_error(env, "windows-kill: bad arguments to the native find");
        }
        const wchar_t** fields[6] = {&m.name, &m.path, &m.directory, &m.command_line, &m.env_name, &m.env_value};
        for (int i = 0; i < 6; ++i) {
            *fields[i] = set[i] ? texts[i].c_str() : nullptr;
        }
        std::vector<void*> handles(16);
        uint32_t count = 0;
        uint32_t unopened = 0;
        wk_status status = WK_OK;
        for (int attempt = 0;; ++attempt) {
            status = wk_open_matching(&m, handles.data(), static_cast<uint32_t>(handles.size()), &count, &unopened);
            if (status != WK_ERR_BUFFER_TOO_SMALL || attempt == 4) {
                break;
            }
            handles.assign(static_cast<size_t>(count) + 16, nullptr); /* the list may grow meanwhile */
        }
        if (status != WK_OK) {
            count = 0;
        }
        napi_value object;
        napi_value list;
        if (napi_create_object(env, &object) != napi_ok ||
            napi_create_array_with_length(env, count, &list) != napi_ok) {
            wk_close_handles(handles.data(), count); /* not handed out: nothing else closes them */
            return nullptr;
        }
        bool built = set_number(env, object, "status", status) && set_number(env, object, "unopened", unopened);
        for (uint32_t i = 0; i < count; ++i) {
            auto* held = new Held{static_cast<HANDLE>(handles[i])};
            napi_value external;
            napi_value process;
            if (napi_create_external(env, held, finalize_held, nullptr, &external) != napi_ok) {
                finalize_held(env, held, nullptr);
                built = false;
            }
            built = built && napi_create_object(env, &process) == napi_ok &&
                    set_number(env, process, "pid", GetProcessId(held->process)) &&
                    napi_set_named_property(env, process, "held", external) == napi_ok &&
                    napi_set_element(env, list, i, process) == napi_ok;
            for (uint32_t j = i + 1; !built && j < count; ++j) {
                CloseHandle(static_cast<HANDLE>(handles[j])); /* not handed out: nothing else closes them */
            }
            if (!built) {
                return nullptr;
            }
        }
        WK_NAPI(napi_set_named_property(env, object, "processes", list));
        return built ? object : nullptr;
    } catch (const std::bad_alloc&) {
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return nullptr;
    }
}

/*
 * wk_send_matching(name, path, directory, commandLine, envName, envValue, port, matchFlags, sig, methods, flags,
 * closeEndMs, waitMs, forceAfterMs, async, cancelled?, collect?): as tree's outcome, or with async a promise of it.
 */
napi_value js_send_matching(napi_env env, napi_callback_info info) {
    size_t argc = 17;
    napi_value argv[17]; /* filled with undefined past argc */
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    MatchingRequest request;
    uint32_t sig = 0;
    bool async = false;
    bool cancelled = false;
    request.opts.struct_size = sizeof(wk_options);
    try {
        bool ok = argc >= 15 && get_uint32(env, argv[6], &request.port) &&
                  get_uint32(env, argv[7], &request.match_flags) && get_uint32(env, argv[8], &sig) &&
                  get_uint32(env, argv[9], &request.opts.methods) && get_uint32(env, argv[10], &request.opts.flags) &&
                  get_uint32(env, argv[11], &request.opts.close_end_ms) && get_wait(env, argv[12], &request.wait_ms) &&
                  get_wait(env, argv[13], &request.force_after_ms) && get_bool(env, argv[14], &async) &&
                  (!async || get_bool(env, argv[15], &cancelled)) && get_optional_bool(env, argv[16], &request.collect);
        for (int i = 0; ok && i < 6; ++i) {
            ok = get_optional_text(env, argv[i], &request.texts[i], &request.set[i]);
        }
        if (!ok) {
            return throw_type_error(env, "windows-kill: bad arguments to the native sendMatching");
        }
    } catch (const std::bad_alloc&) {
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return nullptr;
    }
    request.sig = static_cast<wk_signal>(sig);
    if (async) {
        if (!make_cancel(env, request, cancelled)) {
            return nullptr;
        }
        return start_job<MatchingRequest, TreeOutcome, run_matching, tree_to_js>(env, request,
                                                                                 "windows-kill:sendMatching");
    }
    return tree_to_js(env, run_safely(run_matching, request));
}

/* Closes the handle of a { held } from find; again does nothing. */
napi_value js_close_matched(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    void* data = nullptr;
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    if (argc != 1 || napi_get_value_external(env, argv[0], &data) != napi_ok) {
        return throw_type_error(env, "windows-kill: bad arguments to the native closeMatched");
    }
    auto* held = static_cast<Held*>(data);
    if (held->process != nullptr) {
        CloseHandle(held->process);
        held->process = nullptr;
    }
    return nullptr;
}

napi_value js_version(napi_env env, napi_callback_info) {
    napi_value v;
    WK_NAPI(napi_create_string_utf8(env, wk_version_string(), NAPI_AUTO_LENGTH, &v));
    return v;
}

/* wk_reason_string: the library's words for a reason, as windows-kill.exe prints them. */
napi_value js_reason_string(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    uint32_t reason = 0;
    if (argc != 1 || !get_uint32(env, argv[0], &reason)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native reasonString");
    }
    napi_value v;
    WK_NAPI(napi_create_string_utf8(env, wk_reason_string(static_cast<wk_reason>(reason)), NAPI_AUTO_LENGTH, &v));
    return v;
}

/* wk_status_name or wk_reason_name of the one argument: a string, or null for a value the library doesn't know. */
napi_value name_of(napi_env env, napi_callback_info info, const char*(WK_CALL* name_for)(int32_t), const char* what) {
    size_t argc = 1;
    napi_value argv[1];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    uint32_t value = 0;
    if (argc != 1 || !get_uint32(env, argv[0], &value)) {
        return throw_type_error(env, what);
    }
    const char* name = name_for(static_cast<int32_t>(value));
    napi_value v;
    if (name == nullptr) {
        WK_NAPI(napi_get_null(env, &v));
    } else {
        WK_NAPI(napi_create_string_utf8(env, name, NAPI_AUTO_LENGTH, &v));
    }
    return v;
}

napi_value js_status_name(napi_env env, napi_callback_info info) {
    return name_of(env, info, wk_status_name, "windows-kill: bad arguments to the native statusName");
}

napi_value js_reason_name(napi_env env, napi_callback_info info) {
    return name_of(env, info, wk_reason_name, "windows-kill: bad arguments to the native reasonName");
}

/* enableTrace(): the library's trace to on_trace from now on, for the whole process (every Worker shares the library).
   Without a collecting call, a line still goes to stderr, so it is never taken back. */
napi_value js_enable_trace(napi_env, napi_callback_info) {
    wk_set_trace(on_trace, nullptr);
    return nullptr;
}

/* setHelperTimeout(ms): wk_set_helper_timeout, for the whole process (every Worker shares the library). */
napi_value js_set_helper_timeout(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    uint32_t ms = 0;
    if (argc != 1 || !get_uint32(env, argv[0], &ms)) {
        return throw_type_error(env, "windows-kill: bad arguments to the native setHelperTimeout");
    }
    napi_value v;
    WK_NAPI(napi_create_int32(env, wk_set_helper_timeout(ms), &v));
    return v;
}

/* The command line with these arguments, after argv[0], in UTF-16 as wmain takes them. It blocks until it ends. */
napi_value js_cli(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    WK_NAPI(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
    bool array = false;
    uint32_t count = 0;
    if (argc != 1 || napi_is_array(env, argv[0], &array) != napi_ok || !array ||
        napi_get_array_length(env, argv[0], &count) != napi_ok) {
        return throw_type_error(env, "windows-kill: bad arguments to the native cli");
    }
    std::vector<std::wstring> args;
    std::vector<wchar_t*> pointers;
    try {
        args.resize(static_cast<size_t>(count) + 1);
        args[0] = L"windows-kill";
        for (uint32_t i = 0; i < count; ++i) {
            napi_value item;
            size_t length = 0;
            WK_NAPI(napi_get_element(env, argv[0], i, &item));
            if (napi_get_value_string_utf16(env, item, nullptr, 0, &length) != napi_ok) {
                return throw_type_error(env, "windows-kill: bad arguments to the native cli");
            }
            std::wstring& arg = args[static_cast<size_t>(i) + 1];
            arg.resize(length + 1);
            WK_NAPI(
                napi_get_value_string_utf16(env, item, reinterpret_cast<char16_t*>(arg.data()), length + 1, &length));
            arg.resize(length);
        }
        for (std::wstring& arg : args) {
            pointers.push_back(arg.data());
        }
        pointers.push_back(nullptr);
    } catch (...) {
        napi_throw_error(env, nullptr, "windows-kill: out of memory");
        return nullptr;
    }
    napi_value code;
    WK_NAPI(napi_create_int32(env, wk_node_cli(static_cast<int>(args.size()), pointers.data()), &code));
    return code;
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
        {"stopService", nullptr, js_stop_service, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"exists", nullptr, js_exists, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"explain", nullptr, js_explain, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"enableTrace", nullptr, js_enable_trace, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"setHelperTimeout", nullptr, js_set_helper_timeout, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"find", nullptr, js_find, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"sendMatching", nullptr, js_send_matching, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"closeMatched", nullptr, js_close_matched, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"version", nullptr, js_version, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"reasonString", nullptr, js_reason_string, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"statusName", nullptr, js_status_name, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"reasonName", nullptr, js_reason_name, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
        {"cli", nullptr, js_cli, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
    };
    if (napi_define_properties(env, exports, sizeof(properties) / sizeof(properties[0]), properties) != napi_ok) {
        return nullptr;
    }
    return exports;
}
