/*
 * wk_stop_service, with a test service installed for the run (wk_test_service.exe) and removed after:
 *   - a service that doesn't exist: WK_ERR_NO_SUCH_PROCESS; bad arguments: WK_ERR_INVALID_ARGUMENT.
 *   - one that stops: WK_REQUESTED with its pid, and with a wait, exited 1; stopping it again:
 *     WK_ERR_NO_SUCH_PROCESS (ERROR_SERVICE_NOT_ACTIVE).
 *   - a wait cancelled once the service has stopped, before the library's next poll sees it: exited 1; cancelled
 *     while the service is still stopping: exited 0, and nothing forced.
 *   - one that never stops: force_after ends its process, and the SCM then reports it stopped.
 *   - one whose process ends while it handles the stop: WK_REQUESTED with ERROR_BROKEN_PIPE, and exited 1.
 *   - with windows-kill.exe given: its --service on a service that stops (--wait: exit 0), one that hangs
 *     (--wait only: exit 8, still running; --force-after: exit 0, its process ended), and the --json line of the
 *     first and the last.
 * With "unanswered" for the last arguments, only services whose control handler doesn't return from the stop, all at
 * once, since Windows holds each stop up for its own time limit (30 s; 120 s on GitHub's runners), and twice that when
 * the service is alone in its process:
 *   - WK_REQUESTED with ERROR_SERVICE_REQUEST_TIMEOUT, in the result and the trace, with a wait or none.
 *   - the wait then sees a service that answers late stop, and reports one that never does as still running.
 *   - a cancel set meanwhile ends the wait at once.
 *   - force_after on one with a process of its own: Windows has ended that by then, so the library ends nothing.
 *   - the same for one that never got the stop, as it was busy with another control all the time.
 *   - force_after on one that gives its answer after Windows gave up on it, and goes on running: its process is ended
 *     if the service reports that it is stopping, and left alone if not, which the result and the trace say.
 * Installing a service needs administrator rights: without them the test says so and passes (CI runs it elevated).
 *
 * Usage: wk_service_test.exe <wk_test_service.exe> [windows-kill.exe <scratch dir> | unanswered]
 */
#include <windows.h>

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "send_helpers.hpp"
#include "test_support.hpp"
#include "windows_kill.h"

using namespace wk_test;

namespace {

/* The exit code CTest shows as skipped (SKIP_RETURN_CODE). */
constexpr int kSkipped = 77;

/* Installs and starts the service `name` running `command`; false if that fails. */
bool install(SC_HANDLE manager, const std::wstring& name, const std::wstring& command,
             DWORD type = SERVICE_WIN32_OWN_PROCESS) {
    SC_HANDLE service =
        CreateServiceW(manager, name.c_str(), name.c_str(), SERVICE_ALL_ACCESS, type, SERVICE_DEMAND_START,
                       SERVICE_ERROR_IGNORE, command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (service == nullptr) {
        std::fprintf(stderr, "CreateService %ls: %lu\n", name.c_str(), GetLastError());
        return false;
    }
    const bool started = StartServiceW(service, 0, nullptr) != 0;
    if (!started) {
        std::fprintf(stderr, "StartService %ls: %lu\n", name.c_str(), GetLastError());
    }
    for (int i = 0; started && i < 100; ++i) { /* up to 10 s to report running */
        SERVICE_STATUS status{};
        if (QueryServiceStatus(service, &status) && status.dwCurrentState == SERVICE_RUNNING) {
            break;
        }
        Sleep(100);
    }
    CloseServiceHandle(service);
    return started;
}

/* Stops what's left (ending its process if it hangs) and deletes the service. */
/* Runs the CLI with `args` and returns its exit code (-1 on a timeout). */
long run_cli(const std::wstring& exe, const std::wstring& args) {
    Child cli;
    if (!launch(exe, args, CREATE_NO_WINDOW, cli)) {
        std::fprintf(stderr, "could not start %ls\n", exe.c_str());
        return -2;
    }
    const long code = wait_for_exit(cli, 30000);
    if (code == -1) {
        TerminateProcess(cli.info.hProcess, 1);
    }
    release(cli);
    return code;
}

/* Whether `json` is the command line's --json of a stop of `name` that worked: every field, and a pid that isn't 0. */
bool stopped_json(const std::string& json, const std::string& name, bool forced) {
    const std::string start = R"({"ok":true,"requested":true,"service":")" + name + R"(","pid":)";
    const std::string rest = R"(,"method":"service","status":"requested","win32_error":0,"exited":true,"forced":)" +
                             std::string(forced ? "true}" : "false}");
    return json.starts_with(start) && !json.starts_with(start + "0") && json.find(rest) != std::string::npos;
}

void uninstall(SC_HANDLE manager, const std::wstring& name) {
    SC_HANDLE service = OpenServiceW(manager, name.c_str(), SERVICE_ALL_ACCESS);
    if (service == nullptr) {
        return;
    }
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    if (QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status),
                             &needed) &&
        status.dwProcessId != 0) {
        if (HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, status.dwProcessId)) {
            TerminateProcess(p, 1);
            CloseHandle(p);
        }
    }
    DeleteService(service);
    CloseServiceHandle(service);
}

