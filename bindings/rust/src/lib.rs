//! Send Ctrl+C, Ctrl+Break, a console close or a window close to a Windows process, or to a whole process
//! tree, then wait for it to exit, and end it if it hasn't.
//!
//! ```no_run
//! use std::time::Duration;
//! use windows_kill::{kill, Options, Signal};
//!
//! // Ctrl+C; if it's still running 5 s later, end it.
//! let outcome = kill(4320, Signal::Int, &Options::new().force_after(Duration::from_secs(5)))?;
//! println!("exited: {:?}, forced: {}", outcome.exited, outcome.forced);
//! # Ok::<(), windows_kill::Error>(())
//! ```
//!
//! The work is done by the windows-kill C library, compiled into this crate. Some delivery methods run a
//! small helper program; the crate carries the helpers, writes them to
//! `%LOCALAPPDATA%\windows-kill\<version>-<arch>-<hash>\` on first use, and points the library there.
//! [`set_helper_dir`] picks another folder. Off Windows the functions build and run, but nothing is sent: every call fails.

use std::ffi::CStr;
use std::fmt;
use std::os::raw::c_void;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;
use std::ptr;
use std::sync::{Arc, Mutex, OnceLock, PoisonError};
use std::time::Duration;

mod sys;

include!(concat!(env!("OUT_DIR"), "/helpers.rs"));

/// The signals windows-kill sends.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum Signal {
    /// Ctrl+C (`CTRL_C_EVENT`).
    Int,
    /// Ctrl+Break (`CTRL_BREAK_EVENT`).
    Break,
    /// The console close event, as when the target's console window is closed; to the target only.
    Close,
    /// The shutdown event (`CTRL_SHUTDOWN_EVENT`), as when Windows shuts down or a Windows container stops;
    /// to the target only. .NET apps on the Generic Host stop gracefully on it. A program without a handler
    /// for it is ended. Added in 4.0.0-beta.14.
    Shutdown,
    /// Asks the program to close: `WM_CLOSE` to its windows, or the close event for a console program
    /// without one. It may refuse: the outcome is then [`KillResult::requested`].
    Term,
    /// Ends the process at once (`TerminateProcess`), with no cleanup. Its children keep running.
    Kill,
}

impl Signal {
    fn raw(self) -> sys::wk_signal {
        match self {
            Signal::Int => sys::WK_SIGINT,
            Signal::Break => sys::WK_SIGBREAK,
            Signal::Close => sys::WK_SIGCLOSE,
            Signal::Shutdown => sys::WK_SIGSHUTDOWN,
            Signal::Term => sys::WK_SIGTERM,
            Signal::Kill => sys::WK_SIGKILL,
        }
    }

    fn from_raw(raw: sys::wk_signal) -> Option<Signal> {
        [
            Signal::Int,
            Signal::Break,
            Signal::Close,
            Signal::Shutdown,
            Signal::Term,
            Signal::Kill,
        ]
        .into_iter()
        .find(|s| s.raw() == raw)
    }
}

/// A way of delivering a signal. The default list is right for nearly everyone.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum Method {
    /// A helper process attaches to the target's console and sends the event there.
    Helper,
    /// The target's own Ctrl handler routine, started in it as a thread.
    Kernel32,
    /// `WM_CLOSE` to the target's windows ([`Signal::Term`]).
    Window,
    /// `TerminateProcess` ([`Signal::Kill`]).
    Terminate,
    /// The stop asked of the Service Control Manager. Only for results: [`stop_service`]'s has it once the stop was
    /// asked for, an [`Error::result`] too. In [`Options::methods`] the library refuses it, with
    /// [`ErrorKind::InvalidArgument`]. Added in 4.0.0-beta.22.
    Service,
}

impl Method {
    fn bit(self) -> u32 {
        match self {
            Method::Helper => sys::WK_METHOD_HELPER_ATTACH,
            Method::Kernel32 => sys::WK_METHOD_KERNEL32_LOOKUP,
            Method::Window => sys::WK_METHOD_WINDOW_CLOSE,
            Method::Terminate => sys::WK_METHOD_TERMINATE,
            Method::Service => sys::WK_METHOD_SERVICE_CONTROL,
        }
    }

    fn from_bit(bit: u32) -> Option<Method> {
        match bit {
            sys::WK_METHOD_HELPER_ATTACH => Some(Method::Helper),
            sys::WK_METHOD_KERNEL32_LOOKUP => Some(Method::Kernel32),
            sys::WK_METHOD_WINDOW_CLOSE => Some(Method::Window),
            sys::WK_METHOD_TERMINATE => Some(Method::Terminate),
            sys::WK_METHOD_SERVICE_CONTROL => Some(Method::Service),
            _ => None,
        }
    }
}

/// How to send, and what to do after. `Options::new()` sends with the default methods and doesn't wait.
#[derive(Clone, Debug, Default)]
pub struct Options {
    wait: Option<Duration>,
    force_after: Option<Duration>,
    allow_console_wide: bool,
    allow_end_session: bool,
    allow_thread_quit: bool,
    allow_critical: bool,
    break_if_ctrl_c_ignored: bool,
    ctrl_c_exit_code: bool,
    close_ends_process: Option<Duration>,
    methods: Option<Vec<Method>>,
    trace: bool,
    descendants_only: bool,
    end_batch_prompt: bool,
    cancel: Option<Cancel>,
}

impl Options {
    pub fn new() -> Self {
        Self::default()
    }

    /// Wait up to this long for the process to exit; [`KillResult::exited`] tells whether it did. Waits are
    /// on a handle held from before the signal, so a process given the same PID meanwhile is never mistaken
    /// for it.
    pub fn wait(mut self, wait: Duration) -> Self {
        self.wait = Some(wait);
        self
    }

    /// If the process is still running this long after the signal, try to end it (`TerminateProcess`)
    /// through the handle held since before the signal, then (if that worked) wait at least 1 s more for it
    /// to exit. `forced` tells whether ending it was accepted; `exited` whether it then exited. Only once the
    /// signal was delivered. The wait defaults to this + 5 s and can't be less. Trees: counted from the end
    /// of the last send attempt; a skipped `cmd.exe` is never forced. Not with [`Signal::Kill`].
    pub fn force_after(mut self, after: Duration) -> Self {
        self.force_after = Some(after);
        self
    }

    /// When the target can only be reached through its console, signal every process on that console, as
    /// Ctrl+C typed in it would. This process is never signaled. Not for trees.
    pub fn allow_console_wide(mut self, allow: bool) -> Self {
        self.allow_console_wide = allow;
        self
    }

    /// [`Signal::Term`] to an app with no visible window (a tray app): ask it to close the way an installer
    /// does, with the end-session messages to its hidden windows. Without it, such an app gives
    /// [`Reason::FlagRequired`].
    pub fn allow_end_session(mut self, allow: bool) -> Self {
        self.allow_end_session = allow;
        self
    }

    /// [`Signal::Term`] to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads,
    /// so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a
    /// program gives [`Reason::NoWindow`]. Added in 4.0.0-beta.15.
    pub fn allow_thread_quit(mut self, allow: bool) -> Self {
        self.allow_thread_quit = allow;
        self
    }

    /// Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any
    /// signal to one, or to one whose criticality can't be read, is refused with [`ErrorKind::ProtectedMatch`], and so
    /// is a whole tree or search with one in it: nothing is sent. Added in 4.0.0-beta.27.
    pub fn allow_critical(mut self, allow: bool) -> Self {
        self.allow_critical = allow;
        self
    }

    /// [`Signal::Int`] only: if the process ignores Ctrl+C, send [`Signal::Break`] instead, in the same call;
    /// [`KillResult::sent_break`] says so. A process without a Ctrl+Break handler is ended at once, with no
    /// cleanup, which is why it's opt-in.
    pub fn break_if_ctrl_c_ignored(mut self, allow: bool) -> Self {
        self.break_if_ctrl_c_ignored = allow;
        self
    }

    /// [`Signal::Kill`] and [`Options::force_after`] end the process with exit code 0xC000013A
    /// (`STATUS_CONTROL_C_EXIT`, as Ctrl+C does) instead of 1, so its parent sees it as interrupted.
    /// Added in 4.0.0-beta.14.
    pub fn ctrl_c_exit_code(mut self, on: bool) -> Self {
        self.ctrl_c_exit_code = on;
        self
    }

    /// [`Signal::Close`] only: wait up to this long (at most an hour) for the close handler to return, then
    /// end the process if it's still running, as Windows does on a real console close. A positive time under
    /// 1 ms is 1 ms. A zero time, another signal, or a tree is [`ErrorKind::InvalidArgument`], and nothing is
    /// sent.
    pub fn close_ends_process(mut self, within: Duration) -> Self {
        self.close_ends_process = Some(within);
        self
    }

    /// The delivery methods to try, in the library's order.
    pub fn methods(mut self, methods: &[Method]) -> Self {
        self.methods = Some(methods.to_vec());
        self
    }

    /// Write each delivery attempt to stderr, or to the function given to [`set_trace`].
    pub fn trace(mut self, trace: bool) -> Self {
        self.trace = trace;
        self
    }

    /// Trees only: signal the descendants, not the process itself. With none, the tree fails with
    /// [`ErrorKind::NoSuchProcess`], as for a missing process.
    pub fn descendants_only(mut self, only: bool) -> Self {
        self.descendants_only = only;
        self
    }

    /// Trees only. A skipped `cmd.exe` asks "Terminate batch job (Y/N)?" when a child of it ends by Ctrl+C,
    /// and waits. `true` ends it then (watched for within the wait, or for 5 s without one). Not for an
    /// interactive `cmd.exe`, which it would close. Added in 4.0.0-beta.14.
    pub fn end_batch_prompt(mut self, end: bool) -> Self {
        self.end_batch_prompt = end;
        self
    }

    /// Lets another thread end the wait early with [`Cancel::cancel`]; nothing is forced after it.
    /// Cancelled before the signal is sent, the call sends nothing: [`ErrorKind::Cancelled`].
    pub fn cancel(mut self, cancel: &Cancel) -> Self {
        self.cancel = Some(cancel.clone());
        self
    }

