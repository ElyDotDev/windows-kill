//! Real processes: ping in a console of its own. It exits on Ctrl+C; on Ctrl+Break it prints its statistics
//! and goes on, which makes it a process that ignores the signal.
#![cfg(windows)]

use std::io::{BufRead, BufReader, Read};
use std::ops::{Deref, DerefMut};
use std::os::windows::io::AsHandle;
use std::os::windows::process::CommandExt;
use std::process::{Child, Command, Stdio};
use std::sync::mpsc;
use std::time::{Duration, Instant};

use windows_kill::{
    clear_trace, exists, explain, find, kill, kill_handle, kill_matching, kill_tree, kill_tree_child, kill_tree_handle,
    set_trace, Cancel, Check, ErrorKind, Match, Method, Options, Signal, TraceOutcome,
};

const CREATE_NEW_CONSOLE: u32 = 0x10;
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// A process a test started. It ends with the test, passed or failed, and so does what it started.
struct Target(Child);

impl Deref for Target {
    type Target = Child;
    fn deref(&self) -> &Child {
        &self.0
    }
}

impl DerefMut for Target {
    fn deref_mut(&mut self) -> &mut Child {
        &mut self.0
    }
}

impl Drop for Target {
    fn drop(&mut self) {
        let _ = kill_tree_child(&self.0, Signal::Kill, &Options::new());
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// Starts ping, or a cmd that runs it, in a console of its own. Returned once ping printed its first reply: it
/// sets its Ctrl handler after its header, the first line that isn't empty, and before that reply.
fn start(program: &str, args: &[&str]) -> Target {
    let child = Command::new(program)
        .args(args)
        .stdout(Stdio::piped())
        .creation_flags(CREATE_NEW_CONSOLE)
        .spawn()
        .unwrap_or_else(|e| panic!("start {program}: {e}"));
    let mut target = Target(child);
    let mut out = BufReader::new(target.stdout.take().unwrap());
    let (sender, receiver) = mpsc::channel();
    std::thread::spawn(move || {
        let lines = out.by_ref().split(b'\n').map_while(Result::ok);
        let replied = lines.filter(|line| line != b"\r").nth(1).is_some();
        let _ = sender.send((replied, out.into_inner()));
    });
    let (replied, out) = receiver
        .recv_timeout(Duration::from_secs(30))
        .expect("ping printed no reply within 30 s");
    assert!(replied, "{program} ended before ping printed a reply");
    target.stdout = Some(out); // left open: ping goes on printing
    target
}

/// ping for 30 s.
fn ping() -> Target {
    start("ping", &["-n", "30", "127.0.0.1"])
}

#[test]
fn ctrl_c_and_the_wait() {
    let child = ping();
    let outcome = kill(child.id(), Signal::Int, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert_eq!(outcome.exited, Some(true));
    assert!(!outcome.forced);
}

#[test]
fn the_trace_goes_to_set_traces_function_on_the_sending_thread() {
    let child = ping();
    let pid = child.id();
    let lines = std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
    let keep = lines.clone();
    set_trace(move |e| {
        if e.pid == pid {
            keep.lock().unwrap().push((e.clone(), std::thread::current().id()));
        }
    });
    let outcome = kill(
        pid,
        Signal::Int,
        &Options::new().trace(true).wait(Duration::from_secs(10)),
    );
    clear_trace();
    let outcome = outcome.unwrap();
    let lines = lines.lock().unwrap();
    let delivered: Vec<_> = lines
        .iter()
        .filter(|(e, _)| e.outcome == TraceOutcome::Delivered)
        .collect();
    assert_eq!(delivered.len(), 1, "{lines:?}");
    assert_eq!(delivered[0].0.method, outcome.method);
    assert_eq!(delivered[0].0.signal, Some(Signal::Int));
    assert!(delivered[0].0.text.starts_with("[windows-kill] method="), "{lines:?}");
    assert!(lines.iter().all(|(_, thread)| *thread == std::thread::current().id()));
}

#[test]
fn shutdown_through_kernel32() {
    let mut child = ping(); // it handles Ctrl+C and Ctrl+Break only: the shutdown event ends it
    let outcome = kill(
        child.id(),
        Signal::Shutdown,
        &Options::new().wait(Duration::from_secs(10)),
    )
    .unwrap();
    assert_eq!(outcome.method, Some(windows_kill::Method::Kernel32));
    assert_eq!(outcome.exited, Some(true));
    assert_eq!(child.wait().unwrap().code(), Some(0xC000013Au32 as i32));
}

#[test]
fn force_after_ends_one_that_ignores_it() {
    let child = ping();
    let began = Instant::now();
    let outcome = kill(
        child.id(),
        Signal::Break,
        &Options::new().force_after(Duration::from_millis(300)),
    )
    .unwrap();
    assert_eq!((outcome.forced, outcome.exited), (true, Some(true)));
    assert!(began.elapsed() < Duration::from_secs(5));
}

#[test]
fn ctrl_c_exit_code_when_forced() {
    let mut child = ping();
    let options = Options::new()
        .force_after(Duration::from_millis(300))
        .ctrl_c_exit_code(true);
    let outcome = kill(child.id(), Signal::Break, &options).unwrap();
    assert_eq!((outcome.forced, outcome.exited), (true, Some(true)));
    assert_eq!(child.wait().unwrap().code(), Some(0xC000013Au32 as i32));
}

#[test]
fn through_a_childs_handle() {
    let child = ping();
    let options = Options::new()
        .wait(Duration::from_secs(5))
        .force_after(Duration::from_millis(300));
    let outcome = kill_handle(child.as_handle(), Signal::Break, &options).unwrap();
    assert_eq!(
        (outcome.pid, outcome.forced, outcome.exited),
        (child.id(), true, Some(true))
    );
}

#[test]
fn cancel_ends_the_wait_and_nothing_is_forced() {
    let mut child = ping();
    let cancel = Cancel::new().unwrap();
    let other = cancel.clone();
    let setter = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(300));
        other.cancel();
    });
    let began = Instant::now();
    let options = Options::new()
        .wait(Duration::from_secs(10))
        .force_after(Duration::from_secs(1))
        .cancel(&cancel);
    let outcome = kill(child.id(), Signal::Break, &options).unwrap();
    setter.join().unwrap();
    assert!(began.elapsed() < Duration::from_millis(900));
    assert_eq!((outcome.forced, outcome.exited), (false, Some(false)));
    std::thread::sleep(Duration::from_millis(1500)); // past force_after
    assert!(
        child.try_wait().unwrap().is_none(),
        "still running: not forced after the cancel"
    );
    // Still cancelled: the next calls send nothing.
    let error = kill(child.id(), Signal::Break, &options).unwrap_err();
    assert_eq!(error.kind, ErrorKind::Cancelled);
    let error = kill_tree(child.id(), Signal::Break, &options).unwrap_err();
    assert_eq!(error.kind, ErrorKind::Cancelled);
}

