#ifndef WK_COMMON_CONSOLE_JOIN_HPP
#define WK_COMMON_CONSOLE_JOIN_HPP

#include <algorithm>
#include <vector>

namespace wk::common {

/*
 * True if `after` holds a PID that `before` doesn't: a process joined the console between the two
 * listings. Compared by PID, not by count: the target may have exited while another process joined,
 * which leaves the count the same.
 *
 * Conservative: a process that joined just after the event was dispatched is flagged too, though it
 * wasn't signaled. One case it can't see: a listed process exits and a new one gets the same PID and
 * joins, all within the helper's delivery wait. Windows doesn't reuse PIDs that quickly.
 */
template <typename Pid>
bool others_joined(const std::vector<Pid>& before, const std::vector<Pid>& after) {
    for (const Pid pid : after) {
        if (std::find(before.begin(), before.end(), pid) == before.end()) {
            return true;
        }
    }
    return false;
}

} // namespace wk::common

#endif
