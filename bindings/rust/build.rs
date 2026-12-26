//! Compiles the windows-kill library (C++20) into the crate, and embeds the helper programs it starts.
//!
//! The sources come from native/ in a published crate, or from the repository two folders up. The helpers
//! (wk-helper-*.exe, signed in a release) come from the folder in WINDOWS_KILL_HELPERS, or from helpers/
//! in a published crate. Without them the crate still builds: the methods that need a helper then report
//! it missing, and the others work.

use std::env;
use std::fs;
use std::path::{Path, PathBuf};

const SOURCES: &[&str] = &[
    "api.cpp",
    "descendants.cpp",
    "matching.cpp",
    "dispatch.cpp",
    "process_util.cpp",
    "helper_attach.cpp",
    "helper_outcome.cpp",
    "kernel32_lookup.cpp",
    "window_close.cpp",
    "terminate.cpp",
    "wait.cpp",
];

fn main() {
    let crate_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let packaged = crate_dir.join("native");
    let root = if packaged.join("include").is_dir() {
        packaged
    } else {
        crate_dir.join("../..")
    };
    let include = root.join("include");
    let core = root.join("src").join("core");
    if !core.join("api.cpp").is_file() {
        panic!("windows-kill: the library's sources are not in {}", root.display());
    }

    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap();
    println!("cargo:rerun-if-env-changed=DOCS_RS"); // else a docs build's output is reused, unlinked
    if env::var_os("DOCS_RS").is_some() {
        embed_helpers(&crate_dir, &target_os); // docs.rs has no C++ compiler; the docs need no library
        return;
    }
    let mut build = cc::Build::new();
    build.cpp(true).std("c++20").include(&include);
    // windows-gnu: libstdc++ linked in, not libstdc++-6.dll, which a machine without MinGW doesn't have.
    let target_env = env::var("CARGO_CFG_TARGET_ENV").unwrap();
    let static_cxx = target_os == "windows" && target_env == "gnu";
    if static_cxx {
        build.cpp_link_stdlib(None);
    }
    for source in SOURCES {
        build.file(core.join(source));
    }
    if target_os == "windows" {
        build.define("_WIN32_WINNT", "0x0A00");
    }
    // cl and clang-cl, not a clang++ for this target. cc doesn't pass it (CMake does): without it, a C++ exception
    // skips the destructors.
    if target_env == "msvc" && build.get_compiler().is_like_msvc() {
        build.flag("/EHsc");
    }
    build.compile("windows_kill");
    if static_cxx {
        let archive = build
            .get_compiler()
            .to_command()
            .arg("-print-file-name=libstdc++.a")
            .output()
            .expect("windows-kill: could not ask the C++ compiler for libstdc++.a");
        let archive = PathBuf::from(String::from_utf8_lossy(&archive.stdout).trim());
        let dir = archive.parent().filter(|_| archive.is_absolute()).unwrap_or_else(|| {
            panic!(
                "windows-kill: the C++ compiler has no libstdc++.a ({})",
                archive.display()
            )
        });
        println!("cargo:rustc-link-search=native={}", dir.display());
        println!("cargo:rustc-link-lib=static:-bundle=stdc++");
    }
    if target_os == "windows" {
        println!("cargo:rustc-link-lib=user32"); // EnumWindows, PostMessageW: WK_SIGTERM's window close
        println!("cargo:rustc-link-lib=advapi32"); // services and tokens; not left to std's own links
    }
    println!("cargo:rerun-if-changed={}", include.display());
    println!("cargo:rerun-if-changed={}", root.join("src").display());

    embed_helpers(&crate_dir, &target_os);
}

/// Writes $OUT_DIR/helpers.rs: `HELPERS`, the helper programs for this target as (name, bytes).
fn embed_helpers(crate_dir: &Path, target_os: &str) {
    println!("cargo:rerun-if-env-changed=WINDOWS_KILL_HELPERS");
    let arch = env::var("CARGO_CFG_TARGET_ARCH").unwrap();
    let names: &[&str] = match (target_os, arch.as_str()) {
        ("windows", "x86_64") => &["wk-helper-x64.exe", "wk-helper-x86.exe"],
        ("windows", "x86") => &["wk-helper-x86.exe"],
        ("windows", "aarch64") => &["wk-helper-arm64.exe"],
        _ => &[],
    };
    let folder = match env::var_os("WINDOWS_KILL_HELPERS") {
        Some(dir) => PathBuf::from(dir),
        None => crate_dir.join("helpers").join(&arch),
    };
    let out = PathBuf::from(env::var("OUT_DIR").unwrap());
    let mut code = String::from("pub(crate) const HELPERS: &[(&str, &[u8])] = &[\n");
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325; // FNV-1a of the names and bytes: other helpers, another folder
    let mut missing = Vec::new();
    for name in names {
        let source = folder.join(name);
        println!("cargo:rerun-if-changed={}", source.display());
        if source.is_file() {
            let copy = out.join(name);
            fs::copy(&source, &copy).expect("copy a helper into OUT_DIR");
            for byte in name.bytes().chain(fs::read(&copy).expect("read a helper")) {
                hash = (hash ^ u64::from(byte)).wrapping_mul(0x0100_0000_01b3);
            }
            code.push_str(&format!(
                "    ({name:?}, include_bytes!({:?})),\n",
                copy.display().to_string()
            ));
        } else {
            missing.push(*name);
        }
    }
    code.push_str("];\n");
    code.push_str(&format!(
        "pub(crate) const HELPERS_HASH: &str = \"{:012x}\";\n",
        hash >> 16
    ));
    fs::write(out.join("helpers.rs"), code).expect("write helpers.rs");
    if missing.is_empty() && !names.is_empty() {
        // The tests then send through them, from this folder: an elevated test run doesn't unpack them.
        // set_helper_dir takes absolute paths only. Not canonicalize: its \\?\ prefix (\\?\UNC\ on a share) is refused.
        // A relative folder was read relative to this script's working directory, so it is joined to that.
        let absolute = env::current_dir().map_or_else(|_| folder.clone(), |dir| dir.join(&folder));
        println!("cargo:rustc-env=WINDOWS_KILL_CARRIES_HELPERS={}", absolute.display());
    }
    if !missing.is_empty() {
        println!(
            "cargo:warning=windows-kill: no {} in {} (set WINDOWS_KILL_HELPERS): the methods that need a helper \
             will report it missing",
            missing.join(", "),
            folder.display()
        );
    }
}
