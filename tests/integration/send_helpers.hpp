#ifndef WK_TEST_SEND_HELPERS_HPP
#define WK_TEST_SEND_HELPERS_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "windows_kill.h"

namespace wk_test {

/* wk_send / wk_send_handle with the full result returned, as the tests check its fields. */
/* The debug trace's lines while it lives (wk_set_trace); the sends must have WK_FLAG_DEBUG_TRACE. */
class TraceLog {
public:
    struct Line {
        wk_trace_event event;
        std::string text;
    };
    std::vector<Line> lines;

    TraceLog() { wk_set_trace(add, this); }
    ~TraceLog() { wk_set_trace(nullptr, nullptr); }
    TraceLog(const TraceLog&) = delete;
    TraceLog& operator=(const TraceLog&) = delete;

    /* The one line whose text starts with `start` and has these values, no error and no notes. */
    [[nodiscard]] bool has_one(const std::string& start, uint32_t pid, wk_signal sig, uint32_t method,
                               wk_trace_outcome outcome) const {
        int found = 0;
        for (const Line& line : lines) {
            const wk_trace_event& e = line.event;
            found += line.text.rfind(start, 0) == 0 && e.pid == pid && e.signal == sig && e.method == method &&
                             e.outcome == outcome && e.win32_error == 0 && e.notes == 0
                         ? 1
                         : 0;
        }
        return found == 1;
    }

private:
    static void WK_CALL add(const wk_trace_event* event, void* self) {
        static_cast<TraceLog*>(self)->lines.push_back({*event, event->text});
    }
};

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
