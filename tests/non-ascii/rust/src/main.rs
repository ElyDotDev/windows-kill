//! Sends Ctrl+C to the PID given, by the helper alone, and waits up to 5 s for it to exit. With a folder, uses the
//! helpers there (set_helper_dir) instead of the ones it carries. Usage: probe-rust <pid> [helper folder]
//! Exits with 0 only if the helper delivered it and the process exited.
use std::{env, path::PathBuf, process::exit, time::Duration};
use windows_kill::{kill, set_helper_dir, Method, Options, Signal};

fn main() {
    let mut args = env::args_os().skip(1);
    let pid: u32 = args.next().unwrap().to_str().unwrap().parse().unwrap();
    if let Some(dir) = args.next() {
        set_helper_dir(&PathBuf::from(dir)).expect("set_helper_dir");
    }
    let options = Options::new().methods(&[Method::Helper]).wait(Duration::from_secs(5));
    let r = kill(pid, Signal::Int, &options);
    println!("{r:?}");
    let ok = matches!(&r, Ok(r) if r.method == Some(Method::Helper) && r.exited == Some(true));
    exit(if ok { 0 } else { 1 });
}
