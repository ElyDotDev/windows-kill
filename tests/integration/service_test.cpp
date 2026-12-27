/*
 * wk_stop_service, with a test service installed for the run (wk_test_service.exe) and removed after:
 *   - a service that doesn't exist: WK_ERR_NO_SUCH_PROCESS; bad arguments: WK_ERR_INVALID_ARGUMENT.
 *   - one that stops: WK_REQUESTED with its pid, and with a wait, exited 1; stopping it again:
 *     WK_ERR_NO_SUCH_PROCESS (ERROR_SERVICE_NOT_ACTIVE).
 *   - a wait cancelled once the service has stopped, before the library's next poll sees it: exited 1; cancelled
 *     while the service is still stopping: exited 0, and nothing forced.
 *   - one that never stops: force_after ends its process, and the SCM then reports it stopped. One whose process
 *     refuses PROCESS_TERMINATE: the stop is WK_REQUESTED, not forced, with the force's error in win32_error.
 *   - one whose process ends while it handles the stop: WK_REQUESTED with ERROR_BROKEN_PIPE, and exited 1. If it was
 *     started again by the time of the force, that ends nothing, and the result and the trace say so: not while the
 *     service runs, nor while it stops in its new process.
 *   - with windows-kill.exe given: its --service on a service that stops (--wait: exit 0), one that hangs
 *     (--wait only: exit 8, still running; --force-after: exit 0, its process ended), and the --json line and the
 *     whole text output of the first and the last.
 *   - one that accepts no stop: WK_ERR_METHOD_UNAVAILABLE, with no wait and no force. One already stopping:
 *     WK_REQUESTED, or refused with a force.
 * With "unanswered" for the last arguments, only services whose control handler doesn't return from the stop, all at
 * once, since Windows holds each stop up for its own time limit (30 s; 120 s on GitHub's runners), and twice that when
 * the service is alone in its process:
 *   - WK_REQUESTED with ERROR_SERVICE_REQUEST_TIMEOUT, in the result and the trace, with a wait or none.
 *   - the wait then sees a service that answers late stop, and reports one that never does as still running.
 *   - a cancel set meanwhile ends the wait at once.
 *   - force_after on one with a process of its own: Windows has ended that by then, so the library ends nothing.
 *   - the same for one that never got the stop, as it was busy with another control all the time.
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

/* The text --service prints for that stop, whole: any PID but 0, and the line for a forced end (--force-after=1000). */
bool stopped_text(std::string text, const std::string& name, bool forced) {
    std::erase(text, '\r');
    const std::string start = "Stop requested. service: " + name + " | pid: ";
    const std::size_t end = text.find('\n');
    const std::string rest =
        (forced ? "Service " + name + " had not stopped after 1000 ms: its process was ended.\n" : std::string()) +
        "Service " + name + " stopped.\n";
    return text.starts_with(start) && !text.starts_with(start + "0") && end != std::string::npos &&
           end > start.size() && text.find_first_not_of("0123456789", start.size()) == end &&
           text.substr(end + 1) == rest;
}

DWORD pid_of(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    return QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status),
                                &needed)
               ? status.dwProcessId
               : 0;
}

/* The service's process, or NULL. Its PID is read again once the handle keeps it from any other process. */
HANDLE open_process_of(SC_HANDLE service, DWORD access) {
    const DWORD pid = pid_of(service);
    HANDLE process = pid != 0 ? OpenProcess(access, FALSE, pid) : nullptr;
    if (process != nullptr && pid_of(service) != pid) {
        CloseHandle(process);
        process = nullptr;
    }
    return process;
}

