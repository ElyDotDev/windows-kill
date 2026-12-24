/*
 * A Windows service for service_test. Usage (as the service's command line): wk_test_service.exe <mode>
 *   stops  on SERVICE_CONTROL_STOP, reports SERVICE_STOPPED and exits
 *   slow   as stops, but half a second after SERVICE_CONTROL_STOP: a wait for it is polling by then
 *   hangs  on SERVICE_CONTROL_STOP, reports SERVICE_STOP_PENDING and never stops (for force_after)
 */
#include <windows.h>

#include <cwchar>

namespace {

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
HANDLE g_stop = nullptr;
bool g_hangs = false;
bool g_slow = false;

void report(DWORD state, DWORD wait_hint = 0) {
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP : 0;
    status.dwWaitHint = wait_hint;
    SetServiceStatus(g_status_handle, &status);
}

DWORD WINAPI on_control(DWORD control, DWORD, LPVOID, LPVOID) {
    if (control == SERVICE_CONTROL_STOP) {
        report(SERVICE_STOP_PENDING, 60000);
        if (!g_hangs) {
            SetEvent(g_stop);
        }
    }
    return NO_ERROR;
}

void WINAPI service_main(DWORD, LPWSTR*) {
    g_status_handle = RegisterServiceCtrlHandlerExW(L"", on_control, nullptr);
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

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    g_hangs = argc >= 2 && std::wcscmp(argv[1], L"hangs") == 0;
    g_slow = argc >= 2 && std::wcscmp(argv[1], L"slow") == 0;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wchar_t name[] = L"";
    const SERVICE_TABLE_ENTRYW table[] = {{name, service_main}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
