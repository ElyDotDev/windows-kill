/*
 * wk_send_wait, wk_send_tree, their _handle forms and wk_cancel: a send, then the wait for the process to
 * exit, an optional forced end, and cancelling the wait from another thread. Built on the public API.
 * wk_stop_service: a service's SCM stop, with the same wait and force. wk_send_matching: a search's matches, each sent
 * the signal, forced and waited for as a tree's processes are. wk_escalate: several signals in turn, each with its
 * wait, to processes or trees. wk_wait_handles: the wait alone, with nothing sent.
 */
#include "windows_kill.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <memory>
#include <new>
#include <span>
#include <unordered_map>
#include <vector>

#include "abi.hpp"
#include "descendants.hpp"
#include "dispatch.hpp"
#include "matching.hpp"
#include "process_util.hpp"
#include "strategies.hpp"

#include "../common/unique_handle.hpp"

#if defined(_WIN32)
#  include <windows.h>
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
/* How long a tree send without a wait watches for a skipped cmd.exe left at its batch prompt. */
constexpr std::uint32_t kBatchPromptWatchMs = 5000;
/* The limits of a forced end's search for children started after the listing (see end_late_children). */
constexpr std::uint32_t kLateChildrenMs = 5000;
constexpr std::size_t kLateChildren = 128;

static_assert(sizeof(wk_wait_options) == WK_WAIT_OPTIONS_SIZE_4_0,
              "wk_wait_options grew: read a new field only when struct_size covers it (0: the 4.0 size)");
static_assert(sizeof(wk_process_result) == WK_PROCESS_RESULT_SIZE_4_0 &&
                  sizeof(wk_tree_result) == WK_TREE_RESULT_SIZE_4_0,
              "a result struct grew: add a _SIZE_ constant for the new layout");
static_assert(sizeof(wk_option_check) == WK_OPTION_CHECK_SIZE_4_0,
              "wk_option_check grew: add a WK_OPTION_CHECK_SIZE_ for the new layout");

struct Wait {
    std::uint32_t wait_ms = WK_NO_WAIT;
    std::uint32_t force_ms = WK_NO_FORCE;
    std::uint32_t tree_flags = 0;
};

using wk::core::copy_out;
using wk::core::size_ok;

/* The wait options, resolved into `out`, or the rule they break (WK_OPTION_*). */
wk_option_problem wait_problem(const wk_wait_options* in, wk_signal sig, Wait& out) {
    out = Wait{};
    if (in == nullptr) {
        return WK_OPTION_OK;
    }
    if (!size_ok(in->struct_size, WK_WAIT_OPTIONS_SIZE_4_0) ||
        !wk::core::tail_is_zero(in, in->struct_size, sizeof(*in))) {
        return WK_OPTION_STRUCT_SIZE;
    }
    out.wait_ms = in->wait_ms;
    out.force_ms = in->force_after_ms;
    out.tree_flags = in->tree_flags;
    if ((out.tree_flags & ~(WK_TREE_DESCENDANTS_ONLY | WK_TREE_END_BATCH_PROMPT)) != 0) {
        return WK_OPTION_TREE_FLAGS;
    }
    if (out.force_ms != WK_NO_FORCE) { /* WK_NO_FORCE is above WK_MAX_WAIT: every other value is in range */
        if (sig == WK_SIGKILL) {
            return WK_OPTION_FORCE_WITH_KILL;
        }
        if (out.wait_ms == WK_NO_WAIT) {
            out.wait_ms = out.force_ms > WK_MAX_WAIT - kWaitPastForceMs ? WK_MAX_WAIT : out.force_ms + kWaitPastForceMs;
        } else if (out.wait_ms < out.force_ms) {
            return WK_OPTION_WAIT_BELOW_FORCE;
        }
    }
    return WK_OPTION_OK;
}

bool resolve_wait(const wk_wait_options* in, wk_signal sig, Wait& out) {
    return wait_problem(in, sig, out) == WK_OPTION_OK;
}

/*
 * Every rule a send's options must keep, for wk_check_options and each send alike, so the two can't disagree: the
 * signal, then opts, then wait, then what goes with a tree or not. Fills the wait and the flags (for the trace flag).
 */
wk_option_problem send_problem(wk_signal sig, const wk_options* opts, const wk_wait_options* wait, bool tree, Wait& w,
                               std::uint32_t& flags) {
    if (!wk::core::valid_signal(sig)) {
        return WK_OPTION_SIGNAL;
    }
    std::uint32_t methods = 0;
    std::uint32_t close_end_ms = 0;
    wk_option_problem problem = wk::core::options_problem(opts, sig, methods, flags, close_end_ms);
    if (problem == WK_OPTION_OK) {
        problem = wait_problem(wait, sig, w);
    }
    if (problem != WK_OPTION_OK) {
        return problem;
    }
    if (!tree) {
        return w.tree_flags == 0 ? WK_OPTION_OK : WK_OPTION_TREE_ONLY;
    }
    return close_end_ms == 0 && (flags & WK_FLAG_ALLOW_CONSOLE_WIDE) == 0 ? WK_OPTION_OK : WK_OPTION_NOT_FOR_TREE;
}

/* The checks wk_send_wait and wk_send_wait_handle share; false: an invalid argument. */
bool single_args_ok(const wk_process_result* result, const wk_wait_options* wait, wk_signal sig, const wk_options* opts,
                    Wait& w, std::uint32_t& flags) {
    return (result == nullptr || size_ok(result->struct_size, WK_PROCESS_RESULT_SIZE_4_0)) &&
           send_problem(sig, opts, wait, false, w, flags) == WK_OPTION_OK;
}

/* wk_escalate's rules for its steps, each step's options checked as a send of its own; fills the flags. */
bool steps_ok(const wk_step* steps, std::uint32_t count, const wk_options* opts, std::uint32_t call,
              std::uint32_t tree_flags, std::uint32_t& flags) {
    if (steps == nullptr || count == 0 || count > WK_MAX_STEPS || (call != WK_FOR_SEND && call != WK_FOR_TREE)) {
        return false;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const wk_wait_options wait{sizeof(wk_wait_options), steps[i].wait_ms, WK_NO_FORCE, tree_flags};
        Wait w;
        std::uint32_t methods = 0;
        std::uint32_t close_end_ms = 0;
        if (steps[i].wait_ms == WK_NO_WAIT ||
            send_problem(steps[i].sig, opts, &wait, call == WK_FOR_TREE, w, flags) != WK_OPTION_OK ||
            !wk::core::resolve_options(opts, steps[i].sig, methods, flags, close_end_ms) || close_end_ms != 0) {
            return false;
        }
        /* Known to fail, or to leave nothing for a later step: refused before the first signal, not found out at it. */
        const bool may_end = (methods & WK_METHOD_TERMINATE) != 0 && (flags & WK_FLAG_ALLOW_TERMINATE) != 0;
        if (steps[i].sig == WK_SIGKILL && (i + 1 != count || !may_end)) {
            return false;
        }
    }
    return true;
}

/*
 * A set cancel sends nothing (WK_ERR_CANCELLED). Checked once the arguments are, before the target is looked at, and
 * again last before a send that had to open or read the target first.
 */
