/*
 * The 4.x ABI, frozen at 4.0.0: every struct's size and field offsets, every constant's value, and every exported
 * function's name. A change that fails here breaks programs built against an older header: add, never change.
 * A new field goes at a struct's end (its struct_size grows); a new constant or function gets its line here.
 */
#include "windows_kill.h"

#include <stddef.h>
#include <stdio.h>
#if defined(_WIN32)
#  include <windows.h>
#endif

#define FROZEN(expr) _Static_assert(expr, #expr)

/* Every field is 4 bytes on every architecture, enums too, but wk_process_details.started, which is 8. */
FROZEN(sizeof(wk_signal) == 4 && sizeof(wk_status) == 4 && sizeof(wk_reason) == 4 && sizeof(wk_trace_outcome) == 4);

FROZEN(sizeof(wk_options) == 16);
FROZEN(offsetof(wk_options, struct_size) == 0);
FROZEN(offsetof(wk_options, methods) == 4);
FROZEN(offsetof(wk_options, flags) == 8);
FROZEN(offsetof(wk_options, close_end_ms) == 12);

FROZEN(sizeof(wk_result) == 24);
FROZEN(offsetof(wk_result, struct_size) == 0);
FROZEN(offsetof(wk_result, status) == 4);
FROZEN(offsetof(wk_result, method_used) == 8);
FROZEN(offsetof(wk_result, win32_error) == 12);
FROZEN(offsetof(wk_result, reason) == 16);
FROZEN(offsetof(wk_result, notes) == 20);

FROZEN(sizeof(wk_wait_options) == 16);
FROZEN(offsetof(wk_wait_options, struct_size) == 0);
FROZEN(offsetof(wk_wait_options, wait_ms) == 4);
FROZEN(offsetof(wk_wait_options, force_after_ms) == 8);
FROZEN(offsetof(wk_wait_options, tree_flags) == 12);

FROZEN(sizeof(wk_process_result) == 40);
FROZEN(offsetof(wk_process_result, struct_size) == 0);
FROZEN(offsetof(wk_process_result, pid) == 4);
FROZEN(offsetof(wk_process_result, status) == 8);
FROZEN(offsetof(wk_process_result, method_used) == 12);
FROZEN(offsetof(wk_process_result, win32_error) == 16);
FROZEN(offsetof(wk_process_result, reason) == 20);
FROZEN(offsetof(wk_process_result, notes) == 24);
FROZEN(offsetof(wk_process_result, exited) == 28);
FROZEN(offsetof(wk_process_result, forced) == 32);
FROZEN(offsetof(wk_process_result, skipped) == 36);

FROZEN(sizeof(wk_tree_result) == 28);
FROZEN(offsetof(wk_tree_result, struct_size) == 0);
FROZEN(offsetof(wk_tree_result, status) == 4);
FROZEN(offsetof(wk_tree_result, win32_error) == 8);
FROZEN(offsetof(wk_tree_result, count) == 12);
FROZEN(offsetof(wk_tree_result, unopened) == 16);
FROZEN(offsetof(wk_tree_result, entry_size) == 20);
FROZEN(offsetof(wk_tree_result, ok) == 24);

FROZEN(sizeof(wk_method_check) == 12);
FROZEN(offsetof(wk_method_check, check) == 0);
FROZEN(offsetof(wk_method_check, reason) == 4);
FROZEN(offsetof(wk_method_check, win32_error) == 8);

FROZEN(sizeof(wk_explanation) == 88);
FROZEN(offsetof(wk_explanation, struct_size) == 0);
FROZEN(offsetof(wk_explanation, status) == 4);
FROZEN(offsetof(wk_explanation, method) == 8);
FROZEN(offsetof(wk_explanation, win32_error) == 12);
FROZEN(offsetof(wk_explanation, reason) == 16);
FROZEN(offsetof(wk_explanation, notes) == 20);
FROZEN(offsetof(wk_explanation, machine) == 24);
FROZEN(offsetof(wk_explanation, subsystem) == 28);
FROZEN(offsetof(wk_explanation, ignores_ctrl_c) == 32);
FROZEN(offsetof(wk_explanation, others_on_console) == 36);
FROZEN(offsetof(wk_explanation, kernel32) == 40);
FROZEN(offsetof(wk_explanation, helper) == 52);
FROZEN(offsetof(wk_explanation, window) == 64);
FROZEN(offsetof(wk_explanation, terminate) == 76);

