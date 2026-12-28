/*
 * WINDOW_CLOSE delivery method (Windows only). Used for WK_SIGTERM.
 *
 * Posts WM_CLOSE to every top-level window owned by the target, which is what `taskkill` does
 * without /F. The app decides what to do: it may close, show a prompt, or ignore the request. So a
 * Delivered result means the request was posted, not that the process has exited.
 *
 * A console program has no window of its own (its console window belongs to the console host, and
 * closing it would signal every process on that console). For one, the method instead starts a
 * target-only CTRL_CLOSE_EVENT through KERNEL32_LOOKUP: the program's close handler runs, as on a
 * console close. A handler that returns TRUE keeps it running, so this is a request too. A program
 * with no handler is ended by Windows' default one (exit code 0xC000013A). Only programs built for
 * the console subsystem get it: a GUI program with only hidden windows has no close handler, and the
 * default one would end it abruptly. The close event starts a thread in the target, so it is sent
 * only when WK_METHOD_KERNEL32_LOOKUP is enabled too, which it is by default.
 *
 * A GUI program with only hidden windows (a tray app, a background app) gets, with
 * WK_FLAG_ALLOW_END_SESSION, what Restart Manager sends when an installer closes an app: to each of
 * its top-level windows, WM_QUERYENDSESSION with ENDSESSION_CLOSEAPP, then WM_ENDSESSION, TRUE if
 * every window agreed and FALSE (the end is called off) if one refused. A program that supports
 * Restart Manager exits on it. Without the flag, such a program is WK_REASON_FLAG_REQUIRED.
 *
 * A GUI program with no window at all (a message loop only) gets, with WK_FLAG_ALLOW_THREAD_QUIT, WM_QUIT posted
 * to each of its threads, as NSSM does: a GetMessage loop returns and the program runs its own exit path.
 * Without the flag, or with no thread that has a message queue, it is WK_REASON_NO_WINDOW.
 *
 * EnumWindows sees only the caller's own desktop, so a GUI program in another session (sent from a service, SSH or a
 * scheduled task in session 0) shows no window at all: that is WK_REASON_OTHER_SESSION, also with
 * WK_FLAG_ALLOW_THREAD_QUIT.
 *
 * user32 is loaded only here, on the first WK_SIGTERM, so a process with Win32k turned off can still use the library.
 * There it doesn't load: a console program still gets its close event, and any other is WK_REASON_NO_WINDOW, with the
 * load's error in win32_error.
 */
#include "strategies.hpp"

#include "process_util.hpp"

#include "../common/function_cast.hpp"
#include "../common/unique_handle.hpp"

#if defined(_WIN32)

#  include <windows.h>

#  include <tlhelp32.h>

#  include <cwchar>
#  include <memory>
#  include <new>
#  include <vector>

