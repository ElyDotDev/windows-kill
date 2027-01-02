//! The C API (include/windows_kill.h), as the library compiled by build.rs exports it.

#![allow(non_camel_case_types, dead_code)]

use std::os::raw::{c_char, c_void};

pub type wk_status = i32;
pub type wk_signal = i32;
pub type wk_reason = i32;
/// The C wchar_t: a UTF-16 code unit on Windows, 32 bits elsewhere (where the crate's tests call wk_check_helper_dir).
#[cfg(windows)]
pub type wchar_t = u16;
#[cfg(not(windows))]
pub type wchar_t = u32;

pub const WK_OK: wk_status = 0;
pub const WK_ERR_INVALID_ARGUMENT: wk_status = 1;
pub const WK_ERR_NO_SUCH_PROCESS: wk_status = 2;
pub const WK_ERR_PERMISSION: wk_status = 3;
pub const WK_ERR_NOT_ATTACHED: wk_status = 4;
pub const WK_ERR_METHOD_UNAVAILABLE: wk_status = 5;
pub const WK_ERR_SYSTEM: wk_status = 6;
pub const WK_REQUESTED: wk_status = 7;
pub const WK_ERR_BUFFER_TOO_SMALL: wk_status = 8;
pub const WK_ERR_CANCELLED: wk_status = 9;
pub const WK_ERR_PROTECTED_MATCH: wk_status = 10;
pub const WK_ERR_ANCESTORS_UNKNOWN: wk_status = 11;
pub const WK_ERR_SEVERAL_MATCHES: wk_status = 12;

pub const WK_SIGBREAK: wk_signal = 21;
pub const WK_SIGINT: wk_signal = 2;
pub const WK_SIGCLOSE: wk_signal = 0x101;
pub const WK_SIGSHUTDOWN: wk_signal = 0x102;
pub const WK_SIGKILL: wk_signal = 9;
pub const WK_SIGTERM: wk_signal = 15;

pub const WK_METHOD_HELPER_ATTACH: u32 = 0x01;
pub const WK_METHOD_KERNEL32_LOOKUP: u32 = 0x02;
pub const WK_METHOD_WINDOW_CLOSE: u32 = 0x10;
pub const WK_METHOD_TERMINATE: u32 = 0x20;
pub const WK_METHOD_SERVICE_CONTROL: u32 = 0x40;
pub const WK_METHOD_DEFAULT: u32 = 0x8000_0000;

pub const WK_FLAG_DEBUG_TRACE: u32 = 0x01;
pub const WK_FLAG_ALLOW_TERMINATE: u32 = 0x08;
pub const WK_FLAG_ALLOW_CONSOLE_WIDE: u32 = 0x10;
pub const WK_FLAG_ALLOW_END_SESSION: u32 = 0x20;
pub const WK_FLAG_BREAK_IF_CTRL_C_IGNORED: u32 = 0x40;
pub const WK_FLAG_CTRL_C_EXIT_CODE: u32 = 0x80;
pub const WK_FLAG_ALLOW_THREAD_QUIT: u32 = 0x100;
pub const WK_FLAG_ALLOW_CRITICAL: u32 = 0x200;

pub const WK_NOTE_OTHERS_MAY_HAVE_RECEIVED: u32 = 0x01;
pub const WK_NOTE_PROCESS_NOT_ENDED: u32 = 0x02;
pub const WK_NOTE_CTRL_C_IGNORED: u32 = 0x04;
pub const WK_NOTE_SENT_BREAK: u32 = 0x08;
pub const WK_NOTE_GUI_PROGRAM: u32 = 0x10;

pub const WK_NO_WAIT: u32 = 0xFFFF_FFFF;
pub const WK_NO_FORCE: u32 = 0xFFFF_FFFF;
pub const WK_MAX_WAIT: u32 = 0xFFFF_FFFE;
pub const WK_TREE_DESCENDANTS_ONLY: u32 = 0x01;
pub const WK_TREE_END_BATCH_PROMPT: u32 = 0x02;
pub const WK_CLOSE_END_MS_MAX: u32 = 3_600_000;
pub const WK_FOR_SEND: u32 = 0; // wk_check_options' call, added in 4.0.0-beta.24
pub const WK_MATCH_ALLOW_UNKNOWN_ANCESTORS: u32 = 0x01;
pub const WK_MATCH_ALL: u32 = 0x02;
pub const WK_MATCH_ALLOW_CRITICAL: u32 = 0x04;

#[repr(C)]
pub struct wk_match {
    pub struct_size: u32,
    pub flags: u32,
    pub port: u32,
    pub name: *const u16,
    pub path: *const u16,
    pub directory: *const u16,
    pub command_line: *const u16,
    pub env_name: *const u16, // added in 4.0.0-beta.24, as part of the 4.0 layout
    pub env_value: *const u16,
}

#[repr(C)]
pub struct wk_options {
    pub struct_size: u32,
    pub methods: u32,
    pub flags: u32,
    pub close_end_ms: u32,
}

#[repr(C)]
pub struct wk_wait_options {
    pub struct_size: u32,
    pub wait_ms: u32,
    pub force_after_ms: u32,
    pub tree_flags: u32,
}

