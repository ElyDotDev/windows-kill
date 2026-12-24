//! Real processes: ping in a console of its own. It exits on Ctrl+C; on Ctrl+Break it prints its statistics
//! and goes on, which makes it a process that ignores the signal.
#![cfg(windows)]

use std::os::windows::io::AsHandle;
use std::os::windows::process::CommandExt;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use windows_kill::{
    exists, kill, kill_handle, kill_tree, kill_tree_child, kill_tree_handle, Cancel, ErrorKind, Options, Signal,
};

const CREATE_NEW_CONSOLE: u32 = 0x10;
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// ping for 30 s.
fn ping() -> Child {
    let child = Command::new("ping")
        .args(["-n", "30", "127.0.0.1"])
        .stdout(Stdio::null())
        .creation_flags(CREATE_NEW_CONSOLE)
        .spawn()
        .expect("start ping");
    std::thread::sleep(Duration::from_millis(500)); // its console and Ctrl handler are set up
    child
}

fn end(mut child: Child) {
    let _ = child.kill();
    let _ = child.wait();
}

#[test]
fn ctrl_c_and_the_wait() {
    let child = ping();
    let outcome = kill(child.id(), Signal::Int, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert_eq!(outcome.exited, Some(true));
    assert!(!outcome.forced);
    end(child);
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
    end(child);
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
    end(child);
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
    end(child);
}

#[test]
fn a_tree_skips_its_cmd_and_ends_with_its_child() {
    let child = Command::new("cmd")
        .args(["/d", "/c", "ping -n 30 127.0.0.1 >nul"])
        .creation_flags(CREATE_NEW_CONSOLE)
        .spawn()
        .expect("start cmd");
    std::thread::sleep(Duration::from_millis(1000));
    let tree = kill_tree_child(&child, Signal::Int, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert_eq!(tree.processes.len(), 2, "{tree:?}");
    let (ping, cmd) = (&tree.processes[0], &tree.processes[1]);
    assert_eq!((cmd.pid, cmd.skipped), (child.id(), true));
    assert!(!ping.skipped);
    assert!(tree.ok(), "{tree:?}");
    end(child);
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
    end(child);
}
