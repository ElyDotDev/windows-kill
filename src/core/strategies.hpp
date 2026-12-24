#ifndef WK_CORE_STRATEGIES_HPP
#define WK_CORE_STRATEGIES_HPP

#include <cstdint>

#include "dispatch.hpp"

namespace wk::core {

/*
 * Starts a thread at `address` in `process` (a CtrlRoutine address valid for this process's
 * bitness), passing the Ctrl event type as the thread parameter. Used by KERNEL32_LOOKUP.
 * With `end_after_ms` (CTRL_CLOSE_EVENT and wk_options.close_end_ms), it then waits up to that long
 * for the handler and ends the process if it is still running; `process` then needs SYNCHRONIZE and
 * PROCESS_TERMINATE. Windows only. `process` is a HANDLE.
 */
Outcome inject_at(void* process, std::uintptr_t address, std::uint32_t event, std::uint32_t end_after_ms = 0);

/* Each strategy has the signature Outcome(const Request&). Implementations live in their own files. */
Outcome helper_attach(const Request& request);
Outcome kernel32_lookup(const Request& request);
Outcome window_close(const Request& request);
Outcome terminate(const Request& request);

/* How long `terminate` lets a process finish that can't be ended because it is exiting already. */
constexpr std::uint32_t kExitingWaitMs = 1000;

} // namespace wk::core

#endif