/* The structs with pointers, whose sizes differ; a new field goes at the end. */
FROZEN(sizeof(wk_trace_event) == (sizeof(void*) == 8 ? 40 : 32));
FROZEN(offsetof(wk_trace_event, struct_size) == 0);
FROZEN(offsetof(wk_trace_event, pid) == 4);
FROZEN(offsetof(wk_trace_event, signal) == 8);
FROZEN(offsetof(wk_trace_event, method) == 12);
FROZEN(offsetof(wk_trace_event, outcome) == 16);
FROZEN(offsetof(wk_trace_event, win32_error) == 20);
FROZEN(offsetof(wk_trace_event, notes) == 24);
FROZEN(offsetof(wk_trace_event, text) == (sizeof(void*) == 8 ? 32 : 28));
FROZEN(sizeof(wk_match) == WK_MATCH_SIZE_4_0);
FROZEN(WK_MATCH_SIZE_4_0 == (sizeof(void*) == 8 ? 64u : 36u));
FROZEN(offsetof(wk_match, struct_size) == 0);
FROZEN(offsetof(wk_match, flags) == 4);
FROZEN(offsetof(wk_match, port) == 8);
FROZEN(offsetof(wk_match, name) == (sizeof(void*) == 8 ? 16 : 12));
FROZEN(offsetof(wk_match, path) == (sizeof(void*) == 8 ? 24 : 16));
FROZEN(offsetof(wk_match, directory) == (sizeof(void*) == 8 ? 32 : 20));
FROZEN(offsetof(wk_match, command_line) == (sizeof(void*) == 8 ? 40 : 24));
FROZEN(offsetof(wk_match, env_name) == (sizeof(void*) == 8 ? 48 : 28));
FROZEN(offsetof(wk_match, env_value) == (sizeof(void*) == 8 ? 56 : 32));