    fn raw(&self, signal: Signal) -> Result<(sys::wk_options, sys::wk_wait_options), Error> {
        let mut flags = 0;
        if self.trace {
            flags |= sys::WK_FLAG_DEBUG_TRACE;
        }
        if self.allow_console_wide {
            flags |= sys::WK_FLAG_ALLOW_CONSOLE_WIDE;
        }
        if self.allow_end_session {
            flags |= sys::WK_FLAG_ALLOW_END_SESSION;
        }
        if self.allow_thread_quit {
            flags |= sys::WK_FLAG_ALLOW_THREAD_QUIT;
        }
        if self.allow_critical {
            flags |= sys::WK_FLAG_ALLOW_CRITICAL;
        }
        if self.break_if_ctrl_c_ignored {
            flags |= sys::WK_FLAG_BREAK_IF_CTRL_C_IGNORED;
        }
        if self.ctrl_c_exit_code {
            flags |= sys::WK_FLAG_CTRL_C_EXIT_CODE;
        }
        if signal == Signal::Kill {
            flags |= sys::WK_FLAG_ALLOW_TERMINATE; // naming Signal::Kill is the opt-in the flag stands for
        }
        let methods = match &self.methods {
            Some(list) => list.iter().fold(0, |bits, m| bits | m.bit()),
            None => sys::WK_METHOD_DEFAULT,
        };
        let close_end_ms = match self.close_ends_process {
            Some(d) if d.is_zero() => return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0)), // 0 is off in C
            Some(d) => ms(d, sys::WK_CLOSE_END_MS_MAX)?,
            None => 0,
        };
        let opts = sys::wk_options {
            struct_size: std::mem::size_of::<sys::wk_options>() as u32,
            methods,
            flags,
            close_end_ms,
        };
        let wait = sys::wk_wait_options {
            struct_size: std::mem::size_of::<sys::wk_wait_options>() as u32,
            wait_ms: self.wait.map_or(Ok(sys::WK_NO_WAIT), |d| ms(d, sys::WK_MAX_WAIT))?,
            force_after_ms: self
                .force_after
                .map_or(Ok(sys::WK_NO_FORCE), |d| ms(d, sys::WK_MAX_WAIT))?,
            tree_flags: if self.descendants_only {
                sys::WK_TREE_DESCENDANTS_ONLY
            } else {
                0
            } | if self.end_batch_prompt {
                sys::WK_TREE_END_BATCH_PROMPT
            } else {
                0
            },
        };
        Ok((opts, wait))
    }

    fn raw_cancel(&self) -> *mut sys::wk_cancel {
        self.cancel.as_ref().map_or(ptr::null_mut(), |c| c.0.raw)
    }
}

/// Whole milliseconds, rounded up as the other packages do, so a positive time is never 0.
fn ms(d: Duration, max: u32) -> Result<u32, Error> {
    u32::try_from(d.as_millis() + u128::from(d.subsec_nanos() % 1_000_000 != 0))
        .ok()
        .filter(|&v| v <= max)
        .ok_or_else(|| Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0))
}

/// Ends a call's wait from another thread. Clone it to hand it over; all clones are the same cancel.
#[derive(Clone)]
pub struct Cancel(Arc<CancelHandle>);

struct CancelHandle {
    raw: *mut sys::wk_cancel,
}

// The library's wk_cancel is made to be set from any thread while another waits on it.
unsafe impl Send for CancelHandle {}
unsafe impl Sync for CancelHandle {}

impl Drop for CancelHandle {
    fn drop(&mut self) {
        unsafe { sys::wk_cancel_free(self.raw) }
    }
}

impl Cancel {
    pub fn new() -> std::io::Result<Self> {
        let raw = unsafe { sys::wk_cancel_create() };
        if raw.is_null() {
            return Err(std::io::Error::last_os_error());
        }
        Ok(Cancel(Arc::new(CancelHandle { raw })))
    }

    /// Ends the wait of every call given this cancel, at once. Nothing is forced after it; a forced end
    /// already under way finishes first. A signal already sent can't be taken back; a call that hasn't sent its
    /// signal yet sends nothing, and is [`ErrorKind::Cancelled`].
    pub fn cancel(&self) {
        unsafe { sys::wk_cancel_set(self.0.raw) }
    }
}

impl fmt::Debug for Cancel {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("Cancel")
    }
}

/// What happened to a process the signal reached.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub struct KillResult {
    pub pid: u32,
    /// How it was delivered; `None` when a tree's process was skipped.
    pub method: Option<Method>,
    /// The request was posted ([`Signal::Term`]), but the program may still refuse it.
    pub requested: bool,
    /// With a wait: whether it exited within it. `None` without a wait.
    pub exited: Option<bool>,
    /// With `force_after`: it was still running then, and ending it was accepted; `exited` tells whether it did.
    pub forced: bool,
    /// Another process joined the target's console during the send and may have received the signal too.
    pub others_may_have_received: bool,
    /// [`Signal::Close`] with `close_ends_process`: it was still running after its handler and couldn't be
    /// ended.
    pub process_not_ended: bool,
    /// [`Signal::Int`] sent, but the process ignores Ctrl+C (started in a new process group, or it turned
    /// Ctrl+C off), so nothing happens: [`Signal::Break`] reaches it. False when that couldn't be read.
    pub ctrl_c_ignored: bool,
    /// [`Options::break_if_ctrl_c_ignored`]: the process ignores Ctrl+C, so [`Signal::Break`] was sent instead.
    pub sent_break: bool,
    /// A console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows ended it
    /// at once (exit code 0xC000013A), with no chance to save. [`Signal::Term`] asks it to close. Added in
    /// 4.0.0-beta.16.
    pub gui_program: bool,
}

/// Why a call failed.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum ErrorKind {
    /// A bad PID, signal or option (nothing was sent).
    InvalidArgument,
    NoSuchProcess,
    Permission,
    /// The target has no console the console methods can reach.
    NotAttached,
    /// Every enabled method failed before delivering; [`Error::reason`] says why. Off Windows, [`kill`] and [`exists`]
    /// fail so, with [`Reason::NotSupported`].
    MethodUnavailable,
    /// An unexpected Windows error ([`Error::win32_error`]), or a status this version doesn't know. Off Windows,
    /// [`kill_tree`] and [`stop_service`] fail so. The signal may have been sent: see [`Error`].
    System,
    /// The call's [`Cancel`] was cancelled before anything was sent. Added in 4.0.0-beta.20.
    Cancelled,
    /// [`find`]: a process that matches is this process, one that started it, or PID 0 or 4; or a search, a send or
    /// a tree has a critical system process in it ([`Options::allow_critical`]; since 4.0.0-beta.27). Nothing was found
    /// or sent. Added in 4.0.0-beta.24.
    ProtectedMatch,
    /// [`find`]: who started this process can't be told (Git Bash), so a match could be one of them; nothing was found
    /// or sent ([`Match::allow_unknown_ancestors`]). Added in 4.0.0-beta.24.
    AncestorsUnknown,
    /// [`kill_matching`]: several processes match and [`Match::all`] isn't set; nothing was sent. Added in
    /// 4.0.0-beta.24.
    SeveralMatches,
}

/// Why no method could deliver the signal.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum Reason {
    NotSupported,
    /// An opt-in is missing ([`Options::allow_console_wide`]).
    FlagRequired,
    /// A helper program is missing or can't start.
    HelperMissing,
    SharedConsole,
    NoWindow,
    HelperMismatch,
    /// Other processes share the target's console ([`Options::allow_console_wide`] would signal them all).
    OthersOnConsole,
    RoutineMismatch,
    /// [`Signal::Term`] found no window, and the target runs in another session (sent from a service, SSH or a
    /// scheduled task in session 0), whose windows can't be reached from this one. Added in 4.0.0-beta.23; before,
    /// [`Reason::NoWindow`].
    OtherSession,
    Other(i32),
}

impl Reason {
    fn from_raw(raw: sys::wk_reason) -> Option<Reason> {
        match raw {
            0 => None,
            1 => Some(Reason::NotSupported),
            2 => Some(Reason::FlagRequired),
            3 => Some(Reason::HelperMissing),
            4 => Some(Reason::SharedConsole),
            5 => Some(Reason::NoWindow),
            6 => Some(Reason::HelperMismatch),
            7 => Some(Reason::OthersOnConsole),
            8 => Some(Reason::RoutineMismatch),
            9 => Some(Reason::OtherSession),
            other => Some(Reason::Other(other)),
        }
    }
}

/// A signal that wasn't sent, or a tree that couldn't be listed. With [`ErrorKind::System`] the signal may have been
/// sent all the same: the result's `method` is then the method whose outcome is unknown (its helper timed out, say),
/// and sending again could signal the process twice. With `method: None`, nothing was sent.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    pub kind: ErrorKind,
    pub pid: u32,
    pub reason: Option<Reason>,
    /// The Windows error behind it, 0 if none.
    pub win32_error: u32,
    /// What else is known about the process: for a stopped service whose status then couldn't be read, `forced`
    /// tells whether its process was ended; `ctrl_c_ignored` is set for a [`Signal::Int`] that failed too. `None` for
    /// a tree that couldn't be listed, for [`exists`], and for a call refused before it reached the library. Added in
    /// 4.0.0-beta.21.
    pub result: Option<KillResult>,
    status: sys::wk_status,
}

impl Error {
    fn new(status: sys::wk_status, pid: u32, reason: sys::wk_reason, win32_error: u32) -> Self {
        let kind = match status {
            sys::WK_ERR_INVALID_ARGUMENT => ErrorKind::InvalidArgument,
            sys::WK_ERR_NO_SUCH_PROCESS => ErrorKind::NoSuchProcess,
            sys::WK_ERR_PERMISSION => ErrorKind::Permission,
            sys::WK_ERR_NOT_ATTACHED => ErrorKind::NotAttached,
            sys::WK_ERR_METHOD_UNAVAILABLE => ErrorKind::MethodUnavailable,
            sys::WK_ERR_CANCELLED => ErrorKind::Cancelled,
            sys::WK_ERR_PROTECTED_MATCH => ErrorKind::ProtectedMatch,
            sys::WK_ERR_ANCESTORS_UNKNOWN => ErrorKind::AncestorsUnknown,
            sys::WK_ERR_SEVERAL_MATCHES => ErrorKind::SeveralMatches,
            _ => ErrorKind::System,
        };
        let reason = Reason::from_raw(reason);
        Error {
            kind,
            pid,
            reason,
            win32_error,
            result: None,
            status,
        }
    }
}

fn text(s: *const std::os::raw::c_char) -> String {
    if s.is_null() {
        return String::new();
    }
    unsafe { CStr::from_ptr(s) }.to_string_lossy().into_owned()
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "windows-kill: {}",
            text(unsafe { sys::wk_status_string(self.status) })
        )?;
        if self.pid != 0 {
            write!(f, " (pid {})", self.pid)?;
        }
        if let Some(reason) = self.reason {
            let raw = match reason {
                Reason::NotSupported => 1,
                Reason::FlagRequired => 2,
                Reason::HelperMissing => 3,
                Reason::SharedConsole => 4,
                Reason::NoWindow => 5,
                Reason::HelperMismatch => 6,
                Reason::OthersOnConsole => 7,
                Reason::RoutineMismatch => 8,
                Reason::OtherSession => 9,
                Reason::Other(n) => n,
            };
            write!(f, ": {}", text(unsafe { sys::wk_reason_string(raw) }))?;
        }
        if self.win32_error != 0 {
            write!(f, " (Windows error {})", self.win32_error)?;
        }
        Ok(())
    }
}

impl std::error::Error for Error {}