bool is_set(const wk_cancel* cancel) {
    return cancel != nullptr && cancel->set;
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

wk_status deliver(const wk_process_result& r, wk_process_result* out) {
    if (out != nullptr && size_ok(out->struct_size, WK_PROCESS_RESULT_SIZE_4_0)) { /* a refused layout: left alone */
        copy_out(r, out, out->struct_size, WK_PROCESS_RESULT_SIZE_4_0);
    }
    return r.status;
}

#if defined(_WIN32)

/* After a forced end, how long the process gets to be seen exiting, past wait_ms if need be. */
constexpr std::uint32_t kForceGraceMs = 1000;
/* How often a watched cmd.exe is checked for being at "Terminate batch job (Y/N)?". */
constexpr DWORD kPromptPollMs = 50;

enum class Waited { Exited, Timeout, Cancelled, Failed }; /* Failed: the service's status can't be read */

/* Waits up to ms for the process to exit; a cancel ends it at once. An exit seen first wins. */
Waited wait_for(HANDLE process, wk_cancel* cancel, DWORD ms) {
    if (cancel == nullptr) {
        return WaitForSingleObject(process, ms) == WAIT_OBJECT_0 ? Waited::Exited : Waited::Timeout;
    }
    const HANDLE handles[2] = {process, cancel->event};
    const DWORD r = WaitForMultipleObjects(2, handles, FALSE, ms);
    return r == WAIT_OBJECT_0 ? Waited::Exited : r == WAIT_OBJECT_0 + 1 ? Waited::Cancelled : Waited::Timeout;
}

/* TerminateProcess through the held handle, with the caller's trace and exit-code flags. Once cancelled, never:
   WK_ERR_CANCELLED, also when the cancel comes while one that is exiting already is given time to finish. */
wk_result force(HANDLE process, std::uint32_t flags, wk_cancel* cancel) {
    if (cancel != nullptr) {
        AcquireSRWLockExclusive(&cancel->lock); /* wk_cancel_set takes it too: a force and a cancel never cross */
    }
    bool tried = false;
    bool exiting = false;
    wk_result r{};
    r.status = WK_ERR_CANCELLED;
    if (cancel == nullptr || !cancel->set) {
        /* No trace and no wait under the lock: a write to a full stderr pipe, say, would hold up wk_cancel_set. */
        wk::core::Request request{GetProcessId(process), WK_SIGKILL,
                                  WK_FLAG_ALLOW_TERMINATE |
                                      (flags & (WK_FLAG_CTRL_C_EXIT_CODE | WK_FLAG_ALLOW_CRITICAL))};
        request.process = process;
        request.exiting = &exiting;
        r = wk::core::dispatch_send(request, WK_METHOD_TERMINATE); /* fails if it has exited */
        tried = true;
    }
    if (cancel != nullptr) {
        ReleaseSRWLockExclusive(&cancel->lock);
    }
    if (exiting) { /* the wait terminate() would have done; nothing is ended after it */
        const Waited waited = wait_for(process, cancel, wk::core::kExitingWaitMs);
        if (waited != Waited::Timeout) {
            r = wk_result{};
            r.status = waited == Waited::Exited ? WK_ERR_NO_SUCH_PROCESS : WK_ERR_CANCELLED;
        }
    }
    if (tried && (flags & WK_FLAG_DEBUG_TRACE) != 0) {
        char text[wk::core::kTraceText];
        std::snprintf(text, sizeof(text), "[windows-kill] method=terminate (force_after) status=%d win32_error=%lu",
                      static_cast<int>(r.status), static_cast<unsigned long>(r.win32_error));
        wk::core::trace({0, GetProcessId(process), WK_SIGKILL, WK_METHOD_TERMINATE,
                         wk_succeeded(r.status) ? WK_TRACE_DELIVERED : WK_TRACE_FAILED, r.win32_error, 0, text});
    }
    return r;
}

/*
 * A skipped cmd.exe whose children have all exited, one this call signaled with STATUS_CONTROL_C_EXIT, waits at
 * "Terminate batch job (Y/N)?" for an answer that never comes: end it, with that code. Not if it has a running
 * child now (one the walk didn't see, or a batch file that went on). Under the cancel lock, as a force; never
 * once cancelled.
 */
bool end_at_batch_prompt(const std::vector<HANDLE>& targets, const std::vector<std::size_t>& parents,
                         const std::vector<wk_process_result>& results, std::size_t shell, ULONGLONG deadline,
                         std::uint32_t flags, wk_cancel* cancel) {
    bool ctrl_c_exit = false;
    for (std::size_t j = 0; j < targets.size(); ++j) {
        if (parents[j] != shell) {
            continue;
        }
        DWORD code = 0;
        if (WaitForSingleObject(targets[j], 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(targets[j], &code)) {
            return false; /* a child still running: the batch file goes on */
        }
        /* Ended by this call (forced, or a skipped cmd.exe it ended), or reached by its signal: not an exit of its
           own, or another's. */
        const wk_process_result& r = results[j];
        const bool ignored = (r.notes & WK_NOTE_CTRL_C_IGNORED) != 0 && (r.notes & WK_NOTE_SENT_BREAK) == 0;
        const bool by_this_call = r.forced != 0 || (r.skipped == 0 && wk_succeeded(r.status) && !ignored);
        ctrl_c_exit = ctrl_c_exit || (code == static_cast<DWORD>(STATUS_CONTROL_C_EXIT) && by_this_call);
    }
    std::uint32_t error = 0;
    if (!ctrl_c_exit || WaitForSingleObject(targets[shell], 0) == WAIT_OBJECT_0 ||
        wk::core::has_running_child(targets[shell]) ||
        ((flags & WK_FLAG_ALLOW_CRITICAL) == 0 && wk::core::refused_as_critical(targets[shell], error))) {
        return false;
    }
    if (cancel != nullptr) {
        AcquireSRWLockExclusive(&cancel->lock);
    }
    bool ended = false;
    bool tried = false;
    if (cancel == nullptr || !cancel->set) {
        tried = true;
        const HANDLE p = static_cast<HANDLE>(
            wk::core::open_for(GetProcessId(targets[shell]), targets[shell], PROCESS_TERMINATE, error));
        if (p != nullptr) {
            if (GetTickCount64() <= deadline) { /* the watch may have run out since the caller checked */
                ended = TerminateProcess(p, static_cast<UINT>(STATUS_CONTROL_C_EXIT)) != 0;
                error = ended ? 0 : GetLastError();
            } else {
                tried = false;
            }
            CloseHandle(p);
        }
    }
    if (cancel != nullptr) {
        ReleaseSRWLockExclusive(&cancel->lock);
    }
    if (tried && (flags & WK_FLAG_DEBUG_TRACE) != 0) { /* after the lock, as in force() */
        const DWORD pid = GetProcessId(targets[shell]);
        char text[wk::core::kTraceText];
        std::snprintf(text, sizeof(text), "[windows-kill] end batch prompt pid=%lu ended=%d win32_error=%lu", pid,
                      ended ? 1 : 0, static_cast<unsigned long>(error));
        wk::core::trace(
            {0, pid, WK_SIGKILL, WK_METHOD_TERMINATE, ended ? WK_TRACE_DELIVERED : WK_TRACE_FAILED, error, 0, text});
    }
    return ended;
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
        r.forced = wk_succeeded(force(process, flags, cancel).status) ? 1 : 0;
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

/* As wk_send reports a target it can't open: no error for one that doesn't exist. */
wk_process_result open_failed(DWORD error, std::uint32_t pid) {
    wk_process_result r = with_status(wk::core::open_error_status(error), pid);
    r.win32_error = r.status == WK_ERR_NO_SUCH_PROCESS ? 0 : error;
    return r;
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

/* The processes of a send, each once, with what the listing says of them. */
struct Group {
    std::list<wk::core::Tree> trees; /* closes the listed descendants' handles */
    std::vector<HANDLE> targets;     /* not owned: a tree's, or the caller's root */
    std::vector<bool> shells;
    std::vector<bool> untracked;
    std::vector<std::size_t> parents; /* index in targets; kTarget: a root left out, or none; kExited: exited */
    std::vector<std::uint32_t> unopened;
};

/*
 * Fills `g` with `roots` (held processes) or, with `tree`, with their trees: each root's descendants, deepest first,
 * then the root unless WK_TREE_DESCENDANTS_ONLY. Decided before anything is sent: once its children have exited, a
 * cmd.exe has none left to tell by. A process in two of the trees is there once.
 */
wk_status list_group(std::span<const HANDLE> roots, bool tree, std::uint32_t tree_flags, Group& g) {
    std::unordered_map<DWORD, std::size_t> places; /* by PID: every process is held, so no two share one */
    const auto add = [&](HANDLE process, bool shell, bool untracked) {
        const auto [place, added] = places.try_emplace(GetProcessId(process), g.targets.size());
        if (added) {
            g.targets.push_back(process);
            g.shells.push_back(shell);
            g.untracked.push_back(untracked);
            g.parents.push_back(wk::core::Tree::kTarget);
        } else { /* a later walk may see a child that started since the earlier one */
            g.shells[place->second] = g.shells[place->second] || shell;
            g.untracked[place->second] = g.untracked[place->second] || untracked;
        }
        return place->second;
    };
    const bool descendants_only = (tree_flags & WK_TREE_DESCENDANTS_ONLY) != 0;
    /* A root that a walk of another root's tree couldn't open by its PID: signaled all the same, through the caller's
       handle. That was held before the walk, so the PID is no other process's. */
    const auto sent_as_root = [&](DWORD pid) {
        return !descendants_only && std::any_of(roots.begin(), roots.end(), [&](HANDLE root) {
            return GetProcessId(root) == pid;
        });
    };
    for (const HANDLE root : roots) {
        if (!tree) {
            add(root, false, false);
            continue;
        }
        wk::core::Tree& found = g.trees.emplace_back();
        const wk_status listed = wk::core::walk_tree(root, found);
        for (const std::uint32_t pid : found.unopened) {
            if (!sent_as_root(pid) && std::find(g.unopened.begin(), g.unopened.end(), pid) == g.unopened.end()) {
                g.unopened.push_back(pid);
            }
        }
        if (listed != WK_OK) {
            return listed;
        }
        std::vector<std::size_t> at;
        at.reserve(found.handles.size());
        for (std::size_t i = 0; i < found.handles.size(); ++i) {
            at.push_back(add(found.handles[i], found.shell_with_children[i], found.untracked_children[i]));
        }
        const std::size_t own = descendants_only
                                    ? wk::core::Tree::kTarget
                                    : add(root, found.root_shell_with_children, found.root_untracked_children);
        for (std::size_t i = 0; i < at.size(); ++i) {
            const std::size_t parent = found.parent[i];
            const std::size_t now = parent == wk::core::Tree::kTarget   ? own
                                    : parent == wk::core::Tree::kExited ? parent
                                                                        : at[parent];
            /* An earlier tree may know its parent where this one doesn't: a root left out, or one that has exited. */
            std::size_t& known = g.parents[at[i]];
            if (known == wk::core::Tree::kTarget ||
                (known == wk::core::Tree::kExited && now != wk::core::Tree::kTarget)) {
                known = now;
            }
        }
    }
    return WK_OK;
}

/* A send's signals: one, or wk_escalate's steps, each with its own wait. */
struct Sends {
    std::span<const wk_step> steps;
    bool escalate; /* wk_escalate: the steps' own waits, results per step, and each process looked at after its step */
    bool tree;     /* the roots' trees, not the roots alone */
};

/*
 * The trees of `roots`, held processes (or, for wk_escalate, the processes alone): listed, then for each step signaled,
 * forced and waited for. `wait`: for the one signal of a send that isn't wk_escalate's.
 */
wk_status send_group(std::span<const HANDLE> roots, const Sends& sends, const wk_options* opts, std::uint32_t flags,
                     const Wait& wait, wk_cancel* cancel, unsigned char*& entries, std::uint32_t stride,
                     wk_tree_result& t) {
    Group group;
    const wk_status listed = list_group(roots, sends.tree, wait.tree_flags, group);
    t.unopened = static_cast<std::uint32_t>(group.unopened.size());
    if (listed != WK_OK) {
        return t.status = listed;
    }
    std::vector<HANDLE>& targets = group.targets;
    std::vector<bool>& shells = group.shells;
    std::vector<bool>& untracked = group.untracked;
    std::vector<std::size_t>& parents = group.parents;
    const std::size_t step_count = sends.steps.size();
    wk_signal sig = sends.steps.back().sig; /* the current step's; the last one until the first is sent */
    const std::size_t n = targets.size();
    /* Descendants only, and there are none (none unopened either): nothing to signal, as for a missing process. */
    if (n == 0 && t.unopened == 0) {
        return t.status = WK_ERR_NO_SUCH_PROCESS;
    }
    /* All or nothing, as for a search: one critical process (see WK_FLAG_ALLOW_CRITICAL) and none gets a signal. */
    if ((flags & WK_FLAG_ALLOW_CRITICAL) == 0 && std::any_of(targets.begin(), targets.end(), [&t](HANDLE target) {
            return wk::core::refused_as_critical(target, t.win32_error);
        })) {
        return t.status = WK_ERR_PROTECTED_MATCH;
    }
    /* What a forced end may add: children the listing couldn't see, and a look that failed. */
    const bool ends = sends.tree && (sig == WK_SIGKILL || wait.force_ms != WK_NO_FORCE);
    const std::size_t room = n + (ends ? kLateChildren + 1 : 0);
    /* The caller's array, allocated before anything is sent; handed over only at the end. */
    std::unique_ptr<unsigned char, decltype(&std::free)> array(nullptr, &std::free);
    if (n != 0) {
        array.reset(static_cast<unsigned char*>(std::calloc(room * step_count, stride)));
        if (!array) {
            t.win32_error = ERROR_NOT_ENOUGH_MEMORY;
            return t.status = WK_ERR_SYSTEM; /* nothing sent */
        }
    }

    std::vector<wk_process_result> results(n);
    std::vector<std::size_t> waited;  /* signaled or skipped */
    std::vector<std::size_t> pending; /* end_prompts: the cmd.exe still watched */
    std::vector<std::size_t> ended;   /* end_prompts: the ones it ended */
    std::vector<HANDLE> gone;         /* a forced end: the processes to look for new children under */
    Held late;                        /* the children found there */
    results.reserve(room);            /* no allocation once the first signal is sent, but a look's own */
    waited.reserve(room);
    gone.reserve(room);
    targets.reserve(room);
    shells.reserve(room);
    untracked.reserve(room);
    parents.reserve(room);
    late.handles.reserve(room - n);
    if ((wait.tree_flags & WK_TREE_END_BATCH_PROMPT) != 0) {
        pending.reserve(n);
        ended.reserve(n);
    }
    std::vector<wk_process_result> earlier(n * (step_count - 1)); /* the steps before; struct_size 0: not run */
    std::vector<bool> ran(n);                                     /* the current step was run for it */
    std::vector<bool> done(n);                                    /* seen to have exited: no further step */
    std::vector<bool> stuck(n);                                   /* a step's send failed to one under this cmd.exe */
    for (std::size_t i = 0; i < n; ++i) {
        results[i] = with_status(WK_OK, GetProcessId(targets[i]));
    }

    /* Step `s` to each process that is still running. False if there is nothing to wait for: it reached none. A skipped
       cmd.exe gets its time, as it may be running the rest of its batch file, unless a send to a process under it
       failed: it waits for that one, which goes on. */
    const auto send_step = [&](std::size_t s) {
        waited.clear();
        pending.clear();
        ended.clear();
        bool reached = false;
        stuck.assign(n, false);
        /* It exited since the last look: by the step before. */
        const auto exited_before = [&](std::size_t i) {
            wk_process_result& last = earlier[i * (step_count - 1) + s - 1];
            last.exited = 1;
            results[i] = last;
            ran[i] = false;
            done[i] = true;
        };
        for (std::size_t i = 0; i < n; ++i) {
            ran[i] = !done[i];
            if (done[i]) {
                continue;
            }
            results[i] = with_status(WK_OK, results[i].pid);
            if ((sig == WK_SIGINT || sig == WK_SIGBREAK) && shells[i]) {
                if (s != 0 && WaitForSingleObject(targets[i], 0) == WAIT_OBJECT_0) {
                    exited_before(i);
                    continue;
                }
                results[i].skipped = 1;
                waited.push_back(i);
                continue;
            }
            wk_result sent{};
            /* Its status is in `sent` as well. */
            static_cast<void>(wk_send_handle(targets[i], sig, opts, &sent));
            if (sent.status == WK_ERR_NO_SUCH_PROCESS && s != 0) {
                exited_before(i);
            } else {
                results[i] = from_send(sent, results[i].pid);
                results[i].forced = sends.escalate && sig == WK_SIGKILL && wk_succeeded(sent.status) ? 1 : 0;
            }
            if (sig == WK_SIGKILL && (wk_succeeded(sent.status) || sent.status == WK_ERR_NO_SUCH_PROCESS)) {
                gone.push_back(targets[i]);
            }
            /* A helper whose outcome isn't known may have sent it: the next step gives it its time too. */
            const bool maybe = sends.escalate && sent.status == WK_ERR_SYSTEM && sent.method_used != 0;
            if (wk_succeeded(sent.status) || maybe) {
                waited.push_back(i);
                reached = true;
            } else if (sent.status != WK_ERR_NO_SUCH_PROCESS) {
                for (std::size_t p = parents[i]; p < n; p = parents[p]) {
                    stuck[p] = true;
                }
            }
        }
        return reached || std::any_of(waited.begin(), waited.end(), [&](std::size_t i) {
                   return !stuck[i];
               });
    };

    /*
     * A forced end: children that the processes in `gone` started since the listing are ended too, then theirs,
     * until a look finds none. `gone` holds only processes this call ended (or that exited just before it could),
     * so not a root left out by WK_TREE_DESCENDANTS_ONLY, nor a skipped cmd.exe: what those start is no leftover.
     * Each found one is added to `results`; one left running, at a limit or by a cancel, with an error. So is a look
     * that failed or that a cancel prevented, with PID 0: what is left is then unknown, and the result must not be ok.
     */
    /* Once at most: `room` has one place for it. */
    const auto not_looked = [&](DWORD error) {
        results.push_back(with_status(WK_ERR_SYSTEM));
        results.back().win32_error = error;
    };
    const auto end_late_children = [&](bool& cancelled) {
        if (cancelled) {
            not_looked(ERROR_CANCELLED);
            return;
        }
        const bool killing = sig == WK_SIGKILL; /* a tree that has begun to get it gets all of it, cancelled or not */
        /* The last end is early enough for it (one refused takes kExitingWaitMs), and the wait after it, to be over
           within kLateChildrenMs. */
        const ULONGLONG limit = GetTickCount64() + kLateChildrenMs - kForceGraceMs - wk::core::kExitingWaitMs;
        std::size_t waited_for = 0; /* of `gone`: each gets one grace, so one that never exits can't use up the limit */
        for (bool left = false; !left && !cancelled;) {
            /* Until it has exited, a process can still be starting a child. */
            const ULONGLONG grace = GetTickCount64() + kForceGraceMs;
            for (; waited_for < gone.size(); ++waited_for) {
                if (wait_for(gone[waited_for], killing ? nullptr : cancel, left_until(grace)) == Waited::Cancelled) {
                    cancelled = true;
                    not_looked(ERROR_CANCELLED);
                    return;
                }
            }
            const std::size_t before = late.handles.size();
            DWORD look_error = 0;
            try {
                /* Not the other roots: held since before the listing, so one under a target is itself in `targets`. */
                look_error =
                    wk::core::open_new_children(gone, targets, roots[0], late.handles, kLateChildren, group.unopened);
            } catch (...) { /* out of memory: the results so far are kept */
                look_error = ERROR_NOT_ENOUGH_MEMORY;
            }
            for (std::size_t k = before; k < late.handles.size(); ++k) {
                const HANDLE child = late.handles[k];
                wk_process_result r = with_status(WK_ERR_SYSTEM, GetProcessId(child));
                if (GetTickCount64() >= limit || k + 1 == kLateChildren) { /* no room to see what it started */
                    r.win32_error = ERROR_TIMEOUT;
                    left = true;
                } else {
                    wk_result sent{};
                    if (killing) {
                        /* Its status is in `sent` as well. */
                        static_cast<void>(wk_send_handle(child, sig, opts, &sent));
                    } else {
                        sent = force(child, flags, cancel);
                    }
                    if (sent.status == WK_ERR_CANCELLED) {
                        r.win32_error = ERROR_CANCELLED;
                        cancelled = true;
                    } else {
                        r = from_send(sent, r.pid);
                        r.forced = (!killing || sends.escalate) && wk_succeeded(sent.status) ? 1 : 0;
                    }
                }
                if (wk_succeeded(r.status)) {
                    waited.push_back(results.size());
                }
                if (wk_succeeded(r.status) || r.status == WK_ERR_NO_SUCH_PROCESS) {
                    gone.push_back(child);
                }
                targets.push_back(child);
                shells.push_back(false);
                untracked.push_back(false);
                parents.push_back(wk::core::Tree::kTarget); /* never a skipped cmd.exe's */
                results.push_back(r);
            }
            if (look_error != 0) {
                not_looked(look_error);
                return;
            }
            if (late.handles.size() == before) {
                return;
            }
        }
    };

    /* wk_escalate: a skipped cmd.exe that waits for a process the step's send failed to: watched and looked at, but no
       reason to go on waiting, unless this call has ended it. */
    const auto not_waited_for = [&](std::size_t i) {
        return sends.escalate && results[i].skipped != 0 && results[i].forced == 0 && stuck[i];
    };
    /*
     * WK_TREE_END_BATCH_PROMPT: a skipped cmd.exe whose every child is in the list (none it couldn't open or
     * that started during the walk) is watched until its children have exited, by `deadline`, then ended if it
     * waits at "Terminate batch job (Y/N)?". Each of its children, the ones whose send failed too.
     */
    const bool watch_prompts = (wait.tree_flags & WK_TREE_END_BATCH_PROMPT) != 0;
    /*
     * Every such cmd.exe at once, checked each kPromptPollMs until `deadline`, so one whose batch file goes on
     * can't use up the watch of another already asking. Fills `ended` (forced set); sets `cancelled`. Once a step.
     */
    const auto end_prompts = [&](ULONGLONG deadline, bool& cancelled) {
        if (watch_prompts) {
            for (const std::size_t i : waited) {
                if (results[i].skipped != 0 && !untracked[i]) {
                    pending.push_back(i);
                }
            }
        }
        while (!pending.empty() && !cancelled) {
            /* Before the look at each cmd.exe, so that one follows the last exit waited for. */
            const bool over = std::all_of(waited.begin(), waited.end(), [&](std::size_t i) {
                return not_waited_for(i) || WaitForSingleObject(targets[i], 0) == WAIT_OBJECT_0;
            });
            const std::size_t ended_before = ended.size();
            for (std::size_t k = pending.size(); k-- > 0;) {
                const std::size_t i = pending[k];
                bool running = false;
                for (std::size_t j = 0; j < n && !running; ++j) {
                    running = parents[j] == i && WaitForSingleObject(targets[j], 0) != WAIT_OBJECT_0;
                }
                if (running && WaitForSingleObject(targets[i], 0) != WAIT_OBJECT_0) {
                    continue; /* its batch file may still end at the question */
                }
                /* Past the watch, waits only observe: a grace never starts another end. */
                if (!running && GetTickCount64() <= deadline &&
                    end_at_batch_prompt(targets, parents, results, i, deadline, flags, cancel)) {
                    results[i].forced = 1; /* at once: a cmd.exe that ran this one counts its exit as this call's */
                    ended.push_back(i);
                }
                pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(k));
            }
            const DWORD left = left_until(deadline);
            /* One ended just now may leave the cmd.exe that ran it at its own question: looked at once more. */
            if (pending.empty() || left == 0 || (over && ended.size() == ended_before)) {
                break;
            }
            cancelled = wait_for(targets[pending.front()], cancel, left < kPromptPollMs ? left : kPromptPollMs) ==
                        Waited::Cancelled;
        }
    };
    /* No wait asked: only the skipped cmd.exe are watched, for a short while. */
    const auto watch_only = [&] {
        bool cancelled = false;
        end_prompts(GetTickCount64() + kBatchPromptWatchMs, cancelled);
        for (const std::size_t i : ended) {
            /* Not seen to exit: "not waited for", as after a SIGKILL without a wait, not a wait that ran out. */
            results[i].exited = wait_for(targets[i], cancel, kForceGraceMs) == Waited::Exited ? 1 : -1;
        }
    };

    /* The wait after a step's sends; true if a cancel ended it. */
    const auto wait_for_all = [&](const Wait& limits) {
        /*
         * Two passes, so a process that outlives its wait (a skipped cmd.exe still running its batch file, or
         * one that couldn't be forced) can't hold up the others: first force every process still running at
         * the one force deadline, then wait for them all by the one overall deadline.
         */
        const ULONGLONG started = GetTickCount64();
        ULONGLONG deadline = started + limits.wait_ms;
        ULONGLONG watch_until = deadline; /* the caller's wait: a grace never starts another end */
        bool cancelled = false;
        if (limits.force_ms != WK_NO_FORCE) {
            for (const std::size_t i : waited) {
                if (results[i].skipped != 0) {
                    continue; /* never forced: it goes on when its children exit */
                }
                const Waited first = wait_for(targets[i], cancel, left_until(started + limits.force_ms));
                if (first == Waited::Cancelled) {
                    cancelled = true;
                    break;
                }
                if (first == Waited::Timeout) {
                    results[i].forced = wk_succeeded(force(targets[i], flags, cancel).status) ? 1 : 0;
                    if (results[i].forced != 0) {
                        gone.push_back(targets[i]);
                    }
                }
            }
            if (!gone.empty()) {
                /* The search's time is given back to the watch, if any was left. Counted from force_after_ms at the
                   earliest: a wait can end a tick early, and a wait_ms equal to it leaves none. */
                const ULONGLONG now = GetTickCount64();
                const ULONGLONG forced = started + limits.force_ms;
                const ULONGLONG searching = now > forced ? now : forced;
                end_late_children(cancelled);
                const ULONGLONG searched = GetTickCount64();
                if (searching < watch_until && searched > searching) {
                    watch_until += searched - searching;
                }
                /* one grace for all of them, from when the last one was forced */
                const ULONGLONG grace = GetTickCount64() + kForceGraceMs;
                deadline = deadline > grace ? deadline : grace;
            }
        }
        if (!cancelled) {
            end_prompts(watch_until, cancelled);
        }
        if (!ended.empty()) { /* one grace for them, from when the last one was ended */
            const ULONGLONG grace = GetTickCount64() + kForceGraceMs;
            deadline = deadline > grace ? deadline : grace;
        }
        for (std::size_t k = 0; k < waited.size() && !cancelled; ++k) {
            if (not_waited_for(waited[k])) {
                continue;
            }
            const Waited w = wait_for(targets[waited[k]], cancel, left_until(deadline));
            results[waited[k]].exited = w == Waited::Exited ? 1 : 0;
            cancelled = w == Waited::Cancelled;
        }
        /* A cancel ends the wait, not the answer: the ones not waited for say whether they have exited. */
        for (const std::size_t i : waited) {
            if (results[i].exited < 0) {
                results[i].exited = WaitForSingleObject(targets[i], 0) == WAIT_OBJECT_0 ? 1 : 0;
            }
        }
        return cancelled;
    };

    for (std::size_t s = 0; s < step_count; ++s) {
        if (is_set(cancel)) { /* once, not per process: half a tree signaled would be worse than all of it */
            if (s == 0) {
                return t.status = WK_ERR_CANCELLED;
            }
            break;
        }
        sig = sends.steps[s].sig;
        const bool reached = send_step(s);
        if (sends.tree && sig == WK_SIGKILL && !gone.empty()) {
            bool cancelled = false;
            end_late_children(cancelled);
        }
        if (!sends.escalate) { /* the only step */
            ran.assign(n, true);
            if (wait.wait_ms != WK_NO_WAIT) {
                wait_for_all(wait);
            } else if (watch_prompts) {
                watch_only();
            }
            break;
        }
        const bool cancelled = wait_for_all({reached ? sends.steps[s].wait_ms : 0, WK_NO_FORCE, wait.tree_flags});
        bool left = false;
        for (std::size_t i = 0; i < n; ++i) {
            if (!ran[i]) {
                continue;
            }
            wk_process_result& r = results[i];
            if (r.exited < 0 && r.status != WK_ERR_NO_SUCH_PROCESS) { /* the send failed, so it wasn't waited for */
                r.exited = WaitForSingleObject(targets[i], 0) == WAIT_OBJECT_0 ? 1 : 0;
            }
            done[i] = r.exited != 0;
            left = left || !done[i];
            if (s + 1 < step_count) {
                r.struct_size = sizeof(r); /* run */
                earlier[i * (step_count - 1) + s] = r;
                ran[i] = false;
            }
        }
        if (cancelled || !left) {
            break;
        }
    }

    /* `results` only grows in a forced end, which `room` counts: the bound keeps every write inside `array` anyway. */
    bool all_gone = true;
    for (std::size_t i = 0; i < room && i < results.size(); ++i) {
        unsigned char* const row = array.get() + i * step_count * stride;
        for (std::size_t s = 0; i < n && s + 1 < step_count; ++s) {
            if (const wk_process_result& r = earlier[i * (step_count - 1) + s]; r.struct_size != 0) {
                copy_out(r, row + s * stride, stride, WK_PROCESS_RESULT_SIZE_4_0);
            }
        }
        if (i >= n || ran[i]) { /* the last step, the only one for a child found late */
            copy_out(results[i], row + (step_count - 1) * stride, stride, WK_PROCESS_RESULT_SIZE_4_0);
        }
        all_gone = all_gone && (results[i].exited == 1 || results[i].status == WK_ERR_NO_SUCH_PROCESS);
        ++t.count; /* the rows written; 0 until here */
    }
    t.unopened = static_cast<std::uint32_t>(group.unopened.size()); /* with those a look found */
    t.ok = all_gone && t.unopened == 0 ? 1 : 0;                     /* wk_escalate's; the others' is tree_ok */
    entries = array.release();
    return t.status = WK_OK;
}

/* send_group for the tree of the caller's handle, or, with none, for the process `pid`, held here for the call. */
wk_status send_tree_to(void* process, std::uint32_t pid, wk_signal sig, const wk_options* opts, std::uint32_t flags,
                       const Wait& wait, wk_cancel* cancel, unsigned char*& entries, std::uint32_t stride,
                       wk_tree_result& t) {
    const wk_step only{sig, WK_NO_WAIT}; /* its wait is `wait`'s */
    const Sends sends{{&only, 1}, false, true};
    if (process != nullptr) {
        /* Before anything is sent: a descendant would be signaled before the root's own send refused these. */
        const DWORD root = GetProcessId(process);
        if (root == GetCurrentProcessId() || root == 4 /* System */ ||
            wk::core::poll_target(process) == wk::core::WaitState::CannotWait) {
            return t.status = WK_ERR_INVALID_ARGUMENT;
        }
        const HANDLE held = process;
        return send_group({&held, 1}, sends, opts, flags, wait, cancel, entries, stride, t); /* refuses bad handles */
    }
    DWORD error = 0;
    const wk::common::UniqueHandle root{open_held(pid, wait.force_ms != WK_NO_FORCE, error)};
    if (!root) {
        const wk_process_result failed = open_failed(error, pid);
        t.win32_error = failed.win32_error;
        return t.status = failed.status;
    }
    const HANDLE held = root.get();
    return send_group({&held, 1}, sends, opts, flags, wait, cancel, entries, stride, t);
}

/*
 * wk_send_matching's work, its arguments checked: the search, then each match sent the signal, forced and waited for
 * as the processes of a tree are (see send_group), through the handles the search holds.
 */
wk_status send_matching(const wk_match& match, wk_signal sig, const wk_options* opts, std::uint32_t flags,
                        const Wait& wait, wk_cancel* cancel, unsigned char*& entries, std::uint32_t stride,
                        wk_tree_result& t) {
    std::vector<wk::common::UniqueHandle> found;
    const wk_status listed = wk::core::find_matching(match, found, t.unopened, t.win32_error);
    if (listed != WK_OK && listed != WK_ERR_SEVERAL_MATCHES) {
        return t.status = listed;
    }
    if (found.empty()) {
        return t.status = t.unopened != 0 ? WK_ERR_PERMISSION : WK_ERR_NO_SUCH_PROCESS;
    }
    const std::size_t n = found.size();
    /* The caller's array, allocated before anything is sent; handed over only at the end. */
    std::unique_ptr<unsigned char, decltype(&std::free)> array(static_cast<unsigned char*>(std::calloc(n, stride)),
                                                               &std::free);
    if (!array) {
        t.win32_error = ERROR_NOT_ENOUGH_MEMORY;
        return t.status = WK_ERR_SYSTEM;
    }
    std::vector<wk_process_result> results(n);
    for (std::size_t i = 0; i < n; ++i) {
        results[i] = with_status(listed, GetProcessId(found[i].get())); /* several: the PIDs, nothing sent */
    }
    if (listed == WK_OK) {
        if (is_set(cancel)) { /* once, not per process, as for a tree */
            return t.status = WK_ERR_CANCELLED;
        }
        for (std::size_t i = 0; i < n; ++i) {
            wk_result sent{};
            /* Its status is in `sent` as well. */
            static_cast<void>(wk_send_handle(found[i].get(), sig, opts, &sent));
            results[i] = from_send(sent, results[i].pid);
        }
        if (wait.wait_ms != WK_NO_WAIT) {
            /* As send_group's two passes: every force by the one force deadline, then every wait by the one deadline.
             */
            const ULONGLONG started = GetTickCount64();
            ULONGLONG deadline = started + wait.wait_ms;
            bool cancelled = false;
            if (wait.force_ms != WK_NO_FORCE) {
                bool forced = false;
                for (std::size_t i = 0; i < n && !cancelled; ++i) {
                    if (!wk_succeeded(results[i].status)) {
                        continue;
                    }
                    const Waited first = wait_for(found[i].get(), cancel, left_until(started + wait.force_ms));
                    cancelled = first == Waited::Cancelled;
                    if (first == Waited::Timeout) {
                        results[i].forced = wk_succeeded(force(found[i].get(), flags, cancel).status) ? 1 : 0;
                        forced = forced || results[i].forced != 0;
                    }
                }
                if (forced) { /* one grace for all of them, from when the last one was forced */
                    const ULONGLONG grace = GetTickCount64() + kForceGraceMs;
                    deadline = deadline > grace ? deadline : grace;
                }
            }
            for (std::size_t i = 0; i < n && !cancelled; ++i) {
                if (wk_succeeded(results[i].status)) {
                    const Waited w = wait_for(found[i].get(), cancel, left_until(deadline));
                    results[i].exited = w == Waited::Exited ? 1 : 0;
                    cancelled = w == Waited::Cancelled;
                }
            }
            /* A cancel ends the wait, not the answer: the ones it didn't reach say whether they have exited. */
            for (std::size_t i = 0; i < n; ++i) {
                if (wk_succeeded(results[i].status) && results[i].exited < 0) {
                    results[i].exited = WaitForSingleObject(found[i].get(), 0) == WAIT_OBJECT_0 ? 1 : 0;
                }
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        copy_out(results[i], array.get() + i * stride, stride, WK_PROCESS_RESULT_SIZE_4_0);
    }
    t.count = static_cast<std::uint32_t>(n);
    entries = array.release();
    return t.status = listed;
}

#endif

/* wk_send_tree_handle, or, with no handle, wk_send_tree. */
wk_status tree_call(void* process, std::uint32_t pid, wk_signal sig, const wk_options* opts,
                    const wk_wait_options* wait, wk_cancel* cancel, wk_process_result** entries,
                    wk_tree_result* result) {
    if (entries != nullptr) {
        *entries = nullptr;
    }
    if (result == nullptr || !size_ok(result->struct_size, WK_TREE_RESULT_SIZE_4_0)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    const std::uint32_t asked = result->struct_size;
    const std::uint32_t stride = result->entry_size == 0 ? WK_PROCESS_RESULT_SIZE_4_0 : result->entry_size;
    wk_tree_result t{};
    try {
        Wait w;
        std::uint32_t flags = 0;
        if (entries == nullptr || send_problem(sig, opts, wait, true, w, flags) != WK_OPTION_OK ||
            !(process == nullptr ? wk::core::valid_pid(pid) : wk::core::valid_handle(process)) ||
            !size_ok(stride, WK_PROCESS_RESULT_SIZE_4_0) || stride > wk::core::kMaxStructSize) {
            t.status = WK_ERR_INVALID_ARGUMENT;
        } else if (is_set(cancel)) {
            t.status = WK_ERR_CANCELLED;
        } else {
#if defined(_WIN32)
            unsigned char* array = nullptr;
            /* Its status is in `t` as well. */
            static_cast<void>(send_tree_to(process, pid, sig, opts, flags, w, cancel, array, stride, t));
            *entries = reinterpret_cast<wk_process_result*>(array);
#else
            t.status = WK_ERR_SYSTEM;
#endif
        }
    } catch (...) { /* std::bad_alloc */
        t.status = WK_ERR_SYSTEM;
        t.win32_error = 8;
    }
    t.entry_size = stride;
    t.ok = wk::core::tree_ok(t, entries != nullptr ? *entries : nullptr);
    copy_out(t, result, asked, WK_TREE_RESULT_SIZE_4_0);
    return t.status;
}

} // namespace

namespace wk::core {

std::uint32_t tree_ok(const wk_tree_result& t, const wk_process_result* entries) {
    if (t.status != WK_OK || t.unopened != 0) {
        return 0;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(entries);
    for (std::uint32_t i = 0; i < t.count; ++i) {
        wk_process_result e{};
        std::memcpy(&e, bytes + std::size_t{i} * t.entry_size, WK_PROCESS_RESULT_SIZE_4_0);
        const bool not_ended = (e.notes & WK_NOTE_PROCESS_NOT_ENDED) != 0 && e.exited != 1; /* close_end_ms failed */
        if ((!wk_succeeded(e.status) && e.status != WK_ERR_NO_SUCH_PROCESS) || e.exited == 0 || not_ended) {
            return 0;
        }
    }
    return 1;
}

} // namespace wk::core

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

wk_status WK_CALL wk_wait_handles(void* const* handles, uint32_t count, uint32_t wait_ms,
                                  [[maybe_unused]] wk_cancel* cancel, int32_t* exited) {
    if ((count != 0 && (handles == nullptr || exited == nullptr)) || wait_ms > WK_MAX_WAIT) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        if (handles[i] == nullptr) {
            continue;
        }
        if (!wk::core::valid_handle(handles[i])) {
            return WK_ERR_INVALID_ARGUMENT;
        }
#if defined(_WIN32)
        if (wk::core::target_pid(handles[i]) == 0 ||
            wk::core::poll_target(handles[i]) == wk::core::WaitState::CannotWait) {
            return WK_ERR_INVALID_ARGUMENT;
        }
#endif
    }
#if defined(_WIN32)
    const ULONGLONG deadline = GetTickCount64() + wait_ms;
    bool cancelled = false;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (handles[i] == nullptr) {
            exited[i] = -1;
            continue;
        }
        /* Past the deadline, or once cancelled, this only looks: wait_for tells an exit before a cancel. */
        const Waited w = wait_for(static_cast<HANDLE>(handles[i]), cancel, left_until(deadline));
        exited[i] = w == Waited::Exited ? 1 : 0;
        cancelled = cancelled || w == Waited::Cancelled;
    }
    return cancelled ? WK_ERR_CANCELLED : WK_OK;
#else
    return WK_ERR_SYSTEM; /* no process handles off Windows */
#endif
}

wk_status WK_CALL wk_send_wait(uint32_t pid, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                               wk_cancel* cancel, wk_process_result* result) {
    try {
        Wait w;
        std::uint32_t flags = 0;
        if (!wk::core::valid_pid(pid) || !single_args_ok(result, wait, sig, opts, w, flags)) {
            return deliver(with_status(WK_ERR_INVALID_ARGUMENT, pid), result);
        }
        if (is_set(cancel)) {
            return deliver(with_status(WK_ERR_CANCELLED, pid), result);
        }
#if defined(_WIN32)
        if (w.wait_ms != WK_NO_WAIT) {
            DWORD error = 0;
            Held held;
            held.handles.reserve(1); /* allocated before the open: a handle is never left without an owner */
            held.handles.push_back(open_held(pid, w.force_ms != WK_NO_FORCE, error));
            if (held.handles[0] == nullptr) {
                held.handles.clear();
                return deliver(open_failed(error, pid), result);
            }
            if (is_set(cancel)) {
                return deliver(with_status(WK_ERR_CANCELLED, pid), result);
            }
            wk_result sent{};
            /* Its status is in `sent` as well. */
            static_cast<void>(wk_send_handle(held.handles[0], sig, opts, &sent));
            wk_process_result r = from_send(sent, pid);
            wait_one(held.handles[0], flags, w, cancel, r);
            return deliver(r, result);
        }
#endif
        return deliver(
            from_send(wk::core::send_by_pid(pid, sig, opts, cancel != nullptr ? &cancel->set : nullptr), pid), result);
    } catch (...) { /* std::bad_alloc */
        wk_process_result r = with_status(WK_ERR_SYSTEM, pid);
        r.win32_error = 8; /* ERROR_NOT_ENOUGH_MEMORY */
        return deliver(r, result);
    }
}

wk_status WK_CALL wk_send_wait_handle(void* process, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                                      wk_cancel* cancel, wk_process_result* result) {
    Wait w;
    std::uint32_t flags = 0;
    if (!wk::core::valid_handle(process) || !single_args_ok(result, wait, sig, opts, w, flags)) {
        return deliver(with_status(WK_ERR_INVALID_ARGUMENT), result);
    }
#if defined(_WIN32)
    const std::uint32_t pid = GetProcessId(static_cast<HANDLE>(process)); /* 0: wk_send_handle refuses it */
#else
    const std::uint32_t pid = 0;
#endif
    if (is_set(cancel)) {
        return deliver(with_status(WK_ERR_CANCELLED, pid), result);
    }
    wk_result sent{};
    /* Its status is in `sent` as well. */
    static_cast<void>(wk_send_handle(process, sig, opts, &sent));
    wk_process_result r = from_send(sent, pid);
#if defined(_WIN32)
    wait_one(static_cast<HANDLE>(process), flags, w, cancel, r);
#endif
    return deliver(r, result);
}

wk_status WK_CALL wk_check_options(wk_signal sig, const wk_options* opts, const wk_wait_options* wait, uint32_t call,
                                   wk_option_check* check) {
    if (check != nullptr && !size_ok(check->struct_size, WK_OPTION_CHECK_SIZE_4_0)) {
        return WK_ERR_INVALID_ARGUMENT; /* a refused layout: left alone */
    }
    wk_option_check c{};
    c.wait_ms = WK_NO_WAIT;
    Wait w;
    std::uint32_t flags = 0;
    if (call != WK_FOR_SEND && call != WK_FOR_TREE) {
        c.problem = wk::core::valid_signal(sig) ? WK_OPTION_CALL : WK_OPTION_SIGNAL;
    } else {
        c.problem = send_problem(sig, opts, wait, call == WK_FOR_TREE, w, flags);
        if (c.problem == WK_OPTION_OK) {
            c.wait_ms = w.wait_ms;
        }
    }
    if (check != nullptr) {
        copy_out(c, check, check->struct_size, WK_OPTION_CHECK_SIZE_4_0);
    }
    return c.problem == WK_OPTION_OK ? WK_OK : WK_ERR_INVALID_ARGUMENT;
}

#if defined(_WIN32)
namespace {

constexpr DWORD kServicePollMs = 100;

/* Closes a service or service-manager handle. */
struct ScHandle {
    SC_HANDLE handle;
    explicit ScHandle(SC_HANDLE h) : handle(h) {}
    ScHandle(const ScHandle&) = delete;
    ScHandle& operator=(const ScHandle&) = delete;
    ~ScHandle() {
        if (handle != nullptr) {
            CloseServiceHandle(handle);
        }
    }
};

/* The service's state (0 when it can't be read), its process, and whether it has that process to itself. */
DWORD service_state(SC_HANDLE service, DWORD* pid = nullptr, bool* own = nullptr) {
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status),
                              &needed)) {
        return 0;
    }
    if (pid != nullptr) {
        *pid = status.dwProcessId;
    }
    if (own != nullptr) { /* a process of its own: not shared (svchost), not a driver, not in the system process */
        *own = (status.dwServiceType & SERVICE_WIN32_OWN_PROCESS) != 0 &&
               (status.dwServiceType & SERVICE_WIN32_SHARE_PROCESS) == 0 &&
               (status.dwServiceFlags & SERVICE_RUNS_IN_SYSTEM_PROCESS) == 0;
    }
    return status.dwCurrentState;
}

/*
 * Polls the SCM until the service has stopped, or ms pass; a cancel ends it at once, after one last read, so a stop
 * since the poll before wins over it. Failed, with GetLastError set, once its status can't be read: polling on would
 * only spin until the deadline.
 */
Waited wait_stopped(SC_HANDLE service, wk_cancel* cancel, DWORD ms) {
    const ULONGLONG deadline = GetTickCount64() + ms;
    bool cancelled = false;
    for (;;) {
        const DWORD state = service_state(service);
        if (state == 0) {
            return Waited::Failed;
        }
        if (state == SERVICE_STOPPED) {
            return Waited::Exited;
        }
        if (cancelled) {
            return Waited::Cancelled;
        }
        const DWORD left = left_until(deadline);
        if (left == 0) {
            return Waited::Timeout;
        }
        const DWORD step = left < kServicePollMs ? left : kServicePollMs;
        if (cancel != nullptr) {
            cancelled = WaitForSingleObject(cancel->event, step) == WAIT_OBJECT_0;
        } else {
            Sleep(step);
        }
    }
}

wk_process_result service_failed(DWORD error, std::uint32_t pid = 0) {
    wk_status status = WK_ERR_SYSTEM;
    switch (error) {
        case ERROR_SERVICE_DOES_NOT_EXIST:
        case ERROR_SERVICE_NOT_ACTIVE:
            status = WK_ERR_NO_SUCH_PROCESS;
            break;
        case ERROR_ACCESS_DENIED:
            status = WK_ERR_PERMISSION;
            break;
        case ERROR_INVALID_NAME:
            status = WK_ERR_INVALID_ARGUMENT;
            break;
        case ERROR_DEPENDENT_SERVICES_RUNNING:
        case ERROR_INVALID_SERVICE_CONTROL:
        case ERROR_SERVICE_CANNOT_ACCEPT_CTRL:
            status = WK_ERR_METHOD_UNAVAILABLE;
            break;
        default:
            break;
    }
    wk_process_result r = with_status(status, pid);
    r.win32_error = error;
    return r;
}

/* A force refused: ending svchost would end every service in it; pid 0: no process. */
wk_process_result not_its_own(DWORD pid) {
    wk_process_result r = with_status(WK_ERR_INVALID_ARGUMENT, pid);
    r.win32_error = ERROR_INVALID_PARAMETER;
    return r;
}

wk_process_result stop_service(const wchar_t* name, std::uint32_t flags, const Wait& w, wk_cancel* cancel) {
    const ScHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (manager.handle == nullptr) {
        return service_failed(GetLastError());
    }
    const ScHandle service{OpenServiceW(manager.handle, name, SERVICE_STOP | SERVICE_QUERY_STATUS)};
    if (service.handle == nullptr) {
        return service_failed(GetLastError());
    }
    DWORD pid = 0;
    bool own = false;
    const DWORD state = service_state(service.handle, &pid, &own);
    if (state == 0) {
        return service_failed(GetLastError());
    }
    if (state == SERVICE_STOPPED) {
        return service_failed(ERROR_SERVICE_NOT_ACTIVE, pid);
    }
    const bool to_force = w.force_ms != WK_NO_FORCE;
    if (to_force && (!own || pid == 0)) {
        return not_its_own(pid);
    }
    /* QueryServiceStatusEx: the PID may not be valid while the service is starting or stopping. */
    const auto pid_valid = [](DWORD s) {
        return s != SERVICE_START_PENDING && s != SERVICE_STOP_PENDING;
    };
    if (to_force && !pid_valid(state)) {
        return service_failed(ERROR_SERVICE_CANNOT_ACCEPT_CTRL, pid);
    }
    /*
     * Held from before the stop, so a force never reaches another process given its PID. Read again once held, the
     * service must name the same PID in a state where it is valid: the held handle keeps that PID from any other
     * process, so it is the service's. It must still be the service's alone: the first read may have been of an
     * earlier process with that PID. Otherwise nothing is sent.
     */
    DWORD error = 0;
    const wk::common::UniqueHandle process{to_force ? open_held(pid, true, error) : nullptr};
    if (to_force && !process) {
        return open_failed(error, pid);
    }
    if (process) {
        DWORD held_pid = 0;
        bool held_own = false;
        const DWORD held = service_state(service.handle, &held_pid, &held_own);
        if (held == 0) {
            return service_failed(GetLastError(), pid);
        }
        if (held == SERVICE_STOPPED || held_pid != pid) {
            return service_failed(ERROR_SERVICE_NOT_ACTIVE, pid); /* stopped or restarted meanwhile */
        }
        if (!held_own) {
            return not_its_own(pid);
        }
        if (!pid_valid(held)) {
            return service_failed(ERROR_SERVICE_CANNOT_ACCEPT_CTRL, pid); /* began stopping meanwhile */
        }
        wk_process_result refused = with_status(WK_ERR_PROTECTED_MATCH, pid);
        if (wk::core::refused_as_critical(process.get(), refused.win32_error)) {
            return refused; /* the force would be: said before the stop */
        }
    }
    if (is_set(cancel)) {
        return with_status(WK_ERR_CANCELLED, pid);
    }
    SERVICE_STATUS status{};
    error = ControlService(service.handle, SERVICE_CONTROL_STOP, &status) ? 0 : GetLastError();
    if (error == ERROR_SERVICE_CANNOT_ACCEPT_CTRL && service_state(service.handle) == SERVICE_STOP_PENDING) {
        error = 0; /* asked before, by another */
    }
    /*
     * Asked, but with no answer: the control handler didn't return in the time Windows gives it
     * (ERROR_SERVICE_REQUEST_TIMEOUT), or its process ended in it (ERROR_BROKEN_PIPE).
     */
    if (error != 0 && error != ERROR_SERVICE_REQUEST_TIMEOUT && error != ERROR_BROKEN_PIPE) {
        return service_failed(error, pid); /* nothing was asked */
    }
    if ((flags & WK_FLAG_DEBUG_TRACE) != 0) {
        char text[wk::core::kTraceText];
        const int n =
            std::snprintf(text, sizeof(text), "[windows-kill] method=service (SERVICE_CONTROL_STOP) pid=%lu", pid);
        if (error != 0) {
            std::snprintf(text + n, sizeof(text) - static_cast<std::size_t>(n), " win32_error=%lu (%s)", error,
                          error == ERROR_BROKEN_PIPE ? "its process ended" : "no answer");
        }
        wk::core::trace({0, pid, 0, WK_METHOD_SERVICE_CONTROL, WK_TRACE_REQUESTED, error, 0, text});
    }
    wk_process_result r = with_status(WK_REQUESTED, pid);
    r.method_used = WK_METHOD_SERVICE_CONTROL;
    r.win32_error = error;
    if (w.wait_ms == WK_NO_WAIT) {
        return r;
    }
    const ULONGLONG deadline = GetTickCount64() + w.wait_ms;
    bool gone = false; /* the force came as the process exited by itself */
    if (to_force) {
        const Waited first = wait_stopped(service.handle, cancel, w.force_ms);
        if (first == Waited::Failed) {
            /* Not known whether it stopped: nothing is forced, and the asked-for wait failed. */
            r.win32_error = GetLastError();
            r.status = WK_ERR_SYSTEM;
            return r;
        }
        if (first != Waited::Timeout) {
            r.exited = first == Waited::Exited ? 1 : 0;
            return r;
        }
        /*
         * A stop with no answer may not have reached the handler (queued behind another control, say), so only the
         * service's own word that it is stopping, in the process the stop was for, lets a force end it.
         */
        DWORD now_pid = pid;
        const DWORD now = error == 0 ? SERVICE_STOP_PENDING : service_state(service.handle, &now_pid);
        if (now == SERVICE_STOP_PENDING && now_pid == pid) {
            const wk_result ended = force(process.get(), flags, cancel);
            r.forced = wk_succeeded(ended.status) ? 1 : 0;
            gone = ended.status == WK_ERR_NO_SUCH_PROCESS;
            if (ended.win32_error != 0) {
                r.win32_error = ended.win32_error; /* the force's error, not the stop's (which says it wasn't tried) */
            }
        } else if (now != 0 && now != SERVICE_STOPPED && (flags & WK_FLAG_DEBUG_TRACE) != 0) {
            wk::core::trace(
                {0, pid, WK_SIGKILL, WK_METHOD_TERMINATE, WK_TRACE_NOT_ATTEMPTED, error, 0,
                 "[windows-kill] method=terminate (force_after) not attempted: the service gave the stop no "
                 "answer, and does not report that it is stopping in this process"});
        }
    }
    DWORD left = left_until(deadline);
    if ((r.forced != 0 || gone) && left < kForceGraceMs) {
        left = kForceGraceMs;
    }
    const Waited waited = wait_stopped(service.handle, cancel, left);
    if (waited == Waited::Failed) {
        r.win32_error = GetLastError();
        r.status = WK_ERR_SYSTEM; /* forced stays set if its process was already ended */
        return r;
    }
    r.exited = waited == Waited::Exited ? 1 : 0;
    return r;
}

} // namespace
#endif

wk_status WK_CALL wk_stop_service(const wchar_t* name, const wk_options* opts, const wk_wait_options* wait,
                                  wk_cancel* cancel, wk_process_result* result) {
    try {
        Wait w;
        std::uint32_t flags = 0;
        std::uint32_t methods = 0;
        std::uint32_t close_end_ms = 0;
        if (name == nullptr || name[0] == L'\0' ||
            (result != nullptr && !size_ok(result->struct_size, WK_PROCESS_RESULT_SIZE_4_0)) ||
            !resolve_wait(wait, WK_SIGTERM, w) || w.tree_flags != 0 ||
            !wk::core::resolve_options(opts, WK_SIGTERM, methods, flags, close_end_ms) || /* no close_end_ms */
            (opts != nullptr && opts->methods != WK_METHOD_DEFAULT) ||
            (flags & ~(WK_FLAG_DEBUG_TRACE | WK_FLAG_CTRL_C_EXIT_CODE)) != 0) {
            return deliver(with_status(WK_ERR_INVALID_ARGUMENT), result);
        }
        if (is_set(cancel)) {
            return deliver(with_status(WK_ERR_CANCELLED), result);
        }
#if defined(_WIN32)
        return deliver(stop_service(name, flags, w, cancel), result);
#else
        return deliver(with_status(WK_ERR_SYSTEM), result);
#endif
    } catch (...) { /* std::bad_alloc */
        wk_process_result r = with_status(WK_ERR_SYSTEM);
        r.win32_error = 8; /* ERROR_NOT_ENOUGH_MEMORY */
        return deliver(r, result);
    }
}

wk_status WK_CALL wk_send_tree(uint32_t pid, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                               wk_cancel* cancel, wk_process_result** entries, wk_tree_result* result) {
    return tree_call(nullptr, pid, sig, opts, wait, cancel, entries, result);
}

wk_status WK_CALL wk_send_tree_handle(void* process, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                                      wk_cancel* cancel, wk_process_result** entries, wk_tree_result* result) {
    return tree_call(process, 0, sig, opts, wait, cancel, entries, result); /* NULL: 0 is no PID, so refused */
}

void WK_CALL wk_free_results(wk_process_result* entries) {
    std::free(entries);
}

wk_status WK_CALL wk_send_matching(const wk_match* match, wk_signal sig, const wk_options* opts,
                                   const wk_wait_options* wait, wk_cancel* cancel, wk_process_result** entries,
                                   wk_tree_result* result) {
    if (entries != nullptr) {
        *entries = nullptr;
    }
    if (result == nullptr || !size_ok(result->struct_size, WK_TREE_RESULT_SIZE_4_0)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    const std::uint32_t asked = result->struct_size;
    const std::uint32_t stride = result->entry_size == 0 ? WK_PROCESS_RESULT_SIZE_4_0 : result->entry_size;
    wk_tree_result t{};
    try {
        Wait w;
        std::uint32_t flags = 0;
        wk_match m{};
        if (entries == nullptr || !wk::core::valid_match(match, m) ||
            send_problem(sig, opts, wait, false, w, flags) != WK_OPTION_OK ||
            !size_ok(stride, WK_PROCESS_RESULT_SIZE_4_0) || stride > wk::core::kMaxStructSize) {
            t.status = WK_ERR_INVALID_ARGUMENT;
        } else if (is_set(cancel)) {
            t.status = WK_ERR_CANCELLED;
        } else {
#if defined(_WIN32)
            /* The send's flag decides, alone: found but refused, a critical match would leave the others signaled. */
            m.flags &= ~WK_MATCH_ALLOW_CRITICAL;
            m.flags |= (flags & WK_FLAG_ALLOW_CRITICAL) != 0 ? WK_MATCH_ALLOW_CRITICAL : 0u;
            unsigned char* array = nullptr;
            /* Its status is in `t` as well. */
            static_cast<void>(send_matching(m, sig, opts, flags, w, cancel, array, stride, t));
            *entries = reinterpret_cast<wk_process_result*>(array);
#else
            t.status = WK_ERR_SYSTEM; /* no processes to look through off Windows */
#endif
        }
    } catch (...) { /* std::bad_alloc: every handle the search opened was closed */
        t = wk_tree_result{};
        t.status = WK_ERR_SYSTEM;
        t.win32_error = 8;
    }
    t.entry_size = stride;
    t.ok = wk::core::tree_ok(t, entries != nullptr ? *entries : nullptr);
    copy_out(t, result, asked, WK_TREE_RESULT_SIZE_4_0);
    return t.status;
}

wk_status WK_CALL wk_escalate(void* const* handles, uint32_t count, const wk_step* steps, uint32_t step_count,
                              const wk_options* opts, uint32_t call, uint32_t tree_flags, wk_cancel* cancel,
                              wk_process_result** entries, wk_tree_result* result) {
    if (entries != nullptr) {
        *entries = nullptr;
    }
    if (result == nullptr || !size_ok(result->struct_size, WK_TREE_RESULT_SIZE_4_0)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    const std::uint32_t asked = result->struct_size;
    const std::uint32_t stride = result->entry_size == 0 ? WK_PROCESS_RESULT_SIZE_4_0 : result->entry_size;
    wk_tree_result t{};
    try {
        std::uint32_t flags = 0;
        if (entries == nullptr || handles == nullptr || count == 0 ||
            !std::all_of(handles, handles + count, wk::core::valid_handle) ||
            !steps_ok(steps, step_count, opts, call, tree_flags, flags) ||
            !size_ok(stride, WK_PROCESS_RESULT_SIZE_4_0) || stride > wk::core::kMaxStructSize) {
            t.status = WK_ERR_INVALID_ARGUMENT;
        } else if (is_set(cancel)) {
            t.status = WK_ERR_CANCELLED;
        } else {
#if defined(_WIN32)
            const std::vector<HANDLE> roots(handles, handles + count);
            const bool usable = std::all_of(roots.begin(), roots.end(), [](HANDLE root) {
                const DWORD pid = GetProcessId(root);
                return wk::core::valid_pid(pid) && pid != GetCurrentProcessId() &&
                       wk::core::poll_target(root) != wk::core::WaitState::CannotWait;
            });
            if (usable) {
                unsigned char* array = nullptr;
                /* Its status is in `t` as well. */
                static_cast<void>(send_group(roots, {{steps, step_count}, true, call == WK_FOR_TREE}, opts, flags,
                                             {WK_NO_WAIT, WK_NO_FORCE, tree_flags}, cancel, array, stride, t));
                *entries = reinterpret_cast<wk_process_result*>(array);
            } else {
                t.status = WK_ERR_INVALID_ARGUMENT;
            }
#else
            t.status = WK_ERR_SYSTEM; /* no process handles off Windows */
#endif
        }
    } catch (...) { /* std::bad_alloc */
        t = wk_tree_result{};
        t.status = WK_ERR_SYSTEM;
        t.win32_error = 8;
    }
    t.entry_size = stride;
    copy_out(t, result, asked, WK_TREE_RESULT_SIZE_4_0);
    return t.status;
}

} // extern "C"
