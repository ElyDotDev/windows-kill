/*
 * windows_kill.h - send POSIX-style signals to a process on Windows.
 *
 * C11-compatible public API. No C++ types, no exceptions.
 */
/*
 * Deployment: the helper executables are required by HELPER_ATTACH (and by the kernel32 and close
 * methods for cross-bitness targets). Place wk-helper-x64.exe (x64 builds), wk-helper-x86.exe
 * (32-bit builds) or wk-helper-arm64.exe (ARM64 builds) in the directory of the module that contains the library code:
 *   - DLL build: the directory of windows_kill.dll.
 *   - Static build: the directory of the executable that links the library, since the code is
 *     linked into it. Copy the helper next to that executable.
 * Without the helper, the helper-based methods are unavailable and the other methods still work.
 */
#ifndef WINDOWS_KILL_H
#define WINDOWS_KILL_H

#include <stddef.h> /* wchar_t */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(WK_SHARED)
#  if defined(WK_BUILDING)
#    define WK_API __declspec(dllexport)
#  else
#    define WK_API __declspec(dllimport)
#  endif
#else
#  define WK_API
#endif

/*
 * Calling convention of every function, stated so other languages can bind to it: on 32-bit
 * Windows, C#'s DllImport assumes stdcall unless told otherwise (CallingConvention.Cdecl). The
 * parameters and results are fixed-width integers and plain structs, with no enums or structs
 * returned by value, so any FFI can call them.
 */
#if defined(_WIN32)
#  define WK_CALL __cdecl
#else
#  define WK_CALL
#endif

/*
 * Library version. The one place it is defined: the build, wk_version() and the version resources
 * are made from these. Compare WK_VERSION at compile time to require a 4.x feature, and
 * wk_version() at run time for the DLL actually loaded.
 */
#define WK_VERSION_MAJOR 4
#define WK_VERSION_MINOR 0
#define WK_VERSION_PATCH 0
#define WK_VERSION ((WK_VERSION_MAJOR << 16) | (WK_VERSION_MINOR << 8) | WK_VERSION_PATCH)
/*
 * Pre-release label: "beta.27" makes this 4.0.0-beta.27; "" for a release. Shown by the CLI and in the
 * version resources. WK_VERSION and wk_version() carry the numbers only; wk_version_string() has the
 * label too.
 */
#define WK_VERSION_PRERELEASE "beta.27"

/*
 * Compatibility within 4.x. The ABI (function signatures, struct layouts, the values below) is fixed
 * at 4.0; later 4.x releases only add. What a caller can rely on, and must allow for:
 *   - Statuses: new ones are only ever errors. A new kind of success comes as WK_OK or WK_REQUESTED
 *     plus a note, so wk_succeeded() stays correct. Treat an unknown status as an error.
 *   - Reasons, notes, flags and methods may gain values. Treat unknown reasons and notes as opaque:
 *     print wk_reason_string(), ignore note bits you don't know. Passing a flag or method bit this
 *     library doesn't know is WK_ERR_INVALID_ARGUMENT, so a newer caller can tell an older DLL lacks it.
 *   - wk_options, wk_result, wk_explanation, wk_wait_options, wk_process_result, wk_tree_result, wk_option_check,
 * wk_match and wk_process_details grow at the end, versioned by struct_size (see each). Every 4.x library takes the 4.0
 * sizes. wk_trace_event grows at the end too, but there the library fills the struct and the program only reads it (see
 * its struct_size).
 *   - Values never change meaning or get reused, removed ones included.
 * Threads: wk_send and wk_send_handle may be called from several threads at once. They block: a
 * send can take up to the helper timeout (10 s unless wk_set_helper_timeout changed it), plus close_end_ms for
 * WK_SIGCLOSE. They start and wait for processes, so never call them from DllMain or with the loader lock held.
 */

/*
 * Signals (wk_signal). The type is a fixed-width integer, not an enum, so its size never depends
 * on the compiler; the WK_SIG* names are its values.
 * The rule: a number is Windows' own where its C runtime has one (SIGINT 2, SIGTERM 15, SIGBREAK 21, as in
 * Node.js and Python), otherwise POSIX's (SIGKILL 9). Elsewhere 21 is another signal (SIGTTIN on macOS and most
 * Linux): pass a number from there on by name. Signals only windows-kill has (WK_SIGCLOSE, WK_SIGSHUTDOWN) take
 * numbers from its own range, 0x100 to 0x1FF, which is reserved for them. 1, 3 and 6 never get a meaning other
 * than POSIX's SIGHUP, SIGQUIT and SIGABRT. Every value without a name here, 0 and the 1, 3 and 6 of earlier 4.0
 * betas included, is WK_ERR_INVALID_ARGUMENT. Fixed from 4.0.0-beta.22.
 */
typedef int32_t wk_signal;
enum {
    WK_SIGINT = 2,       /* CTRL_C_EVENT */
    WK_SIGKILL = 9,      /* forced termination (TerminateProcess); opt-in with WK_FLAG_ALLOW_TERMINATE */
    WK_SIGTERM = 15,     /* graceful close: WM_CLOSE to the process's top-level windows */
    WK_SIGBREAK = 21,    /* CTRL_BREAK_EVENT */
    WK_SIGCLOSE = 0x101, /* CTRL_CLOSE_EVENT to the target only, as when its console is closed */
    /*
     * CTRL_SHUTDOWN_EVENT to the target only, as when Windows shuts down or a Windows container is stopped.
     * .NET raises PosixSignal.SIGTERM for it (the Generic Host's graceful stop), Go syscall.SIGTERM, Java its
     * shutdown hooks. KERNEL32_LOOKUP only. A handler that returns FALSE, or no handler, ends the process; one
     * that returns TRUE leaves it running. Added in 4.0.0-beta.14.
     */
    WK_SIGSHUTDOWN = 0x102
};

/* wk_status: a fixed-width integer; the WK_OK, WK_ERR_* and WK_REQUESTED names are its values. */
typedef int32_t wk_status;
enum {
    WK_OK = 0,
    WK_ERR_INVALID_ARGUMENT = 1,   /* bad signal, pid 0 or 4, or bad options (see wk_options) */
    WK_ERR_NO_SUCH_PROCESS = 2,    /* ESRCH */
    WK_ERR_PERMISSION = 3,         /* EPERM */
    WK_ERR_NOT_ATTACHED = 4,       /* target has no console and console methods can't reach it */
    WK_ERR_METHOD_UNAVAILABLE = 5, /* every enabled method failed before delivering */
    WK_ERR_SYSTEM = 6,             /* unexpected Win32 error, see wk_result.win32_error */
    WK_REQUESTED = 7,              /* the request was posted, but the target may still refuse it (e.g. WK_SIGTERM) */
    /* The caller's array is too small; the count says how many are needed (added in 4.0.0-beta.3). */
    WK_ERR_BUFFER_TOO_SMALL = 8,
    /* The call's wk_cancel was set before anything was sent: nothing was (added in 4.0.0-beta.20). */
    WK_ERR_CANCELLED = 9,
    /*
     * Nothing is sent or returned, for the machine's or the caller's own safety (added in 4.0.0-beta.22):
     *   - A search: a process that matches is the caller itself, one of its ancestors, PID 0 or 4, or a critical system
     *     process (WK_MATCH_ALLOW_CRITICAL). A search with command_line or env_name set skips the caller and its
     *     ancestors instead.
     *   - Any send, since 4.0.0-beta.27: the target, or a process in its tree, is a critical system process, or that
     *     can't be told (win32_error says why then). WK_FLAG_ALLOW_CRITICAL allows it.
     */
    WK_ERR_PROTECTED_MATCH = 10,
    /*
     * wk_open_matching: who started the caller can't be told (see WK_MATCH_ALLOW_UNKNOWN_ANCESTORS), so a match could
     * be one of its ancestors; nothing is returned (added in 4.0.0-beta.22).
     */
    WK_ERR_ANCESTORS_UNKNOWN = 11,
    /*
     * wk_open_matching and wk_send_matching: more than one process matches and WK_MATCH_ALL isn't set; nothing is
     * returned or sent (added in 4.0.0-beta.24).
     */
    WK_ERR_SEVERAL_MATCHES = 12
};

/*
 * True for a status that means the signal was sent (WK_OK) or the request posted (WK_REQUESTED).
 * A function, not a macro, so wk_succeeded(wk_send(...)) sends once.
 */
static inline int wk_succeeded(wk_status status) {
    return status == WK_OK || status == WK_REQUESTED;
}

/*
 * Statuses (wk_status):
 *   WK_OK         the signal was delivered to the target: a Ctrl event was generated, a thread
 *                 was started in the target, or the process was terminated. A process started
 *                 in a new process group without a console of its own (CREATE_NEW_PROCESS_GROUP,
 *                 Node's `detached: true`), or by
 *                 one, ignores Ctrl+C unless it turns it back on: WK_SIGINT is still WK_OK, and
 *                 nothing happens. WK_SIGBREAK reaches it.
 *   WK_REQUESTED  the request was posted (WM_CLOSE), but the target may still refuse it. Check
 *                 whether the process actually exited.
 *   WK_ERR_SYSTEM with method_used set: a helper process ran but its outcome is unknown. Either it
 *                 timed out (win32_error 1460, ERROR_TIMEOUT) or its exit code could not be read
 *                 (win32_error is that error). The signal may already have been sent, so no other
 *                 method was tried. With WK_METHOD_WINDOW_CLOSE, no helper ran: the round of
 *                 WK_FLAG_ALLOW_END_SESSION took too long (ERROR_TIMEOUT), or waiting for its outcome
 *                 failed (win32_error is that error), and a query may have gone out.
 *   Errors: WK_ERR_* values. WK_ERR_METHOD_UNAVAILABLE means no enabled method could run.
 *
 * Rights: the library and its helpers use the rights the calling process has, and never change them. An elevated
 * program that gets WK_ERR_PERMISSION for another account's process or a service's can turn on its own debug
 * privilege (SE_DEBUG_NAME, with AdjustTokenPrivileges) before the send, as windows-kill.exe does.
 *
 * Delivery methods (wk_method). Bit values; the library tries the enabled ones in this order.
 * Only the target is signaled, unless the caller sets WK_FLAG_ALLOW_CONSOLE_WIDE.
 *
 *   WK_METHOD_KERNEL32_LOOKUP (Ctrl+C, Ctrl+Break, close, shutdown) Starts a thread at kernelbase!CtrlRoutine in the
 *                             target, with the event as its parameter: the target's handlers run as for
 *                             the real event, in the target only. CtrlRoutine is not a documented
 *                             export; it is found by name, and its address is valid only for the
 *                             target's machine type, which is checked. A 64-bit caller with a 32-bit
 *                             (WOW64) target runs the injection in wk-helper-x86.exe. A 32-bit caller
 *                             cannot reach a 64-bit target this way, and the method is skipped. Needs
 *                             thread-creation access to the target, so an elevated target refuses a
 *                             caller that isn't elevated.
 *                             For WK_SIGSHUTDOWN it passes CTRL_SHUTDOWN_EVENT.
 *                             For WK_SIGCLOSE it passes CTRL_CLOSE_EVENT, on classic and pseudo
 *                             (ConPTY) consoles alike, with or without a console window. A handler that
 *                             returns FALSE, or no handler, ends the process (exit code 0xC000013A). A
 *                             handler that returns TRUE leaves it running, unlike a real console close,
 *                             unless wk_options.close_end_ms is set.
 *                             Where Windows doesn't export CtrlRoutine, the helper finds it instead:
 *                             it raises Ctrl+Break on its own console, and the thread Windows starts
 *                             for it begins at CtrlRoutine. The address is used only if it lies in
 *                             kernelbase.dll or kernel32.dll.
 *                             Before starting the thread, the first bytes at the address are read
 *                             from the target and compared with the caller's. A target that loads
 *                             kernelbase.dll elsewhere (a process-isolated container, for example)
 *                             is skipped with WK_REASON_ROUTINE_MISMATCH rather than crashed.
 *
 *   WK_METHOD_HELPER_ATTACH   (Ctrl+C, Ctrl+Break) Fallback. A helper process attaches to the target's
 *                             console and generates the event with documented APIs. Windows delivers it
 *                             to EVERY process on that console, so the method runs only when the target
 *                             is alone on its console, or with WK_FLAG_ALLOW_CONSOLE_WIDE; otherwise it
 *                             reports WK_REASON_OTHERS_ON_CONSOLE. It always refuses when the caller is
 *                             on that console (WK_REASON_SHARED_CONSOLE), and never touches the caller's
 *                             own console. Needs a target with a console.
 *
 *   WK_METHOD_WINDOW_CLOSE    (WK_SIGTERM) Asks the target to close, and returns WK_REQUESTED: it may
 *                             refuse. A program with visible top-level windows gets WM_CLOSE on them,
 *                             as taskkill without /F sends. A console program without one gets a
 *                             target-only CTRL_CLOSE_EVENT instead, as through KERNEL32_LOOKUP, so its
 *                             close handler runs; with no handler, Windows ends it (0xC000013A). Its
 *                             console window is never closed, since that would signal every process
 *                             on the console. A GUI program without a visible window is not reached
 *                             (WK_REASON_NO_WINDOW) unless WK_FLAG_ALLOW_END_SESSION (hidden windows) or
 *                             WK_FLAG_ALLOW_THREAD_QUIT (no window at all) applies; one in another session
 *                             than the caller's, whose windows aren't visible from here, is
 *                             WK_REASON_OTHER_SESSION. The console close event starts a
 *                             thread in the target, so it is sent only when WK_METHOD_KERNEL32_LOOKUP is enabled too
 *                             (it is by default); without it, a console program gets WK_REASON_NO_WINDOW. When the
 *                             close event is sent, method_used is WK_METHOD_WINDOW_CLOSE, as for WM_CLOSE.
 *
 *   WK_METHOD_TERMINATE       (WK_SIGKILL) TerminateProcess. Opt-in with WK_FLAG_ALLOW_TERMINATE. Ends the
 *                             process with no cleanup; its children keep running.
 */
