//! Rust probe. Usage: probe-rust default|tokio|ctrlc
#![cfg(windows)]

use std::{env, fs, io::Write, process::exit, thread::sleep, time::Duration};

fn log(text: &str) {
    let path = env::var("PROBE_LOG").unwrap();
    let mut file = fs::OpenOptions::new().append(true).create(true).open(path).unwrap();
    writeln!(file, "{text}").unwrap();
}

/// Listens for one of tokio's Windows events; each has a type of its own.
macro_rules! listen {
    ($runtime:expr, $($name:ident),+) => {$(
        let mut event = tokio::signal::windows::$name().unwrap();
        $runtime.spawn(async move {
            event.recv().await;
            log(concat!("tokio ", stringify!($name)));
            exit(0);
        });
    )+};
}

fn main() {
    let runtime = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(1)
        .enable_all()
        .build()
        .unwrap();
    match env::args().nth(1).as_deref() {
        Some("tokio") => {
            let _guard = runtime.enter();
            listen!(runtime, ctrl_c, ctrl_break, ctrl_close, ctrl_shutdown);
        }
        Some("ctrlc") => ctrlc::set_handler(|| {
            log("ctrlc handler");
            exit(0);
        })
        .unwrap(),
        _ => {}
    }
    fs::write(env::var("PROBE_LOG").unwrap() + ".ready", "").unwrap();
    sleep(Duration::from_secs(15));
    log("slept to the end");
}