#[test]
fn a_tree_skips_its_cmd_and_ends_with_its_child() {
    let child = start("cmd", &["/d", "/c", "ping", "-n", "30", "127.0.0.1"]);
    let tree = kill_tree_child(&child, Signal::Int, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert_eq!(tree.processes.len(), 2, "{tree:?}");
    let (ping, cmd) = (&tree.processes[0], &tree.processes[1]);
    assert_eq!((cmd.pid, cmd.skipped), (child.id(), true));
    assert!(!ping.skipped);
    assert!(tree.ok(), "{tree:?}");
}

/// The children an exited process left running are reached through its handle, which a waited-for `Child` keeps.
#[test]
fn a_tree_whose_root_has_exited() {
    let options = Options::new().wait(Duration::from_secs(5));
    for by_handle in [true, false] {
        let mut child = Command::new("cmd")
            .args(["/d", "/c", "start", "/b", "ping", "-n", "30", "127.0.0.1"])
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .expect("start cmd");
        child.wait().unwrap();
        let tree = if by_handle {
            kill_tree_handle(child.as_handle(), Signal::Kill, &options)
        } else {
            kill_tree_child(&child, Signal::Kill, &options)
        }
        .unwrap();
        assert_eq!(tree.processes.len(), 2, "{tree:?}");
        assert_eq!(tree.processes[0].result.as_ref().unwrap().exited, Some(true));
        assert_eq!(tree.processes[1].pid, child.id());
        assert_eq!(
            tree.processes[1].result.as_ref().unwrap_err().kind,
            ErrorKind::NoSuchProcess
        );
        assert!(tree.ok(), "{tree:?}");
    }
}

#[test]
fn a_handle_to_this_process_is_refused() {
    use std::os::windows::io::BorrowedHandle;
    // GetCurrentProcess(), which INVALID_HANDLE_VALUE equals.
    let this = unsafe { BorrowedHandle::borrow_raw(-1isize as _) };
    let error = kill_tree_handle(this, Signal::Int, &Options::new()).unwrap_err();
    assert_eq!(error.kind, ErrorKind::InvalidArgument);
}

#[test]
fn sigkill_ends_it() {
    let mut child = Command::new("ping")
        .args(["-n", "30", "127.0.0.1"])
        .stdout(Stdio::null())
        .creation_flags(CREATE_NO_WINDOW)
        .spawn()
        .unwrap();
    let outcome = kill(child.id(), Signal::Kill, &Options::new().wait(Duration::from_secs(5))).unwrap();
    assert_eq!(outcome.exited, Some(true));
    assert!(child.try_wait().unwrap().is_some());
}

#[test]
fn exists_tells_whether_a_process_exists() {
    assert!(exists(std::process::id()).unwrap());
    assert!(exists(4).unwrap(), "System exists, though this process may not open it");
    assert!(!exists(0x7FFF_FFF0).unwrap());
    assert_eq!(exists(1233).unwrap_err().kind, ErrorKind::InvalidArgument);
}

#[test]
fn explain_says_what_a_send_would_do_and_sends_nothing() {
    let mut child = ping();
    let e = explain(child.id(), Signal::Int, &Options::new());
    let outcome = e.outcome.clone().unwrap();
    assert_eq!(
        (outcome.pid, outcome.method, outcome.exited),
        (child.id(), Some(Method::Kernel32), None)
    );
    assert!(matches!(e.kernel32.check, Check::Passed | Check::Unsure), "{e:?}"); // unsure through a helper (x86)
    assert_eq!(e.terminate.check, Check::NotTried);
    assert_eq!((e.subsystem, e.others_on_console), (3, None));
    assert_ne!(
        e.ignores_ctrl_c,
        Some(true),
        "ping in a console of its own takes Ctrl+C"
    );
    assert_ne!(e.machine, 0);
    let killing = explain(child.id(), Signal::Kill, &Options::new());
    assert_eq!(killing.outcome.unwrap().method, Some(Method::Terminate));
    assert_eq!(killing.terminate.check, Check::Passed);
    let gone = explain(0x7FFF_FFF0, Signal::Int, &Options::new());
    assert_eq!(gone.outcome.unwrap_err().kind, ErrorKind::NoSuchProcess);
    assert_eq!(gone.kernel32.check, Check::NotTried);
    std::thread::sleep(Duration::from_millis(500));
    assert!(child.try_wait().unwrap().is_none(), "nothing was sent");
}

#[test]
fn an_unknown_tree_is_an_error() {
    assert_eq!(
        kill_tree(0x7FFF_FFF0, Signal::Int, &Options::new()).unwrap_err().kind,
        ErrorKind::NoSuchProcess
    );
}

#[test]
fn the_carried_helper_runs() {
    let Some(helpers) = option_env!("WINDOWS_KILL_CARRIES_HELPERS") else {
        // Built without helpers: nothing to check. CI's builds carry them.
        assert!(std::env::var_os("CI").is_none(), "built without helpers");
        return;
    };
    windows_kill::set_helper_dir(std::path::Path::new(helpers)).unwrap();
    let child = ping();
    let options = Options::new()
        .methods(&[windows_kill::Method::Helper])
        .wait(Duration::from_secs(10));
    let outcome = kill(child.id(), Signal::Int, &options).unwrap();
    assert_eq!(
        (outcome.method, outcome.exited),
        (Some(windows_kill::Method::Helper), Some(true))
    );
}

/// cmd.exe running ping, with `token` in its command line, in no console window.
fn with_token(token: &str) -> Target {
    let child = Command::new("cmd")
        .args(["/d", "/c", &format!("ping -n 30 127.0.0.1 >nul & rem {token}")])
        .creation_flags(CREATE_NO_WINDOW)
        .spawn()
        .expect("start cmd");
    Target(child)
}

#[test]
fn find_and_kill_matching_reach_only_the_processes_started_here() {
    // A token only these processes' command lines hold: a search never names a common program.
    let token = format!("wk-match-{}-{:?}", std::process::id(), Instant::now());
    let (one, two) = (with_token(&token), with_token(&token));
    let mut started = vec![one.id(), two.id()];
    started.sort_unstable();
    let search = Match::new().command_line(&token);
    let mut found: Vec<u32> = find(&search).unwrap().processes.iter().map(|p| p.pid).collect();
    found.sort_unstable();
    assert_eq!(found, started);

    let refused = kill_matching(&search, Signal::Kill, &Options::new()).unwrap_err();
    assert_eq!(refused.kind, ErrorKind::SeveralMatches);
    assert!(started.iter().all(|&pid| exists(pid).unwrap()), "nothing was sent");

    let all = search.clone().all(true);
    let killed = kill_matching(&all, Signal::Kill, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert!(killed.ok(), "{killed:?}");
    let mut signaled: Vec<u32> = killed.processes.iter().map(|p| p.pid).collect();
    signaled.sort_unstable();
    assert_eq!(signaled, started);
    assert!(find(&search).unwrap().processes.is_empty());
    let none = kill_matching(&all, Signal::Kill, &Options::new()).unwrap_err();
    assert_eq!(none.kind, ErrorKind::NoSuchProcess);
}