namespace wk::core {

namespace {

/*
 * user32, loaded on first use instead of imported: a process with Win32k turned off (an mxc sandbox, say) can't load
 * it, and as an import it would stop the library, the command line and their caller from starting at all. Only this
 * method calls it, and only for WK_SIGTERM. Loaded once, from System32 only, and kept loaded.
 */
struct User32 {
    bool loaded = false; /* every function below is there */
    DWORD error = 0;     /* when not loaded: why */
    decltype(&::EnumWindows) enum_windows = nullptr;
    decltype(&::GetWindowThreadProcessId) get_window_thread_process_id = nullptr;
    decltype(&::IsWindowVisible) is_window_visible = nullptr;
    decltype(&::GetWindow) get_window = nullptr;
    decltype(&::GetClassNameW) get_class_name = nullptr;
    decltype(&::PostMessageW) post_message = nullptr;
    decltype(&::SendMessageTimeoutW) send_message_timeout = nullptr;
    decltype(&::SendNotifyMessageW) send_notify_message = nullptr;
    decltype(&::PostThreadMessageW) post_thread_message = nullptr;
    decltype(&::GetThreadDesktop) get_thread_desktop = nullptr;
    decltype(&::SetThreadDesktop) set_thread_desktop = nullptr;
    decltype(&::PeekMessageW) peek_message = nullptr;
    decltype(&::MsgWaitForMultipleObjects) msg_wait_for_multiple_objects = nullptr;
};

template <typename Fn> bool find(HMODULE module, const char* name, Fn& fn) {
    fn = wk::common::function_cast<Fn>(GetProcAddress(module, name));
    return fn != nullptr;
}

User32 g_user32;                                 /* filled once, by load_user32 */
INIT_ONCE g_user32_once = INIT_ONCE_STATIC_INIT; /* at the first WK_SIGTERM, never while the library loads */

BOOL CALLBACK load_user32(PINIT_ONCE /*once*/, PVOID /*parameter*/, PVOID* /*context*/) {
    User32& u = g_user32;
    const HMODULE module = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) {
        u.error = GetLastError();
        return TRUE;
    }
    u.error = ERROR_PROC_NOT_FOUND; /* read only if one is missing */
    bool all = true;                /* & and not &&: no branch for each, which would never be taken */
    all &= find(module, "EnumWindows", u.enum_windows);
    all &= find(module, "GetWindowThreadProcessId", u.get_window_thread_process_id);
    all &= find(module, "IsWindowVisible", u.is_window_visible);
    all &= find(module, "GetWindow", u.get_window);
    all &= find(module, "GetClassNameW", u.get_class_name);
    all &= find(module, "PostMessageW", u.post_message);
    all &= find(module, "SendMessageTimeoutW", u.send_message_timeout);
    all &= find(module, "SendNotifyMessageW", u.send_notify_message);
    all &= find(module, "PostThreadMessageW", u.post_thread_message);
    all &= find(module, "GetThreadDesktop", u.get_thread_desktop);
    all &= find(module, "SetThreadDesktop", u.set_thread_desktop);
    all &= find(module, "PeekMessageW", u.peek_message);
    all &= find(module, "MsgWaitForMultipleObjects", u.msg_wait_for_multiple_objects);
    u.loaded = all;
    return TRUE;
}

/* Callers past check() may assume it loaded: check() finds no window to act on otherwise. */
const User32& user32() {
    (void)InitOnceExecuteOnce(&g_user32_once, load_user32, nullptr, nullptr); /* load_user32 can't fail */
    return g_user32;
}

struct Scan {
    DWORD pid;
    DWORD owned;  /* the target's windows that take WM_CLOSE */
    DWORD posted; /* of those, WM_CLOSE posted successfully */
    DWORD error;  /* last PostMessage error, if any */
};

/*
 * Windows the system creates for a process that aren't app windows: console windows and the input
 * method (IME) windows. An IME window shows up as a top-level window of the app, but closing it
 * doesn't close the app, so it is skipped too.
 */
bool is_console_or_ime_class(const wchar_t* class_name) {
    return wcscmp(class_name, L"ConsoleWindowClass") == 0 || wcscmp(class_name, L"PseudoConsoleWindow") == 0 ||
           wcscmp(class_name, L"IME") == 0 || wcscmp(class_name, L"MSCTFIME UI") == 0 ||
           wcscmp(class_name, L"Default IME") == 0;
}

/* Whether SIGTERM closes this window: one of the target's own. */
bool takes_close(HWND window, DWORD pid) {
    DWORD owner = 0;
    user32().get_window_thread_process_id(window, &owner);
    if (owner != pid) {
        return false;
    }
    /*
     * Only visible windows with no owner are the app's own windows, as taskkill uses. Hidden
     * windows (COM's, for example) and owned dialogs are internal to the app, so they are not closed.
     */
    if (!user32().is_window_visible(window) || user32().get_window(window, GW_OWNER) != nullptr) {
        return false;
    }
    /*
     * A console window is not the app's own window. WM_CLOSE to it closes the console, and the
     * console host then sends a close event to every process on that console. That ends the target
     * and anything sharing its console, so it is skipped here. A console app has no window this
     * method can use.
     */
    wchar_t class_name[64] = {0};
    user32().get_class_name(window, class_name, 64);
    return !is_console_or_ime_class(class_name);
}

BOOL CALLBACK count_close(HWND window, LPARAM lparam) {
    Scan* scan = reinterpret_cast<Scan*>(lparam);
    scan->owned += takes_close(window, scan->pid) ? 1 : 0;
    return TRUE;
}

BOOL CALLBACK post_close(HWND window, LPARAM lparam) {
    Scan* scan = reinterpret_cast<Scan*>(lparam);
    if (!takes_close(window, scan->pid)) {
        return TRUE;
    }
    ++scan->owned;
    if (user32().post_message(window, WM_CLOSE, 0, 0)) {
        ++scan->posted;
    } else {
        scan->error = GetLastError();
    }
    return TRUE;
}

/* How long each window gets to answer an end-session message; a hung one is skipped at once. */
constexpr ULONGLONG kEndSessionAnswerMs =
    5000; /* for all the windows together to answer the query: the target can't stall us */
constexpr ULONGLONG kEndSessionTailMs = 2000; /* past that, for the worker to start late and post the outcome */

struct HiddenScan {
    DWORD pid;
    std::vector<HWND> windows;
    bool out_of_memory = false;
    bool visible = false; /* a visible one (an owned dialog, say): not an app with only hidden windows */
};

/* Every top-level window of the target, hidden or not, but its console and IME windows. */
BOOL CALLBACK collect_window(HWND window, LPARAM lparam) {
    HiddenScan* scan = reinterpret_cast<HiddenScan*>(lparam);
    DWORD owner = 0;
    user32().get_window_thread_process_id(window, &owner);
    if (owner != scan->pid) {
        return TRUE;
    }
    wchar_t class_name[64] = {0};
    user32().get_class_name(window, class_name, 64);
    if (is_console_or_ime_class(class_name)) {
        return TRUE;
    }
    if (user32().is_window_visible(window)) {
        scan->visible = true;
    }
    try {
        scan->windows.push_back(window);
    } catch (...) { /* std::bad_alloc must not cross the callback */
        scan->out_of_memory = true;
        return FALSE;
    }
    return TRUE;
}

/* The end-session round over the scanned windows; runs on a worker thread (end_session below), and caller is
   the thread that asked. No query goes out after deadline, which was set before the worker was started. */
Outcome end_session_round(DWORD pid, DWORD caller, const HiddenScan& scan, ULONGLONG deadline) {
    /* Still the target's, and not on the caller's thread: a handle can be reused once its window is destroyed,
       and the caller only answers messages while it waits, it doesn't run a query of its own. */
    const auto still_its = [pid, caller](HWND window) {
        DWORD owner = 0;
        return user32().get_window_thread_process_id(window, &owner) != caller && owner == pid;
    };
    /* Each window gets what is left of the round's time; one that doesn't answer in it counts as a no.
       sent says whether the message went out at all (no time left, or not its window: it didn't). */
    const auto send = [&still_its](HWND window, UINT message, WPARAM wparam, ULONGLONG deadline, DWORD_PTR& answer,
                                   bool& sent) {
        sent = false;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            SetLastError(ERROR_TIMEOUT);
            return false;
        }
        if (!still_its(window)) {
            SetLastError(ERROR_INVALID_WINDOW_HANDLE);
            return false;
        }
        sent = true;
        SetLastError(0); /* so a failure doesn't report an older error */
        return user32().send_message_timeout(window, message, wparam, ENDSESSION_CLOSEAPP, SMTO_ABORTIFHUNG,
                                             static_cast<UINT>(deadline - now), &answer) != 0;
    };
    std::vector<HWND> asked;
    std::vector<HWND> late; /* the query may have reached it, but no answer came in time */
    try {
        asked.reserve(scan.windows.size()); /* then push_back never allocates */
        late.reserve(scan.windows.size());
    } catch (const std::bad_alloc&) {
        return {Attempt::Failed, ERROR_NOT_ENOUGH_MEMORY};
    }
    bool agreed = true;
    DWORD error = 0;
    for (const HWND window : scan.windows) {
        DWORD_PTR answer = 0;
        bool sent = false;
        if (send(window, WM_QUERYENDSESSION, 0, deadline, answer, sent)) {
            asked.push_back(window);
            agreed = agreed && answer != 0;
        } else {
            error = GetLastError();
            agreed = false;
            if (sent && error == ERROR_TIMEOUT) {
                late.push_back(window);
            }
        }
    }
    if (asked.empty() && late.empty()) {
        return {Attempt::Failed, error != 0 ? error : ERROR_GEN_FAILURE};
    }
    /* All agreed: go ahead. Otherwise the ones asked are told it's off, as Restart Manager does. Posted
       (SendNotifyMessageW): a busy window still gets it, where a timed-out send would be dropped, and a
       late one hears it's off once its handler returns. Nothing here needs the answer. */
    for (const HWND window : asked) {
        if (still_its(window)) {
            user32().send_notify_message(window, WM_ENDSESSION, agreed ? TRUE : FALSE, ENDSESSION_CLOSEAPP);
        }
    }
    for (const HWND window : late) {
        if (still_its(window)) {
            user32().send_notify_message(window, WM_ENDSESSION, FALSE, ENDSESSION_CLOSEAPP);
        }
    }
    if (asked.empty()) {
        return {Attempt::Failed, ERROR_TIMEOUT}; /* none answered: nothing was asked to close */
    }
    /* Asked, not told: a window may have refused, and a program may stay after WM_ENDSESSION. */
    return {Attempt::Requested, 0};
}

