//! The shared scenarios (tests/vectors/scenarios.json), each a real send through this crate's API. They run where
//! WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs, with
//! --include-ignored); elsewhere they're ignored: a Rust test can't skip itself when it runs. Each runs the target of its own architecture: a caller
//! of another one takes other paths.
#![cfg(windows)]

use std::collections::HashMap;
use std::process::Command;
use std::time::Duration;

use windows_kill::{exists, kill, kill_matching, kill_tree, Match, Method, Options, Signal};

/// One scenario's line as key -> raw value (strings without their quotes). The file keeps each one flat on a line.
fn scenarios(json: &str) -> Vec<HashMap<String, String>> {
    json.lines()
        .map(str::trim)
        .filter(|l| l.starts_with("{\"name\""))
        .map(|l| {
            let body = l.trim_end_matches(',').trim_start_matches('{').trim_end_matches('}');
            body.split(", \"")
                .filter_map(|pair| {
                    let (k, v) = pair.split_once(": ")?;
                    Some((k.trim_matches('"').to_string(), v.trim_matches('"').to_string()))
                })
                .collect()
        })
        .collect()
}

fn kebab(debug: String) -> String {
    let mut out = String::new();
    for (i, c) in debug.chars().enumerate() {
        if c.is_ascii_uppercase() && i > 0 {
            out.push('-');
        }
        out.push(c.to_ascii_lowercase());
    }
    out
}

