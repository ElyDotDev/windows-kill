/*
 * The target of tests/sync_experiment.ps1: a process whose own DACL refuses some access to anyone who opens it by PID,
 * such as SYNCHRONIZE alone. Records each console event it gets.
 *
 * Usage: wk_sync_target.exe <dacl> <exit|stay> <log> [<child dacl>]
 *   <dacl>        open (left as Windows made it), nosync (all but SYNCHRONIZE), query (only
 *                 PROCESS_QUERY_LIMITED_INFORMATION) or noterm (all but PROCESS_TERMINATE). The denials are for
 *                 Everyone; what is granted, to this process's user and SYSTEM.
 *   exit|stay     at Ctrl+C, Ctrl+Break or close: let Windows end it (exit code 0xC000013A), or stay
 *   <log>         one line per event: "ready ..." once set up, then "ctrl-c", "ctrl-break", "close", ...
 *   <child dacl>  also start one child on this console, with that DACL, logging to <log>.child; ready after it
 * The ready line says what this process can open of itself by PID ("self: sync=ok query=ok terminate=denied
 * thread=ok") and "check=ok" if that is what <dacl> means. Ends by itself after 60 seconds, with exit code 3.
 */
#include <windows.h>

#include <sddl.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace {

wchar_t g_log[MAX_PATH];

void log_line(const char* text) {
    const HANDLE file = CreateFileW(g_log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        const std::string line = std::string(text) + "\r\n";
        DWORD written = 0;
        WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
        CloseHandle(file);
    }
}

bool g_stay = false;

BOOL WINAPI on_ctrl(DWORD event) {
    static const char* const names[] = {"ctrl-c", "ctrl-break", "close", "event-3", "event-4", "logoff", "shutdown"};
    log_line(event < 7 ? names[event] : "event-other");
    return g_stay ? TRUE : FALSE;
}

std::wstring user_sid() {
    std::wstring sid;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        alignas(TOKEN_USER) unsigned char buffer[256];
        DWORD size = 0;
        wchar_t* text = nullptr;
        if (GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, &text)) {
            sid = text;
            LocalFree(text);
        }
        CloseHandle(token);
    }
    return sid;
}

/* Replaces this process's DACL. Opens of it by PID are checked against it; handles already open keep their access. */
bool set_dacl(const std::wstring& dacl) {
    if (dacl == L"open") {
        return true;
    }
    const std::wstring all = L"(A;;0x1FFFFF;;;" + user_sid() + L")(A;;0x1FFFFF;;;SY)"; /* PROCESS_ALL_ACCESS */
    std::wstring sddl;
    if (dacl == L"nosync") {
        sddl = L"D:(D;;0x100000;;;WD)" + all; /* SYNCHRONIZE */
    } else if (dacl == L"noterm") {
        sddl = L"D:(D;;0x1;;;WD)" + all; /* PROCESS_TERMINATE */
    } else if (dacl == L"query") {
        sddl = L"D:(A;;0x1000;;;WD)"; /* PROCESS_QUERY_LIMITED_INFORMATION */
    } else {
        return false;
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    const bool set = SetKernelObjectSecurity(GetCurrentProcess(), DACL_SECURITY_INFORMATION, sd) != FALSE;
    LocalFree(sd);
    return set;
}

/* Turns off SeDebugPrivilege in this process's token, where it's on (inherited from an elevated caller that turned it
   on): with it, this process would open itself whatever its DACL says. */
void debug_privilege_off() {
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
        TOKEN_PRIVILEGES off{};
        off.PrivilegeCount = 1;
        if (LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &off.Privileges[0].Luid)) {
            AdjustTokenPrivileges(token, FALSE, &off, 0, nullptr, nullptr);
        }
        CloseHandle(token);
    }
}

bool can_open(DWORD access) {
    const HANDLE self = OpenProcess(access, FALSE, GetCurrentProcessId());
    if (self != nullptr) {
        CloseHandle(self);
    }
    return self != nullptr;
}

/* Starts a copy of this program on this console with `dacl`, and waits until its log says it is ready. */
bool start_child(const std::wstring& dacl, const wchar_t* mode) {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring log = std::wstring(g_log) + L".child";
    std::wstring command = L"\"" + std::wstring(self) + L"\" " + dacl + L" " + mode + L" \"" + log + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info)) {
        return false;
    }
    CloseHandle(info.hThread);
    bool ready = false;
    for (int waited_ms = 0; !ready && waited_ms < 10000; waited_ms += 50) {
        if (WaitForSingleObject(info.hProcess, 50) == WAIT_OBJECT_0) {
            break;
        }
        const HANDLE file = CreateFileW(log.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            char text[5] = {0};
            DWORD read = 0;
            ready = ReadFile(file, text, sizeof(text), &read, nullptr) && read == sizeof(text) &&
                    std::memcmp(text, "ready", sizeof(text)) == 0;
            CloseHandle(file);
        }
    }
    CloseHandle(info.hProcess);
    return ready;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 4 || argc > 5 || (std::wcscmp(argv[2], L"exit") != 0 && std::wcscmp(argv[2], L"stay") != 0)) {
        return 2;
    }
    const std::wstring dacl = argv[1];
    g_stay = std::wcscmp(argv[2], L"stay") == 0;
    lstrcpynW(g_log, argv[3], MAX_PATH);

    /* Ctrl+C back on (a caller may have started this with it ignored), then the handler, then the DACL. */
    if (!SetConsoleCtrlHandler(nullptr, FALSE) || !SetConsoleCtrlHandler(on_ctrl, TRUE) || !set_dacl(dacl)) {
        log_line("setup failed");
        return 4;
    }
    if (argc == 5 && !start_child(argv[4], argv[2])) {
        log_line("child failed");
        return 4;
    }

    debug_privilege_off();
    const bool sync = can_open(SYNCHRONIZE);
    const bool query = can_open(PROCESS_QUERY_LIMITED_INFORMATION);
    const bool terminate = can_open(PROCESS_TERMINATE);
    /* What a Ctrl event by a thread started in this process needs (src/common/ctrl_thread.hpp). */
    const bool thread = can_open(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                 PROCESS_VM_WRITE | PROCESS_VM_READ);
    const bool as_meant =
        query && (dacl == L"query" ? !sync && !terminate && !thread
                                   : sync == (dacl != L"nosync") && terminate == (dacl != L"noterm") && thread);
    char line[160];
    std::snprintf(line, sizeof(line), "ready pid=%lu dacl=%ls self: sync=%s query=%s terminate=%s thread=%s check=%s",
                  GetCurrentProcessId(), dacl.c_str(), sync ? "ok" : "denied", query ? "ok" : "denied",
                  terminate ? "ok" : "denied", thread ? "ok" : "denied", as_meant ? "ok" : "NOT-AS-MEANT");
    log_line(line);

    Sleep(60000);
    return 3;
}