/*
 * Delivery methods. Bit values; the library tries them in the order above, whatever the bits. They are unsigned
 * macros, not an enum, so they fit the uint32_t fields of wk_options and wk_result without a
 * narrowing conversion in C++ brace initializers.
 */
typedef uint32_t wk_method;
#define WK_METHOD_NONE 0x00u            /* wk_result.method_used only: nothing delivered */
#define WK_METHOD_HELPER_ATTACH 0x01u   /* helper process: AttachConsole + GenerateConsoleCtrlEvent */
#define WK_METHOD_KERNEL32_LOOKUP 0x02u /* GetProcAddress("CtrlRoutine") + remote thread */
/* 0x04 and 0x08 are reserved: CLOSE_WINDOW and STACKWALK, removed before 4.0. Any bit not defined
   here, reserved ones included, makes wk_send return WK_ERR_INVALID_ARGUMENT. */
#define WK_METHOD_WINDOW_CLOSE 0x10u    /* WM_CLOSE to the target's top-level windows (WK_SIGTERM) */
#define WK_METHOD_TERMINATE 0x20u       /* TerminateProcess (WK_SIGKILL); opt-in only */
#define WK_METHOD_SERVICE_CONTROL 0x40u /* wk_process_result.method_used only: wk_stop_service's SCM stop */
/*
 * This library's default set: a marker, expanded when the call runs, so a caller built against 4.0
 * gets whatever default set the DLL it loads has. In 4.0 that is KERNEL32_LOOKUP, HELPER_ATTACH and
 * WINDOW_CLOSE. Method bits OR-ed with it add to the default set. A list without the marker is used
 * exactly as given. An empty list (methods 0, WK_METHOD_NONE) is WK_ERR_INVALID_ARGUMENT, so a list
 * built up from nothing that ends up empty never turns into the default set.
 */
#define WK_METHOD_DEFAULT 0x80000000u

/*
 * Option flags. With the default set (WK_METHOD_DEFAULT), each WK_FLAG_ALLOW_* also
 * enables its method (for example WK_FLAG_ALLOW_TERMINATE adds WK_METHOD_TERMINATE), so the flag
 * alone is enough. A list without WK_METHOD_DEFAULT is used exactly as given: the flag then only
 * permits a method already listed.
 */
#define WK_FLAG_DEBUG_TRACE 0x00000001u /* write a line per attempt to stderr, or to wk_set_trace's callback */
/* 0x02 and 0x04 are reserved: ALLOW_STACKWALK and ALLOW_CLOSE_WINDOW, removed before 4.0. Any flag
   not defined here, reserved ones included, makes wk_send return WK_ERR_INVALID_ARGUMENT. */

/*
 * Required for WK_SIGKILL. TerminateProcess ends the process at once, with no cleanup, and its
 * children keep running. Windows refuses to end one that is exiting already: since 4.0.0-beta.22 the call
 * then waits up to 1000 ms for it (in a tree, for each such process), also without a wait asked for, and
 * reports WK_ERR_NO_SUCH_PROCESS once it has exited, or else WK_ERR_PERMISSION.
 */
#define WK_FLAG_ALLOW_TERMINATE 0x00000008u

/*
 * Lets WK_METHOD_HELPER_ATTACH signal every process on the target's console, as Ctrl+C typed in it
 * would: siblings, the parent shell, and the target's own children (a wrapper such as `npm run` or a
 * batch file then passes it on). Without it, only the target is signaled. The caller is never
 * signaled, with or without it.
 */
#define WK_FLAG_ALLOW_CONSOLE_WIDE 0x00000010u

/*
 * Lets WK_SIGTERM ask a program with no visible window (a tray app, a background app) to close the way
 * an installer does through Restart Manager: WM_QUERYENDSESSION with ENDSESSION_CLOSEAPP to each of its
 * top-level windows, hidden ones included, then WM_ENDSESSION (TRUE if all agreed). A program that
 * supports Restart Manager exits; status is WK_REQUESTED, since it may refuse or stay. Without it, such
 * a program gives WK_REASON_FLAG_REQUIRED; one with no window at all, WK_REASON_NO_WINDOW. Opt-in, as
 * the program is told the session ends, and some hidden windows belong to libraries it uses. Added in
 * 4.0.0-beta.11.
 *
 * The windows have 5 s in all to answer. Meanwhile the calling thread answers messages sent to its own
 * windows, as a thread in SendMessage does, so a window procedure of the caller's may run inside the call:
 * one that waits for a lock the caller holds blocks it. Call from a thread without windows to avoid that.
 * If the round's outcome isn't in about 7 s, the call returns WK_ERR_SYSTEM (win32_error ERROR_TIMEOUT)
 * and no other method runs, as the query may have gone out.
 */
#define WK_FLAG_ALLOW_END_SESSION 0x00000020u

/*
 * With WK_SIGINT: if the target ignores Ctrl+C (see WK_NOTE_CTRL_C_IGNORED), send WK_SIGBREAK instead, in the
 * same call, and set WK_NOTE_SENT_BREAK. A target without a Ctrl+Break handler is ended by Windows' default
 * handler, with no cleanup, which is why it is opt-in. PowerShell (pwsh and powershell.exe) isn't ended: it stops
 * in its debugger and waits at a [DBG] prompt; WK_SIGCLOSE or WK_SIGTERM end it. When the setting can't be read,
 * Ctrl+C is sent as asked.
 * The Ctrl+Break goes to the target only, even with WK_FLAG_ALLOW_CONSOLE_WIDE: it is sent only through
 * WK_METHOD_KERNEL32_LOOKUP, which runs the handler in the target itself, never through WK_METHOD_HELPER_ATTACH,
 * whose Ctrl+Break can reach the whole console. When that method can't deliver (not enabled, a 32-bit caller and
 * a 64-bit target, an elevated target), the call fails rather than end other processes on the console. Does
 * nothing with other signals. Added in 4.0.0-beta.12; kernel32 only since 4.0.0-beta.13.
 */
#define WK_FLAG_BREAK_IF_CTRL_C_IGNORED 0x00000040u

/*
 * The terminate method (WK_SIGKILL, and wk_wait_options.force_after_ms) ends the process with exit code
 * STATUS_CONTROL_C_EXIT (0xC000013A), the one a program ended by Ctrl+C has, instead of 1: its parent sees it
 * as interrupted. A cmd.exe running a batch file then asks "Terminate batch job (Y/N)?"; in a tree send
 * with WK_TREE_END_BATCH_PROMPT that cmd.exe is ended too, unless it is the target left out by
 * WK_TREE_DESCENDANTS_ONLY. Added in 4.0.0-beta.14.
 */
#define WK_FLAG_CTRL_C_EXIT_CODE 0x00000080u

/*
 * WK_SIGTERM to a GUI program with no window at all (a message loop only, which WM_CLOSE and the end-session
 * messages can't reach): post WM_QUIT to each of its threads, as NSSM does. A GetMessage loop then returns and
 * the program may run its own exit path and exit; status is WK_REQUESTED, as a loop may not end on it (wait to
 * know). Without the flag, or when no thread has a message queue, WK_REASON_NO_WINDOW. Opt-in: WM_QUIT ends a loop
 * without asking the program, so it is never sent to a program with a top-level window, visible or hidden, whose
 * close a user may have to confirm. Message-only windows (HWND_MESSAGE, such as the one COM creates) have no
 * user interface and don't count. Added in 4.0.0-beta.15.
 */
#define WK_FLAG_ALLOW_THREAD_QUIT 0x00000100u

/*
 * Lets a send reach a critical system process: one whose end crashes Windows at once (bug check CRITICAL_PROCESS_DIED),
 * such as csrss.exe, wininit.exe, smss.exe, services.exe and some of the svchost.exe. Without it every signal to one is
 * WK_ERR_PROTECTED_MATCH, with nothing sent, in every call that sends: Ctrl+C, Ctrl+Break and the close event too, as
 * they end a process that has no handler for them, and start a thread in it. IsProcessCritical tells, through the
 * handle the send holds; it needs only PROCESS_QUERY_LIMITED_INFORMATION, which every send has. If it can't tell, the
 * process is refused in the same way, and win32_error says why (0: it is critical).
 *   - wk_send_tree, wk_escalate: if one of the processes listed is critical, none is sent anything.
 *   - wk_send_matching: a critical match refuses the whole search (see wk_match); this flag allows it there too.
 *   - A child found later by a forced end is checked before it is ended, and so is a process before a forced end.
 *   - wk_stop_service doesn't take it: with force_after_ms, a service whose process is critical is refused.
 * Not checked: the other processes on a console, with WK_FLAG_ALLOW_CONSOLE_WIDE. Windows' own critical processes have
 * no console. Added in 4.0.0-beta.27; before, nothing was refused for this.
 */
#define WK_FLAG_ALLOW_CRITICAL 0x00000200u

typedef struct wk_options {
    /*
     * Set to sizeof(wk_options). It lets the struct grow without breaking callers. Fields past
     * struct_size read as 0, so a caller built against an older, smaller struct keeps working (from
     * the first three fields, 12 bytes, up). A caller built against a newer, larger struct works with
     * an older library only if every field the library doesn't know is 0; otherwise the call is
     * WK_ERR_INVALID_ARGUMENT, so an option the library can't apply is never silently dropped.
     * Sizes below 12, above 4096, or not a multiple of 4 are WK_ERR_INVALID_ARGUMENT.
     */
    uint32_t struct_size;
    uint32_t methods; /* bitmask of wk_method; WK_METHOD_DEFAULT (or NULL options): the default set; 0 is invalid */
    uint32_t flags;   /* bitmask of WK_FLAG_* */
    /*
     * WK_SIGCLOSE only. 0 (the default) delivers the close event only: a handler that returns TRUE
     * keeps the process running. Otherwise, behave like a real console close: wait up to this many
     * milliseconds for the target's close handler, then end the process (exit code 0xC000013A) if it
     * is still running. Windows itself allows 5000. wk_send can take that long. At most
     * WK_CLOSE_END_MS_MAX; larger values are WK_ERR_INVALID_ARGUMENT. So is any value but 0 with another
     * signal, with nothing sent, since 4.0.0-beta.22 (before, it was ignored).
     */
    uint32_t close_end_ms;
} wk_options;

#define WK_CLOSE_END_MS_MAX 3600000u

/*
 * Why a request could not be delivered, when status is WK_ERR_METHOD_UNAVAILABLE (wk_reason): a
 * fixed-width integer; the WK_REASON_* names are its values.
 */
typedef int32_t wk_reason;
enum {
    WK_REASON_NONE = 0,
    WK_REASON_NOT_SUPPORTED = 1,     /* the signal or target isn't handled by any enabled method */
    WK_REASON_FLAG_REQUIRED = 2,     /* an opt-in flag is missing (WK_FLAG_ALLOW_*) */
    WK_REASON_HELPER_MISSING = 3,    /* a helper executable is missing next to the library, or can't start */
    WK_REASON_SHARED_CONSOLE = 4,    /* the caller shares the target's console */
    WK_REASON_NO_WINDOW = 5,         /* the target has no top-level window to close */
    WK_REASON_HELPER_MISMATCH = 6,   /* a helper next to the library is from another version */
    WK_REASON_OTHERS_ON_CONSOLE = 7, /* other processes share the target's console (WK_FLAG_ALLOW_CONSOLE_WIDE) */
    WK_REASON_ROUTINE_MISMATCH = 8,  /* the Ctrl handler routine is not at the same address in the target */
    /*
     * WK_SIGTERM found no window to ask, and the target runs in another session (ProcessIdToSessionId) than the
     * caller, whose windows can't be seen or reached from the caller's (a service, SSH or a scheduled task in
     * session 0, and a program on the user's desktop). WK_REASON_NO_WINDOW when either session can't be read.
     * Running in the target's session reaches it; from here, WK_SIGKILL ends it, and a console program takes the
     * console signals. Added in 4.0.0-beta.23; before, WK_REASON_NO_WINDOW.
     */
    WK_REASON_OTHER_SESSION = 9
};

