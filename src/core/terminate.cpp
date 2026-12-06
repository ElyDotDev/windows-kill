/*
 * TERMINATE delivery method (Windows only). Used for WK_SIGKILL, and only with WK_FLAG_ALLOW_TERMINATE.
 *
 * TerminateProcess ends the target at once. It runs no cleanup and doesn't end the target's
 * children. The exit code is 1.
 */
#include "strategies.hpp"

#if defined(_WIN32)

#include <windows.h>

#include "process_util.hpp"

#include "../common/unique_handle.hpp"

namespace wk::core {

Outcome terminate(const Request& request) {
    if (request.sig != WK_SIGKILL || (request.flags & WK_FLAG_ALLOW_TERMINATE) == 0) {
        return {Attempt::NotAttempted, 0, request.sig == WK_SIGKILL ? WK_REASON_FLAG_REQUIRED : WK_REASON_NOT_SUPPORTED};
    }

    std::uint32_t error = 0;
    const wk::common::UniqueHandle process{
        static_cast<HANDLE>(open_for(request.pid, request.process, PROCESS_TERMINATE, error))};
    if (!process) {
        return {Attempt::Failed, error};
    }
    if (!TerminateProcess(process.get(), 1)) {
        return {Attempt::Failed, GetLastError()};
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