#[test]
#[ignore = "needs WK_SCENARIO_TARGETS"]
fn every_shared_scenario() {
    let targets = std::env::var("WK_SCENARIO_TARGETS").expect("WK_SCENARIO_TARGETS");
    let arch = if cfg!(target_arch = "x86") {
        "x86"
    } else if cfg!(target_arch = "aarch64") {
        "arm64"
    } else {
        "x64"
    };
    let target = std::path::Path::new(&targets).join(arch).join("wk_scenario_target.exe");
    // Elevated (CI), the crate doesn't unpack its helpers: name the folder they were carried from.
    if let Some(helpers) = option_env!("WINDOWS_KILL_CARRIES_HELPERS") {
        windows_kill::set_helper_dir(std::path::Path::new(helpers)).unwrap();
    }
    let path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../tests/vectors/scenarios.json");
    let all = scenarios(&std::fs::read_to_string(path).expect("read scenarios.json"));
    assert!(all.len() >= 10, "{} scenarios read", all.len());
    let mut failures = Vec::new();
    // A 32-bit build on 64-bit Windows, which a match scenario's wow64 is for.
    let wow64 = std::env::var_os("PROCESSOR_ARCHITEW6432").is_some();
    // No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
    for (n, s) in all.iter().enumerate() {
        let name = &s["name"];
        // A match scenario's variable, made up per run: only its target has it, never this process.
        let nanos = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map_or(0, |d| d.as_nanos());
        let (env_name, env_value) = (format!("WK_SCENARIO_{}_{n}", std::process::id()), format!("{nanos:x}"));
        let mut start = Command::new(&target);
        start.arg(&s["target"]);
        if s["call"] == "match" {
            start.env(&env_name, &env_value);
        }
        let out = start.output().expect("start the target");
        assert!(out.status.success(), "{name}: the target did not start");
        let pid: u32 = String::from_utf8_lossy(&out.stdout).trim().parse().expect("its PID");
        let mut actual: HashMap<&str, String> = HashMap::new();
        if s["call"] == "exists" {
            actual.insert("exists", exists(pid).expect("exists").to_string());
        } else {
            let signal = match s["signal"].as_str() {
                "SIGINT" => Signal::Int,
                "SIGBREAK" => Signal::Break,
                "SIGCLOSE" => Signal::Close,
                "SIGTERM" => Signal::Term,
                "SIGKILL" => Signal::Kill,
                other => panic!("{name}: signal {other}"),
            };
            let mut options = Options::new();
            if let Some(ms) = s.get("wait_ms") {
                options = options.wait(Duration::from_millis(ms.parse().unwrap()));
            }
            if let Some(ms) = s.get("force_after_ms") {
                options = options.force_after(Duration::from_millis(ms.parse().unwrap()));
            }
            if let Some(list) = s.get("methods") {
                let methods: Vec<Method> = list
                    .split(',')
                    .map(|m| match m {
                        "helper" => Method::Helper,
                        "kernel32" => Method::Kernel32,
                        "window" => Method::Window,
                        "terminate" => Method::Terminate,
                        other => panic!("{name}: method {other}"),
                    })
                    .collect();
                options = options.methods(&methods);
            }
            options = options.break_if_ctrl_c_ignored(s.get("break_if_ctrl_c_ignored").is_some_and(|v| v == "true"));
            if s["call"] == "match" {
                let m = Match::new().env_name(&env_name).env_value(&env_value).all(true);
                let (ok, status, pids) = match kill_matching(&m, signal, &options) {
                    Ok(t) => {
                        for p in &t.processes {
                            if !matches!(&p.result, Ok(r) if r.exited == Some(true)) {
                                failures.push(format!("{name}: process {} {:?}", p.pid, p.result));
                            }
                        }
                        (t.ok(), "ok".to_string(), t.processes.iter().map(|p| p.pid).collect())
                    }
                    Err(e) => (false, kebab(format!("{:?}", e.kind)), Vec::new()),
                };
                if wow64 && s.contains_key("wow64") {
                    if status != s["wow64"] {
                        failures.push(format!("{name}: status {status}, not {}", s["wow64"]));
                    }
                    continue;
                }
                actual.insert("count", pids.len().to_string());
                if pids != [pid] {
                    failures.push(format!("{name}: matched {pids:?}, not the target {pid} alone"));
                }
                actual.insert("ok", ok.to_string());
                actual.insert("status", status);
            } else if s["call"] == "tree" {
                options = options.descendants_only(s.get("descendants_only").is_some_and(|v| v == "true"));
                let tree = kill_tree(pid, signal, &options).expect("kill_tree");
                actual.insert("ok", tree.ok().to_string());
                actual.insert("count", tree.processes.len().to_string());
                for p in &tree.processes {
                    if !matches!(&p.result, Ok(r) if r.exited == Some(true)) {
                        failures.push(format!("{name}: process {} {:?}", p.pid, p.result));
                    }
                }
            } else {
                match kill(pid, signal, &options) {
                    Ok(r) => {
                        actual.insert("ok", "true".into());
                        actual.insert("status", if r.requested { "requested" } else { "ok" }.into());
                        actual.insert("method", r.method.map_or("null".into(), |m| kebab(format!("{m:?}"))));
                        actual.insert("exited", r.exited.map_or("null".into(), |e| e.to_string()));
                        actual.insert("forced", r.forced.to_string());
                        actual.insert("ctrl_c_ignored", r.ctrl_c_ignored.to_string());
                        actual.insert("sent_break", r.sent_break.to_string());
                    }
                    Err(e) => {
                        actual.insert("ok", "false".into());
                        actual.insert("status", kebab(format!("{:?}", e.kind)));
                    }
                }
            }
        }
        for key in [
            "ok",
            "status",
            "method",
            "exited",
            "forced",
            "ctrl_c_ignored",
            "sent_break",
            "count",
            "exists",
        ] {
            if let Some(want) = s.get(key) {
                if actual.get(key) != Some(want) {
                    failures.push(format!("{name}: {key} {:?}, not {want}", actual.get(key)));
                }
            }
        }
    }
    assert!(failures.is_empty(), "{failures:#?}");
}

#[test]
fn reads_each_scenario_line() {
    let s = &scenarios(
        r#"    {"name": "a", "call": "kill", "wait_ms": 10, "methods": "helper,kernel32", "exited": null},"#,
    )[0];
    assert_eq!((s["name"].as_str(), s["wait_ms"].as_str()), ("a", "10"));
    assert_eq!(
        (s["methods"].as_str(), s["exited"].as_str()),
        ("helper,kernel32", "null")
    );
}