/*
 * Notes on a delivered send (wk_result.notes): bits, 0 unless set. The values never change.
 *   WK_NOTE_OTHERS_MAY_HAVE_RECEIVED  HELPER_ATTACH in target-only mode checks the target is alone on
 *       its console before sending, but a process joined the console between that check and the end
 *       of the delivery, so it may have received the signal too. The signal was sent; status stays
 *       WK_OK. A best effort: the console is looked at again after the send, so a process that joined
 *       and has already exited by then (ended by that Ctrl+C, say) is missed, and the note isn't set.
 */
#define WK_NOTE_OTHERS_MAY_HAVE_RECEIVED 0x00000001u
/*
 *   WK_NOTE_PROCESS_NOT_ENDED  WK_SIGCLOSE with close_end_ms: the close event was sent, but the
 *       process was still running after close_end_ms and could not be ended. win32_error has the
 *       error of that attempt. The status stays WK_OK, since the event was delivered.
 */
#define WK_NOTE_PROCESS_NOT_ENDED 0x00000002u
/*
 *   WK_NOTE_CTRL_C_IGNORED  WK_SIGINT was delivered, but the target ignores Ctrl+C, so nothing happens:
 *       it was started with CREATE_NEW_PROCESS_GROUP (and so was each process it starts, which inherit
 *       the setting), or it called SetConsoleCtrlHandler(NULL, TRUE). WK_SIGBREAK reaches it. Read from
 *       the target's process parameters, which Windows doesn't document: when they can't be read the
 *       note is left out, so its absence doesn't promise the Ctrl+C was acted on. Added in 4.0.0-beta.11. Since
 *       4.0.0-beta.16 it is set on a failed WK_SIGINT too, so a caller of WK_FLAG_BREAK_IF_CTRL_C_IGNORED whose
 *       Ctrl+Break couldn't be sent learns why it was tried.
 */
#define WK_NOTE_CTRL_C_IGNORED 0x00000004u
/*
 *   WK_NOTE_SENT_BREAK  WK_FLAG_BREAK_IF_CTRL_C_IGNORED: the target ignores Ctrl+C, so Ctrl+Break was sent
 *       instead (WK_NOTE_CTRL_C_IGNORED is set too). Added in 4.0.0-beta.12.
 */
#define WK_NOTE_SENT_BREAK 0x00000008u
/*
 *   WK_NOTE_GUI_PROGRAM  A console event (Ctrl+C, Ctrl+Break, close, shutdown) was delivered to a GUI program.
 *       A GUI program has no console handler of its own: if it registered one (SetConsoleCtrlHandler, as
 *       Node.js or a Python signal handler do), it ran; if not, Windows ended the program at once
 *       (exit code 0xC000013A), with no WM_CLOSE and no chance to save (an Electron 45 app too: its
 *       process.on() signal listeners never ran). Ctrl+C is usually ignored by a GUI
 *       program too (WK_NOTE_CTRL_C_IGNORED). WK_SIGTERM asks it to close instead. A 32-bit caller reaches a
 *       64-bit GUI program only through HELPER_ATTACH: Ctrl+C or Ctrl+Break, and only if it has a console
 *       (WK_ERR_NOT_ATTACHED otherwise); a close or shutdown is WK_ERR_METHOD_UNAVAILABLE. Added in 4.0.0-beta.16.
 */
#define WK_NOTE_GUI_PROGRAM 0x00000010u

/* sizeof(wk_result) in 4.0, the layout struct_size 0 asks for. */
#define WK_RESULT_SIZE_4_0 24u

typedef struct wk_result {
    /*
     * In: sizeof(wk_result), or 0 for the 4.0 layout (so `wk_result r = {0};` works). Out: the bytes
     * the library filled. A library newer than the caller's header fills only what struct_size
     * covers; an older one fills its own fields and writes back its own size, so the caller can tell
     * which fields are real (zero the struct first: fields past that size are left as they were).
     * A non-zero size below WK_RESULT_SIZE_4_0, or not a multiple of 4, is WK_ERR_INVALID_ARGUMENT,
     * with nothing sent and nothing written.
     */
    uint32_t struct_size;
    wk_status status;     /* the same value wk_send returns */
    uint32_t method_used; /* a wk_method value, or 0 if nothing delivered the signal */
    uint32_t win32_error; /* GetLastError() of the failing attempt, 0 if none. On WK_OK it is 0, except
                             with WK_NOTE_PROCESS_NOT_ENDED, where it is the error of ending it. */
    wk_reason reason;     /* set when status is WK_ERR_METHOD_UNAVAILABLE; WK_REASON_NONE otherwise */
    uint32_t notes;       /* WK_NOTE_* bits about a delivered send; 0 unless set */
} wk_result;

/*
 * Send a signal. Returns the status; `result`, if not NULL, is filled with the full result (status,
 * method, Win32 error, reason, notes). Zero it first (`wk_result r = {0};`): an uninitialized
 * struct_size makes the call return WK_ERR_INVALID_ARGUMENT, with nothing sent, which looks like a
 * bad PID or signal. opts may be NULL. A PID with either of its two low bits set is
 * WK_ERR_INVALID_ARGUMENT: Windows never gives one out, and would open the process whose PID has
 * those bits clear. So are 0 (no process) and 4 (System, which a send can only fail or harm; http.sys's
 * ports show it as their owner), in every call that takes a PID but wk_process_exists, and a handle to
 * process 4 in every call that takes a handle; nothing is opened or sent. The library holds a handle on the target for
 * the whole call, so its PID can't be reused by another process meanwhile. If the target can't be opened at all (not
 * even PROCESS_QUERY_LIMITED_INFORMATION), nothing is sent: WK_ERR_PERMISSION, or WK_ERR_SYSTEM, with the open's error
 * in win32_error. A PID reused before the call starts can't be detected; wk_send_handle avoids that.
 * The handle asks for PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, or the first alone if the process refuses the
 * second; whether it has exited is then read from its exit code. wk_send_wait with a wait or force_after_ms,
 * wk_send_tree and wk_stop_service's force_after_ms have no such fallback.
 */
WK_API wk_status WK_CALL wk_send(uint32_t pid, wk_signal sig, const wk_options* opts, wk_result* result);

/*
 * Send a signal to a process given by a handle (a Windows HANDLE) instead of a PID. For callers
 * that started the process and still hold its handle: while it is open, the process's PID can't be
 * reused, so the signal can't reach another process. The handle needs
 * PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE (without SYNCHRONIZE, a process that exited with
 * code 259 can't be told from a running one). This is stricter than wk_send, which makes do with query
 * access alone for its own handle when the target refuses SYNCHRONIZE. It is not closed. NULL, or a handle without that
 * access, is WK_ERR_INVALID_ARGUMENT; a process that has exited is WK_ERR_NO_SUCH_PROCESS. The handle's own access is
 * used by the methods that run in this process (WK_METHOD_TERMINATE, and WK_METHOD_KERNEL32_LOOKUP when this process
 * and the target run the same machine code), so a handle with more rights than an open by PID would get still works for
 * them. A helper process opens the target by PID: WK_METHOD_HELPER_ATTACH, a 32-bit target of a
 * 64-bit caller, and Windows builds where CtrlRoutine isn't exported.
 * INVALID_HANDLE_VALUE is WK_ERR_INVALID_ARGUMENT too, in every function here that takes a process handle: it is what a
 * failed call may have returned, and also what GetCurrentProcess() returns, so it would mean the calling process. A
 * process that means itself passes its PID to wk_send, or a handle from OpenProcess. Since 4.0.0-beta.22.
 */
WK_API wk_status WK_CALL wk_send_handle(void* process, wk_signal sig, const wk_options* opts, wk_result* result);

/*
 * Whether process `pid` exists, as POSIX kill(pid, 0) tells; nothing is sent. WK_OK: it is running.
 * WK_ERR_NO_SUCH_PROCESS: no process has that PID, or it has exited (and something still holds it open).
 * WK_ERR_PERMISSION: it exists, but this process may not open it (another user's, or an elevated one from an
 * unelevated caller); the Win32 error is in win32_error. WK_ERR_INVALID_ARGUMENT: 0, or a PID with either of its
 * two low bits set (see wk_send). PID 4 (System), which every other call refuses, is answered: it exists (WK_OK, or
 * WK_ERR_PERMISSION from an unelevated caller), and this call sends nothing. WK_ERR_SYSTEM: the open failed otherwise.
 * The answer can be out of date as soon as it is given: a process may exit, and its PID be reused, right after. A
 * process that grants query access but not SYNCHRONIZE, and that exited with code 259 (STILL_ACTIVE) while something
 * still holds it open, counts as running: its exit code can't be told from a running one's (wk_send has the same
 * limit). `result` may be NULL. Off Windows, WK_ERR_METHOD_UNAVAILABLE with WK_REASON_NOT_SUPPORTED. Added
 * in 4.0.0-beta.16.
 */
WK_API wk_status WK_CALL wk_process_exists(uint32_t pid, wk_result* result);

/*
 * What a send would do, without doing it: which method would go first, why the others wouldn't, and what is known of
 * the target. Added in 4.0.0-beta.22.
 *
 * Nothing is sent, no helper is started, no console is joined and no process is ended. The target is opened, with the
 * rights a send would ask for, and read. The checks are the ones wk_send makes before it sends, in the same order. It
 * is no promise, since the target can change before a send.
 *
 * The first six fields are what wk_result would say, as far as that can be known without sending. An error in `status`
 * is one the send is known to give. WK_OK (WK_REQUESTED where the send would give that) means only that nothing seen
 * would stop it: look at `method`'s own check, which is WK_CHECK_UNSURE when only the attempt can tell. That is so for
 *   - WK_METHOD_HELPER_ATTACH: whether the target has a console, and who else is on it, shows only from that console,
 *     so WK_ERR_NOT_ATTACHED, WK_REASON_SHARED_CONSOLE and WK_REASON_OTHERS_ON_CONSOLE are never foretold;
 *   - WK_METHOD_KERNEL32_LOOKUP through a helper (a 32-bit target of a 64-bit caller, or a Windows build that doesn't
 *     export CtrlRoutine), also for the close event WK_SIGTERM sends a console program: only the started helper can
 *     compare the routine's address with the target's, so WK_REASON_ROUTINE_MISMATCH isn't foretold there;
 *   - WK_SIGTERM to the windows of a program whose integrity level is higher than this process's (an elevated one, from
 *     one that isn't), or can't be read: Windows may refuse WM_CLOSE and the end-session messages to it, which gives
 *     WK_ERR_PERMISSION with win32_error 5;
 *   - WK_FLAG_ALLOW_THREAD_QUIT: whether a thread has a message queue shows only from posting to it.
 * What only a started helper can say (its version, a damaged file) isn't foretold either, nor what the target's handler
 * would do, or whether it has one.
 */
typedef uint32_t wk_check;
#define WK_CHECK_NOT_TRIED 0u /* not enabled for this send, or the target couldn't be opened */
#define WK_CHECK_PASSED 1u    /* nothing seen that would stop it */
#define WK_CHECK_UNSURE 2u    /* the same, but only the attempt tells whether it works (see above) */
#define WK_CHECK_REFUSED 3u   /* it would not send: reason or win32_error says why */

/* One method's check. It never grows: a new fact about a method gets a field in wk_explanation. */
typedef struct wk_method_check {
    wk_check check;
    wk_reason reason;     /* WK_CHECK_REFUSED: why; WK_REASON_NONE if win32_error says it */
    uint32_t win32_error; /* WK_CHECK_REFUSED: the error, such as ERROR_ACCESS_DENIED; 0 if none */
} wk_method_check;

/* sizeof(wk_explanation) in 4.0, the layout struct_size 0 asks for. */
#define WK_EXPLANATION_SIZE_4_0 88u

typedef struct wk_explanation {
    /*
     * In: sizeof(wk_explanation), or 0 for the 4.0 layout. Out: the bytes filled, by the rules of
     * wk_result.struct_size, with WK_EXPLANATION_SIZE_4_0 the smallest size.
     */
    uint32_t struct_size;
    wk_status status;     /* the same value wk_explain returns */
    uint32_t method;      /* the wk_method that would go first, or 0 if none would */
    uint32_t win32_error; /* as in wk_result, for a send that would fail */
    wk_reason reason;     /* as in wk_result, for a send that would fail */
    uint32_t notes;       /* WK_NOTE_CTRL_C_IGNORED, WK_NOTE_SENT_BREAK (Ctrl+Break would go) and WK_NOTE_GUI_PROGRAM */
    /* The target. Unknown when it can't be opened. */
    uint32_t machine;          /* what it runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386, _ARM64, ...; 0: unknown */
    uint32_t subsystem;        /* IMAGE_SUBSYSTEM_WINDOWS_GUI (2), _CUI (3: a console program), ...; 0: unknown */
    int32_t ignores_ctrl_c;    /* 1: yes; 0: no; -1: unknown. Read for every signal, see WK_NOTE_CTRL_C_IGNORED */
    int32_t others_on_console; /* -1: not checked. Always so in this version */
    /* Each method's check, in the order they would be tried. */
    wk_method_check kernel32;
    wk_method_check helper;
    wk_method_check window;
    wk_method_check terminate;
} wk_explanation;