FROZEN(WK_SIGBREAK == 21);
FROZEN(WK_SIGINT == 2);
FROZEN(WK_SIGCLOSE == 0x101);
FROZEN(WK_SIGSHUTDOWN == 0x102);
FROZEN(WK_SIGKILL == 9);
FROZEN(WK_SIGTERM == 15);
FROZEN(WK_OK == 0);
FROZEN(WK_ERR_INVALID_ARGUMENT == 1);
FROZEN(WK_ERR_NO_SUCH_PROCESS == 2);
FROZEN(WK_ERR_PERMISSION == 3);
FROZEN(WK_ERR_NOT_ATTACHED == 4);
FROZEN(WK_ERR_METHOD_UNAVAILABLE == 5);
FROZEN(WK_ERR_SYSTEM == 6);
FROZEN(WK_REQUESTED == 7);
FROZEN(WK_ERR_BUFFER_TOO_SMALL == 8);
FROZEN(WK_ERR_CANCELLED == 9);
FROZEN(WK_ERR_PROTECTED_MATCH == 10);
FROZEN(WK_ERR_ANCESTORS_UNKNOWN == 11);
FROZEN(WK_ERR_SEVERAL_MATCHES == 12);
FROZEN(WK_MATCH_ALLOW_UNKNOWN_ANCESTORS == 0x00000001u);
FROZEN(WK_MATCH_ALL == 0x00000002u);
FROZEN(WK_MATCH_ALLOW_CRITICAL == 0x00000004u);
FROZEN(WK_REASON_NONE == 0);
FROZEN(WK_REASON_NOT_SUPPORTED == 1);
FROZEN(WK_REASON_FLAG_REQUIRED == 2);
FROZEN(WK_REASON_HELPER_MISSING == 3);
FROZEN(WK_REASON_SHARED_CONSOLE == 4);
FROZEN(WK_REASON_NO_WINDOW == 5);
FROZEN(WK_REASON_HELPER_MISMATCH == 6);
FROZEN(WK_REASON_OTHERS_ON_CONSOLE == 7);
FROZEN(WK_REASON_ROUTINE_MISMATCH == 8);
FROZEN(WK_REASON_OTHER_SESSION == 9);
FROZEN(WK_METHOD_NONE == 0x00u);
FROZEN(WK_METHOD_HELPER_ATTACH == 0x01u);
FROZEN(WK_METHOD_KERNEL32_LOOKUP == 0x02u);
FROZEN(WK_METHOD_WINDOW_CLOSE == 0x10u);
FROZEN(WK_METHOD_TERMINATE == 0x20u);
FROZEN(WK_METHOD_SERVICE_CONTROL == 0x40u);
FROZEN(WK_METHOD_DEFAULT == 0x80000000u);
FROZEN(WK_FLAG_DEBUG_TRACE == 0x00000001u);
FROZEN(WK_FLAG_ALLOW_TERMINATE == 0x00000008u);
FROZEN(WK_FLAG_ALLOW_CONSOLE_WIDE == 0x00000010u);
FROZEN(WK_FLAG_ALLOW_END_SESSION == 0x00000020u);
FROZEN(WK_FLAG_BREAK_IF_CTRL_C_IGNORED == 0x00000040u);
FROZEN(WK_FLAG_CTRL_C_EXIT_CODE == 0x00000080u);
FROZEN(WK_FLAG_ALLOW_THREAD_QUIT == 0x00000100u);
FROZEN(WK_FLAG_ALLOW_CRITICAL == 0x00000200u);
FROZEN(WK_CLOSE_END_MS_MAX == 3600000u);
FROZEN(WK_NOTE_OTHERS_MAY_HAVE_RECEIVED == 0x00000001u);
FROZEN(WK_NOTE_PROCESS_NOT_ENDED == 0x00000002u);
FROZEN(WK_NOTE_CTRL_C_IGNORED == 0x00000004u);
FROZEN(WK_NOTE_SENT_BREAK == 0x00000008u);
FROZEN(WK_NOTE_GUI_PROGRAM == 0x00000010u);
FROZEN(WK_RESULT_SIZE_4_0 == 24u);
FROZEN(WK_WAIT_OPTIONS_SIZE_4_0 == 16u);
FROZEN(WK_PROCESS_RESULT_SIZE_4_0 == 40u);
FROZEN(WK_TREE_RESULT_SIZE_4_0 == 28u); /* with ok, since 4.0.0-beta.24 */
FROZEN(WK_EXPLANATION_SIZE_4_0 == 88u);
FROZEN(WK_CHECK_NOT_TRIED == 0u);
FROZEN(WK_CHECK_PASSED == 1u);
FROZEN(WK_CHECK_UNSURE == 2u);
FROZEN(WK_CHECK_REFUSED == 3u);
FROZEN(WK_TRACE_DELIVERED == 0);
FROZEN(WK_TRACE_NOT_ATTEMPTED == 1);
FROZEN(WK_TRACE_FAILED == 2);
FROZEN(WK_TRACE_REQUESTED == 3);
FROZEN(WK_TRACE_UNKNOWN == 4);
FROZEN(WK_NO_WAIT == 0xFFFFFFFFu);
FROZEN(WK_NO_FORCE == 0xFFFFFFFFu);
FROZEN(WK_MAX_WAIT == 0xFFFFFFFEu);
FROZEN(WK_TREE_DESCENDANTS_ONLY == 0x00000001u);
FROZEN(WK_TREE_END_BATCH_PROMPT == 0x00000002u);
/* wk_check_options, added in 4.0.0-beta.24. */
FROZEN(sizeof(wk_option_check) == WK_OPTION_CHECK_SIZE_4_0);
FROZEN(WK_OPTION_CHECK_SIZE_4_0 == 12u);
FROZEN(offsetof(wk_option_check, problem) == 4);
FROZEN(offsetof(wk_option_check, wait_ms) == 8);
FROZEN(WK_FOR_SEND == 0u);
FROZEN(WK_FOR_TREE == 1u);
FROZEN(WK_OPTION_OK == 0u);
FROZEN(WK_OPTION_SIGNAL == 1u);
FROZEN(WK_OPTION_CALL == 2u);
FROZEN(WK_OPTION_STRUCT_SIZE == 3u);
FROZEN(WK_OPTION_METHODS == 4u);
FROZEN(WK_OPTION_FLAGS == 5u);
FROZEN(WK_OPTION_CLOSE_END_RANGE == 6u);
FROZEN(WK_OPTION_CLOSE_END_SIGNAL == 7u);
FROZEN(WK_OPTION_TREE_FLAGS == 8u);
FROZEN(WK_OPTION_FORCE_WITH_KILL == 9u);
FROZEN(WK_OPTION_WAIT_BELOW_FORCE == 10u);
FROZEN(WK_OPTION_TREE_ONLY == 11u);
FROZEN(WK_OPTION_NOT_FOR_TREE == 12u);
/* wk_get_process_details, added in 4.0.0-beta.26. */
FROZEN(sizeof(wk_process_details) == WK_PROCESS_DETAILS_SIZE_4_0);
FROZEN(WK_PROCESS_DETAILS_SIZE_4_0 == 40u);
FROZEN(offsetof(wk_process_details, struct_size) == 0);
FROZEN(offsetof(wk_process_details, machine) == 4);
FROZEN(offsetof(wk_process_details, subsystem) == 8);
FROZEN(offsetof(wk_process_details, elevated) == 12);
FROZEN(offsetof(wk_process_details, session) == 16);
FROZEN(offsetof(wk_process_details, parent_pid) == 20);
FROZEN(offsetof(wk_process_details, started) == 24);
FROZEN(offsetof(wk_process_details, exited) == 32);
FROZEN(offsetof(wk_process_details, path_size) == 36);
FROZEN(WK_SESSION_UNKNOWN == 0xFFFFFFFFu);
/* wk_escalate, added in 4.0.0-beta.26. */
FROZEN(sizeof(wk_step) == 8);
FROZEN(offsetof(wk_step, sig) == 0);
FROZEN(offsetof(wk_step, wait_ms) == 4);
FROZEN(WK_MAX_STEPS == 16u);