/* Shared by the caller and the worker, so a caller that stops waiting leaves nothing dangling. */
struct EndSessionJob {
    HiddenScan scan;
    DWORD caller;
    HDESK desktop; /* the caller's: a new thread starts on the process's */
    ULONGLONG deadline;
    wk::common::UniqueHandle done;   /* set once outcome is written */
    wk::common::UniqueHandle target; /* held while the worker runs, so its PID can't be given to another process */
    Outcome outcome{Attempt::Failed, ERROR_GEN_FAILURE};
};

struct WorkerStart {
    std::shared_ptr<EndSessionJob> job;
    HMODULE library; /* this library, held for the worker: the caller may unload it once it stops waiting */
};

void run_end_session_job(WorkerStart& start) {
    EndSessionJob& job = *start.job;
    if (job.desktop != nullptr && !user32().set_thread_desktop(job.desktop)) {
        job.outcome = {Attempt::Failed, GetLastError()};
    } else {
        job.outcome = end_session_round(job.scan.pid, job.caller, job.scan, job.deadline);
    }
    SetEvent(job.done.get());
}

DWORD WINAPI end_session_worker(LPVOID parameter) {
    HMODULE library = nullptr;
    {
        const std::unique_ptr<WorkerStart> start{static_cast<WorkerStart*>(parameter)};
        library = start->library;
        run_end_session_job(*start);
    } /* the job is let go here, while the library is still held */
    FreeLibraryAndExitThread(library, 0); /* doesn't return into the library */
}

