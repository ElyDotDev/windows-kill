/*
 * The command line's text for results that no test can bring about: a tree entry with PID 0 (a forced end that
 * couldn't look for later children), SIGTERM's failure for a window in another session (WK_REASON_OTHER_SESSION, which
 * needs a second Windows session), a critical process refused (never signaled, even in a test), and, with the argument
 * "service", a service stop whose wait failed after its process was ended at --force-after; with "match x", a search's
 * match that exited before its signal. CTest compares the output. With "escalate x y z [json]", --escalate's text or
 * JSON for made-up steps, which Python's test_the_command_reports_an_escalation has too; with one more argument
 * (Windows), a call that failed. With "read the times", it checks parse_ms instead, and the exit code says whether it
 * passed.
 */
#define main wk_cli_main
#define wmain wk_cli_wmain
#include "../cli/windows_kill_cli.cpp" // NOLINT(bugprone-suspicious-include): to call its print functions
#undef main
#undef wmain

/* parse_ms with --wait's limits (0 to an hour), then with --helper-timeout's (from 1). Returns how many were wrong. */
int check_times() {
    struct Time {
        const char* text;
        long ms; /* -1: refused */
    };
    static constexpr Time kTimes[] = {
        {"0", 0},
        {"1500", 1500},
        {"3600000", 3600000},
        {"500ms", 500},
        {"3600000ms", 3600000},
        {"0s", 0},
        {"30s", 30000},
        {"3600s", 3600000},
        {"5m", 300000},
        {"60m", 3600000},
        {"007s", 7000},
        {"3600001", -1},
        {"3600001ms", -1},
        {"3601s", -1},
        {"61m", -1},
        {"4294968s", -1},
        {"999999999m", -1},
        {"71583m", -1},
        {"0000000001", -1},
        {"99999999999999999999s", -1},
        {"", -1},
        {"ms", -1},
        {"s", -1},
        {"m", -1},
        {"1h", -1},
        {"1d", -1},
        {"1S", -1},
        {"1M", -1},
        {"1sec", -1},
        {"1mss", -1},
        {"1m30s", -1},
        {"1.5s", -1},
        {"1,5s", -1},
        {"-1", -1},
        {"-1s", -1},
        {"+1s", -1},
        {" 1s", -1},
        {"1 s", -1},
        {"1s ", -1},
        {"0x1s", -1},
        {"\xEF\xBC\x91s", -1}, /* a fullwidth 1 */
    };
    int wrong = 0;
    for (const Time& t : kTimes) {
        for (const unsigned long min : {0UL, 1UL}) {
            const bool taken = t.ms >= static_cast<long>(min);
            unsigned long ms = 12345; /* left as it is when refused */
            if (parse_ms(t.text, min, kMaxWaitMs, ms) != taken ||
                ms != (taken ? static_cast<unsigned long>(t.ms) : 12345UL)) {
                std::printf("parse_ms(\"%s\") from %lu: wrong, value %lu\n", t.text, min, ms);
                ++wrong;
            }
        }
    }
    return wrong;
}

/* A step's result: struct_size 0, "not run", unless it is made here. */
wk_process_result ran(uint32_t pid, wk_status status, int32_t exited) {
    wk_process_result r{};
    r.struct_size = sizeof(r);
    r.pid = pid;
    r.status = status;
    r.method_used = wk_succeeded(status) ? WK_METHOD_KERNEL32_LOOKUP : 0;
    r.exited = exited;
    return r;
}

/* --escalate=INT:2s,BREAK:3s,KILL's report of seven processes, with each one's exit code. */
void print_escalated() {
    const std::vector<wk_step> steps{{WK_SIGINT, 2000}, {WK_SIGBREAK, 3000}, {WK_SIGKILL, 5000}};
    wk_process_result cmd = ran(24, WK_OK, 0);
    cmd.skipped = 1;
    cmd.method_used = 0;
    wk_process_result killed = ran(24, WK_OK, 1);
    killed.method_used = WK_METHOD_TERMINATE;
    killed.forced = 1;
    wk_process_result late = killed;
    late.pid = 28;
    const std::vector<std::vector<wk_process_result>> processes{
        {ran(8, WK_OK, 1), {}, {}},                               /* exits on the first */
        {ran(12, WK_OK, 0), ran(12, WK_OK, 1), {}},               /* on the second */
        {ran(16, WK_ERR_NOT_ATTACHED, 0), ran(16, WK_OK, 0), {}}, /* cancelled before the third: still there */
        {ran(20, WK_OK, 0), ran(20, WK_OK, 0), ran(20, WK_ERR_PERMISSION, 0)}, /* the last one fails */
        {cmd, cmd, killed},                                                    /* a cmd.exe, skipped until KILL */
        {{}, {}, late},                                                        /* started during the call */
        {ran(32, WK_ERR_NO_SUCH_PROCESS, -1), {}, {}},                         /* gone before the first */
    };
    for (const auto& results : processes) {
        const Escalated e{results, steps};
        const int code = report_escalated(e, true);
        if (g_json) {
            print_json_escalated(e);
            std::printf("\n");
        }
        std::printf("code %d\n", code);
    }
}

#if defined(_WIN32)
/*
 * --escalate when a PID can't be opened and then wk_escalate fails as a whole: in the order of the PIDs, with the first
 * one's code. Nothing can be sent: the library refuses the step's wait, and also a handle on the calling process.
 */
void print_failed_call() {
    void* self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    Sending how{};
    how.sig = WK_SIGINT;
    how.steps = {{WK_SIGINT, WK_NO_WAIT}};
    std::printf("code %d\n", run_escalate({4320, 4294967292u, 4324}, {self, nullptr, self}, how, true));
    wk_close_handles(&self, 1);
}
#endif

int main(int argc, char** /*argv*/) {
#if defined(_WIN32)
    if (argc > 6) {
        g_json = true;
        print_failed_call();
        return 0;
    }
#endif
    if (argc > 4) {
        g_json = argc > 5;
        print_escalated();
        return 0;
    }
    if (argc > 3) {
        return check_times() == 0 ? 0 : 1;
    }
    wk_process_result entry{};
    entry.status = WK_ERR_SYSTEM;
    entry.win32_error = 8;
    entry.exited = -1;
    if (argc > 2) { /* "match x": a search's match that exited before its signal is done, exit code 0 */
        wk_process_result gone{};
        gone.pid = 1236;
        gone.status = WK_ERR_NO_SUCH_PROCESS;
        gone.exited = -1;
        const int code = report_match(gone, WK_SIGINT, true, 100, -1);
        std::printf("code %d\n", code);
        return 0;
    }
    if (argc > 1) {
        entry.forced = 1;
        print_service_error("x", entry, 100);
        return 0;
    }
    print_result(entry, WK_SIGKILL, entry.pid);
    wk_process_result other{};
    other.status = WK_ERR_METHOD_UNAVAILABLE;
    other.reason = WK_REASON_OTHER_SESSION;
    print_result(other, WK_SIGTERM, 1236);
    wk_process_result critical{};
    critical.status = WK_ERR_PROTECTED_MATCH;
    print_result(critical, WK_SIGKILL, 1240);
    critical.win32_error = 5;
    print_result(critical, WK_SIGKILL, 1244);
    return 0;
}
