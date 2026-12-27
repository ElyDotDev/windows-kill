/*
 * TERMINATE delivery method (Windows only). Used for WK_SIGKILL, and only with WK_FLAG_ALLOW_TERMINATE.
 *
 * TerminateProcess ends the target at once. It runs no cleanup and doesn't end the target's
 * children. The exit code is 1, or STATUS_CONTROL_C_EXIT with WK_FLAG_CTRL_C_EXIT_CODE.
 */
#include "strategies.hpp"

#if defined(_WIN32)

#  include <windows.h>

#  include "process_util.hpp"

#  include "../common/unique_handle.hpp"

namespace wk::core {

namespace {

/* What comes before TerminateProcess, for a send and an explanation. Delivered: `process` may be ended. */
Outcome check(const Request& request, wk::common::UniqueHandle& process) {
    if (request.sig != WK_SIGKILL || (request.flags & WK_FLAG_ALLOW_TERMINATE) == 0) {
        return {Attempt::NotAttempted, 0,
                request.sig == WK_SIGKILL ? WK_REASON_FLAG_REQUIRED : WK_REASON_NOT_SUPPORTED};
    }

    std::uint32_t error = 0;
    process.reset(static_cast<HANDLE>(open_for(request.pid, request.process, PROCESS_TERMINATE, error)));
    return process ? Outcome{Attempt::Delivered, 0} : Outcome{Attempt::Failed, error};
}

/*
 * True if `process`, the call's handle, exits within `ms`. A target that refused SYNCHRONIZE leaves a handle that can't
 * be waited on: then target_exited asks every few milliseconds.
 */
bool exits_within(void* process, DWORD ms) {
    const DWORD waited = WaitForSingleObject(static_cast<HANDLE>(process), ms);
    if (waited != WAIT_FAILED) {
        return waited == WAIT_OBJECT_0;
    }
    constexpr DWORD kPollMs = 10;
    for (const ULONGLONG end = GetTickCount64() + ms; !target_exited(process); Sleep(kPollMs)) {
        if (GetTickCount64() >= end) {
            return false;
        }
    }
    return true;
}

} // namespace

Outcome terminate_check(const Request& request) {
    wk::common::UniqueHandle process;
    return check(request, process);
}

Outcome terminate(const Request& request) {
    wk::common::UniqueHandle process;
    if (const Outcome checked = check(request, process); checked.attempt != Attempt::Delivered) {
        return checked;
    }
    const UINT code = (request.flags & WK_FLAG_CTRL_C_EXIT_CODE) != 0 ? static_cast<UINT>(STATUS_CONTROL_C_EXIT) : 1;
    if (!TerminateProcess(process.get(), code)) {
        const DWORD refused = GetLastError();
        /*
         * The right to end it was granted above, so access denied now means that it is exiting already. Given time to
         * finish, it is reported as gone (see dispatch), not as one that may not be ended.
         */
        if (refused == ERROR_ACCESS_DENIED && request.process != nullptr) {
            if (request.exiting != nullptr) {
                *request.exiting = true;
            } else if (exits_within(request.process, kExitingWaitMs)) {
                return {Attempt::Failed, 0};
            }
        }
        return {Attempt::Failed, refused};
    }
    return {Attempt::Delivered, 0};
}

} // namespace wk::core

#else

namespace wk::core {

Outcome terminate_check(const Request&) {
    return {Attempt::NotAttempted, 0};
}
Outcome terminate(const Request&) {
    return {Attempt::NotAttempted, 0};
}

} // namespace wk::core

#endif