/* No window found for a GUI program: WK_REASON_OTHER_SESSION if it runs in another session than the caller, whose
   windows can't be seen from here; WK_REASON_NO_WINDOW otherwise, or when either session can't be read. */
Outcome no_window(const Request& request) {
    DWORD mine = 0;
    DWORD theirs = 0;
    const bool other = ProcessIdToSessionId(GetCurrentProcessId(), &mine) != 0 &&
                       ProcessIdToSessionId(request.pid, &theirs) != 0 && mine != theirs;
    return {Attempt::NotAttempted, 0, other ? WK_REASON_OTHER_SESSION : WK_REASON_NO_WINDOW};
}

/* SIGTERM for a GUI program with no window: WM_QUIT to its threads (see the top of the file). */
Outcome thread_quit(const Request& request) {
    const HANDLE raw = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (raw == INVALID_HANDLE_VALUE) { /* not nullptr, which UniqueHandle takes for empty */
        return {Attempt::Failed, GetLastError()};
    }
    const wk::common::UniqueHandle snapshot{raw};
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    DWORD posted = 0;
    DWORD error = 0;
    for (BOOL more = Thread32First(snapshot.get(), &entry); more; more = Thread32Next(snapshot.get(), &entry)) {
        if (entry.th32OwnerProcessID != request.pid) {
            continue;
        }
        /* Held while posting, so its ID can't go to a thread of another process; checked to be the target's. */
        const wk::common::UniqueHandle thread{OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID)};
        if (!thread) {
            if (GetLastError() != ERROR_INVALID_PARAMETER) { /* that one: the thread has exited */
                error = GetLastError();
            }
            continue;
        }
        if (GetProcessIdOfThread(thread.get()) != request.pid) {
            continue; /* exited, and its ID reused before it was opened */
        }
        if (user32().post_thread_message(entry.th32ThreadID, WM_QUIT, 0, 0)) {
            ++posted;
        } else if (GetLastError() != ERROR_INVALID_THREAD_ID) { /* that one: no message queue */
            error = GetLastError();
        }
    }
    if (posted > 0) {
        return {Attempt::Requested, 0}; /* its loop may not be one that ends on WM_QUIT */
    }
    return error != 0 ? Outcome{Attempt::Failed, error} : no_window(request);
}

