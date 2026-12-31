/*
 * The command line's text for results that no test can bring about: a tree entry with PID 0 (a forced end that
 * couldn't look for later children), SIGTERM's failure for a window in another session (WK_REASON_OTHER_SESSION, which
 * needs a second Windows session), and, with the argument "service", a service stop whose wait failed after its
 * process was ended at --force-after; with "match x", a search's match that exited before its signal. CTest compares
 * the output. With "read the times", it checks parse_ms instead, and the exit code says whether it passed.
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

int main(int argc, char** /*argv*/) {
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
    return 0;
}