/*
 * Explains wk_send(pid, sig, opts, ...); `explanation` may be NULL. Returns the status that send would give, as above.
 * The arguments are checked as wk_send checks them (WK_ERR_INVALID_ARGUMENT). WK_FLAG_DEBUG_TRACE does nothing, as
 * nothing is attempted. Off Windows, WK_ERR_METHOD_UNAVAILABLE with WK_REASON_NOT_SUPPORTED, as wk_send.
 */
WK_API wk_status WK_CALL wk_explain(uint32_t pid, wk_signal sig, const wk_options* opts, wk_explanation* explanation);

/* Human-readable name for a status. Never returns NULL. */
WK_API const char* WK_CALL wk_status_string(wk_status status);

/* Human-readable name for a reason. Never returns NULL. */
WK_API const char* WK_CALL wk_reason_string(wk_reason reason);

/*
 * Names, as windows-kill.exe's arguments and --json and the packages give them: static ASCII strings, the same in
 * every 4.x release. NULL for a value this library doesn't know, so a program can tell one apart (treat an unknown
 * status as an error). Added in 4.0.0-beta.24.
 *   wk_status_name  kebab-case: "ok", "no-such-process", "several-matches" (tests/vectors/result-names.json), and
 *                   "buffer-too-small" and "cancelled", which only a caller of those functions sees.
 *   wk_reason_name  kebab-case: "flag-required", "other-session"; NULL for WK_REASON_NONE too.
 *   wk_signal_name  "SIGINT", "SIGBREAK", "SIGTERM", "SIGKILL", "SIGCLOSE", "SIGSHUTDOWN".
 *   wk_method_name  one bit: "kernel32", "helper", "window", "terminate", and "service" for
 *                   WK_METHOD_SERVICE_CONTROL; NULL for WK_METHOD_NONE and for several bits.
 */
WK_API const char* WK_CALL wk_status_name(wk_status status);
WK_API const char* WK_CALL wk_reason_name(wk_reason reason);
WK_API const char* WK_CALL wk_signal_name(wk_signal sig);
WK_API const char* WK_CALL wk_method_name(wk_method method);

/*
 * The signal `name` names, as windows-kill.exe takes it after - or -s, and POSIX kill does: the name in any ASCII
 * case, with or without SIG (INT, int, SIGINT, sigint), or the number, written as wk_signal's comment gives it (2, not
 * 02 or +2; WK_SIGCLOSE and WK_SIGSHUTDOWN have none). 0 for anything else, NULL included: 0 is no signal, and 1, 3
 * and 6 aren't either (see wk_signal). Added in 4.0.0-beta.24.
 */
WK_API wk_signal WK_CALL wk_signal_from_name(const char* name);

/*
 * The method `name` names, as wk_method_name gives it, in lower case: one of those wk_options.methods takes
 * ("service" is a result only). WK_METHOD_NONE for anything else, NULL included. A list, as windows-kill.exe's
 * --method=helper,kernel32 takes it, is the caller's to split. Added in 4.0.0-beta.24.
 */
WK_API wk_method WK_CALL wk_method_from_name(const char* name);

/*
 * windows-kill.exe's exit code for a status: 0 for WK_OK and WK_REQUESTED; 2 to 7 for WK_ERR_INVALID_ARGUMENT,
 * WK_ERR_NO_SUCH_PROCESS, WK_ERR_PERMISSION, WK_ERR_NOT_ATTACHED, WK_ERR_METHOD_UNAVAILABLE and WK_ERR_SYSTEM; 9
 * (refused for safety) for WK_ERR_PROTECTED_MATCH, WK_ERR_ANCESTORS_UNKNOWN and WK_ERR_SEVERAL_MATCHES; 7 for any
 * other status. The command line's other codes, 1 (usage) and 8 (still running after the wait), come from no status.
 * Added in 4.0.0-beta.24.
 */
WK_API int32_t WK_CALL wk_exit_code(wk_status status);

/* Library version as (major << 16) | (minor << 8) | patch. */
WK_API uint32_t WK_CALL wk_version(void);

/*
 * The library's full version as text, with its pre-release label: "4.0.0-beta.27", or "4.0.0" for a
 * release, so a program can tell a beta from the release it precedes. Static, never NULL. Added in
 * 4.0.0-beta.3.
 */
WK_API const char* WK_CALL wk_version_string(void);

/*
 * Where the helper executables are, instead of the folder of the module that contains the library code
 * (added in 4.0.0-beta.8). For a program whose helpers live elsewhere, such as a language binding that
 * unpacks them to a cache folder. `directory` is an absolute path in UTF-16 (C:\... or \\server\...),
 * with or without a trailing backslash; NULL or "" goes back to the library's own folder. It applies to the
 * whole process, and to sends that start after it returns. Returns WK_OK, or WK_ERR_INVALID_ARGUMENT for a
 * relative path, a \\?\ or \\.\ device path (since 4.0.0-beta.16), or one of 32767 characters or more (nothing
 * changes then). Off Windows, WK_ERR_INVALID_ARGUMENT. The helpers in that folder run with the caller's rights, so
 * it must be one only trusted accounts can write to; a UNC share is allowed, which extends that trust to the share's
 * writers.
 */
WK_API wk_status WK_CALL wk_set_helper_dir(const wchar_t* directory);

/*
 * The rule wk_set_helper_dir applies to `directory`, on its own: WK_OK for an absolute path (C:\... or
 * \\server\share..., with \ or /) under 32767 characters, otherwise WK_ERR_INVALID_ARGUMENT: a relative path, a
 * \\?\ or \\.\ device path, NULL and "" (which wk_set_helper_dir takes as "the library's own folder"). Only the text is
 * checked: nothing is opened, and nothing changes. For a binding that unpacks the helpers to a folder of its own and
 * must refuse one the library wouldn't use. Works off Windows too, where a character is a wchar_t. Added in
 * 4.0.0-beta.24.
 */
WK_API wk_status WK_CALL wk_check_helper_dir(const wchar_t* directory);

/*
 * How long a send waits for a helper executable: from starting it until it answers with its exit code, which comes
 * once it has sent the event or given up. A helper that hasn't answered by then is ended, and the send returns
 * WK_ERR_SYSTEM with win32_error ERROR_TIMEOUT (1460); no other method runs, as the event may have gone out. With
 * close_end_ms (WK_SIGCLOSE), the helper waits that long on purpose, and close_end_ms is added to this timeout.
 * `ms` is in milliseconds, from 1 to WK_CLOSE_END_MS_MAX (one hour); 0 goes back to the default, 10000. Returns WK_OK,
 * or WK_ERR_INVALID_ARGUMENT above WK_CLOSE_END_MS_MAX (nothing changes then). It applies to the whole process, and
 * to sends that start after it returns; a helper already running keeps the timeout it started with. Works off Windows
 * too, where no helper runs. Added in 4.0.0-beta.24.
 *
 * Threads: like wk_set_helper_dir, it can be called at any time, from any thread, also while other threads send.
 */
WK_API wk_status WK_CALL wk_set_helper_timeout(uint32_t ms);

/*
 * The debug trace (WK_FLAG_DEBUG_TRACE) in a callback instead of on stderr, for a program that has none to look at,
 * such as a GUI program or a service. Added in 4.0.0-beta.22.
 *
 * What an attempt came to. The numbers are the ones after attempt= in the text. Later 4.x releases may add some.
 */
typedef int32_t wk_trace_outcome;
enum {
    WK_TRACE_DELIVERED = 0,     /* the signal was sent, or this attempt ended the process */
    WK_TRACE_NOT_ATTEMPTED = 1, /* the method doesn't apply here, or lacks what it needs; nothing was sent */
    WK_TRACE_FAILED = 2,        /* it was tried and failed: nothing was sent, or it didn't end the process (also when
                                   that had just exited by itself) */
    WK_TRACE_REQUESTED = 3,     /* asked for, but the target may still refuse (as WK_REQUESTED) */
    WK_TRACE_UNKNOWN = 4        /* a helper's outcome is unknown: the signal may have been sent */
};

/*
 * One line of the trace. There are four kinds:
 *   1. An attempt to send with one method. A send has one for each method it tries, a tree send that for each process.
 *   2. A forced end, when force_after_ms has passed: signal WK_SIGKILL, method WK_METHOD_TERMINATE. The outcome is
 *      WK_TRACE_NOT_ATTEMPTED for a service left running, as it didn't answer its stop (see wk_stop_service).
 *   3. The end of a cmd.exe at its question (WK_TREE_END_BATCH_PROMPT): the same two values.
 *   4. A service stop that was asked for: signal 0, method WK_METHOD_SERVICE_CONTROL, outcome WK_TRACE_REQUESTED, and
 *      win32_error ERROR_SERVICE_REQUEST_TIMEOUT if the service didn't answer it in time, or ERROR_BROKEN_PIPE if its
 *      process ended while it handled the stop.
 */
typedef struct wk_trace_event {
    /*
     * The bytes the library filled. In the result structs the program says how much room it has; here nothing is
     * asked, and the library passes all it knows:
     *   - The fields below are there in every 4.x library: a program can read them without a look at struct_size.
     *   - A field added later comes after them. Before reading one, check that struct_size reaches its end: an older
     *     library's event stops before it.
     *   - A larger struct_size than sizeof(wk_trace_event) is a newer library's, and no error. To keep an event, copy
     *     the smaller of the two sizes, and the text apart.
     */
    uint32_t struct_size;
    uint32_t pid;     /* the process this attempt was for: in a tree, that entry's; for a service, its process,
                         or 0 if it has none */
    wk_signal signal; /* what this attempt was to send: WK_SIGBREAK where that goes in place of Ctrl+C
                         (WK_FLAG_BREAK_IF_CTRL_C_IGNORED); see above for the other kinds */
    uint32_t method;  /* the wk_method. One that a helper carries out is still that method, not the helper's */
    wk_trace_outcome outcome;
    uint32_t win32_error; /* the attempt's own error, 0 if none is known */
    uint32_t notes;       /* WK_NOTE_* bits the method itself set: OTHERS_MAY_HAVE_RECEIVED, PROCESS_NOT_ENDED. The
                             others are about the whole send, and only in its result. Always 0 for kinds 2 to 4 */
    /*
     * The line as stderr would get it, without the line's end. Never NULL, and valid only until the callback returns.
     * It is for people to read: its words can change in any release, so use the fields to decide something.
     */
    const char* text;
} wk_trace_event;

typedef void(WK_CALL* wk_trace_fn)(const wk_trace_event* event, void* context);

/*
 * Sets the function that gets the trace's lines from now on, with the `context` it is given; NULL goes back to stderr.
 * There is one for the whole process (for each copy of the library in it, if a program has more). It changes only where
 * the lines go: a call is traced when its options have WK_FLAG_DEBUG_TRACE. While a function is set, nothing is written
 * to stderr. Works off Windows too, for the calls that attempt something there. Added in 4.0.0-beta.22.
 *
 * Threads: it can be called at any time, from any thread. `fn` runs on the thread that made the traced call, before
 * that call returns; when several threads send, it runs on several at once. A function always gets the context it was
 * set with. No lock of the library is held while it runs.
 *
 * wk_set_trace doesn't wait, also not when it sets NULL: a call that was already running on another thread may be in
 * the former function, or about to call it, when wk_set_trace returns. So keep the former context (and the DLL the
 * function is in) until every traced call that began before wk_set_trace returned has returned too, or for good.
 *
 * What `fn` must not do:
 *   - throw a C++ exception or longjmp out of the callback. It runs in the middle of a send, and the program may end
 *     (std::terminate). wk::set_trace in windows_kill.hpp takes a function that may throw.
 *   - call this library, wk_set_trace included: a traced send in it would call it again, without end.
 *   - take long: the call goes on only once it returns, so the next process of a tree gets its signal later, and a wait
 *     that is running runs out meanwhile.
 *
 * What it doesn't get, as stderr doesn't: a call that ends before its first attempt (a wrong argument, a process that
 * doesn't exist or can't be opened, a cancel), a service stop that was refused, the methods that aren't enabled, the
 * waiting itself, and wk_explain, which attempts nothing. The helper executables write no trace: what one did is in the
 * line of the method that started it.
 */
WK_API void WK_CALL wk_set_trace(wk_trace_fn fn, void* context);