fn outcome(r: &sys::wk_process_result) -> Result<KillResult, Error> {
    let result = KillResult {
        pid: r.pid,
        method: Method::from_bit(r.method_used),
        requested: r.status == sys::WK_REQUESTED,
        exited: if r.exited < 0 { None } else { Some(r.exited == 1) },
        forced: r.forced != 0,
        others_may_have_received: r.notes & sys::WK_NOTE_OTHERS_MAY_HAVE_RECEIVED != 0,
        process_not_ended: r.notes & sys::WK_NOTE_PROCESS_NOT_ENDED != 0,
        ctrl_c_ignored: r.notes & sys::WK_NOTE_CTRL_C_IGNORED != 0,
        sent_break: r.notes & sys::WK_NOTE_SENT_BREAK != 0,
        gui_program: r.notes & sys::WK_NOTE_GUI_PROGRAM != 0,
    };
    if r.status != sys::WK_OK && r.status != sys::WK_REQUESTED {
        return Err(Error {
            result: Some(result),
            ..Error::new(r.status, r.pid, r.reason, r.win32_error)
        });
    }
    Ok(result)
}

/// Sends `signal` to process `pid`, then (with [`Options::wait`] or [`Options::force_after`]) waits for it.
/// `Err` when no method reported the signal sent; with [`ErrorKind::System`] from the helper method, it may
/// have arrived all the same (the helper ended before it could say; see [`Error`]). A process still running after the wait
/// is `Ok` with `exited: Some(false)`.
pub fn kill(pid: u32, signal: Signal, options: &Options) -> Result<KillResult, Error> {
    let (opts, wait) = options.raw(signal).map_err(|e| Error { pid, ..e })?;
    if options.descendants_only || options.end_batch_prompt {
        return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, pid, 0, 0));
    }
    ensure_helpers();
    let mut r = sys::wk_process_result {
        struct_size: std::mem::size_of::<sys::wk_process_result>() as u32,
        ..Default::default()
    };
    unsafe { sys::wk_send_wait(pid, signal.raw(), &opts, &wait, options.raw_cancel(), &mut r) };
    r.pid = pid;
    outcome(&r)
}

/// Whether process `pid` exists, as POSIX `kill(pid, 0)` tells; nothing is sent. `Ok(true)` also for a process
/// this account may not open (another user's, or an elevated one). `Err` for a PID with either of its two low
/// bits set, a failed open, and off Windows. The answer can be out of date at once: the process may exit.
pub fn exists(pid: u32) -> Result<bool, Error> {
    let mut r = sys::wk_result {
        struct_size: std::mem::size_of::<sys::wk_result>() as u32,
        ..Default::default()
    };
    match unsafe { sys::wk_process_exists(pid, &mut r) } {
        sys::WK_OK | sys::WK_ERR_PERMISSION => Ok(true),
        sys::WK_ERR_NO_SUCH_PROCESS => Ok(false),
        status => Err(Error::new(status, pid, r.reason, r.win32_error)),
    }
}

/// What [`explain`] says of one method.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum Check {
    /// Not enabled for this send, or the process couldn't be opened.
    NotTried,
    /// Nothing seen would stop it.
    Passed,
    /// The same, but only the attempt tells whether it works.
    Unsure,
    /// It would not send: `reason` or `win32_error` says why.
    Refused,
}

/// One method's check in an [`Explanation`].
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub struct MethodCheck {
    pub check: Check,
    /// [`Check::Refused`]: why, unless `win32_error` says it.
    pub reason: Option<Reason>,
    /// [`Check::Refused`]: the Windows error, such as 5 (access denied); 0 if none.
    pub win32_error: u32,
}

impl MethodCheck {
    fn from_raw(c: &sys::wk_method_check) -> Self {
        let check = match c.check {
            sys::WK_CHECK_NOT_TRIED => Check::NotTried,
            sys::WK_CHECK_PASSED => Check::Passed,
            sys::WK_CHECK_UNSURE => Check::Unsure,
            _ => Check::Refused,
        };
        MethodCheck {
            check,
            reason: Reason::from_raw(c.reason),
            win32_error: c.win32_error,
        }
    }
}

/// What [`kill`] would do with the same arguments, as the library's `wk_explain` tells; nothing was sent. No promise:
/// the process can change before a send. Added in 4.0.0-beta.22.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub struct Explanation {
    /// What the send would give: `Ok` with the method that would go first (and `requested`, `ctrl_c_ignored`,
    /// `sent_break`, `gui_program` as it would set them), or the [`Error`] it is known to give. `Ok` means only that
    /// nothing seen would stop it: look at that method's check, which is [`Check::Unsure`] when only the attempt can
    /// tell.
    pub outcome: Result<KillResult, Error>,
    /// What the process runs: `IMAGE_FILE_MACHINE_AMD64` (0x8664), `_I386` (0x14C), `_ARM64` (0xAA64), ...; 0: unknown.
    pub machine: u32,
    /// 2: a GUI program; 3: a console program; 0: unknown.
    pub subsystem: u32,
    /// Whether the process ignores Ctrl+C, whatever the signal; `None`: unknown.
    pub ignores_ctrl_c: Option<bool>,
    /// `None`: not checked (always so in this version).
    pub others_on_console: Option<bool>,
    /// The methods' checks, in the order they would be tried.
    pub kernel32: MethodCheck,
    pub helper: MethodCheck,
    pub window: MethodCheck,
    pub terminate: MethodCheck,
}

/// What [`kill`] would do with `signal` and `options`, and why; nothing is sent, no helper started and no process
/// ended. The process is opened and read. A send that would fail is in [`Explanation::outcome`]. Options [`kill`] would
/// refuse are refused here too ([`ErrorKind::InvalidArgument`]), the wait, `force_after` and tree options included
/// (since 4.0.0-beta.24); otherwise the wait, `force_after`, `trace` and `cancel` don't apply, as nothing is sent. Off
/// Windows the outcome is [`ErrorKind::MethodUnavailable`] with [`Reason::NotSupported`]. Added in 4.0.0-beta.22.
pub fn explain(pid: u32, signal: Signal, options: &Options) -> Explanation {
    let mut e = sys::wk_explanation {
        struct_size: std::mem::size_of::<sys::wk_explanation>() as u32,
        ignores_ctrl_c: -1,
        others_on_console: -1,
        ..Default::default()
    };
    // Refused as kill() would refuse them (the library's wk_check_options), wait and tree options included.
    let checked = options.raw(signal).and_then(|(opts, wait)| {
        let status = unsafe { sys::wk_check_options(signal.raw(), &opts, &wait, sys::WK_FOR_SEND, ptr::null_mut()) };
        if status != sys::WK_OK {
            return Err(Error::new(status, 0, 0, 0));
        }
        Ok(opts)
    });
    let result = match checked {
        Err(error) => Err(Error { pid, ..error }),
        Ok(opts) => {
            ensure_helpers(); // the helper method's check looks for its helper
            unsafe { sys::wk_explain(pid, signal.raw(), &opts, &mut e) };
            outcome(&sys::wk_process_result {
                pid,
                status: e.status,
                method_used: e.method,
                win32_error: e.win32_error,
                reason: e.reason,
                notes: e.notes,
                exited: -1,
                ..Default::default()
            })
        }
    };
    let known = |v: i32| if v < 0 { None } else { Some(v != 0) };
    Explanation {
        outcome: result,
        machine: e.machine,
        subsystem: e.subsystem,
        ignores_ctrl_c: known(e.ignores_ctrl_c),
        others_on_console: known(e.others_on_console),
        kernel32: MethodCheck::from_raw(&e.kernel32),
        helper: MethodCheck::from_raw(&e.helper),
        window: MethodCheck::from_raw(&e.window),
        terminate: MethodCheck::from_raw(&e.terminate),
    }
}

/// [`kill`] for a process you hold a handle to, such as a [`std::process::Child`] (`child.as_handle()`):
/// while the handle is open, its PID can't go to another process. The handle needs `PROCESS_QUERY_LIMITED_INFORMATION`
/// and `SYNCHRONIZE`, even without a wait, and `PROCESS_TERMINATE` to force; a `Child`'s has all three. It is not closed. `INVALID_HANDLE_VALUE`, which
/// `GetCurrentProcess()` returns too, is [`ErrorKind::InvalidArgument`], and nothing is sent; pass this process's PID to
/// [`kill`] instead.
#[cfg(windows)]
pub fn kill_handle(
    process: std::os::windows::io::BorrowedHandle<'_>,
    signal: Signal,
    options: &Options,
) -> Result<KillResult, Error> {
    use std::os::windows::io::AsRawHandle;
    let (opts, wait) = options.raw(signal)?;
    if options.descendants_only || options.end_batch_prompt {
        return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0));
    }
    ensure_helpers();
    let mut r = sys::wk_process_result {
        struct_size: std::mem::size_of::<sys::wk_process_result>() as u32,
        ..Default::default()
    };
    unsafe {
        sys::wk_send_wait_handle(
            process.as_raw_handle().cast(),
            signal.raw(),
            &opts,
            &wait,
            options.raw_cancel(),
            &mut r,
        )
    };
    outcome(&r)
}

/// Stops a Windows service through the Service Control Manager, as `sc stop` does. `name` is its service
/// name, as `sc query` shows. [`Options::wait`] waits for it to stop ([`KillResult::exited`]); a service that
/// shares its process (svchost) stops without the process exiting. [`Options::force_after`] ends its process
/// if it hasn't stopped by then, only for a service with a process of its own, and after a stop it didn't answer
/// only if it reports that it is stopping. Of the other options only
/// [`Options::ctrl_c_exit_code`], [`Options::trace`] and [`Options::cancel`] apply. `Ok` with `requested`
/// once the stop was asked for, and `pid` the service's process. [`ErrorKind::NoSuchProcess`] for a service
/// that doesn't exist or isn't running. Usually needs administrator rights. Windows only. Added in
/// 4.0.0-beta.15.
pub fn stop_service(name: &str, options: &Options) -> Result<KillResult, Error> {
    let (opts, wait) = options.raw(Signal::Term)?;
    let wide: Vec<u16> = name.encode_utf16().chain(std::iter::once(0)).collect();
    if name.is_empty() || wide[..wide.len() - 1].contains(&0) {
        return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0)); // C would read only up to the NUL
    }
    let mut r = sys::wk_process_result {
        struct_size: std::mem::size_of::<sys::wk_process_result>() as u32,
        ..Default::default()
    };
    unsafe { sys::wk_stop_service(wide.as_ptr(), &opts, &wait, options.raw_cancel(), &mut r) };
    outcome(&r)
}

/// One process of a tree.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub struct KillTreeEntry {
    pub pid: u32,
    /// A `cmd.exe` with children, not sent Ctrl+C or Ctrl+Break: given one, it would stop at "Terminate
    /// batch job (Y/N)?" and wait. It goes on when its children exit. Waited for, never forced at
    /// `force_after`; but if a child of it ends by Ctrl+C it asks all the same, and with
    /// [`Options::end_batch_prompt`] is then ended (`forced`).
    pub skipped: bool,
    /// The signal's outcome; for a skipped process, only `exited` and `forced` are meaningful.
    pub result: Result<KillResult, Error>,
}

/// A tree's outcome, deepest process first, then the process itself, then children that a forced end found later.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub struct KillTreeResult {
    pub processes: Vec<KillTreeEntry>,
    /// Descendants found but not openable by this process (an elevated one, say): not signaled.
    pub unopened: u32,
    ok: bool, // the library's wk_tree_result.ok
}