/*
 * SIGTERM for a GUI program with only hidden windows: the end-session messages to them (see the top of the file).
 * On a new thread: SendMessageTimeoutW ignores its timeout for a window whose thread shares the sender's
 * input queue (AttachThreadInput, or a cross-process parent window), and a new thread shares no one's.
 */
Outcome end_session(const Request& request, HiddenScan scan) {
    /* The deadline starts now: a worker that starts late (the loader lock, say) sends no query after it. */
    const ULONGLONG deadline = GetTickCount64() + kEndSessionAnswerMs;
    std::shared_ptr<EndSessionJob> job;
    std::unique_ptr<WorkerStart> for_worker;
    try {
        /* GetThreadDesktop's handle is not ours to close. */
        job = std::make_shared<EndSessionJob>(EndSessionJob{std::move(scan), GetCurrentThreadId(),
                                                            user32().get_thread_desktop(GetCurrentThreadId()), deadline,
                                                            wk::common::UniqueHandle{}, wk::common::UniqueHandle{}});
        for_worker = std::make_unique<WorkerStart>(WorkerStart{job, nullptr});
    } catch (const std::bad_alloc&) {
        return {Attempt::Failed, ERROR_NOT_ENOUGH_MEMORY};
    }
    job->done = wk::common::UniqueHandle{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!job->done) {
        return {Attempt::Failed, GetLastError()};
    }
    /* The caller's handle closes once it stops waiting; the worker may still post then. */
    HANDLE target = nullptr;
    const bool held = request.process != nullptr
                          ? DuplicateHandle(GetCurrentProcess(), request.process, GetCurrentProcess(), &target, 0,
                                            FALSE, DUPLICATE_SAME_ACCESS) != 0
                          : (target = OpenProcess(SYNCHRONIZE, FALSE, request.pid)) != nullptr;
    if (!held) {
        return {Attempt::Failed, GetLastError()};
    }
    job->target = wk::common::UniqueHandle{target};
    /* A reference to the module this code is in (the DLL, or the program it is linked into). */
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&end_session_worker),
                            &for_worker->library)) {
        return {Attempt::Failed, GetLastError()};
    }
    WorkerStart* const handed = for_worker.release(); /* the worker owns it once it starts */
    const wk::common::UniqueHandle worker{CreateThread(nullptr, 0, end_session_worker, handed, 0, nullptr)};
    if (!worker) {
        const DWORD error = GetLastError();
        for_worker.reset(handed); /* it never started: ours again */
        FreeLibrary(for_worker->library);
        return {Attempt::Failed, error};
    }
    /*
     * Wait for the outcome, not for the thread to end (its exit can wait on the loader lock), and only until
     * the deadline plus the time to post the outcome. Meanwhile this thread answers messages sent to its own
     * windows, as SendMessageTimeoutW did here (a target's handler may call back): a window procedure of the
     * caller's runs here then (documented with WK_FLAG_ALLOW_END_SESSION).
     */
    const HANDLE done = job->done.get();
    const ULONGLONG give_up = deadline + kEndSessionTailMs;
    DWORD woke = WAIT_OBJECT_0 + 1;
    while (woke == WAIT_OBJECT_0 + 1) {
        MSG message;
        (void)user32().peek_message(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE); /* runs the sent ones */
        const ULONGLONG now = GetTickCount64();
        /* At the limit, one last look: the outcome may have come in while a callback of the caller's ran. */
        woke = now >= give_up ? WaitForSingleObject(done, 0)
                              : user32().msg_wait_for_multiple_objects(
                                    1, &done, FALSE, static_cast<DWORD>(give_up - now), QS_SENDMESSAGE);
    }
    if (woke != WAIT_OBJECT_0) {
        /* A query may have gone out, and its outcome isn't known: no other method runs. */
        return {Attempt::Unknown, woke == WAIT_TIMEOUT ? static_cast<DWORD>(ERROR_TIMEOUT) : GetLastError()};
    }
    return job->outcome;
}