struct CancelOn {
    wk_cancel* cancel;
    SC_HANDLE service;
    DWORD state; /* set the cancel once the service is in it */
    bool seen;
};

/* Sets the cancel as soon as the SCM reports the state (or after 20 s, with seen false). */
DWORD WINAPI cancel_once_in_state(LPVOID param) {
    auto* on = static_cast<CancelOn*>(param);
    const ULONGLONG deadline = GetTickCount64() + 20000;
    SERVICE_STATUS status{};
    while (!on->seen && GetTickCount64() < deadline && QueryServiceStatus(on->service, &status)) {
        on->seen = status.dwCurrentState == on->state;
    }
    wk_cancel_set(on->cancel);
    return 0;
}

/*
 * A cancel once the service is in `state`. SERVICE_STOPPED: the library polls every 100 ms, so the cancel nearly
 * always comes before its next poll; exited is 1 whichever comes first, as the service has stopped before the cancel
 * is set. SERVICE_STOP_PENDING, for a service that hangs there: exited 0, and not forced.
 */
void test_cancel_in_state(SC_HANDLE manager, const std::wstring& name, const std::wstring& command, DWORD state,
                          uint32_t force_after_ms) {
    if (!install(manager, name, command)) {
        ++failures;
        uninstall(manager, name);
        return;
    }
    CancelOn on{wk_cancel_create(), OpenServiceW(manager, name.c_str(), SERVICE_QUERY_STATUS), state, false};
    CHECK(on.cancel != nullptr && on.service != nullptr);
    const HANDLE thread = CreateThread(nullptr, 0, cancel_once_in_state, &on, 0, nullptr);
    CHECK(thread != nullptr);
    const wk_wait_options wait{sizeof(wk_wait_options), 30000, force_after_ms, 0};
    wk_process_result r{};
    const wk_status status = wk_stop_service(name.c_str(), nullptr, &wait, on.cancel, &r);
    if (thread != nullptr) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    std::printf("cancel a service stop in state %lu: status=%d seen=%d exited=%d forced=%u\n", state, status,
                on.seen ? 1 : 0, r.exited, r.forced);
    CHECK(on.seen);
    CHECK(status == WK_REQUESTED && r.exited == (state == SERVICE_STOPPED ? 1 : 0) && r.forced == 0);
    if (on.service != nullptr) {
        CloseServiceHandle(on.service);
    }
    wk_cancel_free(on.cancel);
    uninstall(manager, name);
}

/* A stop that gets no answer: the service, what is asked for, and what came of it. */
struct Unanswered {
    const wchar_t* label;
    DWORD type;
    wk_wait_options wait;
    bool answer_late;    /* the handler returns once Windows has given up on it: the trace's line tells when */
    bool cancel;         /* the cancel is set while the stop has no answer */
    bool queued;         /* the handler is busy with another control from before the stop, so it never gets the stop */
    DWORD answer_ms = 0; /* the handler returns this long after the stop was asked for (0: see answer_late) */
    int lines = 0;
    std::wstring name{};
    HANDLE answer = nullptr;
    HANDLE got_stop = nullptr;
    HANDLE got_other = nullptr;
    HANDLE process = nullptr;
    wk_process_result r{};
    ULONGLONG asked_ms = 0; /* from the call to the trace's line */
    ULONGLONG waited_ms = 0;
    std::string line{};
    wk_trace_event event{};
    wk_trace_event force_event{}; /* the second line's */
    std::string force_line{};
};