impl KillTreeResult {
    /// Every process got the signal (or was skipped, or had exited before its turn), none was left unopened, and with a
    /// wait, all exited. The library's rule.
    pub fn ok(&self) -> bool {
        self.ok
    }
}

/// Sends `signal` to process `pid` and all its descendants, the way the command line's `--tree` does:
/// deepest first, each one alone, through handles held from before the first send. For [`Signal::Int`] and
/// [`Signal::Break`] a `cmd.exe` with children is skipped (see [`KillTreeEntry::skipped`]). `Err` only when
/// the tree couldn't be listed, with nothing sent; each process's own result is in [`KillTreeResult::processes`].
pub fn kill_tree(pid: u32, signal: Signal, options: &Options) -> Result<KillTreeResult, Error> {
    kill_tree_root(ptr::null_mut(), pid, signal, options)
}

/// [`kill_tree`] for a process you hold a handle to: while the handle is open, its PID can't go to another process, so
/// the tree is its own, also once it has exited: the children it left running are signaled, and its own entry is
/// [`ErrorKind::NoSuchProcess`]. The handle needs `PROCESS_QUERY_LIMITED_INFORMATION` and `SYNCHRONIZE`, and
/// `PROCESS_TERMINATE` to force. It is not closed. One without that access, or to this process, is
/// [`ErrorKind::InvalidArgument`], and nothing is sent. Added in 4.0.0-beta.22.
#[cfg(windows)]
pub fn kill_tree_handle(
    process: std::os::windows::io::BorrowedHandle<'_>,
    signal: Signal,
    options: &Options,
) -> Result<KillTreeResult, Error> {
    use std::os::windows::io::AsRawHandle;
    kill_tree_root(process.as_raw_handle().cast(), 0, signal, options)
}

/// [`kill_tree`] for a process you started, through its handle, which `child` holds until it is dropped (a wait doesn't
/// close it): its PID can't go to another process, also once it has exited. The children it left running are then
/// signaled, as with `kill_tree_handle`. Added in 4.0.0-beta.16.
pub fn kill_tree_child(
    child: &std::process::Child,
    signal: Signal,
    options: &Options,
) -> Result<KillTreeResult, Error> {
    #[cfg(windows)]
    let process = std::os::windows::io::AsRawHandle::as_raw_handle(child).cast();
    #[cfg(not(windows))]
    let process = ptr::null_mut();
    kill_tree_root(process, child.id(), signal, options)
}

/// The tree of `process`, a handle, or, when that is null, of `pid`, which is also the PID an [`Error`] names.
fn kill_tree_root(process: *mut c_void, pid: u32, signal: Signal, options: &Options) -> Result<KillTreeResult, Error> {
    let (opts, wait) = options.raw(signal).map_err(|e| Error { pid, ..e })?;
    ensure_helpers();
    let mut entries: *mut sys::wk_process_result = ptr::null_mut();
    let mut t = sys::wk_tree_result {
        struct_size: std::mem::size_of::<sys::wk_tree_result>() as u32,
        entry_size: std::mem::size_of::<sys::wk_process_result>() as u32,
        ..Default::default()
    };
    let (sig, cancel) = (signal.raw(), options.raw_cancel());
    unsafe {
        if process.is_null() {
            sys::wk_send_tree(pid, sig, &opts, &wait, cancel, &mut entries, &mut t)
        } else {
            sys::wk_send_tree_handle(process, sig, &opts, &wait, cancel, &mut entries, &mut t)
        }
    };
    tree_result(entries, &t, pid)
}

/// The library's array and result as a [`KillTreeResult`]; the array is freed. `pid` is the one an [`Error`] names.
fn tree_result(
    entries: *mut sys::wk_process_result,
    t: &sys::wk_tree_result,
    pid: u32,
) -> Result<KillTreeResult, Error> {
    let list: Vec<sys::wk_process_result> = if entries.is_null() {
        Vec::new()
    } else {
        let copy = unsafe { std::slice::from_raw_parts(entries, t.count as usize) }.to_vec();
        unsafe { sys::wk_free_results(entries) };
        copy
    };
    if t.status != sys::WK_OK {
        return Err(Error::new(t.status, pid, 0, t.win32_error));
    }
    let processes = list
        .iter()
        .map(|r| {
            let skipped = r.skipped != 0;
            let result = if skipped {
                Ok(KillResult {
                    pid: r.pid,
                    method: None,
                    requested: false,
                    exited: if r.exited < 0 { None } else { Some(r.exited == 1) },
                    forced: r.forced != 0, // ended at its batch prompt
                    others_may_have_received: false,
                    process_not_ended: false,
                    ctrl_c_ignored: false,
                    sent_break: false,
                    gui_program: false,
                })
            } else {
                outcome(r)
            };
            KillTreeEntry {
                pid: r.pid,
                skipped,
                result,
            }
        })
        .collect();
    Ok(KillTreeResult {
        processes,
        unopened: t.unopened,
        ok: t.ok != 0,
    })
}

/// What [`find`] and [`kill_matching`] look for: processes by what they run or do instead of by PID. Every field that is
/// set must match, and at least one must be set. Names and paths are compared case ignored, with no wildcards. Never
/// found: this process, the processes that started it, PID 0 and PID 4, and critical system processes without
/// [`Match::allow_critical`] (see [`ErrorKind::ProtectedMatch`]). Added in 4.0.0-beta.24.
#[derive(Clone, Debug, Default)]
pub struct Match {
    name: Option<String>,
    path: Option<String>,
    directory: Option<String>,
    command_line: Option<String>,
    env_name: Option<String>,
    env_value: Option<String>,
    port: u16,
    all: bool,
    allow_unknown_ancestors: bool,
    allow_critical: bool,
}

impl Match {
    pub fn new() -> Self {
        Self::default()
    }

    /// The program's file name, exactly: `"node.exe"`.
    pub fn name(mut self, name: &str) -> Self {
        self.name = Some(name.to_owned());
        self
    }

    /// The program's full path, exactly.
    pub fn path(mut self, path: &str) -> Self {
        self.path = Some(path.to_owned());
        self
    }

    /// A folder the program is in, at any depth: `C:\App` finds `C:\App\bin\b.exe`, not `C:\App2\c.exe`.
    pub fn directory(mut self, directory: &str) -> Self {
        self.directory = Some(directory.to_owned());
        self
    }

    /// Text the command line contains, case ignored. This process and the ones that started it are skipped, not
    /// refused: the text is in their command lines too.
    pub fn command_line(mut self, text: &str) -> Self {
        self.command_line = Some(text.to_owned());
        self
    }

    /// A variable in its environment, its name compared as Windows does (case ignored; no `=` in it). Children inherit
    /// it, so a program started with `MY_JOB=123` is found with everything it started. This process and the ones that
    /// started it are skipped, as for [`Match::command_line`]. A process whose environment can't be read (another
    /// user's, an elevated one) doesn't match. Needs a 64-bit build on 64-bit Windows: from a 32-bit one it is
    /// [`ErrorKind::System`]. Added in 4.0.0-beta.24.
    pub fn env_name(mut self, name: &str) -> Self {
        self.env_name = Some(name.to_owned());
        self
    }

    /// With [`Match::env_name`]: only where the variable has exactly this value (case counts).
    pub fn env_value(mut self, value: &str) -> Self {
        self.env_value = Some(value.to_owned());
        self
    }

    /// Listens on this TCP port, IPv4 or IPv6; clients connected to it don't count.
    pub fn port(mut self, port: u16) -> Self {
        self.port = port;
        self
    }

    /// [`kill_matching`] signals every process that matches; without it, several are refused
    /// ([`ErrorKind::SeveralMatches`]), as the command line's `--all`.
    pub fn all(mut self, all: bool) -> Self {
        self.all = all;
        self
    }

    /// Search even when who started this process can't be told (Git Bash; see [`ErrorKind::AncestorsUnknown`]).
    pub fn allow_unknown_ancestors(mut self, allow: bool) -> Self {
        self.allow_unknown_ancestors = allow;
        self
    }

    /// Find critical system processes too (see [`ErrorKind::ProtectedMatch`]). A send to one still needs
    /// [`Options::allow_critical`], which is enough for [`kill_matching`]. Added in 4.0.0-beta.27.
    pub fn allow_critical(mut self, allow: bool) -> Self {
        self.allow_critical = allow;
        self
    }
}

/// A process [`find`] found, held: while `handle` is open, its PID can't go to another process.
#[cfg(windows)]
#[derive(Debug)]
pub struct Found {
    pub pid: u32,
    /// For [`kill_handle`] and [`kill_tree_handle`].
    pub handle: std::os::windows::io::OwnedHandle,
}

/// What [`find`] found.
#[cfg(windows)]
#[derive(Debug)]
pub struct Matches {
    pub processes: Vec<Found>,
    /// Processes that match by name or port but that this process can't open (an elevated one, say).
    pub unopened: u32,
}

#[cfg(windows)]
#[link(name = "kernel32")]
extern "system" {
    fn GetProcessId(process: *mut c_void) -> u32;
}

/// `m` as the library's struct, which points into `wide`'s strings: keep `wide` while it is used. `all`: WK_MATCH_ALL.
#[cfg(windows)]
fn raw_match(m: &Match, all: bool, wide: &mut [Option<Vec<u16>>; 6]) -> Result<sys::wk_match, Error> {
    let texts = [
        &m.name,
        &m.path,
        &m.directory,
        &m.command_line,
        &m.env_name,
        &m.env_value,
    ];
    for (to, from) in wide.iter_mut().zip(texts) {
        *to = match from {
            None => None,
            Some(s) if s.contains('\0') => return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0)), // C would stop there
            Some(s) => Some(s.encode_utf16().chain(std::iter::once(0)).collect()),
        };
    }
    let ptr_of = |w: &Option<Vec<u16>>| w.as_ref().map_or(ptr::null(), |w| w.as_ptr());
    Ok(sys::wk_match {
        struct_size: std::mem::size_of::<sys::wk_match>() as u32,
        flags: if all { sys::WK_MATCH_ALL } else { 0 }
            | if m.allow_unknown_ancestors {
                sys::WK_MATCH_ALLOW_UNKNOWN_ANCESTORS
            } else {
                0
            }
            | if m.allow_critical {
                sys::WK_MATCH_ALLOW_CRITICAL
            } else {
                0
            },
        port: u32::from(m.port),
        name: ptr_of(&wide[0]),
        path: ptr_of(&wide[1]),
        directory: ptr_of(&wide[2]),
        command_line: ptr_of(&wide[3]),
        env_name: ptr_of(&wide[4]),
        env_value: ptr_of(&wide[5]),
    })
}

