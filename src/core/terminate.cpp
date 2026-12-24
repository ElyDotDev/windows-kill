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

Outcome terminate(const Request& request) {
    if (request.sig != WK_SIGKILL || (request.flags & WK_FLAG_ALLOW_TERMINATE) == 0) {
        return {Attempt::NotAttempted, 0,
                request.sig == WK_SIGKILL ? WK_REASON_FLAG_REQUIRED : WK_REASON_NOT_SUPPORTED};
    }

    std::uint32_t error = 0;
    const wk::common::UniqueHandle process{
        static_cast<HANDLE>(open_for(request.pid, request.process, PROCESS_TERMINATE, error))};
    if (!process) {
        return {Attempt::Failed, error};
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
            } else if (WaitForSingleObject(static_cast<HANDLE>(request.process), kExitingWaitMs) == WAIT_OBJECT_0) {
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

Outcome terminate(const Request&) {
    return {Attempt::NotAttempted, 0};
}

} // namespace wk::core

#endif