/* The traces of the calls below, each on a thread of its own. */
thread_local Unanswered* t_case = nullptr;
thread_local ULONGLONG t_began = 0;

void WK_CALL on_unanswered(const wk_trace_event* event, void*) {
    if (++t_case->lines > 1) {
        t_case->force_event = *event;
        t_case->force_line = event->text;
        return;
    }
    t_case->asked_ms = GetTickCount64() - t_began;
    t_case->event = *event;
    t_case->line = event->text;
    if (t_case->answer_late) {
        SetEvent(t_case->answer);
    }
}

void stop_unanswered(Unanswered& c) {
    t_case = &c;
    wk_cancel* const cancel = c.cancel ? wk_cancel_create() : nullptr;
    std::thread canceller;
    if (cancel != nullptr) {
        canceller = std::thread([cancel] {
            Sleep(3000);
            wk_cancel_set(cancel);
        });
    }
    std::thread answerer;
    if (c.answer_ms != 0) {
        answerer = std::thread([&c] {
            Sleep(c.answer_ms);
            SetEvent(c.answer);
        });
    }
    const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
    t_began = GetTickCount64();
    wk_stop_service(c.name.c_str(), &traced, &c.wait, cancel, &c.r);
    c.waited_ms = GetTickCount64() - t_began - c.asked_ms;
    if (canceller.joinable()) {
        canceller.join();
    }
    if (answerer.joinable()) {
        answerer.join();
    }
    wk_cancel_free(cancel);
}

/* Sends the service a control of the user's own, which its handler never returns from; back once it is there. */
std::thread keep_busy(SC_HANDLE manager, const Unanswered& c) {
    std::thread sender([manager, &c] {
        SC_HANDLE service = OpenServiceW(manager, c.name.c_str(), SERVICE_USER_DEFINED_CONTROL);
        SERVICE_STATUS status{};
        ControlService(service, 200, &status);
        CloseServiceHandle(service);
    });
    CHECK(WaitForSingleObject(c.got_other, 10000) == WAIT_OBJECT_0);
    return sender;
}

/* The process of the service, to see how it ended. */
HANDLE process_of(SC_HANDLE manager, const std::wstring& name) {
    SC_HANDLE service = OpenServiceW(manager, name.c_str(), SERVICE_QUERY_STATUS);
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &needed);
    CloseServiceHandle(service);
    return OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, status.dwProcessId);
}

/* The time Windows gives a service to answer: 30 s, unless the machine is set to another. */
DWORD answer_limit_ms() {
    DWORD ms = 0;
    DWORD size = sizeof(ms);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control", L"ServicesPipeTimeout",
                        RRF_RT_REG_DWORD, nullptr, &ms, &size) == ERROR_SUCCESS
               ? ms
               : 30000;
}