/// The processes that match `m`, held (see [`Found`]): every one, whatever [`Match::all`] says. No match is `Ok` with
/// none. `Err` with [`ErrorKind::ProtectedMatch`] or [`ErrorKind::AncestorsUnknown`] when the library refuses the
/// search, with nothing found; [`ErrorKind::InvalidArgument`] for a `Match` with nothing set or an empty text. Added in
/// 4.0.0-beta.24.
#[cfg(windows)]
pub fn find(m: &Match) -> Result<Matches, Error> {
    use std::os::windows::io::{FromRawHandle, OwnedHandle};
    let mut wide = Default::default();
    let raw = raw_match(m, true, &mut wide)?;
    let (mut handles, mut count, mut unopened) = (vec![ptr::null_mut(); 16], 0u32, 0u32);
    let mut status;
    for attempt in 0.. {
        status = unsafe {
            sys::wk_open_matching(
                &raw,
                handles.as_mut_ptr(),
                handles.len() as u32,
                &mut count,
                &mut unopened,
            )
        };
        if status != sys::WK_ERR_BUFFER_TOO_SMALL || attempt == 4 {
            if status != sys::WK_OK {
                return Err(Error::new(status, 0, 0, 0));
            }
            break;
        }
        handles = vec![ptr::null_mut(); count as usize + 16]; // the list may grow meanwhile
    }
    let processes = handles[..count as usize]
        .iter()
        .map(|&h| Found {
            pid: unsafe { GetProcessId(h) },
            handle: unsafe { OwnedHandle::from_raw_handle(h) },
        })
        .collect();
    Ok(Matches { processes, unopened })
}

/// Sends `signal` to the processes that match `m`, each through the handle the search holds, as [`kill_handle`] does
/// (the library's `wk_send_matching`; a wait and a force have one deadline for them all): one entry each in the result.
/// Several matches are refused unless [`Match::all`] is set ([`ErrorKind::SeveralMatches`], nothing sent), as the
/// command line's `--all`. No match is [`ErrorKind::NoSuchProcess`], or [`ErrorKind::Permission`] if some matched but
/// couldn't be opened. Added in 4.0.0-beta.24.
#[cfg(windows)]
pub fn kill_matching(m: &Match, signal: Signal, options: &Options) -> Result<KillTreeResult, Error> {
    let mut wide = Default::default();
    let raw = raw_match(m, m.all, &mut wide)?;
    let (opts, wait) = options.raw(signal)?;
    ensure_helpers();
    let mut entries: *mut sys::wk_process_result = ptr::null_mut();
    let mut t = sys::wk_tree_result {
        struct_size: std::mem::size_of::<sys::wk_tree_result>() as u32,
        entry_size: std::mem::size_of::<sys::wk_process_result>() as u32,
        ..Default::default()
    };
    unsafe {
        sys::wk_send_matching(
            &raw,
            signal.raw(),
            &opts,
            &wait,
            options.raw_cancel(),
            &mut entries,
            &mut t,
        )
    };
    tree_result(entries, &t, 0)
}

/// The library's version, as written in its header: "4.0.0-beta.27".
pub fn library_version() -> String {
    text(unsafe { sys::wk_version_string() })
}

/// What a traced attempt came to.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
#[non_exhaustive]
pub enum TraceOutcome {
    /// The signal was sent, or this attempt ended the process.
    Delivered,
    /// The method doesn't apply here, or lacks what it needs; nothing was sent.
    NotAttempted,
    /// It was tried and failed: nothing was sent, or it didn't end the process.
    Failed,
    /// Asked for, but the target may still refuse (as [`KillResult::requested`]).
    Requested,
    /// A helper's outcome is unknown: the signal may have been sent.
    Unknown,
}

/// One line of the debug trace ([`Options::trace`]), as [`set_trace`]'s function gets it. The C header's
/// `wk_trace_event` says what each field holds for each kind of line: an attempt with one method, a forced end, a
/// `cmd.exe` ended at its question, and a service stop.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub struct TraceEvent {
    /// The process this attempt was for: in a tree, that entry's; for a service, its process, or 0 if it has none.
    pub pid: u32,
    /// What this attempt was to send; `None` for a service stop, which sends none.
    pub signal: Option<Signal>,
    /// The method; a forced end is [`Method::Terminate`], a service stop [`Method::Service`].
    pub method: Option<Method>,
    pub outcome: TraceOutcome,
    /// The attempt's own Windows error, 0 if none is known.
    pub win32_error: u32,
    /// As in [`KillResult`], for this attempt alone.
    pub others_may_have_received: bool,
    /// As in [`KillResult`], for this attempt alone.
    pub process_not_ended: bool,
    /// The line stderr would get, without its end. For people to read: its words can change in any release.
    pub text: String,
}

type TraceFn = dyn Fn(&TraceEvent) + Send + Sync;

/// The function set with set_trace. Each line takes its own reference, so a replaced one lives until its last
/// call has returned.
static TRACE: Mutex<Option<Arc<TraceFn>>> = Mutex::new(None);

/// Gives the debug trace's lines ([`Options::trace`]) to `callback` instead of stderr, for a program that has no
/// stderr to look at, such as a GUI program or a service. One for the whole process: it replaces the one before.
/// [`clear_trace`] goes back to stderr. Added in 4.0.0-beta.22.
///
/// - It runs on the thread that made the traced call, before that call returns, and on several threads at once
///   when several send.
/// - A panic in it is caught and dropped: that line is lost, and the send goes on.
/// - It must not call this crate (a traced send in it would call it again), and should return quickly: the send
///   waits for it, so the next process of a tree gets its signal later.
/// - A send already running may still call the one before for a moment after this returns.
pub fn set_trace<F: Fn(&TraceEvent) + Send + Sync + 'static>(callback: F) {
    replace_trace(Some(Arc::new(callback)));
}

/// Takes away [`set_trace`]'s function: the trace goes to stderr again. Added in 4.0.0-beta.22.
pub fn clear_trace() {
    replace_trace(None);
}

fn replace_trace(next: Option<Arc<TraceFn>>) {
    let mut slot = TRACE.lock().unwrap_or_else(PoisonError::into_inner);
    let native: sys::wk_trace_fn = if next.is_some() { Some(on_trace) } else { None };
    let former = std::mem::replace(&mut *slot, next);
    unsafe { sys::wk_set_trace(native, ptr::null_mut()) }; // under the lock, so the two always agree
    drop(slot);
    drop(former); // after the lock: dropping it may run the program's code
}

/// What the library calls. No panic leaves it: its caller is the library, in the middle of a send.
unsafe extern "C" fn on_trace(event: *const sys::wk_trace_event, _context: *mut c_void) {
    let Some(callback) = TRACE.lock().unwrap_or_else(PoisonError::into_inner).clone() else {
        return; // taken away since this line began
    };
    let _ = catch_unwind(AssertUnwindSafe(move || {
        let e = unsafe { &*event };
        callback(&TraceEvent {
            pid: e.pid,
            signal: Signal::from_raw(e.signal),
            method: Method::from_bit(e.method),
            outcome: match e.outcome {
                sys::WK_TRACE_DELIVERED => TraceOutcome::Delivered,
                sys::WK_TRACE_NOT_ATTEMPTED => TraceOutcome::NotAttempted,
                sys::WK_TRACE_FAILED => TraceOutcome::Failed,
                sys::WK_TRACE_REQUESTED => TraceOutcome::Requested,
                _ => TraceOutcome::Unknown,
            },
            win32_error: e.win32_error,
            others_may_have_received: e.notes & sys::WK_NOTE_OTHERS_MAY_HAVE_RECEIVED != 0,
            process_not_ended: e.notes & sys::WK_NOTE_PROCESS_NOT_ENDED != 0,
            text: text(e.text),
        });
    }));
}

static HELPERS_READY: OnceLock<()> = OnceLock::new();

/// Use the helper programs in `dir` (an absolute path) instead of the ones this crate carries. Call it
/// before the first signal; the crate then writes nothing to disk.
pub fn set_helper_dir(dir: &Path) -> Result<(), Error> {
    set_library_helper_dir(dir)?; // a refused path leaves the carried helpers in use
    HELPERS_READY.get_or_init(|| ());
    set_library_helper_dir(dir) // again: a first signal on another thread may have just set the cache
}

/// How long a send waits for a helper program to start and send the event, instead of 10 seconds: for a machine
/// whose security software holds up new programs. `None` goes back to 10 seconds. At most an hour; a positive time is
/// rounded up to whole milliseconds. Zero or longer is [`ErrorKind::InvalidArgument`], and nothing changes. A helper
/// that takes longer is ended, and the send fails with [`ErrorKind::System`] (`win32_error` 1460); no other method is
/// tried, as the signal may have gone out. One for the whole process, for the sends that start after it returns.
/// Added in 4.0.0-beta.24.
pub fn set_helper_timeout(timeout: Option<Duration>) -> Result<(), Error> {
    let value = match timeout {
        Some(d) if d.is_zero() => return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0)), // 0 is the default in C
        Some(d) => ms(d, sys::WK_CLOSE_END_MS_MAX)?,
        None => 0,
    };
    match unsafe { sys::wk_set_helper_timeout(value) } {
        sys::WK_OK => Ok(()),
        status => Err(Error::new(status, 0, 0, 0)),
    }
}

#[cfg(windows)]
fn set_library_helper_dir(dir: &Path) -> Result<(), Error> {
    use std::os::windows::ffi::OsStrExt;
    let wide: Vec<u16> = dir.as_os_str().encode_wide().chain(std::iter::once(0)).collect();
    if wide[..wide.len() - 1].contains(&0) {
        return Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0)); // C would read only up to the NUL
    }
    match unsafe { sys::wk_set_helper_dir(wide.as_ptr()) } {
        sys::WK_OK => Ok(()),
        status => Err(Error::new(status, 0, 0, 0)),
    }
}

#[cfg(not(windows))]
fn set_library_helper_dir(_dir: &Path) -> Result<(), Error> {
    Err(Error::new(sys::WK_ERR_INVALID_ARGUMENT, 0, 0, 0))
}

/// Once per process: the carried helpers, written to a cache folder (each checked byte for byte, and
/// replaced if it differs), and the library pointed there. If that fails, the methods that need a helper
/// report it missing; the others still work. Not if elevated: the cache is in the user's own profile, where
/// their other programs could swap a helper for one that would then run with this process's rights.
fn ensure_helpers() {
    HELPERS_READY.get_or_init(|| {
        if let Some(dir) = helper_cache() {
            let _ = set_library_helper_dir(&dir);
        }
    });
}

/// The cache folder with the carried helpers written to it, or None: none carried, elevated, no absolute
/// LOCALAPPDATA, or not writable.
fn helper_cache() -> Option<std::path::PathBuf> {
    if HELPERS.is_empty() || elevated() {
        return None;
    }
    write_helpers()
}

#[cfg(windows)]
#[link(name = "advapi32")]
extern "system" {
    fn OpenProcessToken(process: *mut c_void, access: u32, token: *mut *mut c_void) -> i32;
    fn GetTokenInformation(token: *mut c_void, class: u32, info: *mut c_void, size: u32, returned: *mut u32) -> i32;
}
#[cfg(windows)]
extern "system" {
    fn GetCurrentProcess() -> *mut c_void;
    fn CloseHandle(handle: *mut c_void) -> i32;
}
#[cfg(windows)]
const TOKEN_QUERY: u32 = 0x0008;

