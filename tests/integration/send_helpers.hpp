#ifndef WK_TEST_SEND_HELPERS_HPP
#define WK_TEST_SEND_HELPERS_HPP

#include <cstdint>

#include "windows_kill.h"

namespace wk_test {

/* wk_send / wk_send_handle with the full result returned, as the tests check its fields. */
inline wk_result send_pid(uint32_t pid, wk_signal sig, const wk_options* opts) {
    wk_result r{};
    const wk_status status = wk_send(pid, sig, opts, &r);
    if (status != r.status) {
        r.status = -1; /* the returned status must match the filled-in one */
    }
    return r;
}

inline wk_result send_handle(void* process, wk_signal sig, const wk_options* opts) {
    wk_result r{};
    const wk_status status = wk_send_handle(process, sig, opts, &r);
    if (status != r.status) {
        r.status = -1;
    }
    return r;
}

} // namespace wk_test

#endif