/* How check() found SIGTERM would ask this target. */
enum class Ask { Windows, CloseEvent, EndSession, ThreadQuit };

/* The hidden windows of a GUI or background program, and what may be sent to it. `scan` is filled. */
Outcome check_hidden(const Request& request, Ask& ask, HiddenScan& scan) {
    user32().enum_windows(collect_window, reinterpret_cast<LPARAM>(&scan));
    if (scan.out_of_memory) {
        return {Attempt::Failed, ERROR_NOT_ENOUGH_MEMORY};
    }
    if (scan.windows.empty()) {
        ask = Ask::ThreadQuit;
        /* Another session's windows are out of sight, not missing: WM_QUIT doesn't reach that program either. */
        const Outcome none = no_window(request);
        return none.reason != WK_REASON_OTHER_SESSION && (request.flags & WK_FLAG_ALLOW_THREAD_QUIT) != 0
                   ? Outcome{Attempt::Requested, 0}
                   : none;
    }
    if (scan.visible) {
        /* Nothing to ask (a background program), or a visible window WM_CLOSE doesn't take (an owned dialog):
           end-session is for apps with only hidden windows. */
        return {Attempt::NotAttempted, 0, WK_REASON_NO_WINDOW};
    }
    ask = Ask::EndSession;
    return (request.flags & WK_FLAG_ALLOW_END_SESSION) != 0
               ? Outcome{Attempt::Requested, 0}
               : Outcome{Attempt::NotAttempted, 0, WK_REASON_FLAG_REQUIRED};
}

/*
 * What comes before anything is posted or sent, for a send and an explanation. Requested: `ask` says how.
 *
 * A target without a window that takes WM_CLOSE gets a target-only close event if it is a console program. That starts
 * a thread in the target, as KERNEL32_LOOKUP does, so only when that method is enabled; that method makes its own
 * checks. Any other program gets the end-session messages or WM_QUIT, if allowed.
 */