/// Whether this process runs elevated or with uiAccess (or that can't be told: then as if it did, the safe side).
#[cfg(windows)]
fn elevated() -> bool {
    let mut token = ptr::null_mut();
    if unsafe { OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) } == 0 {
        return true;
    }
    let elevated = counts_as_elevated(|class| token_flag(token, class));
    unsafe { CloseHandle(token) };
    elevated
}

/// A DWORD of the token's, such as TokenElevation. None if it can't be read.
#[cfg(windows)]
fn token_flag(token: *mut c_void, class: u32) -> Option<u32> {
    let mut value = 0u32;
    let mut size = 0u32;
    let info = (&mut value as *mut u32).cast();
    let ok = unsafe { GetTokenInformation(token, class, info, 4, &mut size) };
    (ok != 0).then_some(value)
}

#[cfg(not(windows))]
fn elevated() -> bool {
    false
}

/// Whether a token has more rights than the user's ordinary programs: it is elevated, or has the uiAccess flag,
/// which lets a program control elevated windows. A flag that can't be read (None) counts as set.
#[cfg(any(windows, test))]
fn counts_as_elevated(token_flag: impl Fn(u32) -> Option<u32>) -> bool {
    const TOKEN_ELEVATION: u32 = 20;
    const TOKEN_UI_ACCESS: u32 = 26;
    [TOKEN_ELEVATION, TOKEN_UI_ACCESS]
        .iter()
        .any(|class| token_flag(*class) != Some(0))
}

/// Whether path is C:\... or \\server\share..., with either slash, and not a \\?\ or \\.\ path: the library's own
/// rule for a helper folder, wk_check_helper_dir, given the path as the library would get it.
fn is_absolute_folder(path: &Path) -> bool {
    #[cfg(windows)]
    let mut wide: Vec<sys::wchar_t> = {
        use std::os::windows::ffi::OsStrExt;
        path.as_os_str().encode_wide().collect()
    };
    // Off Windows (tests only), the same UTF-16 code units, so lengths count as on Windows.
    #[cfg(not(windows))]
    let mut wide: Vec<sys::wchar_t> = path.to_string_lossy().encode_utf16().map(u32::from).collect();
    if wide.contains(&0) {
        return false; // C would read only up to the NUL
    }
    wide.push(0);
    unsafe { sys::wk_check_helper_dir(wide.as_ptr()) == sys::WK_OK }
}

fn write_helpers() -> Option<std::path::PathBuf> {
    write_helpers_in(Path::new(&std::env::var_os("LOCALAPPDATA")?))
}

