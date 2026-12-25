/*
 * A Windows service for service_test. Usage (as the service's command line): wk_test_service.exe <mode>
 *   stops  on SERVICE_CONTROL_STOP, reports SERVICE_STOPPED and exits
 *   slow   as stops, but half a second after SERVICE_CONTROL_STOP: a wait for it is polling by then
 *   hangs  on SERVICE_CONTROL_STOP, reports SERVICE_STOP_PENDING and never stops (for force_after)
 *   dies   on SERVICE_CONTROL_STOP, its process ends in the handler
 *   blocks         its handler returns from SERVICE_CONTROL_STOP, and the service stops, only once the event
 *                  Global\\<service name> is set: until then the stop has no answer. The same for control 200. Each
 *                  sets Global\\<service name>-<control> when it gets there
 *   blocks-running, blocks-stopping  as blocks, but the service never stops. The second reports SERVICE_STOP_PENDING
 *                  before it waits for the event, the first nothing
 *   blocks-shared <service name> <companion>  as blocks, sharing its process with the service <companion>, which only
 *                  runs: Windows ends the process of a service that is alone in it
 */
#include <windows.h>

#include <string>

namespace {

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
HANDLE g_stop = nullptr;
bool g_hangs = false;
bool g_slow = false;
bool g_blocks = false;
bool g_says_stopping = false;
bool g_dies = false;
constexpr DWORD kBusyControl = 200; /* one of the user's own: 128 to 255 */
DWORD g_type = SERVICE_WIN32_OWN_PROCESS;
std::wstring g_name;

void report(DWORD state, DWORD wait_hint = 0) {
    SERVICE_STATUS status{};
    status.dwServiceType = g_type;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP : 0;
    status.dwWaitHint = wait_hint;
    SetServiceStatus(g_status_handle, &status);
}

DWORD WINAPI on_control(DWORD control, DWORD, LPVOID, LPVOID) {
    if (g_blocks && (control == SERVICE_CONTROL_STOP || control == kBusyControl)) {
        const std::wstring event = L"Global\\" + g_name;
        if (const HANDLE got =
                OpenEventW(EVENT_MODIFY_STATE, FALSE, (event + L"-" + std::to_wstring(control)).c_str())) {
            SetEvent(got);
            CloseHandle(got);
        }
        if (g_says_stopping && control == SERVICE_CONTROL_STOP) {
            report(SERVICE_STOP_PENDING, 60000);
        }
        if (const HANDLE answer = OpenEventW(SYNCHRONIZE, FALSE, event.c_str())) {
            WaitForSingleObject(answer, INFINITE); /* no event: answered at once, and the test fails */
            CloseHandle(answer);
        }
        if (control == SERVICE_CONTROL_STOP && !g_hangs) {
            SetEvent(g_stop);
        }
    } else if (control == SERVICE_CONTROL_STOP) {
        if (g_dies) {
            ExitProcess(3);
        }
        report(SERVICE_STOP_PENDING, 60000);
        if (!g_hangs) {
            SetEvent(g_stop);
        }
    }
    return NO_ERROR;
}

void WINAPI service_main(DWORD, LPWSTR* argv) {
    g_name = argv[0];
    g_status_handle = RegisterServiceCtrlHandlerExW(g_name.c_str(), on_control, nullptr);
    if (g_status_handle == nullptr) {
        return;
    }
    report(SERVICE_RUNNING);
    WaitForSingleObject(g_stop, INFINITE);
    if (g_slow) {
        Sleep(500);
    }
    report(SERVICE_STOPPED);
}

/* The other service of a shared process: it runs, and takes no stop. */
DWORD WINAPI on_companion_control(DWORD, DWORD, LPVOID, LPVOID) {
    return NO_ERROR;
}

void WINAPI companion_main(DWORD, LPWSTR* argv) {
    const SERVICE_STATUS_HANDLE handle = RegisterServiceCtrlHandlerExW(argv[0], on_companion_control, nullptr);
    SERVICE_STATUS status{};
    status.dwServiceType = g_type;
    status.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(handle, &status);
    Sleep(INFINITE);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    const std::wstring mode = argc >= 2 ? argv[1] : L"";
    g_says_stopping = mode == L"blocks-stopping";
    g_hangs = mode == L"hangs" || mode == L"blocks-running" || g_says_stopping;
    g_slow = mode == L"slow";
    g_dies = mode == L"dies";
    g_blocks = mode.starts_with(L"blocks");
    const bool shared = argc == 4 && mode == L"blocks-shared";
    if (shared) {
        g_type = SERVICE_WIN32_SHARE_PROCESS;
    }
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wchar_t name[] = L"";
    const SERVICE_TABLE_ENTRYW table[] = {{shared ? argv[2] : name, service_main},
                                          {shared ? argv[3] : nullptr, shared ? companion_main : nullptr},
                                          {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