Outcome check(const Request& request, Ask& ask, HiddenScan& hidden) {
    if (request.sig != WK_SIGTERM) {
        return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
    }
    /* Without user32 (Win32k turned off here) no window shows: a console program still gets its close event. */
    const bool windows = user32().loaded;
    Scan scan{request.pid, 0, 0, 0};
    if (windows) {
        user32().enum_windows(count_close, reinterpret_cast<LPARAM>(&scan));
    }
    if (scan.owned != 0) {
        ask = Ask::Windows;
        return {Attempt::Requested, 0};
    }

    bool console = false;
    if (request.process != nullptr) {
        console = is_console_program(request.process);
    } else {
        /* No held handle (only a caller of dispatch_send that doesn't hold one); report a refused open. */
        const wk::common::UniqueHandle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, request.pid)};
        if (!process) {
            return {Attempt::Failed, GetLastError()};
        }
        console = is_console_program(process.get());
    }
    if (!console) {
        /* A GUI program's windows, and WM_QUIT to its threads, are out of reach of a process without Win32k. */
        return windows ? check_hidden(request, ask, hidden)
                       : Outcome{Attempt::NotAttempted, user32().error, WK_REASON_NO_WINDOW};
    }
    if ((request.methods & WK_METHOD_KERNEL32_LOOKUP) == 0) {
        return {Attempt::NotAttempted, 0, WK_REASON_NO_WINDOW};
    }
    ask = Ask::CloseEvent;
    return {Attempt::Requested, 0};
}

/* WM_CLOSE to the target's windows. */
Outcome close_windows(const Request& request) {
    Scan scan{request.pid, 0, 0, 0};
    user32().enum_windows(post_close, reinterpret_cast<LPARAM>(&scan));
    if (scan.owned == 0) {
        return {Attempt::NotAttempted, 0, WK_REASON_NO_WINDOW}; /* gone since check() saw it */
    }
    return scan.posted == 0 ? Outcome{Attempt::Failed, scan.error} : Outcome{Attempt::Requested, 0};
}

/* The console program's close event, through `kernel32`: KERNEL32_LOOKUP itself, or its check. */
Outcome close_event(const Request& request, StrategyFn kernel32) {
    Request close = request;
    close.sig = WK_SIGCLOSE;
    close.close_end_ms = 0;
    Outcome outcome = kernel32(close);
    if (outcome.attempt == Attempt::Delivered) {
        /* The handler may keep the program running, as WM_CLOSE may be refused. */
        outcome.attempt = Attempt::Requested;
    }
    /* Otherwise KERNEL32_LOOKUP's reason stands: NOT_SUPPORTED, HELPER_MISSING, and so on. */
    return outcome;
}

} // namespace

Outcome window_close_check(const Request& request) {
    Ask ask = Ask::Windows;
    HiddenScan hidden{request.pid, {}};
    Outcome checked = check(request, ask, hidden);
    if (checked.attempt == Attempt::Requested) {
        if (ask == Ask::CloseEvent) {
            return close_event(request, kernel32_lookup_check);
        }
        /* A thread's message queue shows only from posting to it, and whether Windows lets a message through to a
           program with higher rights only from sending it. */
        checked.unsure = ask == Ask::ThreadQuit || may_refuse_messages(request.process);
    }
    return checked;
}

Outcome window_close(const Request& request) {
    Ask ask = Ask::Windows;
    HiddenScan hidden{request.pid, {}};
    if (const Outcome checked = check(request, ask, hidden); checked.attempt != Attempt::Requested) {
        return checked;
    }
    switch (ask) {
        case Ask::Windows:
            return close_windows(request);
        case Ask::CloseEvent:
            return close_event(request, kernel32_lookup);
        case Ask::EndSession:
            return end_session(request, std::move(hidden));
        case Ask::ThreadQuit:
            break;
    }
    return thread_quit(request);
}

} // namespace wk::core

#else

namespace wk::core {

Outcome window_close_check(const Request&) {
    return {Attempt::NotAttempted, 0};
}
Outcome window_close(const Request&) {
    return {Attempt::NotAttempted, 0};
}

} // namespace wk::core

#endif