int main(void) {
#if defined(_WIN32)
    /* Exported under these undecorated names. */
    static const char* const kExports[] = {
        "wk_send",
        "wk_send_handle",
        "wk_process_exists",
        "wk_status_string",
        "wk_reason_string",
        "wk_version",
        "wk_version_string",
        "wk_set_helper_dir",
        "wk_set_helper_timeout",
        "wk_open_descendants",
        "wk_open_descendants_handle",
        "wk_close_handles",
        "wk_open_matching",
        "wk_cancel_create",
        "wk_cancel_set",
        "wk_cancel_free",
        "wk_send_wait",
        "wk_send_wait_handle",
        "wk_send_tree",
        "wk_send_tree_handle",
        "wk_free_results",
        "wk_send_matching",
        "wk_stop_service",
        "wk_explain",
        "wk_set_trace",
        "wk_status_name",
        "wk_reason_name",
        "wk_signal_name",
        "wk_method_name",
        "wk_signal_from_name",
        "wk_method_from_name",
        "wk_exit_code",
        /* Added in 4.0.0-beta.24: the checks for PIDs and helper folders found some other way. */
        "wk_check_not_protected",
        "wk_check_helper_dir",
        /* added in 4.0.0-beta.24: the option check */
        "wk_check_options",
        /* Added in 4.0.0-beta.26. */
        "wk_get_process_details",
        "wk_open_process",
        "wk_wait_handles",
        "wk_escalate",
    };
    /* A call, so the import is kept and the DLL is loaded (a static build has none to look up). */
    if (wk_version() != WK_VERSION) {
        return 1;
    }
    const HMODULE dll = GetModuleHandleW(L"windows_kill.dll");
    int missing = 0;
    if (dll != NULL) {
        for (size_t i = 0; i < sizeof kExports / sizeof kExports[0]; ++i) {
            if (GetProcAddress(dll, kExports[i]) == NULL) {
                fprintf(stderr, "FAILED: windows_kill.dll does not export %s\n", kExports[i]);
                ++missing;
            }
        }
    }
    if (missing != 0) {
        return 1;
    }
    printf("ABI matches 4.0.0 (exports %s)\n", dll != NULL ? "checked" : "not checked: static build");
#else
    printf("ABI matches 4.0.0\n");
#endif
    return 0;
}