/* Stops what's left (ending its process if it hangs) and deletes the service. */
void uninstall(SC_HANDLE manager, const std::wstring& name) {
    SC_HANDLE service = OpenServiceW(manager, name.c_str(), SERVICE_ALL_ACCESS);
    if (service == nullptr) {
        return;
    }
    if (HANDLE p = open_process_of(service, PROCESS_TERMINATE)) {
        TerminateProcess(p, 1);
        CloseHandle(p);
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

/* A service whose process ended while it handled the stop, and the state to bring it to before the library looks. */
struct Dies {
    SC_HANDLE service;
    const std::wstring& exe;
    DWORD again; /* SERVICE_STOPPED: left as it is. The other two: started again, and stopping again */
    std::vector<wk_trace_event> events{};
    std::string text{}; /* the last line */
};

/* On the stop's own line: the library has asked, and not yet begun to wait. */
void WK_CALL on_dies(const wk_trace_event* event, void* context) {
    auto& d = *static_cast<Dies*>(context);
    d.events.push_back(*event);
    d.text = event->text;
    if (d.events.size() > 1 || d.again == SERVICE_STOPPED) {
        return;
    }
    const auto reach = [&d](DWORD state) {
        SERVICE_STATUS status{};
        for (int i = 0; i < 100 && QueryServiceStatus(d.service, &status) && status.dwCurrentState != state; ++i) {
            Sleep(100);
        }
        CHECK(status.dwCurrentState == state);
    };
    reach(SERVICE_STOPPED);
    CHECK(ChangeServiceConfigW(d.service, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE,
                               (d.exe + L" hangs").c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr));
    CHECK(StartServiceW(d.service, 0, nullptr));
    reach(SERVICE_RUNNING);
    if (d.again == SERVICE_STOP_PENDING) {
        SERVICE_STATUS status{};
        CHECK(ControlService(d.service, SERVICE_CONTROL_STOP, &status));
        reach(SERVICE_STOP_PENDING);
    }
}

void test_dies(SC_HANDLE manager, const std::wstring& name, const std::wstring& exe, DWORD again) {
    if (!install(manager, name, exe + L" dies")) {
        ++failures;
        uninstall(manager, name);
        return;
    }
    Dies d{OpenServiceW(manager, name.c_str(), SERVICE_ALL_ACCESS), exe, again};
    const wk_wait_options wait{sizeof(wk_wait_options), 1000, 200, 0};
    const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
    wk_process_result r{};
    wk_set_trace(on_dies, &d);
    const wk_status status = wk_stop_service(name.c_str(), &traced, &wait, nullptr, &r);
    wk_set_trace(nullptr, nullptr);
    std::printf("stop a service whose process ends in its handler, then in state %lu: status=%d win32_error=%u "
                "exited=%d forced=%u\n  %s\n",
                again, status, r.win32_error, r.exited, r.forced, d.text.c_str());
    CHECK(status == WK_REQUESTED && r.method_used == WK_METHOD_SERVICE_CONTROL);
    CHECK(r.win32_error == ERROR_BROKEN_PIPE && r.forced == 0);
    CHECK(r.exited == (again == SERVICE_STOPPED ? 1 : 0));
    CHECK(d.events.size() == (again == SERVICE_STOPPED ? 1u : 2u));
    CHECK(!d.events.empty() && d.events[0].outcome == WK_TRACE_REQUESTED &&
          d.events[0].win32_error == ERROR_BROKEN_PIPE);
    if (again != SERVICE_STOPPED) {
        CHECK(d.events.back().outcome == WK_TRACE_NOT_ATTEMPTED && d.events.back().method == WK_METHOD_TERMINATE &&
              d.events.back().signal == WK_SIGKILL && d.events.back().pid == r.pid);
        SERVICE_STATUS now{};
        CHECK(QueryServiceStatus(d.service, &now) && now.dwCurrentState == again); /* left alone */
    }
    CloseServiceHandle(d.service);
    uninstall(manager, name);
}

/* A stop that gets no answer: the service, what is asked for, and what came of it. */
struct Unanswered {
    const wchar_t* label;
    DWORD type;
    wk_wait_options wait;
    bool answer_late; /* the handler returns once Windows has given up on it: the trace's line tells when */
    bool cancel;      /* the cancel is set while the stop has no answer */
    bool queued;      /* the handler is busy with another control from before the stop, so it never gets the stop */
    std::wstring name{};
    HANDLE answer = nullptr;
    HANDLE got_stop = nullptr;
    HANDLE got_other = nullptr;
    HANDLE process = nullptr;
    wk_process_result r{};
    ULONGLONG asked_ms = 0; /* from the call to the trace's line */
    ULONGLONG waited_ms = 0;
    int lines = 0;
    std::string line{};
    wk_trace_event event{};
};

/* The traces of the calls below, each on a thread of its own. */
thread_local Unanswered* t_case = nullptr;
thread_local ULONGLONG t_began = 0;

void WK_CALL on_unanswered(const wk_trace_event* event, void*) {
    t_case->asked_ms = GetTickCount64() - t_began;
    ++t_case->lines;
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
    const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
    t_began = GetTickCount64();
    wk_stop_service(c.name.c_str(), &traced, &c.wait, cancel, &c.r);
    c.waited_ms = GetTickCount64() - t_began - c.asked_ms;
    if (canceller.joinable()) {
        canceller.join();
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
    HANDLE process = open_process_of(service, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE);
    CloseServiceHandle(service);
    return process;
}

void test_unanswered(SC_HANDLE manager, const std::wstring& exe) {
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
        const std::wstring command = exe + (shared ? L" blocks-shared " + c.name + L" " + companion : L" blocks");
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
        CHECK(c.lines == 1 && c.event.pid == r.pid && c.event.signal == 0 &&
              c.event.method == WK_METHOD_SERVICE_CONTROL && c.event.outcome == WK_TRACE_REQUESTED &&
              c.event.win32_error == ERROR_SERVICE_REQUEST_TIMEOUT);
        CHECK(c.line == "[windows-kill] method=service (SERVICE_CONTROL_STOP) pid=" + std::to_string(r.pid) +
                            " win32_error=1053 (no answer)");
        const std::wstring label = c.label;
        const bool to_force = c.wait.force_after_ms != WK_NO_FORCE;
        CHECK(r.exited == (label == L"no-wait" ? -1 : label == L"late" || to_force ? 1 : 0));
        CHECK(WaitForSingleObject(c.got_stop, 0) == (c.queued ? WAIT_TIMEOUT : WAIT_OBJECT_0));
        CHECK(r.forced == 0);
        if (to_force) { /* Windows ended the process, with exit code 0. The library's force would have given it 1 */
            DWORD code = STILL_ACTIVE;
            CHECK(WaitForSingleObject(c.process, 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(c.process, &code));
            std::printf("  its process ended with exit code %lu\n", code);
            CHECK(code == 0);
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

    /* The stop is taken, but the force fails: its error is in win32_error (before beta.23: 0). Without
       SeDebugPrivilege, which would open the process whatever its DACL says. */
    set_debug_privilege(0);
    const std::wstring guarded = L"wk-test-guarded-" + tag;
    if (install(manager, guarded, exe + L" guarded")) {
        const wk_wait_options wait{sizeof(wk_wait_options), 2000, 1000, 0};
        const wk_status status = wk_stop_service(guarded.c_str(), nullptr, &wait, nullptr, &r);
        std::printf("force a service whose process refuses it: status=%d win32_error=%u forced=%u exited=%d\n", status,
                    r.win32_error, r.forced, r.exited);
        CHECK(status == WK_REQUESTED && r.win32_error == ERROR_ACCESS_DENIED && r.forced == 0 && r.exited == 0);
        const wk_wait_options rest{sizeof(wk_wait_options), 15000, WK_NO_FORCE, 0}; /* it stops 5 s after the stop */
        CHECK(wk_stop_service(guarded.c_str(), nullptr, &rest, nullptr, &r) == WK_REQUESTED && r.exited == 1);
    } else {
        ++failures;
    }
    uninstall(manager, guarded);

    for (const DWORD again : {SERVICE_STOPPED, SERVICE_RUNNING, SERVICE_STOP_PENDING}) {
        test_dies(manager, L"wk-test-dies-" + std::to_wstring(again) + L"-" + tag, exe, again);
    }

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
        const wk_status third = wk_stop_service(stuck.c_str(), nullptr, &brief, nullptr, &r); /* asked before */
        CHECK(third == WK_REQUESTED && r.method_used == WK_METHOD_SERVICE_CONTROL && r.win32_error == 0 &&
              r.exited == 0);
    } else {
        ++failures;
    }
    uninstall(manager, stuck);

    const std::wstring refuses = L"wk-test-refuses-" + tag;
    if (install(manager, refuses, exe + L" refuses")) {
        const wk_wait_options wait{sizeof(wk_wait_options), 10000, 1000, 0};
        const wk_status status = wk_stop_service(refuses.c_str(), nullptr, &wait, nullptr, &r);
        std::printf("force a service that accepts no stop: status=%d win32_error=%u forced=%u\n", status, r.win32_error,
                    r.forced);
        CHECK(status == WK_ERR_METHOD_UNAVAILABLE && r.win32_error == ERROR_INVALID_SERVICE_CONTROL);
        CHECK(r.method_used == 0 && r.exited == -1 && r.forced == 0); /* nothing asked, so no wait and no force */
    } else {
        ++failures;
    }
    uninstall(manager, refuses);

    if (argc == 4) { /* the command line's --service, on services of its own names */
        const std::wstring cli = argv[2];
        const std::wstring json_out = std::wstring(argv[3]) + L"\\service-json.txt";
        const std::string narrow_tag = std::to_string(GetCurrentProcessId());
        for (const bool as_json : {true, false}) {
            const std::string name = (as_json ? "wk-test-cli-stops-" : "wk-test-cli-stops-text-") + narrow_tag;
            const std::wstring cli_stops = (as_json ? L"wk-test-cli-stops-" : L"wk-test-cli-stops-text-") + tag;
            if (install(manager, cli_stops, exe + L" stops")) {
                const long code = run_cli_to_file(
                    cli, (as_json ? L"--json --service=" : L"--service=") + cli_stops + L" --wait=10000", json_out);
                const std::string said = take_text(json_out);
                std::printf("--service --wait on a service that stops: exit=%ld %s", code, said.c_str());
                CHECK(code == 0);
                CHECK(as_json ? stopped_json(said, name, false) : stopped_text(said, name, false));
            } else {
                ++failures;
            }
            uninstall(manager, cli_stops);
        }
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
        for (const bool as_json : {true, false}) {
            const std::string name = (as_json ? "wk-test-cli-forced-" : "wk-test-cli-forced-text-") + narrow_tag;
            const std::wstring cli_forced = (as_json ? L"wk-test-cli-forced-" : L"wk-test-cli-forced-text-") + tag;
            if (install(manager, cli_forced, exe + L" hangs")) {
                const long code = run_cli_to_file(
                    cli, (as_json ? L"--json --service=" : L"--service=") + cli_forced + L" --force-after=1000",
                    json_out);
                const std::string said = take_text(json_out);
                std::printf("--service --force-after on a service that hangs: exit=%ld %s", code, said.c_str());
                CHECK(code == 0);
                CHECK(as_json ? stopped_json(said, name, true) : stopped_text(said, name, true));
            } else {
                ++failures;
            }
            uninstall(manager, cli_forced);
        }
        for (const bool as_json : {true, false}) {
            const std::wstring cli_dies = (as_json ? L"wk-test-cli-dies-json-" : L"wk-test-cli-dies-") + tag;
            if (install(manager, cli_dies, exe + L" dies")) {
                const long code = run_cli_to_file(cli,
                                                  (as_json ? L"--json --service=" : L"--service=") + cli_dies +
                                                      L" --wait=10000 --force-after=5000",
                                                  json_out);
                const std::string said = take_text(json_out);
                std::printf("--service on a service whose process ends in its handler: exit=%ld %s", code,
                            said.c_str());
                CHECK(code == 0);
                CHECK(said.find(as_json ? R"("status":"requested","win32_error":109,"exited":true,"forced":false})"
                                        : " ended its process while it handled the stop (win32 error 109).") !=
                      std::string::npos);
                CHECK(said.find("Nothing was ended") == std::string::npos);
            } else {
                ++failures;
            }
            uninstall(manager, cli_dies);
        }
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