#[repr(C)]
#[derive(Default)]
pub struct wk_result {
    pub struct_size: u32,
    pub status: wk_status,
    pub method_used: u32,
    pub win32_error: u32,
    pub reason: wk_reason,
    pub notes: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct wk_process_result {
    pub struct_size: u32,
    pub pid: u32,
    pub status: wk_status,
    pub method_used: u32,
    pub win32_error: u32,
    pub reason: wk_reason,
    pub notes: u32,
    pub exited: i32,
    pub forced: u32,
    pub skipped: u32,
}

#[repr(C)]
#[derive(Default)]
pub struct wk_tree_result {
    pub struct_size: u32,
    pub status: wk_status,
    pub win32_error: u32,
    pub count: u32,
    pub unopened: u32,
    pub entry_size: u32,
    pub ok: u32, // 4.0.0-beta.24
}

pub type wk_check = u32;
pub const WK_CHECK_NOT_TRIED: wk_check = 0;
pub const WK_CHECK_PASSED: wk_check = 1;
pub const WK_CHECK_UNSURE: wk_check = 2;
pub const WK_CHECK_REFUSED: wk_check = 3;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct wk_method_check {
    pub check: wk_check,
    pub reason: wk_reason,
    pub win32_error: u32,
}

#[repr(C)]
#[derive(Default)]
pub struct wk_explanation {
    pub struct_size: u32,
    pub status: wk_status,
    pub method: u32,
    pub win32_error: u32,
    pub reason: wk_reason,
    pub notes: u32,
    pub machine: u32,
    pub subsystem: u32,
    pub ignores_ctrl_c: i32,
    pub others_on_console: i32,
    pub kernel32: wk_method_check,
    pub helper: wk_method_check,
    pub window: wk_method_check,
    pub terminate: wk_method_check,
}

pub type wk_trace_outcome = i32;
pub const WK_TRACE_DELIVERED: wk_trace_outcome = 0;
pub const WK_TRACE_NOT_ATTEMPTED: wk_trace_outcome = 1;
pub const WK_TRACE_FAILED: wk_trace_outcome = 2;
pub const WK_TRACE_REQUESTED: wk_trace_outcome = 3;
pub const WK_TRACE_UNKNOWN: wk_trace_outcome = 4;

#[repr(C)]
pub struct wk_trace_event {
    pub struct_size: u32,
    pub pid: u32,
    pub signal: wk_signal,
    pub method: u32,
    pub outcome: wk_trace_outcome,
    pub win32_error: u32,
    pub notes: u32,
    pub text: *const c_char,
}

pub type wk_trace_fn = Option<unsafe extern "C" fn(event: *const wk_trace_event, context: *mut c_void)>;

#[repr(C)]
pub struct wk_cancel {
    _private: [u8; 0],
}

// __cdecl on 32-bit Windows (WK_CALL), which is what "C" means there.
extern "C" {
    pub fn wk_send_wait(
        pid: u32,
        sig: wk_signal,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        cancel: *mut wk_cancel,
        result: *mut wk_process_result,
    ) -> wk_status;
    pub fn wk_send_wait_handle(
        process: *mut c_void,
        sig: wk_signal,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        cancel: *mut wk_cancel,
        result: *mut wk_process_result,
    ) -> wk_status;
    pub fn wk_send_tree(
        pid: u32,
        sig: wk_signal,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        cancel: *mut wk_cancel,
        entries: *mut *mut wk_process_result,
        result: *mut wk_tree_result,
    ) -> wk_status;
    pub fn wk_send_tree_handle(
        process: *mut c_void,
        sig: wk_signal,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        cancel: *mut wk_cancel,
        entries: *mut *mut wk_process_result,
        result: *mut wk_tree_result,
    ) -> wk_status;
    pub fn wk_stop_service(
        name: *const u16,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        cancel: *mut wk_cancel,
        result: *mut wk_process_result,
    ) -> wk_status;
    pub fn wk_process_exists(pid: u32, result: *mut wk_result) -> wk_status;
    pub fn wk_explain(pid: u32, sig: wk_signal, opts: *const wk_options, explanation: *mut wk_explanation)
        -> wk_status;
    pub fn wk_open_matching(
        m: *const wk_match,
        handles: *mut *mut c_void,
        capacity: u32,
        count: *mut u32,
        unopened: *mut u32,
    ) -> wk_status;
    pub fn wk_send_matching(
        m: *const wk_match,
        sig: wk_signal,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        cancel: *mut wk_cancel,
        entries: *mut *mut wk_process_result,
        result: *mut wk_tree_result,
    ) -> wk_status;
    pub fn wk_free_results(entries: *mut wk_process_result);
    pub fn wk_cancel_create() -> *mut wk_cancel;
    pub fn wk_cancel_set(cancel: *mut wk_cancel);
    pub fn wk_cancel_free(cancel: *mut wk_cancel);
    pub fn wk_set_helper_dir(directory: *const u16) -> wk_status;
    pub fn wk_set_helper_timeout(ms: u32) -> wk_status;
    pub fn wk_check_helper_dir(directory: *const wchar_t) -> wk_status;
    // Added in 4.0.0-beta.24. `check` is a wk_option_check; only NULL is passed, for the status alone.
    pub fn wk_check_options(
        sig: wk_signal,
        opts: *const wk_options,
        wait: *const wk_wait_options,
        call: u32,
        check: *mut c_void,
    ) -> wk_status;
    pub fn wk_set_trace(f: wk_trace_fn, context: *mut c_void);
    pub fn wk_version_string() -> *const c_char;
    pub fn wk_status_string(status: wk_status) -> *const c_char;
    pub fn wk_reason_string(reason: wk_reason) -> *const c_char;
}