/*
 * A process's descendants (its children, their children, and so on), for signaling a process tree one
 * process at a time with wk_send_handle. Added in 4.0.0-beta.3.
 *
 * Fills `handles` with up to `capacity` process handles (Windows HANDLEs with
 * PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, what wk_send_handle needs), deepest first: every
 * process comes before its parent. The target itself is not included. While a handle is open, its
 * process's PID can't be reused, so a signal sent through it can't reach another process. Close them
 * with wk_close_handles (or CloseHandle).
 *
 * `count` (required) is set to the number of descendants found. With `capacity` 0 only the count is
 * returned (`handles` may be NULL; nothing is left open). If the descendants don't fit in `capacity`,
 * the call returns WK_ERR_BUFFER_TOO_SMALL with `count` set to the number needed and nothing left open;
 * ask again with a larger array (the tree may have grown meanwhile). `unopened`, if not NULL, is set to
 * the number of descendants found but not openable by this process (an elevated one, say); their own
 * children aren't looked for. That includes a process that grants query access but refuses SYNCHRONIZE.
 * What a process started is found also when that process exits during the call (since 4.0.0-beta.26);
 * if that can't be told from an unrelated process, it is counted in `unopened`, not left out. What a
 * process that had exited before the call started isn't found: nothing links it to the tree any more.
 * One gap is left: a process that exits before the call's first snapshot is known only from a list of
 * start times read just before it. If Windows doesn't give that list, or the process started after it
 * was read, what that process started is left out, and not counted in `unopened`.
 *
 * A process counts as a child only if its parent PID matches and it started after its parent, and
 * only if a second look, taken once it is held, still shows that parent: a PID reused by an unrelated
 * process is never returned. The calling process is never returned, nor anything under it, nor a
 * console host (conhost.exe, OpenConsole.exe: since Windows 10 a console's host is a child of the
 * process that made the console, and signaling it would end the console). A process started after the
 * call has looked is not found (wk_send_tree looks again after a forced end).
 *
 * Signaling a tree with these handles: a cmd.exe running a batch file (`cmd /c`, npm.cmd and other
 * .cmd wrappers) that gets Ctrl+C or Ctrl+Break asks "Terminate batch job (Y/N)?" once its child
 * exits, and waits for an answer. The CLI's --tree skips a cmd.exe that has children for those two
 * signals (left alone, it goes on when they exit); a caller signaling a tree should do the same.
 *
 * wk_open_descendants opens the target by PID (WK_ERR_NO_SUCH_PROCESS if there is none,
 * WK_ERR_PERMISSION if it can't be opened) and holds it for the call. wk_open_descendants_handle takes
 * a handle the caller holds, which needs PROCESS_QUERY_LIMITED_INFORMATION; it is not closed. NULL and
 * INVALID_HANDLE_VALUE, so GetCurrentProcess() too, are WK_ERR_INVALID_ARGUMENT (see wk_send_handle); for what the
 * calling process started, pass its PID to wk_open_descendants. A target that has exited is accepted: its children may
 * still run. WK_ERR_SYSTEM off Windows, or if the process list can't be read.
 */
WK_API wk_status WK_CALL wk_open_descendants(uint32_t pid, void** handles, uint32_t capacity, uint32_t* count,
                                             uint32_t* unopened);
WK_API wk_status WK_CALL wk_open_descendants_handle(void* process, void** handles, uint32_t capacity, uint32_t* count,
                                                    uint32_t* unopened);

/*
 * The process with this PID, held: `*process` gets a handle with PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE,
 * what wk_wait_handles, wk_send_handle, wk_open_descendants_handle and wk_get_process_details need. While it is open
 * the PID can't be reused, so what is done through it reaches that process. Close it with wk_close_handles (or
 * CloseHandle). Nothing is sent. To wait for a process someone else asked to stop, open it, then wk_wait_handles.
 *
 * Returns what wk_process_exists would, with the same `result` (may be NULL), but for a process that refuses
 * SYNCHRONIZE: it exists, and is WK_ERR_PERMISSION here (win32_error 5), as nothing could wait for it. `*process` is
 * NULL unless the call returns WK_OK. A NULL `process` or a bad `result` struct_size is WK_ERR_INVALID_ARGUMENT. Added
 * in 4.0.0-beta.26.
 */
WK_API wk_status WK_CALL wk_open_process(uint32_t pid, void** process, wk_result* result);

/* Closes `count` handles from wk_open_process, wk_open_descendants or wk_open_matching and sets each to NULL. NULL
 * entries are skipped. */
WK_API void WK_CALL wk_close_handles(void** handles, uint32_t count);

/*
 * Processes found by what they run or do instead of by PID: a program's name, its path or folder, text in its command
 * line, a TCP port it listens on, a variable in its environment. Added in 4.0.0-beta.22 (the environment in
 * 4.0.0-beta.24).
 *
 * wk_match.flags: WK_MATCH_ALLOW_UNKNOWN_ANCESTORS searches even when who started the caller can't be told. The walk up
 * from the caller to its ancestors follows each process's parent PID. Git Bash, MSYS2 and Cygwin start a program
 * through a short-lived process, so that walk can end early at a parent that has exited: the program that started the
 * shell (an AI agent's node.exe, say) is then not known to be an ancestor, and a search could find and return it. When
 * the walk ends at a parent that has exited and the last process it found is an MSYS2 or Cygwin program (msys-2.0.dll
 * or cygwin1.dll next to it), the search returns WK_ERR_ANCESTORS_UNKNOWN unless this flag is set. A parent that has
 * exited is no sign by itself: explorer.exe usually has one.
 */
#define WK_MATCH_ALLOW_UNKNOWN_ANCESTORS 0x00000001u
/*
 * wk_match.flags: WK_MATCH_ALL takes every process that matches. Without it, more than one is WK_ERR_SEVERAL_MATCHES,
 * the command line's rule without --all: a search meant for one process (a port, a program's path) that finds several
 * shouldn't signal them all. Added in 4.0.0-beta.24; before, wk_open_matching always returned every match.
 */
#define WK_MATCH_ALL 0x00000002u
/*
 * wk_match.flags: WK_MATCH_ALLOW_CRITICAL takes critical system processes too (see WK_FLAG_ALLOW_CRITICAL). Without it,
 * one that matches, or that may be critical as it can't be told, is WK_ERR_PROTECTED_MATCH for the whole search. It
 * lets them be found, not signaled: a send to one still needs WK_FLAG_ALLOW_CRITICAL. For wk_send_matching that flag
 * alone decides, and this one changes nothing. Added in 4.0.0-beta.27.
 */
#define WK_MATCH_ALLOW_CRITICAL 0x00000004u

/* sizeof(wk_match) in 4.0, the layout struct_size 0 asks for: its pointers make it 36 bytes in a 32-bit program and 64
   in a 64-bit one (28 and 48 before 4.0.0-beta.24, which added env_name and env_value). struct_size 0 means the 4.0
   size of the library loaded at run time, which matches your header only when both come from the same version: rebuild
   a program built against 4.0.0-beta.22 or beta.23, or pass its real sizeof (refused), or the library reads past it. */
#define WK_MATCH_SIZE_4_0 (sizeof(void*) == 8 ? 64u : 36u)

typedef struct wk_match {
    /*
     * sizeof(wk_match), or 0 for the 4.0 layout. A non-zero size below WK_MATCH_SIZE_4_0, above 4096, or not a multiple
     * of 4 is WK_ERR_INVALID_ARGUMENT; so is a larger struct than the library knows unless every byte past its own is
     * 0.
     */
    uint32_t struct_size;
    uint32_t flags; /* WK_MATCH_*; any other bit is WK_ERR_INVALID_ARGUMENT */
    uint32_t
        port; /* listens on this TCP port, IPv4 or IPv6 (1 to 65535); clients connected to it don't count. 0: any */
    /*
     * The fields below are NULL for "any"; an empty string is WK_ERR_INVALID_ARGUMENT. Each is compared with the
     * program's full path as Windows gives it (QueryFullProcessImageNameW), case ignored, with no wildcards.
     */
    const wchar_t* name; /* the program's file name, exactly: L"node.exe" */
    /* The program's full path, exactly. A relative path, or one with / or .., is made full as GetFullPathNameW does;
       a short 8.3 name (PROGRA~1) isn't expanded. */
    const wchar_t* path;
    /* A folder the program is in, at any depth below it: L"C:\\App" finds C:\App\a.exe and C:\App\bin\b.exe, not
       C:\App2\c.exe. Made full as `path` is. */
    const wchar_t* directory;
    /*
     * Text its command line contains, case ignored. Git Bash's and MSYS2's programs have their arguments in their
     * Windows command line; a plain Cygwin program's lacks them (Cygwin's default), so only its name and path match.
     * A process whose command line can't be read doesn't match.
     */
    const wchar_t* command_line;
    /*
     * A variable in its environment: `env_name` alone finds the processes that have it, with `env_value` too only those
     * where it has exactly that value (case counts). The name is compared as Windows looks it up, case ignored; it
     * can't contain `=`. Children inherit their parent's environment, so a program started with a variable of its own
     * (MY_JOB=123) is found with everything it started, without parent PIDs. What is read is the process's Windows
     * environment as it is now: what it inherited, unless it changed the variable itself (SetEnvironmentVariable;
     * Node.js's process.env and Python's os.environ do). Git Bash's and MSYS2's own programs (sleep.exe, tail.exe) get
     * only a few variables in theirs, so they aren't found; node.exe or python.exe started from Git Bash are.
     *
     * Windows has no documented way to read another process's environment: it is read from the process's memory (its
     * PEB's process parameters), which takes PROCESS_VM_READ. A process that refuses it (another user's, an elevated
     * one from a process that isn't, a protected one) doesn't match, and counts in `unopened` if it matches `name` or
     * `port`. A console host (conhost.exe, OpenConsole.exe) has the environment of the program that made its console,
     * and signaling it would end that console: never returned by a search with env_name. A 32-bit process on 64-bit
     * Windows can't read 64-bit processes' memory: a search with env_name from it is WK_ERR_SYSTEM; use a 64-bit build.
     * A process that changes its environment while it is read may be seen before or after the change, or as a mix of
     * the two: that affects only whether it matches, never memory safety.
     * The library never prints or returns what it reads. A value given on a command line (windows-kill --env=, or the
     * PowerShell module, which runs it) can be seen by other programs on the machine: search by a variable that holds
     * no secret. Added in 4.0.0-beta.24.
     */
    const wchar_t* env_name;
    const wchar_t* env_value; /* NULL: any value; set only with env_name */
} wk_match;

/*
 * The processes that match every field of `match` that is set (at least one must be), as held handles: while a handle
 * is open its process's PID can't be reused, so a signal sent through it with wk_send_handle (or wk_send_wait_handle,
 * wk_send_tree_handle) reaches the process that was found. The handles have PROCESS_QUERY_LIMITED_INFORMATION and
 * SYNCHRONIZE, and PROCESS_TERMINATE where this process may end it (what force_after_ms needs); close them with
 * wk_close_handles. Each process is opened first and only then checked (its path and
 * command line read through the handle, the port looked up again), so a PID reused meanwhile is never returned.
 *
 * Never returned: the calling process, its ancestors (its parent, that one's parent, and so on), PID 0 and PID 4
 * (System; Windows' own web server, http.sys, listens on its ports as PID 4), and, since 4.0.0-beta.27, a critical
 * system process without WK_MATCH_ALLOW_CRITICAL. If one of them matches, the call returns
 * WK_ERR_PROTECTED_MATCH and nothing at all, so a search for node.exe from a program that runs in Node.js ends nothing.
 * A search with command_line or env_name set skips the calling process and its ancestors instead (not returned, not
 * counted, no WK_ERR_PROTECTED_MATCH; a critical process still is one): the text searched for is in the caller's own
 * command line, and often in a parent's too (bash -c "...", cmd /c ..., powershell -Command ...), and the caller
 * usually inherited the variable it looks for. PID 0 and 4 can't match either: their command lines and environments
 * can't be read. The same with WK_ERR_ANCESTORS_UNKNOWN when the ancestors can't be told (see
 * WK_MATCH_ALLOW_UNKNOWN_ANCESTORS), whether or not anything matches. The processes on the caller's console are not
 * counted as ancestors: a process the caller's shell started in the background is a usual target.
 *
 * `count`, `capacity` and BUFFER_TOO_SMALL work as for wk_open_descendants: `count` (required) gets the number found;
 * with `capacity` 0 only that (`handles` may be NULL); if they don't fit, WK_ERR_BUFFER_TOO_SMALL with `count` set to
 * the number needed and nothing left open. No match is WK_OK with `count` 0. More than one without WK_MATCH_ALL is
 * WK_ERR_SEVERAL_MATCHES, with `count` and `unopened` set as for WK_OK and nothing left open (since 4.0.0-beta.24).
 * `unopened`, if not NULL, gets the number of processes that this process can't open (an elevated one, say, or one that
 * refuses SYNCHRONIZE), or whose environment it can't read for a search with env_name, and that match `name` and
 * `port`, the fields that can be checked without opening them; it is 0 for a search with neither. The other outputs
 * are 0 after an error.
 *
 * WK_ERR_INVALID_ARGUMENT for a NULL `match`, no field set, a port above 65535, an env_name with `=` in it, an
 * env_value without env_name, or the struct_size and flags rules above; WK_ERR_SYSTEM if the process list or the TCP
 * table can't be read (iphlpapi.dll is loaded from System32 at the first search by port), for a search with env_name
 * from a 32-bit process on 64-bit Windows, and off Windows.
 */
WK_API wk_status WK_CALL wk_open_matching(const wk_match* match, void** handles, uint32_t capacity, uint32_t* count,
                                          uint32_t* unopened);

