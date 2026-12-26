#ifndef WK_CORE_STRATEGIES_HPP
#define WK_CORE_STRATEGIES_HPP

#include <cstdint>

#include "dispatch.hpp"

namespace wk::core {

/* Each strategy has the signature Outcome(const Request&). Implementations live in their own files. */
Outcome helper_attach(const Request& request);
Outcome kernel32_lookup(const Request& request);
Outcome window_close(const Request& request);
Outcome terminate(const Request& request);

/*
 * Each one's checks alone, for wk_explain: they look, and never send, post, or start a process or a thread. The send
 * above makes the same checks through the same code before it goes on. Delivered or Requested: the send would be tried,
 * `unsure` if only that tells whether it works. Any other outcome is the one the send would have.
 */
Outcome helper_attach_check(const Request& request);
Outcome kernel32_lookup_check(const Request& request);
Outcome window_close_check(const Request& request);
Outcome terminate_check(const Request& request);

/* How long `terminate` lets a process finish that can't be ended because it is exiting already. */
constexpr std::uint32_t kExitingWaitMs = 1000;

} // namespace wk::core

#endif
