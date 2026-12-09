//! Real processes: ping (which exits on Ctrl+C) in a console of its own.
#![cfg(windows)]

use std::os::windows::io::AsHandle;
use std::os::windows::process::CommandExt;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use windows_kill::{kill, kill_handle, kill_tree, Cancel, ErrorKind, Options, Signal};

const CREATE_NEW_CONSOLE: u32 = 0x10;
const CREATE_NEW_PROCESS_GROUP: u32 = 0x200;
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// ping for 30 s. With `ignores_ctrl_c`, in a new process group, where Ctrl+C is off: it is delivered, and
/// nothing happens.
fn ping(ignores_ctrl_c: bool) -> Child {
    let flags = CREATE_NEW_CONSOLE | if ignores_ctrl_c { CREATE_NEW_PROCESS_GROUP } else { 0 };
    let child = Command::new("ping")
        .args(["-n", "30", "127.0.0.1"])
        .stdout(Stdio::null())
        .creation_flags(flags)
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
    let child = ping(false);
    let outcome = kill(child.id(), Signal::Int, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert_eq!(outcome.exited, Some(true));
    assert!(!outcome.forced);
    end(child);
}

#[test]
fn force_after_ends_one_that_ignores_it() {
    let child = ping(true);
    let began = Instant::now();
    let outcome = kill(child.id(), Signal::Int, &Options::new().force_after(Duration::from_millis(300))).unwrap();
    assert_eq!((outcome.forced, outcome.exited), (true, Some(true)));
    assert!(began.elapsed() < Duration::from_secs(5));
    end(child);
}

#[test]
fn through_a_childs_handle() {
    let child = ping(true);
    let options = Options::new().wait(Duration::from_secs(5)).force_after(Duration::from_millis(300));
    let outcome = kill_handle(child.as_handle(), Signal::Int, &options).unwrap();
    assert_eq!((outcome.pid, outcome.forced, outcome.exited), (child.id(), true, Some(true)));
    end(child);
}

#[test]
fn cancel_ends_the_wait_and_nothing_is_forced() {
    let mut child = ping(true);
    let cancel = Cancel::new().unwrap();
    let other = cancel.clone();
    let setter = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(300));
        other.cancel();
    });
    let began = Instant::now();
    let options = Options::new().wait(Duration::from_secs(10)).force_after(Duration::from_secs(1)).cancel(&cancel);
    let outcome = kill(child.id(), Signal::Int, &options).unwrap();
    setter.join().unwrap();
    assert!(began.elapsed() < Duration::from_millis(900));
    assert_eq!((outcome.forced, outcome.exited), (false, Some(false)));
    std::thread::sleep(Duration::from_millis(1500)); // past force_after
    assert!(child.try_wait().unwrap().is_none(), "still running: not forced after the cancel");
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
    let tree = kill_tree(child.id(), Signal::Int, &Options::new().wait(Duration::from_secs(10))).unwrap();
    assert_eq!(tree.processes.len(), 2, "{tree:?}");
    let (ping, cmd) = (&tree.processes[0], &tree.processes[1]);
    assert_eq!((cmd.pid, cmd.skipped), (child.id(), true));
    assert!(!ping.skipped);
    assert!(tree.ok(), "{tree:?}");
    end(child);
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
fn an_unknown_tree_is_an_error() {
    assert_eq!(kill_tree(0x7FFF_FFF0, Signal::Int, &Options::new()).unwrap_err().kind, ErrorKind::NoSuchProcess);
}

#[test]
fn the_carried_helper_runs() {
    if option_env!("WINDOWS_KILL_HELPERS").is_none() {
        return; // built without helpers: nothing to check
    }
    let child = ping(false);
    let options = Options::new().methods(&[windows_kill::Method::Helper]).wait(Duration::from_secs(10));
    let outcome = kill(child.id(), Signal::Int, &options).unwrap();
    assert_eq!((outcome.method, outcome.exited), (Some(windows_kill::Method::Helper), Some(true)));
    end(child);
}