/*
 * wk_open_matching's refusals for PIDs found some other way: read from stdin, a file or a user, as the command line's
 * `-` reads them. Added in 4.0.0-beta.24. WK_ERR_PROTECTED_MATCH if one of the `count` PIDs in `pids` is the calling
 * process, one of its ancestors, 0 or 4, or (since 4.0.0-beta.27) a critical system process and `flags` lacks
 * WK_MATCH_ALLOW_CRITICAL; WK_ERR_ANCESTORS_UNKNOWN, before that, when the ancestors can't be told and `flags` lacks
 * WK_MATCH_ALLOW_UNKNOWN_ANCESTORS (see that flag); otherwise WK_OK, also for `count` 0. Nothing is sent. A PID that
 * can't be opened is not refused here: a send to it fails. An ancestor started before the caller and still runs, so its
 * PID can't name another process while the caller runs; the other PIDs are only as good as when they were found (send
 * through a held handle where you can).
 *
 * WK_ERR_INVALID_ARGUMENT, checked first, for a PID that isn't a multiple of 4 (Windows opens PID 5 as PID 4, and an
 * ancestor's PID + 1 as that ancestor; every send refuses such a PID too), a NULL `pids` with `count` above 0, or a
 * `flags` bit other than WK_MATCH_ALLOW_UNKNOWN_ANCESTORS and WK_MATCH_ALLOW_CRITICAL; WK_ERR_SYSTEM if memory runs
 * out, and off Windows.
 */
WK_API wk_status WK_CALL wk_check_not_protected(const uint32_t* pids, uint32_t count, uint32_t flags);

/* wk_process_details.session when it isn't known (0 is a session: the services'). Added in 4.0.0-beta.26. */
#define WK_SESSION_UNKNOWN 0xFFFFFFFFu

/* sizeof(wk_process_details) in 4.0, the layout struct_size 0 asks for. Added in 4.0.0-beta.26. */
#define WK_PROCESS_DETAILS_SIZE_4_0 40u

/* What a process is: what the command line's -0 --json says of each process a search finds. */
typedef struct wk_process_details {
    /*
     * In: sizeof(wk_process_details), or 0 for the 4.0 layout. Out: the bytes filled, by the rules of
     * wk_result.struct_size, with WK_PROCESS_DETAILS_SIZE_4_0 the smallest size.
     */
    uint32_t struct_size;
    uint32_t machine;    /* what it runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386, _ARM64, ...; 0: unknown */
    uint32_t subsystem;  /* IMAGE_SUBSYSTEM_WINDOWS_GUI (2), _CUI (3: a console program), ...; 0: unknown. How it was
                            built, not whether it has a console now */
    int32_t elevated;    /* 1: yes; 0: no; -1: unknown (another account's process may refuse to tell) */
    uint32_t session;    /* the Windows session it runs in; WK_SESSION_UNKNOWN: unknown */
    uint32_t parent_pid; /* the process that started it, which may have exited, and its PID gone to another process;
                            0: unknown */
    uint64_t started;    /* when it started, as a FILETIME in one number: 100 ns units since 1601, UTC; 0: unknown */
    int32_t exited;      /* 1: it has exited; 0: it was still running once everything else here had been read;
                            -1: unknown, as the handle lacks SYNCHRONIZE */
    uint32_t path_size;  /* the characters `path` needs for the program's full path, its ending NUL included;
                            0: the path is unknown */
} wk_process_details;

/*
 * What the process behind a handle is. All of it is read from that process, never from another one given its PID: the
 * PID can't be reused while the handle is open. For the handles of wk_open_matching and wk_open_descendants, or one of
 * your own. Nothing is sent, and the handle is not closed. It needs PROCESS_QUERY_LIMITED_INFORMATION, and SYNCHRONIZE
 * for `exited`. What can't be read is unknown (see each field) and not an error; more of it is for a process that has
 * exited, whose path Windows may no longer tell. Added in 4.0.0-beta.26.
 *
 * `path` gets the full path of the program (QueryFullProcessImageNameW: C:\App\a.exe), ended with a NUL; it is empty
 * when the path is unknown. `capacity` is its size in characters, and `details->path_size` the size needed. With
 * `capacity` 0 only that is told (`path` may be NULL). If the path doesn't fit, the call returns
 * WK_ERR_BUFFER_TOO_SMALL with `path` empty and `details` filled all the same. 32768 is enough for any path.
 *
 * WK_ERR_INVALID_ARGUMENT, with nothing written, for a NULL `details` or a bad struct_size, a NULL `path` with
 * `capacity` above 0, and the handles wk_send_handle refuses: NULL, INVALID_HANDLE_VALUE (so GetCurrentProcess() too),
 * one that isn't a process's or lacks PROCESS_QUERY_LIMITED_INFORMATION, and System's (PID 4). WK_ERR_SYSTEM, with
 * every field unknown and `path` empty, if memory runs out, and off Windows.
 */
WK_API wk_status WK_CALL wk_get_process_details(void* process, wk_process_details* details, wchar_t* path,
                                                uint32_t capacity);

/*
 * Send, then wait: the "Ctrl+C, wait for it to exit, end it if it hasn't" every caller writes, done once
 * here. Added in 4.0.0-beta.8.
 *
 * A cancel object ends a wait from another thread: wk_cancel_set wakes the wait at once, and nothing is
 * forced after it (a force under way finishes first). If it is set before the signal is sent (before the
 * call, say), nothing is sent: WK_ERR_CANCELLED, since 4.0.0-beta.20. One set at the very moment of the send
 * may come too late, and a tree that has begun to get the signal gets all of it. A signal already sent can't
 * be taken back: that includes WK_SIGCLOSE's close_end_ms, which ends the process after its handler as part
 * of the signal, and the time a service takes to answer its stop (see wk_stop_service).
 * wk_send_wait, wk_send_tree, their _handle forms and wk_stop_service check in one order, since 4.0.0-beta.22:
 *   1. the arguments themselves (a PID, signal or options that can't be right, a NULL handle or INVALID_HANDLE_VALUE,
 *      no service name): WK_ERR_INVALID_ARGUMENT, cancel set or not;
 *   2. the cancel: if it is set, WK_ERR_CANCELLED, also when the process or service doesn't exist or can't be opened;
 *   3. the target, and what only a look at it tells: a handle that isn't a process's, is System's or lacks the access
 *      (for a tree, also one to the calling process), a service whose process force_after_ms can't end.
 * The cancel is looked at again right before the send.
 * wk_cancel_create returns NULL if it can't be made (GetLastError says why). Free it once no call uses it.
 */
typedef struct wk_cancel wk_cancel;
WK_API wk_cancel* WK_CALL wk_cancel_create(void);
WK_API void WK_CALL wk_cancel_set(wk_cancel* cancel);
WK_API void WK_CALL wk_cancel_free(wk_cancel* cancel);

#define WK_NO_WAIT 0xFFFFFFFFu               /* wk_wait_options.wait_ms: don't wait */
#define WK_NO_FORCE 0xFFFFFFFFu              /* wk_wait_options.force_after_ms: never force */
#define WK_MAX_WAIT 0xFFFFFFFEu              /* the longest wait, about 49 days */
#define WK_TREE_DESCENDANTS_ONLY 0x00000001u /* wk_send_tree: leave the process itself alone */
/* wk_send_tree: end a skipped cmd.exe left at "Terminate batch job (Y/N)?" (see wk_send_tree). Added in
   4.0.0-beta.14. */
#define WK_TREE_END_BATCH_PROMPT 0x00000002u

/*
 * Waits for processes to exit, and sends nothing: up to `wait_ms` (0: only a look; at most WK_MAX_WAIT) for all of the
 * `count` processes in `handles` together, so one that keeps running doesn't hold up the answer on the others. It waits
 * on the handles themselves, so a PID given to another process meanwhile changes nothing. For the handles of
 * wk_open_process, wk_open_descendants and wk_open_matching, or your own; they are not closed. What the command line's
 * -0 --wait does. Added in 4.0.0-beta.26.
 *
 * exited[i] is set as wk_process_result.exited: 1 when handles[i]'s process has exited, 0 when it is still running, -1
 * for a NULL handle, which is skipped. A process started after the handles were opened isn't waited for: a tree is the
 * processes listed when it was opened.
 *
 * Returns WK_OK once all have exited or the time is up: `exited` says which. WK_ERR_CANCELLED when `cancel` (may be
 * NULL) ended the wait before all had exited; `exited` is filled then too. WK_ERR_INVALID_ARGUMENT, with nothing
 * waited for or written, for a NULL `handles` or `exited` with `count` above 0, a wait_ms of WK_NO_WAIT,
 * INVALID_HANDLE_VALUE (so GetCurrentProcess() too), and a handle that isn't a process's or lacks
 * PROCESS_QUERY_LIMITED_INFORMATION or SYNCHRONIZE. WK_ERR_SYSTEM off Windows, with nothing written.
 */
WK_API wk_status WK_CALL wk_wait_handles(void* const* handles, uint32_t count, uint32_t wait_ms, wk_cancel* cancel,
                                         int32_t* exited);

/*
 * The sizes of these structs in 4.0, the layouts a struct_size of 0 asks for, in every 4.x library. Added in
 * 4.0.0-beta.22.
 */
#define WK_WAIT_OPTIONS_SIZE_4_0 16u
#define WK_PROCESS_RESULT_SIZE_4_0 40u
/* 24 before 4.0.0-beta.24, which added ok. struct_size 0 means the 4.0 size of the library loaded at run time, which
   matches your header only when both come from the same version: rebuild a program built against 4.0.0-beta.22 or
   beta.23, or pass its real sizeof (refused), or the library writes past it. */
#define WK_TREE_RESULT_SIZE_4_0 28u

typedef struct wk_wait_options {
    /*
     * sizeof(wk_wait_options), or 0 for the 4.0 layout. Fields past it read as unset. As with wk_options, a
     * larger struct than the library knows is taken only if every field it doesn't know is 0. A non-zero size
     * below WK_WAIT_OPTIONS_SIZE_4_0, above 4096, or not a multiple of 4 is WK_ERR_INVALID_ARGUMENT.
     */
    uint32_t struct_size;
    /*
     * How long to wait for the process to exit after the signal (WK_NO_WAIT: not at all). With
     * force_after_ms and WK_NO_WAIT, it waits force_after_ms + 5000.
     */
    uint32_t wait_ms;
    /*
     * If it is still running this long after the signal, end it (TerminateProcess) through the handle held
     * since before the signal, so never another process given its PID; then wait at least 1000 ms more for
     * it to exit, past wait_ms if need be. Only when the signal was sent or posted. WK_NO_FORCE: never.
     * Not with WK_SIGKILL, and wait_ms can't be less.
     */
    uint32_t force_after_ms;
    uint32_t tree_flags; /* wk_send_tree: WK_TREE_DESCENDANTS_ONLY, WK_TREE_END_BATCH_PROMPT; 0 for wk_send_wait */
} wk_wait_options;

typedef struct wk_process_result {
    /*
     * In: sizeof(wk_process_result), or 0 for the 4.0 layout. Out: the bytes filled, by the rules of
     * wk_result.struct_size, with WK_PROCESS_RESULT_SIZE_4_0 the smallest size.
     */
    uint32_t struct_size;
    uint32_t pid;
    wk_status status; /* as in wk_result */
    uint32_t method_used;
    uint32_t win32_error;
    wk_reason reason;
    uint32_t notes;
    int32_t exited;   /* 1: exited within the wait; 0: still running; -1: not waited for. Without a wait, never 0:
                         a cmd.exe ended by WK_TREE_END_BATCH_PROMPT is 1 if it is seen to exit, or else -1 */
    uint32_t forced;  /* 1: still running at force_after_ms, and ending it was accepted (exited: whether it did) */
    uint32_t skipped; /* wk_send_tree: a cmd.exe with children, not sent Ctrl+C or Ctrl+Break (see
                         wk_open_descendants); waited for, never forced at force_after_ms. With
                         WK_TREE_END_BATCH_PROMPT, ended (forced 1) if left at its batch prompt */
} wk_process_result;

/*
 * wk_send, then the wait. Returns the send's status; result (may be NULL) has it and the wait's outcome.
 * WK_ERR_INVALID_ARGUMENT, with nothing sent, for bad wait options. wait NULL: no wait. cancel may be NULL.
 * wk_send_wait_handle takes a handle the caller holds (not closed), with the rights wk_send_handle needs
 * (PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, even without a wait) and PROCESS_TERMINATE to force, and refuses
 * the handles wk_send_handle refuses. Its result's pid is the handle's, read before the cancel is looked at, so a
 * WK_ERR_CANCELLED result still carries it. Off Windows, as wk_send, and nothing is waited for.
 * With a wait or force_after_ms, the process is opened with PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE (and
 * PROCESS_TERMINATE to force, or without it if that is refused): a process that refuses SYNCHRONIZE gets nothing, with
 * WK_ERR_PERMISSION and win32_error 5, where wk_send would send. A caller with SeDebugPrivilege turned on opens any
 * process; the library never turns it on.
 */
