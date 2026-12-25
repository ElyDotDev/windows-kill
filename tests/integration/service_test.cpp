/*
 * wk_stop_service, with a test service installed for the run (wk_test_service.exe) and removed after:
 *   - a service that doesn't exist: WK_ERR_NO_SUCH_PROCESS; bad arguments: WK_ERR_INVALID_ARGUMENT.
 *   - one that stops: WK_REQUESTED with its pid, and with a wait, exited 1; stopping it again:
 *     WK_ERR_NO_SUCH_PROCESS (ERROR_SERVICE_NOT_ACTIVE).
 *   - a wait cancelled once the service has stopped, before the library's next poll sees it: exited 1; cancelled
 *     while the service is still stopping: exited 0, and nothing forced.
 *   - one that never stops: force_after ends its process, and the SCM then reports it stopped.
 *   - with windows-kill.exe given: its --service on a service that stops (--wait: exit 0), one that hangs
 *     (--wait only: exit 8, still running; --force-after: exit 0, its process ended), and the --json line of the
 *     first and the last.
 * Installing a service needs administrator rights: without them the test says so and passes (CI runs it elevated).
 *
 * Usage: wk_service_test.exe <wk_test_service.exe> [windows-kill.exe <scratch dir>]
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "send_helpers.hpp"
#include "test_support.hpp"
#include "windows_kill.h"

using namespace wk_test;

namespace {

/* Installs and starts the service `name` running `command`; false if that fails. */
bool install(SC_HANDLE manager, const std::wstring& name, const std::wstring& command) {
    SC_HANDLE service = CreateServiceW(manager, name.c_str(), name.c_str(), SERVICE_ALL_ACCESS,
                                       SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_IGNORE,
                                       command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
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

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 2 && argc != 4) {
        std::fprintf(stderr, "usage: wk_service_test <wk_test_service.exe> [windows-kill.exe <scratch dir>]\n");
        return 2;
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