void test_unanswered(SC_HANDLE manager, const std::wstring& exe) {
    /* Past the limit, so the stop has failed, and before twice that, when Windows ends the process. */
    const DWORD too_late_ms = answer_limit_ms() / 4 * 5;
    const auto wait = [](uint32_t wait_ms, uint32_t force_after_ms = WK_NO_FORCE) {
        return wk_wait_options{sizeof(wk_wait_options), wait_ms, force_after_ms, 0};
    };
    Unanswered cases[] = {
        {L"no-wait", SERVICE_WIN32_SHARE_PROCESS, wait(WK_NO_WAIT), false, false, false},
        {L"never", SERVICE_WIN32_SHARE_PROCESS, wait(1000), false, false, false},
        {L"late", SERVICE_WIN32_SHARE_PROCESS, wait(20000), true, false, false},
        {L"cancel", SERVICE_WIN32_SHARE_PROCESS, wait(60000), false, true, false},
        {L"force", SERVICE_WIN32_OWN_PROCESS, wait(20000, 0), false, false, false},
        {L"queued", SERVICE_WIN32_OWN_PROCESS, wait(20000, 0), false, false, true},
        {L"running", SERVICE_WIN32_OWN_PROCESS, wait(3000, 0), false, false, false, too_late_ms},
        {L"stopping", SERVICE_WIN32_OWN_PROCESS, wait(20000, 0), false, false, false, too_late_ms},
    };
    std::vector<std::thread> threads;
    wk_set_trace(on_unanswered, nullptr);
    for (Unanswered& c : cases) {
        c.name = std::wstring(L"wk-test-unanswered-") + c.label + L"-" + std::to_wstring(GetCurrentProcessId());
        c.answer = CreateEventW(nullptr, TRUE, FALSE, (L"Global\\" + c.name).c_str());
        c.got_stop = CreateEventW(nullptr, TRUE, FALSE, (L"Global\\" + c.name + L"-1").c_str());
        c.got_other = CreateEventW(nullptr, TRUE, FALSE, (L"Global\\" + c.name + L"-200").c_str());
        CHECK(c.answer != nullptr && c.got_stop != nullptr && c.got_other != nullptr);
        const bool shared = c.type == SERVICE_WIN32_SHARE_PROCESS;
        const std::wstring companion = c.name + L"-companion";
        const std::wstring command = exe + (shared             ? L" blocks-shared " + c.name + L" " + companion
                                            : c.answer_ms != 0 ? std::wstring(L" blocks-") + c.label
                                                               : L" blocks");
        if (install(manager, c.name, command, c.type) && (!shared || install(manager, companion, command, c.type))) {
            c.process = process_of(manager, c.name);
            CHECK(c.process != nullptr);
            if (c.queued) {
                threads.push_back(keep_busy(manager, c));
            }
            threads.emplace_back([&c] {
                stop_unanswered(c);
            });
        } else {
            ++failures;
        }
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    wk_set_trace(nullptr, nullptr);
    for (Unanswered& c : cases) {
        const wk_process_result& r = c.r;
        std::printf("unanswered stop, %ls: status=%d win32_error=%u exited=%d forced=%u, after %llu + %llu ms\n",
                    c.label, r.status, r.win32_error, r.exited, r.forced, c.asked_ms, c.waited_ms);
        CHECK(r.status == WK_REQUESTED && r.method_used == WK_METHOD_SERVICE_CONTROL);
        CHECK(r.win32_error == ERROR_SERVICE_REQUEST_TIMEOUT && r.pid != 0);
        CHECK(c.asked_ms > 15000);
        const std::wstring label = c.label;
        const bool left = label == L"running";
        const bool ended = label == L"stopping";
        CHECK(c.lines == (left || ended ? 2 : 1) && c.event.pid == r.pid && c.event.signal == 0 &&
              c.event.method == WK_METHOD_SERVICE_CONTROL && c.event.outcome == WK_TRACE_REQUESTED &&
              c.event.win32_error == ERROR_SERVICE_REQUEST_TIMEOUT);
        CHECK(c.line == "[windows-kill] method=service (SERVICE_CONTROL_STOP) pid=" + std::to_string(r.pid) +
                            " win32_error=1053 (no answer)");
        const bool to_force = c.wait.force_after_ms != WK_NO_FORCE && !left;
        CHECK(r.exited == (label == L"no-wait" ? -1 : label == L"late" || to_force ? 1 : 0));
        CHECK(WaitForSingleObject(c.got_stop, 0) == (c.queued ? WAIT_TIMEOUT : WAIT_OBJECT_0));
        CHECK(r.forced == (ended ? 1u : 0u));
        if (left || ended) {
            std::printf("  %s\n", c.force_line.c_str());
            CHECK(c.force_event.signal == WK_SIGKILL && c.force_event.method == WK_METHOD_TERMINATE);
            CHECK(c.force_event.outcome == (left ? WK_TRACE_NOT_ATTEMPTED : WK_TRACE_DELIVERED));
        }
        CHECK(!left || WaitForSingleObject(c.process, 0) == WAIT_TIMEOUT); /* still running */
        if (to_force) { /* exit code 1: the library ended it. 0: Windows did */
            DWORD code = STILL_ACTIVE;
            CHECK(WaitForSingleObject(c.process, 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(c.process, &code));
            std::printf("  its process ended with exit code %lu\n", code);
            CHECK(code == (ended ? 1u : 0u));
        }
        CHECK(label != L"never" || c.waited_ms >= 900);
        CHECK(label != L"cancel" || c.waited_ms < 5000);
        uninstall(manager, c.name);
        uninstall(manager, c.name + L"-companion"); /* of a shared process only: it is still running */
        for (const HANDLE handle : {c.answer, c.got_stop, c.got_other, c.process}) {
            if (handle != nullptr) {
                CloseHandle(handle);
            }
        }
    }
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    const bool unanswered = argc == 3 && std::wstring(argv[2]) == L"unanswered";
    if (argc != 2 && argc != 4 && !unanswered) {
        std::fprintf(stderr,
                     "usage: wk_service_test <wk_test_service.exe> [windows-kill.exe <scratch dir> | unanswered]\n");
        return 2;
    }
    if (unanswered) {
        wchar_t event[32] = L"";
        GetEnvironmentVariableW(L"GITHUB_EVENT_NAME", event, 32);
        if (std::wstring(event) == L"pull_request") {
            std::printf("skipped on a pull request: it takes 6 minutes on GitHub's runners\n");
            return kSkipped;
        }
        SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
        if (manager == nullptr) {
            std::printf("skipped: not elevated (OpenSCManager: %lu)\n", GetLastError());
            return GetEnvironmentVariableW(L"CI", nullptr, 0) == 0 ? kSkipped : 1; /* CI runs elevated */
        }
        test_unanswered(manager, L"\"" + std::wstring(argv[1]) + L"\"");
        CloseServiceHandle(manager);
        std::printf(failures == 0 ? "all passed\n" : "%d check(s) failed\n", failures);
        return failures == 0 ? 0 : 1;
    }
    wk_process_result r{};
    r.struct_size = sizeof(r);
    CHECK(wk_stop_service(L"wk-no-such-service-here", nullptr, nullptr, nullptr, &r) == WK_ERR_NO_SUCH_PROCESS);
    CHECK(r.win32_error == ERROR_SERVICE_DOES_NOT_EXIST);
    CHECK(wk_stop_service(nullptr, nullptr, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wk_options terminate{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    CHECK(wk_stop_service(L"wk-no-such-service-here", &terminate, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);

    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (manager == nullptr) {
        std::printf("not elevated (OpenSCManager: %lu): the install cases are skipped\n", GetLastError());
        CHECK(GetEnvironmentVariableW(L"CI", nullptr, 0) == 0); /* CI runs elevated: not to be skipped there */
        return failures == 0 ? 0 : 1;
    }
    /* A force on a shared process (svchost: ending it would end every service in it) or a driver (no process) is
       refused before any stop is sent. RpcSs also rejects stop requests, so even a broken check stops nothing. */
    const wk_wait_options force{sizeof(wk_wait_options), 10000, 1000, 0};
    for (const wchar_t* name : {L"RpcSs", L"Null"}) {
        const wk_status status = wk_stop_service(name, nullptr, &force, nullptr, &r);
        std::printf("force %ls: status=%d win32_error=%u forced=%u\n", name, status, r.win32_error, r.forced);
        CHECK(status == WK_ERR_INVALID_ARGUMENT && r.win32_error == ERROR_INVALID_PARAMETER && r.forced == 0);
    }

    const std::wstring tag = std::to_wstring(GetCurrentProcessId());
    const std::wstring stops = L"wk-test-stops-" + tag;
    const std::wstring hangs = L"wk-test-hangs-" + tag;
    const std::wstring exe = L"\"" + std::wstring(argv[1]) + L"\"";

    if (install(manager, stops, exe + L" stops")) {
        const wk_wait_options wait{sizeof(wk_wait_options), 10000, WK_NO_FORCE, 0};
        wk_cancel* cancel = wk_cancel_create(); /* already cancelled: no stop is asked for */
        CHECK(cancel != nullptr);
        wk_cancel_set(cancel);
        CHECK(wk_stop_service(stops.c_str(), nullptr, &wait, cancel, &r) == WK_ERR_CANCELLED);
        CHECK(r.pid == 0 && r.method_used == 0 && r.exited == -1); /* the service was not looked at */
        CHECK(wk_stop_service(L"wk-no-such-service-here", nullptr, &wait, cancel, &r) == WK_ERR_CANCELLED);
        wk_cancel_free(cancel);
        const wk_status status = wk_stop_service(stops.c_str(), nullptr, &wait, nullptr, &r);
        std::printf("stop a service: status=%d pid=%u method=%u exited=%d\n", status, r.pid, r.method_used, r.exited);
        CHECK(status == WK_REQUESTED && r.pid != 0 && r.method_used == WK_METHOD_SERVICE_CONTROL && r.exited == 1);
        CHECK(wk_stop_service(stops.c_str(), nullptr, nullptr, nullptr, &r) == WK_ERR_NO_SUCH_PROCESS);
        CHECK(r.win32_error == ERROR_SERVICE_NOT_ACTIVE);
    } else {
        ++failures;
    }
    uninstall(manager, stops);

    /* Both of the library's waits: the only one, and the one before a force. */
    test_cancel_in_state(manager, L"wk-test-cancel-" + tag, exe + L" slow", SERVICE_STOPPED, WK_NO_FORCE);
    test_cancel_in_state(manager, L"wk-test-cancel-force-" + tag, exe + L" slow", SERVICE_STOPPED, 25000);
    test_cancel_in_state(manager, L"wk-test-cancel-hangs-" + tag, exe + L" hangs", SERVICE_STOP_PENDING, 25000);

    if (install(manager, hangs, exe + L" hangs")) {
        const wk_wait_options wait{sizeof(wk_wait_options), 10000, 1000, 0};
        const TraceLog trace;
        const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
        const wk_status status = wk_stop_service(hangs.c_str(), &traced, &wait, nullptr, &r);
        CHECK(trace.lines.size() == 2);
        CHECK(trace.has_one("[windows-kill] method=service (SERVICE_CONTROL_STOP) pid=" + std::to_string(r.pid), r.pid,
                            0, WK_METHOD_SERVICE_CONTROL, WK_TRACE_REQUESTED));
        CHECK(trace.has_one("[windows-kill] method=terminate (force_after) status=0 win32_error=0", r.pid, WK_SIGKILL,
                            WK_METHOD_TERMINATE, WK_TRACE_DELIVERED));
        std::printf("stop a service that hangs, force_after 1000: status=%d forced=%u exited=%d\n", status, r.forced,
                    r.exited);
        CHECK(status == WK_REQUESTED && r.forced == 1 && r.exited == 1);
    } else {
        ++failures;
    }
    uninstall(manager, hangs);

    const std::wstring dies = L"wk-test-dies-" + tag;
    if (install(manager, dies, exe + L" dies")) {
        const wk_wait_options wait{sizeof(wk_wait_options), 10000, 5000, 0};
        const TraceLog trace;
        const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
        const wk_status status = wk_stop_service(dies.c_str(), &traced, &wait, nullptr, &r);
        std::printf("stop a service whose process ends in its handler: status=%d win32_error=%u exited=%d forced=%u\n",
                    status, r.win32_error, r.exited, r.forced);
        CHECK(status == WK_REQUESTED && r.method_used == WK_METHOD_SERVICE_CONTROL);
        CHECK(r.win32_error == ERROR_BROKEN_PIPE && r.exited == 1 && r.forced == 0);
        CHECK(trace.lines.size() == 1);
        CHECK(trace.has_one("[windows-kill] method=service (SERVICE_CONTROL_STOP) pid=" + std::to_string(r.pid) +
                                " win32_error=109 (its process ended)",
                            r.pid, 0, WK_METHOD_SERVICE_CONTROL, WK_TRACE_REQUESTED));
    } else {
        ++failures;
    }
    uninstall(manager, dies);

    /* A service already stopping: its PID may not be valid (QueryServiceStatusEx), so a force is refused, nothing
       sent. */
    const std::wstring stuck = L"wk-test-stuck-" + tag; /* a name of its own: hangs may still be marked for deletion */
    if (install(manager, stuck, exe + L" hangs")) {
        const wk_wait_options brief{sizeof(wk_wait_options), 500, WK_NO_FORCE, 0};
        const wk_status first = wk_stop_service(stuck.c_str(), nullptr, &brief, nullptr, &r);
        CHECK(first == WK_REQUESTED && r.exited == 0);
        const wk_wait_options wait{sizeof(wk_wait_options), 10000, 1000, 0};
        const wk_status second = wk_stop_service(stuck.c_str(), nullptr, &wait, nullptr, &r);
        std::printf("force a service already stopping: status=%d win32_error=%u forced=%u\n", second, r.win32_error,
                    r.forced);
        CHECK(second == WK_ERR_METHOD_UNAVAILABLE && r.win32_error == ERROR_SERVICE_CANNOT_ACCEPT_CTRL &&
              r.forced == 0);
        HANDLE leftover = OpenProcess(PROCESS_TERMINATE, FALSE, r.pid); /* the test's own service: end it by hand */
        if (leftover != nullptr) {
            TerminateProcess(leftover, 1);
            CloseHandle(leftover);
        }
    } else {
        ++failures;
    }
    uninstall(manager, stuck);

    if (argc == 4) { /* the command line's --service, on services of its own names */
        const std::wstring cli = argv[2];
        const std::wstring json_out = std::wstring(argv[3]) + L"\\service-json.txt";
        const std::string narrow_tag = std::to_string(GetCurrentProcessId());
        const std::wstring cli_stops = L"wk-test-cli-stops-" + tag;
        if (install(manager, cli_stops, exe + L" stops")) {
            const long code = run_cli_to_file(cli, L"--json --service=" + cli_stops + L" --wait=10000", json_out);
            const std::string json = take_text(json_out);
            std::printf("--service --wait on a service that stops: exit=%ld %s", code, json.c_str());
            CHECK(code == 0);
            CHECK(stopped_json(json, "wk-test-cli-stops-" + narrow_tag, false));
        } else {
            ++failures;
        }
        uninstall(manager, cli_stops);
        const std::wstring cli_hangs = L"wk-test-cli-hangs-" + tag;
        if (install(manager, cli_hangs, exe + L" hangs")) {
            const long waited = run_cli(cli, L"--service=" + cli_hangs + L" --wait=500");
            /* Now stopping: its PID may not be valid, so a force is refused (exit 6). */
            const long forced = run_cli(cli, L"--service=" + cli_hangs + L" --force-after=1000 --json");
            std::printf("--service on a service that hangs: --wait exit=%ld, then --force-after exit=%ld\n", waited,
                        forced);
            CHECK(waited == 8);
            CHECK(forced == 6);
        } else {
            ++failures;
        }
        uninstall(manager, cli_hangs);
        const std::wstring cli_forced = L"wk-test-cli-forced-" + tag;
        if (install(manager, cli_forced, exe + L" hangs")) {
            const long code =
                run_cli_to_file(cli, L"--json --service=" + cli_forced + L" --force-after=1000", json_out);
            const std::string json = take_text(json_out);
            std::printf("--service --force-after on a service that hangs: exit=%ld %s", code, json.c_str());
            CHECK(code == 0);
            CHECK(stopped_json(json, "wk-test-cli-forced-" + narrow_tag, true));
        } else {
            ++failures;
        }
        uninstall(manager, cli_forced);
        const long shared = run_cli(cli, L"--service=RpcSs --force-after=1000");
        std::printf("--service --force-after on a shared service: exit=%ld\n", shared);
        CHECK(shared == 2);
    }
    CloseServiceHandle(manager);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all passed\n");
    return 0;
}