WK_API wk_status WK_CALL wk_send_wait(uint32_t pid, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                                      wk_cancel* cancel, wk_process_result* result);
WK_API wk_status WK_CALL wk_send_wait_handle(void* process, wk_signal sig, const wk_options* opts,
                                             const wk_wait_options* wait, wk_cancel* cancel, wk_process_result* result);

/* wk_check_options' `call`: the send the options are for. Added in 4.0.0-beta.24. */
#define WK_FOR_SEND 0u /* wk_send, wk_send_wait, wk_send_matching, wk_explain, and their _handle forms */
#define WK_FOR_TREE 1u /* wk_send_tree and wk_send_tree_handle */

/*
 * The rule wk_check_options found broken (wk_option_check.problem): a fixed-width integer; the WK_OPTION_* names are
 * its values, which never change. A later version may add values, for new rules. Added in 4.0.0-beta.24.
 */
typedef uint32_t wk_option_problem;
#define WK_OPTION_OK 0u
#define WK_OPTION_SIGNAL 1u            /* not a wk_signal */
#define WK_OPTION_CALL 2u              /* `call` is not WK_FOR_SEND or WK_FOR_TREE */
#define WK_OPTION_STRUCT_SIZE 3u       /* a struct_size refused, or a field this library doesn't know is set */
#define WK_OPTION_METHODS 4u           /* methods is 0 (WK_METHOD_NONE), or has a bit this library doesn't know */
#define WK_OPTION_FLAGS 5u             /* a flag this library doesn't know */
#define WK_OPTION_CLOSE_END_RANGE 6u   /* close_end_ms above WK_CLOSE_END_MS_MAX */
#define WK_OPTION_CLOSE_END_SIGNAL 7u  /* close_end_ms with a signal other than WK_SIGCLOSE */
#define WK_OPTION_TREE_FLAGS 8u        /* a tree_flags bit this library doesn't know */
#define WK_OPTION_FORCE_WITH_KILL 9u   /* force_after_ms with WK_SIGKILL, which ends the process already */
#define WK_OPTION_WAIT_BELOW_FORCE 10u /* wait_ms (not WK_NO_WAIT) less than force_after_ms */
#define WK_OPTION_TREE_ONLY 11u        /* tree_flags for WK_FOR_SEND */
#define WK_OPTION_NOT_FOR_TREE 12u     /* close_end_ms or WK_FLAG_ALLOW_CONSOLE_WIDE for WK_FOR_TREE */

/* sizeof(wk_option_check) in 4.0, the layout struct_size 0 asks for. Added in 4.0.0-beta.24. */
#define WK_OPTION_CHECK_SIZE_4_0 12u

typedef struct wk_option_check {
    /*
     * In: sizeof(wk_option_check), or 0 for the 4.0 layout. Out: the bytes filled, by the rules of
     * wk_result.struct_size, with WK_OPTION_CHECK_SIZE_4_0 the smallest size.
     */
    uint32_t struct_size;
    /*
     * WK_OPTION_OK, or the first rule found broken, in this order: the signal, `call`, opts, wait, then the rules for
     * the call (WK_OPTION_TREE_ONLY, WK_OPTION_NOT_FOR_TREE).
     */
    wk_option_problem problem;
    /*
     * The wait the send would use: wait_ms as given, or with force_after_ms and WK_NO_WAIT, force_after_ms + 5000 (at
     * most WK_MAX_WAIT). WK_NO_WAIT without a wait (and for a NULL `wait`). Set only when problem is WK_OPTION_OK.
     */
    uint32_t wait_ms;
} wk_option_check;

/*
 * Checks a send's options as the send itself checks them, with the same code, and sends nothing: no process is opened,
 * and it works off Windows too. Returns WK_OK, or WK_ERR_INVALID_ARGUMENT when the send would refuse them with nothing
 * sent; `check` (may be NULL) then says which rule (problem) and, on WK_OK, the wait the send would use.
 *
 *   - opts and wait may be NULL, as in the sends. Give wait NULL for wk_send and wk_explain, which take none.
 *   - The rules: close_end_ms only with WK_SIGCLOSE and at most WK_CLOSE_END_MS_MAX; no force_after_ms with WK_SIGKILL;
 *     wait_ms not less than force_after_ms; tree_flags only for a tree; no close_end_ms or WK_FLAG_ALLOW_CONSOLE_WIDE
 *     for a tree; and the struct_size, method and flag rules of each struct.
 *   - The PID or handle, wk_send_matching's match, and the result structs are not checked here; nor are
 *     wk_stop_service's own rules (no signal, methods or close_end_ms).
 *
 * For a package that takes a send's options for wk_explain too: wk_check_options with them first, wait included, so
 * explain refuses what the send would refuse. A bad `check` struct_size (as for wk_result) is WK_ERR_INVALID_ARGUMENT
 * with nothing written. Added in 4.0.0-beta.24.
 */
WK_API wk_status WK_CALL wk_check_options(wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                                          uint32_t call, wk_option_check* check);

typedef struct wk_tree_result {
    /*
     * In: sizeof(wk_tree_result), or 0 for the 4.0 layout. Out: the bytes filled, by the rules of
     * wk_result.struct_size, with WK_TREE_RESULT_SIZE_4_0 the smallest size.
     */
    uint32_t struct_size;
    wk_status status; /* the listing: WK_OK, or why nothing was sent (as wk_open_descendants, or
                         WK_ERR_PROTECTED_MATCH: see WK_FLAG_ALLOW_CRITICAL) */
    uint32_t win32_error;
    uint32_t count;    /* entries in the array the call returns */
    uint32_t unopened; /* descendants found but not openable by this process: not signaled, not ended */
    /*
     * In: the distance in bytes between two entries of the returned array. Set it to sizeof(wk_process_result) to
     * index the array: 0 means WK_PROCESS_RESULT_SIZE_4_0, which a later header's struct may be larger than. The
     * same sizes are refused as for wk_process_result.struct_size, and any above 4096. Out: the distance used.
     * The only input here besides struct_size, and it stays so: the library doesn't check fields it doesn't know
     * in this struct, so an older one would ignore a new input. New inputs go in wk_wait_options.
     */
    uint32_t entry_size;
    /*
     * Out: 1 when the whole call went as asked, else 0. That is: status WK_OK, unopened 0, every entry WK_OK or
     * WK_REQUESTED (a skipped cmd.exe's is WK_OK) or WK_ERR_NO_SUCH_PROCESS (it exited before its turn), none
     * still running after the wait (exited 0), and none that close_end_ms couldn't end (WK_NOTE_PROCESS_NOT_ENDED,
     * not seen to exit: wk_send_matching with WK_SIGCLOSE). The rule of the CLI's --json "ok" and of every package's
     * tree and matching results. Added in 4.0.0-beta.24, as part of the 4.0 layout.
     */
    uint32_t ok;
} wk_tree_result;

/*
 * A process tree, the way the CLI's --tree does it: the descendants deepest first, then the process
 * (unless WK_TREE_DESCENDANTS_ONLY), each sent the signal through a handle held from before any send. For
 * WK_SIGINT and WK_SIGBREAK, a cmd.exe with children is skipped. With a wait, first every process still
 * running at force_after_ms is ended (one deadline for all, counted from the last send; skipped ones never),
 * then all are waited for by the one overall deadline, so one slow process can't hold up the others.
 * The process and each descendant are opened with PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, with or without
 * a wait. A root that refuses SYNCHRONIZE: WK_ERR_PERMISSION (win32_error 5), nothing sent to any process. A
 * descendant that refuses it counts in unopened: it isn't signaled, and its own children aren't looked for.
 *
 * The descendants are listed once, before the first send: one started after that isn't signaled. A forced end looks
 * again, since 4.0.0-beta.22: after WK_SIGKILL, or once force_after_ms has ended a process, the call waits for them
 * to exit (1000 ms at most), looks for children they started since the listing, ends those too, and repeats until a
 * look finds none. That comes before the wait, also when there is no wait, and holds each child by a handle first.
 *   - Each child found has an entry after the listed ones (so after the process itself): method_used is
 *     WK_METHOD_TERMINATE, and after force_after_ms forced is 1. One that can't be opened counts in unopened.
 *   - It ends at most 127 of them, within 5000 ms, their time to exit included. Past that, and after a cancel, each
 *     one it has found and leaves running (at the 127, there may be more) has an entry with WK_ERR_SYSTEM, method_used
 *     0 and win32_error 1460 (ERROR_TIMEOUT), or 1223 (ERROR_CANCELLED). If it can't look, an entry with pid 0,
 *     WK_ERR_SYSTEM and the look's win32_error says that some may be left: 1223 after a cancel that came once a process
 *     had been ended and before the call could look.
 *   - It looks only under what the call ended (with WK_SIGKILL, also under one that exited just before its turn). What
 *     a skipped cmd.exe starts next, or the process WK_TREE_DESCENDANTS_ONLY leaves alone, is their own work going on:
 *     not ended, and not in the results. The same for one that exited by itself before force_after_ms.
 *   - It can't find what a new child started if that child exited by itself before a look found it: nothing then links
 *     the grandchild to the tree. It goes on running, isn't in the results, and they can still all be ok.
 *   - A cancel stops it after force_after_ms, but not for WK_SIGKILL, which goes to all of the tree.
 *
 * A skipped cmd.exe running a batch file still asks "Terminate batch job (Y/N)?" when a child of its exits with
 * STATUS_CONTROL_C_EXIT, which most programs ended by Ctrl+C do, and waits for an answer when its input is a
 * console or an open pipe. With WK_TREE_END_BATCH_PROMPT (opt-in), once all its children have exited, one of
 * them with that code, a skipped cmd.exe is ended (TerminateProcess, exit code STATUS_CONTROL_C_EXIT, so a
 * cmd.exe running it from a batch file asks too, and is ended the same way) and reported with forced 1. This is
 * watched for within the wait, or, without one, for up to 5000 ms after the sends. So for a child ended at
 * force_after_ms, wait_ms must be longer than force_after_ms: with the two equal, the watch is over when it is ended,
 * and its cmd.exe is left asking (WK_NO_WAIT gives force_after_ms + 5000). The time a forced end's look for
 * later children takes doesn't count: if any of the wait was left, the watch goes on for that much longer, and the call
 * may return that much later. The time given to ended processes to exit is no part of the watch. A cmd.exe with a child
 * the walk couldn't open, or one started during it, or a running child when it would be ended, is never ended; nor is
 * one whose children's Ctrl+C exit didn't come from this call's signal. A cmd.exe outside the tree (the target,
 * with WK_TREE_DESCENDANTS_ONLY) that ran an ended one from a batch file asks too, and is left asking. The exit
 * code is the only sign of the question: a batch file whose cmd.exe doesn't wait for an answer (input from NUL
 * or an empty pipe) and has only built-in commands left can be ended before they run. It is opt-in because nothing
 * tells a batch file's cmd.exe from an interactive one, which would otherwise be closed instead of going back to its
 * prompt.
 *
 * Returns the listing's status (result->status). With WK_TREE_DESCENDANTS_ONLY and no descendants at all (none
 * unopened either), WK_ERR_NO_SUCH_PROCESS, and nothing is sent. *entries is set to an array of result->count results
 * the library allocates, entry_size bytes apart (NULL when there are none); free it with wk_free_results. It is
 * allocated before anything is sent: if that fails, WK_ERR_SYSTEM and nothing is sent. opts' close_end_ms and
 * WK_FLAG_ALLOW_CONSOLE_WIDE are not for trees (WK_ERR_INVALID_ARGUMENT). entries and result are required; without
 * entries, result is still filled. WK_ERR_SYSTEM off Windows.
 */
WK_API wk_status WK_CALL wk_send_tree(uint32_t pid, wk_signal sig, const wk_options* opts, const wk_wait_options* wait,
                                      wk_cancel* cancel, wk_process_result** entries, wk_tree_result* result);

/*
 * wk_send_tree for a root given by a handle the caller holds (a Windows HANDLE, not closed; keep it open until the call
 * returns) instead of a PID: the same work, options and results, so everything above goes for it too. For a caller that
 * started the process or was given its handle: while the handle is open the PID can't be reused, so the tree is that
 * process's, also once it has exited. Added in 4.0.0-beta.22.
 *
 * The handle needs PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, and PROCESS_TERMINATE to force, as for
 * wk_send_wait_handle. NULL, a handle that isn't a process's or lacks one of the first two, and a handle to the calling
 * process are WK_ERR_INVALID_ARGUMENT, with nothing sent to any process. The calling process is refused with
 * WK_TREE_DESCENDANTS_ONLY too: INVALID_HANDLE_VALUE, what a failed call may have returned, is also what
 * GetCurrentProcess() returns. wk_send_tree with its PID signals its descendants. A cancel set before the call comes
 * after a NULL handle and INVALID_HANDLE_VALUE, and before the others (see wk_cancel).
 *
 * A root that had exited before the call is no error: the children it left running are found, signaled, waited for and
 * forced as any others, and the root's own entry (without WK_TREE_DESCENDANTS_ONLY) has WK_ERR_NO_SUCH_PROCESS and
 * exited -1, with nothing sent to it. This is how to reach what a wrapper left behind. What a descendant started isn't
 * found if that descendant had exited too: nothing holds it. wk_send_tree does the same by PID, but only a held handle
 * (the caller's own, say) makes sure that the PID still is that process's.
 *
 * A forced end then looks for later children as for any tree: under each descendant it ended. The exited root can't
 * have started more, so what it left was all in the listing.
 */
