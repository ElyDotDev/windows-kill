/*
 * HELPER_ATTACH delivery method (Windows only).
 *
 * Launches the helper in console mode, which attaches to the target's console and generates the
 * Ctrl event. The helper is a separate process, so the caller's console is never touched. Windows
 * delivers the event to every process on that console, so the helper refuses when any other
 * process is on it, unless WK_FLAG_ALLOW_CONSOLE_WIDE is set (console-wide mode).
 */
#include "strategies.hpp"

#include "helper_outcome.hpp"
#include "process_util.hpp"

#include "../common/helper_codes.hpp"

#if defined(_WIN32)

#  include <windows.h>

#  include <string>

namespace wk::core {

namespace {

/* What comes before the helper is started, for a send and an explanation. Delivered: nothing is in the way. */
Outcome check(const Request& request) {
    if (!is_ctrl_signal(request.sig)) {
        /* Only Ctrl+C and Ctrl+Break may use this path. Any other signal sent here would become Ctrl+C. */
        return {Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
    }
    return {Attempt::Delivered, 0};
}

} // namespace

Outcome helper_attach_check(const Request& request) {
    Outcome checked = check(request);
    if (checked.attempt == Attempt::Delivered) {
        checked = helper_present(HelperProgram::Native);
        checked.unsure = true; /* the target's console, and who is on it, is seen only from that console */
    }
    return checked;
}

Outcome helper_attach(const Request& request) {
    if (const Outcome checked = check(request); checked.attempt != Attempt::Delivered) {
        return checked;
    }

    /* "console" refuses when other processes share the target's console; "console-wide" allows it. */
    const wchar_t* mode = (request.flags & WK_FLAG_ALLOW_CONSOLE_WIDE) != 0 ? L"console-wide " : L"console ";
    const std::wstring args =
        mode + std::to_wstring(request.pid) + L" " +
        std::to_wstring(request.sig == WK_SIGBREAK ? wk::common::kHelperEventBreak : wk::common::kHelperEventCtrlC) +
        L" " + std::to_wstring(GetCurrentProcessId());

    return helper_run_outcome(run_helper(HelperProgram::Native, args));
}

} // namespace wk::core

#else

namespace wk::core {

Outcome helper_attach_check(const Request&) {
    return {Attempt::NotAttempted, 0};
}
Outcome helper_attach(const Request&) {
    return {Attempt::NotAttempted, 0};
}

} // namespace wk::core

#endif
