/*
 * Checks an installed windows-kill: prints the library's version, then (on Windows) starts ping -t on a
 * console of its own and ends it with Ctrl+C sent through the helper only, so the helper must be found
 * where the library looks for it. Exit code 0 when it works.
 */
#include <stdio.h>

#include <windows_kill.h>

#if defined(_WIN32)
#  include <windows.h>

int main(void) {
    printf("windows-kill %s\n", wk_version_string());

    wchar_t command[] = L"ping -t 127.0.0.1";
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, command, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi)) {
        printf("could not start ping: %lu\n", GetLastError());
        return 1;
    }
    Sleep(2000);

    wk_options options = {sizeof(options), WK_METHOD_HELPER_ATTACH, 0, 0};
    wk_wait_options wait = {sizeof(wait), 10000, WK_NO_FORCE, 0};
    wk_process_result result = {sizeof(result)};
    wk_status status = wk_send_wait(pi.dwProcessId, WK_SIGINT, &options, &wait, NULL, &result);
    /* A busy machine may not have ping's console ready yet: not attached means nothing was sent, so try again. */
    for (int tries = 0; status == WK_ERR_NOT_ATTACHED && tries < 10; ++tries) {
        Sleep(1000);
        status = wk_send_wait(pi.dwProcessId, WK_SIGINT, &options, &wait, NULL, &result);
    }
    printf("Ctrl+C through the helper: %s, exited %d\n", wk_status_string(status), (int)result.exited);
    const int ok = status == WK_OK && result.exited == 1;
    if (!ok) {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ok ? 0 : 1;
}
#else
int main(void) {
    printf("windows-kill %s\n", wk_version_string());
    return 0;
}
#endif