fn write_helpers_in(base: &Path) -> Option<std::path::PathBuf> {
    // Never the temp folder: other users may write there, and swap a helper before it runs.
    if !is_absolute_folder(base) {
        return None;
    }
    let dir = base.join("windows-kill").join(format!(
        "{}-{}-{HELPERS_HASH}",
        env!("CARGO_PKG_VERSION"),
        std::env::consts::ARCH
    ));
    std::fs::create_dir_all(&dir).ok()?;
    for (name, bytes) in HELPERS {
        let path = dir.join(name);
        if std::fs::read(&path).ok().as_deref() == Some(*bytes) {
            continue;
        }
        // Written beside it, then moved over it: a reader never sees half a file. Named per call, since two
        // threads of one process may write at once.
        static CALLS: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let call = CALLS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let partial = dir.join(format!("{name}.{}.{call}.partial", std::process::id()));
        std::fs::write(&partial, bytes).ok()?;
        if std::fs::rename(&partial, &path).is_err() {
            let _ = std::fs::remove_file(&partial);
            // Another process may have written it first and started it: Windows won't replace a running exe.
            if std::fs::read(&path).ok().as_deref() != Some(*bytes) {
                return None;
            }
        }
    }
    Some(dir)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// set_trace's function gets each line as the library gives it, a panic in it goes no further, and clear_trace
    /// takes it away. The library's own call is made here: off Windows no send attempts anything.
    #[test]
    fn set_trace_gets_each_line_and_drops_a_panic() {
        let line = |signal, method, outcome, notes, text: &std::ffi::CString| sys::wk_trace_event {
            struct_size: std::mem::size_of::<sys::wk_trace_event>() as u32,
            pid: 4120,
            signal,
            method,
            outcome,
            win32_error: 5,
            notes,
            text: text.as_ptr(),
        };
        let attempt_text = std::ffi::CString::new("[windows-kill] method=helper-attach attempt=2").unwrap();
        let attempt = line(
            sys::WK_SIGINT,
            sys::WK_METHOD_HELPER_ATTACH,
            sys::WK_TRACE_FAILED,
            sys::WK_NOTE_OTHERS_MAY_HAVE_RECEIVED,
            &attempt_text,
        );
        let stop_text = std::ffi::CString::new("stop").unwrap();
        let stop = line(
            0,
            sys::WK_METHOD_SERVICE_CONTROL,
            sys::WK_TRACE_REQUESTED,
            0,
            &stop_text,
        );
        let got = Arc::new(Mutex::new(Vec::new()));
        let keep = got.clone();
        set_trace(move |e| keep.lock().unwrap().push(e.clone()));
        unsafe { on_trace(&attempt, ptr::null_mut()) };
        unsafe { on_trace(&stop, ptr::null_mut()) };
        set_trace(|_| panic!("dropped"));
        unsafe { on_trace(&attempt, ptr::null_mut()) };
        clear_trace();
        unsafe { on_trace(&attempt, ptr::null_mut()) }; // none set: nothing to call
        let got = got.lock().unwrap();
        assert_eq!(got.len(), 2);
        assert_eq!(
            got[0],
            TraceEvent {
                pid: 4120,
                signal: Some(Signal::Int),
                method: Some(Method::Helper),
                outcome: TraceOutcome::Failed,
                win32_error: 5,
                others_may_have_received: true,
                process_not_ended: false,
                text: "[windows-kill] method=helper-attach attempt=2".into(),
            }
        );
        assert_eq!(
            (got[1].signal, got[1].method, got[1].outcome),
            (None, Some(Method::Service), TraceOutcome::Requested)
        );
    }

    /// Every status and reason in tests/vectors/result-names.json, shared by every package's tests, maps to the
    /// variant of that name (NoSuchProcess for no-such-process). Skipped in the published crate, which has no tests/.
    #[test]
    fn names_every_status_and_reason_as_the_vectors_do() {
        let path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../tests/vectors/result-names.json");
        let Ok(json) = std::fs::read_to_string(path) else {
            return;
        };
        // One "value": "name" pair per line, in a "statuses" then a "reasons" object.
        let pairs = |part: &str| -> Vec<(i32, String)> {
            let start = json.find(&format!("\"{part}\": {{")).expect(part);
            let block = &json[start..start + json[start..].find('}').unwrap()];
            block
                .lines()
                .filter_map(|l| {
                    let (k, v) = l.trim().trim_end_matches(',').split_once(": ")?;
                    Some((k.trim_matches('"').parse().ok()?, v.trim_matches('"').to_string()))
                })
                .collect()
        };
        let kebab = |name: String| {
            let mut out = String::new();
            for (i, c) in name.chars().enumerate() {
                if c.is_ascii_uppercase() && i > 0 {
                    out.push('-');
                }
                out.push(c.to_ascii_lowercase());
            }
            out
        };
        let statuses = pairs("statuses");
        assert_eq!(statuses.len(), 11);
        for (raw, name) in statuses
            .into_iter()
            .filter(|(raw, _)| (1..=6).contains(raw) || *raw >= 10)
        {
            assert_eq!(kebab(format!("{:?}", Error::new(raw, 0, 0, 0).kind)), name);
        }
        let reasons = pairs("reasons");
        assert!(!reasons.is_empty());
        for (raw, name) in reasons {
            let reason = Error::new(sys::WK_ERR_METHOD_UNAVAILABLE, 0, raw, 0).reason.unwrap();
            assert_eq!(kebab(format!("{reason:?}")), name, "reason {raw}");
        }
    }

    /// wk_explanation is the header's 4.0 layout; off Windows the outcome is the library's "not supported", and wrong
    /// options are refused before the library is asked.
    #[test]
    fn explain_fills_the_headers_explanation() {
        assert_eq!(std::mem::size_of::<sys::wk_explanation>(), 88); // WK_EXPLANATION_SIZE_4_0
        let refused = explain(1236, Signal::Int, &Options::new().descendants_only(true));
        assert_eq!(refused.outcome.unwrap_err().kind, ErrorKind::InvalidArgument);
        assert_eq!(
            (refused.ignores_ctrl_c, refused.kernel32.check),
            (None, Check::NotTried)
        );
        let too_long = Options::new().close_ends_process(Duration::from_secs(4000));
        let error = explain(1236, Signal::Close, &too_long).outcome.unwrap_err();
        assert_eq!((error.kind, error.pid), (ErrorKind::InvalidArgument, 1236));
        // What kill() refuses, explain refuses (wk_check_options); a wait kill() takes is no error.
        let refused = |signal, options: &Options| explain(1236, signal, options).outcome.unwrap_err().kind;
        let second = Duration::from_secs(1);
        assert_eq!(
            refused(Signal::Kill, &Options::new().force_after(second)),
            ErrorKind::InvalidArgument
        );
        let short_wait = Options::new().wait(second).force_after(second * 2);
        assert_eq!(refused(Signal::Int, &short_wait), ErrorKind::InvalidArgument);
        assert_eq!(
            refused(Signal::Int, &Options::new().end_batch_prompt(true)),
            ErrorKind::InvalidArgument
        );
        if cfg!(not(windows)) {
            let waited = Options::new().wait(second * 2).force_after(second);
            assert_eq!(refused(Signal::Int, &waited), ErrorKind::MethodUnavailable);
        }
        if cfg!(not(windows)) {
            let e = explain(1236, Signal::Int, &Options::new());
            let error = e.outcome.unwrap_err();
            assert_eq!(
                (error.kind, error.reason),
                (ErrorKind::MethodUnavailable, Some(Reason::NotSupported))
            );
            assert_eq!((e.machine, e.subsystem, e.others_on_console), (0, 0, None));
        }
    }

    /// The crate's bits for the Ctrl+C note and the end-session flag are the header's, and reach the
    /// options and the outcome.
    #[test]
    fn ctrl_c_note_and_end_session_flag_match_the_header() {
        let dir = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"));
        let header = [
            dir.join("native/include/windows_kill.h"),
            dir.join("../../include/windows_kill.h"),
        ]
        .iter()
        .find_map(|p| std::fs::read_to_string(p).ok())
        .expect("windows_kill.h");
        let value = |name: &str| {
            let line = header
                .lines()
                .find(|l| l.starts_with(&format!("#define {name} 0x")))
                .unwrap_or_else(|| panic!("{name} not in the header"));
            let hex = line.split_whitespace().nth(2).unwrap();
            u32::from_str_radix(hex.trim_start_matches("0x").trim_end_matches('u'), 16).unwrap()
        };
        assert_eq!(sys::WK_NOTE_CTRL_C_IGNORED, value("WK_NOTE_CTRL_C_IGNORED"));
        assert_eq!(sys::WK_FLAG_ALLOW_END_SESSION, value("WK_FLAG_ALLOW_END_SESSION"));
        let (opts, _) = Options::new().allow_end_session(true).raw(Signal::Term).unwrap();
        assert_ne!(opts.flags & sys::WK_FLAG_ALLOW_END_SESSION, 0);
        let (plain, _) = Options::new().raw(Signal::Term).unwrap();
        assert_eq!(plain.flags & sys::WK_FLAG_ALLOW_END_SESSION, 0);
        assert_eq!(sys::WK_FLAG_ALLOW_THREAD_QUIT, value("WK_FLAG_ALLOW_THREAD_QUIT"));
        let (quit, _) = Options::new().allow_thread_quit(true).raw(Signal::Term).unwrap();
        assert_eq!(quit.flags, sys::WK_FLAG_ALLOW_THREAD_QUIT);
        assert_eq!(sys::WK_FLAG_ALLOW_CRITICAL, value("WK_FLAG_ALLOW_CRITICAL"));
        assert_eq!(sys::WK_MATCH_ALLOW_CRITICAL, value("WK_MATCH_ALLOW_CRITICAL"));
        let r = sys::wk_process_result {
            status: sys::WK_OK,
            notes: sys::WK_NOTE_CTRL_C_IGNORED,
            ..Default::default()
        };
        let out = outcome(&r).unwrap();
        assert!(out.ctrl_c_ignored && !out.process_not_ended && !out.others_may_have_received);
        assert!(!out.sent_break);
        assert_eq!(sys::WK_NOTE_SENT_BREAK, value("WK_NOTE_SENT_BREAK"));
        assert_eq!(sys::WK_NOTE_GUI_PROGRAM, value("WK_NOTE_GUI_PROGRAM"));
        assert_eq!(
            sys::WK_FLAG_BREAK_IF_CTRL_C_IGNORED,
            value("WK_FLAG_BREAK_IF_CTRL_C_IGNORED")
        );
        let (flagged, _) = Options::new().break_if_ctrl_c_ignored(true).raw(Signal::Int).unwrap();
        assert_ne!(flagged.flags & sys::WK_FLAG_BREAK_IF_CTRL_C_IGNORED, 0);
        assert_eq!(sys::WK_FLAG_CTRL_C_EXIT_CODE, value("WK_FLAG_CTRL_C_EXIT_CODE"));
        let (exit_code, _) = Options::new().ctrl_c_exit_code(true).raw(Signal::Kill).unwrap();
        assert_ne!(exit_code.flags & sys::WK_FLAG_CTRL_C_EXIT_CODE, 0);
        let sent = sys::wk_process_result {
            status: sys::WK_OK,
            notes: sys::WK_NOTE_CTRL_C_IGNORED | sys::WK_NOTE_SENT_BREAK,
            ..Default::default()
        };
        assert!(outcome(&sent).unwrap().sent_break);
    }

    #[test]
    fn library_matches_the_crate() {
        assert_eq!(library_version(), env!("CARGO_PKG_VERSION"));
    }

    #[test]
    fn bad_options_send_nothing() {
        let pid = 0x7FFF_FFF0; // no such process, and a valid PID
        let forced_kill = Options::new().force_after(Duration::from_millis(100));
        assert_eq!(
            kill(pid, Signal::Kill, &forced_kill).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
        let short = Options::new()
            .wait(Duration::from_millis(100))
            .force_after(Duration::from_millis(200));
        assert_eq!(
            kill(pid, Signal::Int, &short).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
        let close = Options::new().close_ends_process(Duration::from_secs(1));
        assert_eq!(
            kill_tree(pid, Signal::Close, &close).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
        let too_long = Options::new().close_ends_process(Duration::from_secs(3601));
        let err = kill(pid, Signal::Close, &too_long).unwrap_err();
        assert_eq!((err.kind, err.pid), (ErrorKind::InvalidArgument, pid));
        let err = kill_tree(pid, Signal::Int, &too_long).unwrap_err();
        assert_eq!((err.kind, err.pid), (ErrorKind::InvalidArgument, pid));
        assert_eq!(
            kill(0, Signal::Int, &Options::new()).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
        let descendants = Options::new().descendants_only(true);
        assert_eq!(
            kill(pid, Signal::Int, &descendants).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
        let end_prompt = Options::new().end_batch_prompt(true);
        assert_eq!(
            kill(pid, Signal::Int, &end_prompt).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
    }

    /// `close_ends_process` takes a time above zero (under 1 ms is 1 ms), and `Signal::Close` only.
    #[test]
    fn close_ends_process_needs_a_time_and_signal_close() {
        let pid = 0x7FFF_FFF0; // no such process, and a valid PID
        let zero = Options::new().close_ends_process(Duration::ZERO);
        let err = kill(pid, Signal::Close, &zero).unwrap_err();
        assert_eq!((err.kind, err.pid), (ErrorKind::InvalidArgument, pid));
        assert!(kill_tree(pid, Signal::Close, &zero).is_err() && stop_service("wk-x", &zero).is_err());
        let nano = Options::new().close_ends_process(Duration::from_nanos(1));
        assert_eq!(nano.raw(Signal::Close).unwrap().0.close_end_ms, 1);
        assert_ne!(
            kill(pid, Signal::Close, &nano).unwrap_err().kind,
            ErrorKind::InvalidArgument
        );
        for signal in [Signal::Int, Signal::Break, Signal::Shutdown, Signal::Term, Signal::Kill] {
            assert_eq!(kill(pid, signal, &nano).unwrap_err().kind, ErrorKind::InvalidArgument);
        }
    }

    /// Each option becomes its bit or field in the library's structs; each method's bit maps back to it.
    #[test]
    fn options_become_the_library_structs() {
        let all = [Method::Helper, Method::Kernel32, Method::Window, Method::Terminate];
        let options = Options::new()
            .trace(true)
            .allow_console_wide(true)
            .allow_end_session(true)
            .allow_thread_quit(true)
            .allow_critical(true)
            .ctrl_c_exit_code(true)
            .methods(&all)
            .descendants_only(true)
            .end_batch_prompt(true)
            .wait(Duration::from_millis(1500));
        let (opts, wait) = options.raw(Signal::Term).unwrap();
        let flags = sys::WK_FLAG_DEBUG_TRACE
            | sys::WK_FLAG_ALLOW_CONSOLE_WIDE
            | sys::WK_FLAG_ALLOW_END_SESSION
            | sys::WK_FLAG_ALLOW_THREAD_QUIT
            | sys::WK_FLAG_ALLOW_CRITICAL
            | sys::WK_FLAG_CTRL_C_EXIT_CODE;
        assert_eq!(opts.flags, flags);
        assert_eq!(opts.methods, all.iter().fold(0, |bits, m| bits | m.bit()));
        assert_eq!(
            (opts.close_end_ms, wait.wait_ms, wait.force_after_ms),
            (0, 1500, sys::WK_NO_FORCE)
        );
        assert_eq!(
            wait.tree_flags,
            sys::WK_TREE_DESCENDANTS_ONLY | sys::WK_TREE_END_BATCH_PROMPT
        );
        assert_eq!(Signal::Term.raw(), sys::WK_SIGTERM);
        for method in all {
            assert_eq!(Method::from_bit(method.bit()), Some(method));
        }
        assert_eq!(Method::from_bit(0), None);
        assert_eq!(format!("{:?}", Cancel::new().unwrap()), "Cancel");
    }

    /// A method named twice is still that method (bits are joined, not toggled).
    #[test]
    fn a_method_named_twice_is_kept() {
        let twice = Options::new().methods(&[Method::Kernel32, Method::Kernel32]);
        assert_eq!(twice.raw(Signal::Int).unwrap().0.methods, Method::Kernel32.bit());
    }

    /// Times round up to whole milliseconds, as in the other packages: a positive time is never 0.
    #[test]
    fn times_round_up_to_whole_milliseconds() {
        assert_eq!(ms(Duration::from_micros(1500), 10).unwrap(), 2);
        assert_eq!(ms(Duration::from_micros(500), 10).unwrap(), 1);
        assert_eq!(ms(Duration::from_millis(2), 10).unwrap(), 2);
        assert!(ms(Duration::from_micros(10_001), 10).is_err());
    }

    fn raw_result(status: sys::wk_status, notes: u32, exited: i32) -> sys::wk_process_result {
        sys::wk_process_result {
            status,
            pid: 8,
            notes,
            exited,
            ..Default::default()
        }
    }

    /// `requested` is WK_REQUESTED alone, and each note bit sets its own field only.
    #[test]
    fn a_result_maps_requested_and_each_note() {
        assert!(!outcome(&raw_result(sys::WK_OK, 0, -1)).unwrap().requested);
        assert!(outcome(&raw_result(sys::WK_REQUESTED, 0, -1)).unwrap().requested);
        let bits = [
            sys::WK_NOTE_OTHERS_MAY_HAVE_RECEIVED,
            sys::WK_NOTE_PROCESS_NOT_ENDED,
            sys::WK_NOTE_CTRL_C_IGNORED,
            sys::WK_NOTE_SENT_BREAK,
            sys::WK_NOTE_GUI_PROGRAM,
        ];
        for notes in std::iter::once(0).chain(bits) {
            let r = outcome(&raw_result(sys::WK_OK, notes, -1)).unwrap();
            let fields = [
                r.others_may_have_received,
                r.process_not_ended,
                r.ctrl_c_ignored,
                r.sent_break,
                r.gui_program,
            ];
            for (bit, field) in bits.iter().zip(fields) {
                assert_eq!(field, notes == *bit, "notes {notes:#x}, bit {bit:#x}");
            }
        }
    }

    /// An error keeps what the library knows: a helper whose outcome is unknown, a service's process ended before the
    /// read of its status failed.
    #[test]
    fn an_error_keeps_the_rest_of_the_result() {
        let err = outcome(&sys::wk_process_result {
            method_used: sys::WK_METHOD_HELPER_ATTACH,
            win32_error: 1460,
            forced: 1,
            ..raw_result(sys::WK_ERR_SYSTEM, sys::WK_NOTE_CTRL_C_IGNORED, -1)
        })
        .unwrap_err();
        assert_eq!((err.kind, err.pid, err.win32_error), (ErrorKind::System, 8, 1460));
        let result = err.result.unwrap();
        assert_eq!((result.pid, result.method), (8, Some(Method::Helper)));
        assert_eq!((result.requested, result.exited, result.forced), (false, None, true));
        assert!(result.ctrl_c_ignored && !result.sent_break);
    }

    /// A service stop that failed names its method once the stop was asked for, and none before that.
    #[test]
    fn a_failed_service_stop_tells_whether_it_was_asked_for() {
        for (method_used, method) in [(0x40, Some(Method::Service)), (0, None)] {
            let err = outcome(&sys::wk_process_result {
                method_used,
                ..raw_result(sys::WK_ERR_SYSTEM, 0, -1)
            })
            .unwrap_err();
            assert_eq!((err.kind, err.result.unwrap().method), (ErrorKind::System, method));
        }
    }

    /// `Method::Service` is only for results: the library refuses it as an option, before it looks for anything.
    #[test]
    fn the_service_method_is_refused_as_an_option() {
        let options = Options::new().methods(&[Method::Service]);
        for err in [
            kill(0x7FFF_FFF0, Signal::Int, &options).unwrap_err(),
            stop_service("wk-no-such-service-here", &options).unwrap_err(),
        ] {
            assert_eq!(err.kind, ErrorKind::InvalidArgument);
        }
    }

    /// A tree's ok is the library's.
    #[test]
    fn a_tree_is_ok_as_the_library_says() {
        for ok in [0, 1] {
            let t = sys::wk_tree_result {
                ok,
                ..Default::default()
            };
            assert_eq!(tree_result(ptr::null_mut(), &t, 8).unwrap().ok(), ok == 1);
        }
    }

    #[test]
    fn cancel_can_be_set_from_anywhere() {
        let cancel = Cancel::new().unwrap();
        let other = cancel.clone();
        std::thread::spawn(move || other.cancel()).join().unwrap();
        cancel.cancel();
        // Already cancelled: nothing is sent. No process has this PID.
        let error = kill(0x7FFF_FFF0, Signal::Int, &Options::new().cancel(&cancel)).unwrap_err();
        assert_eq!(error.kind, ErrorKind::Cancelled);
    }

    /// The cache itself, elevated or not (an elevated process doesn't use it).
    #[cfg(windows)]
    #[test]
    fn the_helpers_are_written_to_the_cache() {
        if HELPERS.is_empty() {
            return;
        }
        let dir = write_helpers().expect("written");
        for (name, bytes) in HELPERS {
            assert_eq!(std::fs::read(dir.join(name)).unwrap(), *bytes, "{name}");
        }
        assert_eq!(write_helpers(), Some(dir), "a second write finds them in place");
    }

    /// A helper in the folder that isn't this build's (an older version's, or one put there) is replaced before use.
    #[cfg(windows)]
    #[test]
    fn a_changed_helper_is_replaced() {
        let Some((name, bytes)) = HELPERS.first() else {
            return;
        };
        let dir = write_helpers().expect("written");
        std::fs::write(dir.join(name), b"an older helper").unwrap();
        assert_eq!(write_helpers(), Some(dir.clone()));
        assert_eq!(std::fs::read(dir.join(name)).unwrap(), *bytes, "{name}");
    }

    /// Only an unelevated process uses the cache in the user's profile; CI runs elevated, so there it's refused.
    #[cfg(windows)]
    #[test]
    fn only_an_unelevated_process_uses_the_helper_cache() {
        if !HELPERS.is_empty() {
            assert_eq!(helper_cache().is_none(), elevated());
        }
    }

    /// The library's rule for a helper folder, wk_check_helper_dir, against tests/vectors/helper-dirs.json, which Go's
    /// and Java's copies of it are checked against too. Skipped in the published crate, which has no tests/.
    #[test]
    fn only_an_absolute_folder_is_written_to() {
        let path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../tests/vectors/helper-dirs.json");
        let Ok(json) = std::fs::read_to_string(path) else {
            return;
        };
        // One string per line in "accepted" and "refused", with \\ the only escape; one object per line in "lengths".
        let strings = |part: &str| -> Vec<String> {
            let start = json.find(&format!("\"{part}\": [")).expect(part);
            let block = &json[start..start + json[start..].find(']').unwrap()];
            block
                .lines()
                .skip(1) // "accepted": [
                .map(str::trim)
                .filter(|l| l.starts_with('"'))
                .map(|l| l.trim_end_matches(',').trim_matches('"').replace("\\\\", "\\"))
                .collect()
        };
        let mut checked = 0;
        for (part, want) in [("accepted", true), ("refused", false)] {
            for path in strings(part) {
                assert_eq!(is_absolute_folder(Path::new(&path)), want, "{part}: {path}");
                checked += 1;
            }
        }
        let start = json.find("\"lengths\": [").unwrap();
        for line in json[start..]
            .lines()
            .skip(1)
            .take_while(|l| l.trim_start().starts_with('{'))
        {
            let field = |name: &str| {
                let rest = &line[line.find(&format!("\"{name}\": ")).expect(name) + name.len() + 4..];
                rest[..rest.find([',', '}']).unwrap()]
                    .trim()
                    .trim_matches('"')
                    .to_string()
            };
            let path = format!("C:\\{}", field("fill").repeat(field("count").parse().unwrap()));
            assert_eq!(
                is_absolute_folder(Path::new(&path)),
                field("accepted") == "true",
                "{line}"
            );
            checked += 1;
        }
        assert!(checked >= 30, "{checked} cases");
        assert!(!is_absolute_folder(Path::new("C:\\a\0b"))); // a NUL would cut the path short in C
    }

    /// A relative LOCALAPPDATA would put the helpers under the current folder: refused, with nothing written.
    #[test]
    fn a_relative_folder_is_not_written_to() {
        let relative = format!("wk-relative-{}", std::process::id()); // no other run's folder
        let device = format!(r"\\?\{}", std::env::temp_dir().join(&relative).display());
        for base in [&relative, &device] {
            assert!(!Path::new(base).exists(), "{base} is there already");
            assert_eq!(write_helpers_in(Path::new(base)), None);
            assert!(!Path::new(base).exists(), "{base}");
        }
    }

    /// An elevated token, one with uiAccess, and one with a flag that can't be read (None).
    #[test]
    fn ui_access_counts_as_elevated() {
        assert!(!counts_as_elevated(|_| Some(0)));
        // TokenElevation and TokenUIAccess
        for class in [20, 26] {
            assert!(counts_as_elevated(|c| Some(u32::from(c == class))), "{class} set");
            assert!(counts_as_elevated(|c| (c != class).then_some(0)), "{class} unreadable");
        }
    }

    /// The uiAccess flag can be read, and this program doesn't have it; an unreadable token counts as elevated.
    #[cfg(windows)]
    #[test]
    fn the_ui_access_flag_is_read() {
        const UI_ACCESS: u32 = 26; // TokenUIAccess
        let mut token = ptr::null_mut();
        assert_ne!(
            unsafe { OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) },
            0
        );
        let flag = token_flag(token, UI_ACCESS);
        unsafe { CloseHandle(token) };
        assert_eq!(flag, Some(0));
        assert!(counts_as_elevated(|class| token_flag(ptr::null_mut(), class)));
    }

    #[test]
    fn the_helper_timeout_takes_up_to_an_hour() {
        for bad in [Duration::ZERO, Duration::from_millis(3_600_001)] {
            assert_eq!(
                set_helper_timeout(Some(bad)).unwrap_err().kind,
                ErrorKind::InvalidArgument
            );
        }
        set_helper_timeout(Some(Duration::from_secs(3600))).unwrap();
        set_helper_timeout(Some(Duration::from_nanos(1))).unwrap();
        set_helper_timeout(None).unwrap();
    }

    #[cfg(windows)]
    #[test]
    fn a_helper_folder_with_a_nul_is_refused() {
        let err = set_helper_dir(Path::new("C:\\helpers\0\\other")).unwrap_err();
        assert_eq!(err.kind, ErrorKind::InvalidArgument);
        // The library's own refusal comes back too: a device path is never a helper folder.
        let err = set_helper_dir(Path::new("\\\\?\\C:\\helpers")).unwrap_err();
        assert_eq!(err.kind, ErrorKind::InvalidArgument);
    }

    #[test]
    fn errors_map_every_status_and_reason_both_ways() {
        let kinds = [
            (sys::WK_ERR_INVALID_ARGUMENT, ErrorKind::InvalidArgument),
            (sys::WK_ERR_NO_SUCH_PROCESS, ErrorKind::NoSuchProcess),
            (sys::WK_ERR_PERMISSION, ErrorKind::Permission),
            (sys::WK_ERR_NOT_ATTACHED, ErrorKind::NotAttached),
            (sys::WK_ERR_METHOD_UNAVAILABLE, ErrorKind::MethodUnavailable),
            (sys::WK_ERR_SYSTEM, ErrorKind::System),
        ];
        for (status, kind) in kinds {
            let err = Error::new(status, 0, 0, 0);
            assert_eq!(err.kind, kind);
            let expected = text(unsafe { sys::wk_status_string(status) });
            assert_eq!(err.to_string(), format!("windows-kill: {expected}"));
        }
        let reasons = [
            (1, Reason::NotSupported),
            (2, Reason::FlagRequired),
            (3, Reason::HelperMissing),
            (4, Reason::SharedConsole),
            (5, Reason::NoWindow),
            (6, Reason::HelperMismatch),
            (7, Reason::OthersOnConsole),
            (8, Reason::RoutineMismatch),
            (9, Reason::OtherSession),
            (99, Reason::Other(99)),
        ];
        for (raw, reason) in reasons {
            let err = Error::new(sys::WK_ERR_METHOD_UNAVAILABLE, 8, raw, 5);
            assert_eq!(err.reason, Some(reason));
            // The text is the library's own for the same code, so the mapping back to it is checked too.
            let expected = text(unsafe { sys::wk_reason_string(raw) });
            let shown = err.to_string();
            assert!(shown.contains(&format!(": {expected}")), "{shown}");
            assert!(
                shown.contains("(pid 8)") && shown.ends_with("(Windows error 5)"),
                "{shown}"
            );
        }
        let plain = Error::new(sys::WK_ERR_SYSTEM, 0, 0, 0);
        assert_eq!(plain.reason, None);
        assert!(!plain.to_string().contains("pid") && !plain.to_string().contains("Windows error"));
    }

    #[cfg(windows)]
    #[test]
    fn a_missing_process_is_reported() {
        let err = kill(
            0x7FFF_FFF0,
            Signal::Int,
            &Options::new().wait(Duration::from_millis(100)),
        )
        .unwrap_err();
        assert_eq!(err.kind, ErrorKind::NoSuchProcess);
        assert!(err.to_string().contains("pid 2147483632"), "{err}");
    }

    #[cfg(windows)]
    #[test]
    fn match_options_become_the_library_flags() {
        let flags = |m: &Match, all| raw_match(m, all, &mut Default::default()).unwrap().flags;
        let m = Match::new().name("a.exe");
        assert_eq!(flags(&m, false), 0);
        assert_eq!(
            flags(&m.clone().allow_unknown_ancestors(true), false),
            sys::WK_MATCH_ALLOW_UNKNOWN_ANCESTORS
        );
        assert_eq!(
            flags(&m.allow_critical(true), true),
            sys::WK_MATCH_ALL | sys::WK_MATCH_ALLOW_CRITICAL
        );
    }

    #[test]
    fn stop_service_checks_the_name() {
        for name in ["", "a\0b"] {
            let err = stop_service(name, &Options::new()).unwrap_err();
            assert_eq!(err.kind, ErrorKind::InvalidArgument);
        }
    }

    #[cfg(windows)]
    #[test]
    fn a_missing_service_is_reported() {
        let err = stop_service("wk-no-such-service-here", &Options::new()).unwrap_err();
        assert_eq!(err.kind, ErrorKind::NoSuchProcess);
        assert_eq!(err.win32_error, 1060);
    }
}