WK_API wk_status WK_CALL wk_send_tree_handle(void* process, wk_signal sig, const wk_options* opts,
                                             const wk_wait_options* wait, wk_cancel* cancel,
                                             wk_process_result** entries, wk_tree_result* result);

/* Frees an array wk_send_tree, wk_send_tree_handle, wk_send_matching or wk_escalate returned. NULL is ignored. */
WK_API void WK_CALL wk_free_results(wk_process_result* entries);

/*
 * The processes wk_open_matching finds for `match`, each sent `sig` as wk_send_wait_handle sends it, through the handle
 * the search holds: what the command line does for a search. Added in 4.0.0-beta.24.
 *
 * The search's rules are wk_open_matching's: never the caller, its ancestors, PID 0 or 4, nor a critical process
 * without WK_FLAG_ALLOW_CRITICAL in opts (WK_ERR_PROTECTED_MATCH), WK_ERR_ANCESTORS_UNKNOWN, and more than one match
 * without WK_MATCH_ALL is WK_ERR_SEVERAL_MATCHES. Then every match is sent the signal first, in the search's order, and
 * with a wait, as for a tree: every one still running at force_after_ms is ended (one deadline for all, counted from
 * the last send), then all are waited for by the one overall deadline, so one slow process can't hold up the others.
 * wait->tree_flags must be 0; opts as for wk_send.
 *
 * Results, as for wk_send_tree: *entries gets an array of result->count results, entry_size bytes apart, one per match
 * in the search's order (NULL when there are none; free it with wk_free_results), and result->unopened the search's
 * `unopened`. result->status, which the call returns, is the search's:
 *   - WK_OK: each was sent the signal, with its own status, method, exited and forced in its entry. A match that has
 *     exited by its turn is WK_ERR_NO_SUCH_PROCESS there.
 *   - WK_ERR_SEVERAL_MATCHES: nothing sent, but the entries are there, so the caller can say which processes match:
 *     each with its pid, status WK_ERR_SEVERAL_MATCHES, method_used 0 and exited -1.
 *   - WK_ERR_NO_SUCH_PROCESS when nothing matches, or WK_ERR_PERMISSION if none matched that could be opened but
 *     `unopened` isn't 0: no entries, nothing sent.
 *   - WK_ERR_PROTECTED_MATCH, WK_ERR_ANCESTORS_UNKNOWN, WK_ERR_INVALID_ARGUMENT (wk_open_matching's and wk_send_wait's
 *     argument rules), WK_ERR_CANCELLED (the cancel was set before the first send), WK_ERR_SYSTEM (the search failed,
 *     the array couldn't be allocated, or off Windows): no entries, nothing sent.
 * The array is allocated before anything is sent. A cancel set once the sends have begun doesn't stop them: every match
 * gets the signal, and the cancel ends the wait (as wk_send_tree). entries and result are required.
 */
WK_API wk_status WK_CALL wk_send_matching(const wk_match* match, wk_signal sig, const wk_options* opts,
                                          const wk_wait_options* wait, wk_cancel* cancel, wk_process_result** entries,
                                          wk_tree_result* result);

/* One step of wk_escalate: a signal, then how long the processes have to exit before the next step. It never grows.
   Added in 4.0.0-beta.26. */
typedef struct wk_step {
    wk_signal sig;
    uint32_t wait_ms; /* 0 to WK_MAX_WAIT; not WK_NO_WAIT */
} wk_step;

/* The most steps wk_escalate takes. Added in 4.0.0-beta.26. */
#define WK_MAX_STEPS 16u

/*
 * Several signals in turn to the same held processes, each with a wait: "Ctrl+C, 2 s, Ctrl+Break, 3 s, then end it",
 * what the command line's --escalate does. Added in 4.0.0-beta.26.
 *
 * `handles`: `count` (at least 1) process handles, such as wk_open_process, wk_open_matching or your own give. They are
 * not closed. They need the rights wk_send_wait_handle's does. With `call` WK_FOR_SEND, those processes; with
 * WK_FOR_TREE, the tree of each, listed once before the first step as wk_send_tree lists it, and `tree_flags` as in
 * wk_wait_options (0 for WK_FOR_SEND). A process given twice, or in two of the trees, counts once.
 *
 * Each of the `step_count` steps (1 to WK_MAX_STEPS):
 *   - Its signal goes to every process that is still running, as wk_send_handle sends it with `opts`. A signal can be
 * in several steps: many programs stop at once on a second Ctrl+C.
 *   - Then one wait for all of them, up to wait_ms from the step's last send. It ends early once all have exited, and
 *     then no later step is run.
 *   - A send that fails (WK_ERR_NOT_ATTACHED, say) is in that step's result, and the next step still goes to that
 *     process. A step whose sends all failed doesn't wait. One that skips a cmd.exe (below) waits for it, unless a send
 *     to a process under it failed: then the step doesn't wait, or go on waiting, for that cmd.exe alone.
 *   - A send whose outcome isn't known (WK_ERR_SYSTEM with method_used set) counts as one that reached the process.
 *   - In a tree, a cmd.exe with children is skipped by the WK_SIGINT and WK_SIGBREAK steps, all of them, and waited for
 *     (see wk_send_tree; with WK_TREE_END_BATCH_PROMPT, each step's wait watches for its batch prompt). Any other step
 *     goes to it too: so a WK_SIGKILL step ends one that is left at the prompt.
 *
 * WK_SIGKILL can only be the last step, and needs WK_FLAG_ALLOW_TERMINATE and, in a list of methods,
 * WK_METHOD_TERMINATE: without them the call is refused before the first signal. In a tree it also ends the children
 * started since the listing, as in wk_send_tree. opts' close_end_ms must be 0.
 *
 * Results: *entries gets an array of result->count rows, one per process, of `step_count` results each, so step s of
 * process i is at (i * step_count + s) * entry_size bytes. Free it with wk_free_results. The order is the handles', or
 * for trees each one's as wk_send_tree gives it. Of each result:
 *   - struct_size 0: the step wasn't run for that process, as it had exited (or, for a child started later, wasn't
 *     there yet), or a cancel came first. All of the result is 0 then.
 *   - Otherwise it is the step's send, as in wk_send_tree, with exited 1 if the process exited before the next step,
 *     else 0, also when the send failed. WK_ERR_NO_SUCH_PROCESS, with exited -1, is only for one that had exited before
 *     the first step. forced is 1 where a WK_SIGKILL step ended it.
 *   - So the last result that was run is the process's outcome: exited 1 there says which step's signal, or its wait,
 *     it exited after.
 * result is filled as by wk_send_tree, but for ok: 1 when every process has exited and none is unopened, whatever
 * became of the single sends. The array is allocated before anything is sent.
 *
 * A cancel ends the wait that is running, and no later step is run; a step that has begun goes to every process. Set
 * before the first send, it is WK_ERR_CANCELLED.
 *
 * Returns result->status: WK_OK once the first step was run; WK_ERR_NO_SUCH_PROCESS for trees with
 * WK_TREE_DESCENDANTS_ONLY and no descendants; WK_ERR_INVALID_ARGUMENT, with nothing sent, for the rules above, the
 * ones wk_check_options tells for a step's signal, and a handle that is NULL, INVALID_HANDLE_VALUE, not a process's,
 * without the rights, or the calling process's; WK_ERR_SYSTEM if the processes can't be listed, and off Windows.
 */
WK_API wk_status WK_CALL wk_escalate(void* const* handles, uint32_t count, const wk_step* steps, uint32_t step_count,
                                     const wk_options* opts, uint32_t call, uint32_t tree_flags, wk_cancel* cancel,
                                     wk_process_result** entries, wk_tree_result* result);

/*
 * Stops a Windows service through the Service Control Manager, as `sc stop` does: SERVICE_CONTROL_STOP to the
 * service `name` (its service name, as `sc query` shows, not its display name). The service decides how to stop,
 * so the status is WK_REQUESTED, and result->pid is its process. Stopping usually needs administrator rights.
 *
 * wait (may be NULL): wait_ms waits for the service to reach the stopped state (exited 1), polling the SCM, since a
 * service that shares its process (svchost) stops without the process exiting. force_after_ms ends the service's
 * process (TerminateProcess, with WK_FLAG_CTRL_C_EXIT_CODE's exit code if set) if the service hasn't stopped by
 * then, through a handle held from before the stop; only for a service with a process of its own: for one that shares
 * its process, a driver, or one with no process, it is WK_ERR_INVALID_ARGUMENT, and nothing is sent. Nor for one
 * starting or stopping (when read, or by the time its process is held), whose process ID Windows doesn't vouch for
 * then: WK_ERR_METHOD_UNAVAILABLE (ERROR_SERVICE_CANNOT_ACCEPT_CTRL), nothing sent; leave force_after out, or end its
 * process by its PID yourself. A service that stops or restarts between its status read and the open of its process is
 * WK_ERR_NO_SUCH_PROCESS, also with nothing sent. tree_flags must be 0. cancel ends the wait. If the service's status
 * can't be read during the wait (the service deleted, say), the wait ends there with WK_ERR_SYSTEM, though the stop
 * was asked for: exited -1, win32_error says why, and nothing is forced from then on (forced is 1 if its process was
 * ended before that read failed). The handle for force_after_ms has PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE
 * (and PROCESS_TERMINATE, or the force fails): a process that refuses SYNCHRONIZE is WK_ERR_PERMISSION (win32_error
 * 5), and the stop isn't asked for.
 *
 * A service that doesn't answer: Windows gives its control handler 30 seconds to return, or what the machine's
 * ServicesPipeTimeout setting says, and the call can't return before. Seen on Windows Server 2022 and 2025: it takes
 * twice as long for a service that is alone in its process, which Windows then ends by itself, and longer still while
 * that process is busy with another control. A hanging service in another process doesn't hold it up. Such a stop
 * was asked for, but whether the service acts on it isn't known. Since 4.0.0-beta.22 it is WK_REQUESTED as any other,
 * with win32_error ERROR_SERVICE_REQUEST_TIMEOUT (1053), and the wait follows; before, it was WK_ERR_SYSTEM, with no
 * wait. The same goes for a service whose process ends while it handles the stop: win32_error ERROR_BROKEN_PIPE (109).
 * So:
 *   - After either, force_after_ms ends the process only if the service itself reports by then that it is stopping
 *     (SERVICE_STOP_PENDING), in the process the stop was for. Otherwise nothing is ended, since the stop may never
 *     have reached the service: a service that hangs without reporting that it stops is left running. The result says
 *     so: forced 0 and exited 0 with win32_error still 1053 or 109 (without a cancel). If ending it was tried and
 *     failed, win32_error is that error instead. To end such a service all the same, end result->pid yourself.
 *   - wait_ms and force_after_ms count from when Windows has taken the stop or given up on it, and the call can take
 *     that much longer than they say. Without a wait too.
 *   - A cancel doesn't end that time. One set during it ends the wait as soon as it starts, and nothing is forced.
 *   - Reading the service's status, before the stop and during the wait, is held up in the same way while another
 *     program's stop of it is unanswered.
 *
 * opts (may be NULL): methods must be WK_METHOD_DEFAULT and close_end_ms 0; of the flags, only WK_FLAG_DEBUG_TRACE
 * and WK_FLAG_CTRL_C_EXIT_CODE are taken. Anything else is WK_ERR_INVALID_ARGUMENT.
 *
 * Errors: WK_ERR_NO_SUCH_PROCESS for a service that doesn't exist (win32_error ERROR_SERVICE_DOES_NOT_EXIST) or
 * isn't running (ERROR_SERVICE_NOT_ACTIVE); WK_ERR_PERMISSION without the right to stop it;
 * WK_ERR_PROTECTED_MATCH with force_after_ms for one whose process is a critical system process (nothing sent; see
 * WK_FLAG_ALLOW_CRITICAL, which isn't taken here);
 * WK_ERR_METHOD_UNAVAILABLE for one that can't take a stop now (ERROR_DEPENDENT_SERVICES_RUNNING,
 * ERROR_INVALID_SERVICE_CONTROL, ERROR_SERVICE_CANNOT_ACCEPT_CTRL). A service already stopping is WK_REQUESTED.
 * WK_ERR_SYSTEM off Windows. Added in 4.0.0-beta.15.
 */
WK_API wk_status WK_CALL wk_stop_service(const wchar_t* name, const wk_options* opts, const wk_wait_options* wait,
                                         wk_cancel* cancel, wk_process_result* result);

#ifdef __cplusplus
}
#endif

#endif /* WINDOWS_KILL_H */
