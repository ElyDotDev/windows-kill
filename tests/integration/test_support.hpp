/*
 * Shared helpers for the Windows integration tests. Header-only, Windows only.
 */
#ifndef WK_TESTS_TEST_SUPPORT_HPP
#define WK_TESTS_TEST_SUPPORT_HPP

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

namespace wk_test {

/* Failed checks in the current test program. CHECK increments it; main() returns non-zero if it isn't 0. */
inline int failures = 0;

/*
 * Turns Ctrl+C back on in this process, at startup, if it was started with Ctrl+C ignored (MSYS2's
 * shell starts Windows programs that way): the processes a test starts inherit the setting, and would
 * never get the Ctrl+C the test sends. Processes started with CREATE_NEW_PROCESS_GROUP still ignore it.
 */
inline const bool ctrl_c_enabled = SetConsoleCtrlHandler(nullptr, FALSE) != FALSE;

/* How long to wait where no ready file can tell: a process that writes none (cmd.exe, ping), or a window in which
   a signal must not arrive. A child of these tests writes its ready file once its handler or window exists. */
constexpr DWORD kSettleMs = 1000;

/* How long to wait for a child to report its PID through its ready file. */
constexpr DWORD kReadyTimeoutMs = 15000;

/* How long a child has to exit after being signaled, when it should exit. */
constexpr DWORD kExitTimeoutMs = 10000;

struct Child {
    PROCESS_INFORMATION info{};
    bool started = false;
};

/*
 * Starts `exe` with `args` (already quoted where needed). Returns false if it could not be started.
 *
 * A new console is opened minimized and not activated. Besides not stealing focus, that keeps it
 * in a classic conhost window: where Windows Terminal is the default terminal, a new visible console
 * is handed off to it, and when a handed-off console starts while the previous one's Terminal window
 * is closing, Terminal sometimes closes the new one too. Its process then gets CTRL_CLOSE_EVENT within
 * milliseconds of starting and exits with STATUS_CONTROL_C_EXIT before the test sends anything.
 * Minimized and hidden consoles are not handed off.
 */
inline bool launch(const std::wstring& exe, const std::wstring& args, DWORD flags, Child& child,
                   SECURITY_ATTRIBUTES* process_attributes = nullptr) {
    std::wstring command = L"\"" + exe + L"\" " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if ((flags & CREATE_NEW_CONSOLE) != 0) {
        startup.dwFlags |= STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_SHOWMINNOACTIVE;
    }
    if (!CreateProcessW(exe.c_str(), command.data(), process_attributes, nullptr, FALSE, flags, nullptr, nullptr,
                        &startup, &child.info)) {
        return false;
    }
    child.started = true;
    return true;
}

/*
 * A job for a test's own processes: every one started in it, and what they start, is ended when it goes out of scope,
 * or when the test itself ends in any way.
 */
class Job {
public:
    Job() : handle_(CreateJobObjectW(nullptr, nullptr)) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ready_ = handle_ != nullptr &&
                 SetInformationJobObject(handle_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE;
    }
    ~Job() {
        if (handle_ != nullptr) {
            CloseHandle(handle_);
        }
    }
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    /* launch(), with the process in the job before it runs. */
    bool start(const std::wstring& exe, const std::wstring& args, DWORD flags, Child& child) const {
        if (!ready_ || !launch(exe, args, flags | CREATE_SUSPENDED, child)) {
            return false;
        }
        if (AssignProcessToJobObject(handle_, child.info.hProcess) &&
            ResumeThread(child.info.hThread) != static_cast<DWORD>(-1)) {
            return true;
        }
        (void)TerminateProcess(child.info.hProcess, 1);
        CloseHandle(child.info.hThread);
        CloseHandle(child.info.hProcess);
        child.started = false;
        return false;
    }

    /* Whether every process in it has exited within `ms` (a console's host exits soon after its last program). */
    bool empties(DWORD ms) const {
        const ULONGLONG deadline = GetTickCount64() + ms;
        for (;;) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
            if (QueryInformationJobObject(handle_, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr) &&
                info.ActiveProcesses == 0) {
                return true;
            }
            if (GetTickCount64() >= deadline) {
                std::fprintf(stderr, "%lu process(es) left in the job\n", info.ActiveProcesses);
                return false;
            }
            Sleep(50);
        }
    }

private:
    HANDLE handle_ = nullptr;
    bool ready_ = false;
};

/* Closes the child's handles. Does not end the process. */
inline void release(Child& child) {
    if (child.started) {
        CloseHandle(child.info.hThread);
        CloseHandle(child.info.hProcess);
        child.started = false;
    }
}

/* Reads a child's PID from its ready file, waiting up to timeout_ms. */
inline bool read_pid(const std::wstring& path, DWORD timeout_ms, DWORD& pid) {
    for (DWORD waited = 0; waited < timeout_ms; waited += 50) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            char buffer[32] = {0};
            DWORD read = 0;
            ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
            CloseHandle(file);
            if (read > 0) {
                pid = std::strtoul(buffer, nullptr, 10);
                return pid != 0;
            }
        }
        Sleep(50);
    }
    return false;
}

/* True if the process is still running after `ms` milliseconds. */
inline bool alive_after(HANDLE process, DWORD ms) {
    return WaitForSingleObject(process, ms) == WAIT_TIMEOUT;
}

/* Lines in a file (a tree node's .signals: how many signals it got); 0 if it doesn't exist. */
inline int lines_in(const std::wstring& path) {
    HANDLE file =
        CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    char buffer[256] = {0};
    DWORD read = 0;
    ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    int lines = 0;
    for (DWORD i = 0; i < read; ++i) {
        lines += buffer[i] == '\n' ? 1 : 0;
    }
    return lines;
}

/* Exit code of a child, or -1 if it didn't exit within `timeout_ms`. */
inline long wait_for_exit(Child& child, DWORD timeout_ms) {
    if (WaitForSingleObject(child.info.hProcess, timeout_ms) != WAIT_OBJECT_0) {
        return -1;
    }
    DWORD code = 0;
    GetExitCodeProcess(child.info.hProcess, &code);
    return static_cast<long>(code);
}

/*
 * The debug privilege in this process's token, which the processes it starts inherit: 0 turns it off, and
 * SE_PRIVILEGE_REMOVED takes it away for good. False if this process doesn't have it.
 */
inline bool set_debug_privilege(DWORD attributes) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
        return false;
    }
    TOKEN_PRIVILEGES debug{};
    debug.PrivilegeCount = 1;
    debug.Privileges[0].Attributes = attributes;
    const bool set = LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &debug.Privileges[0].Luid) &&
                     AdjustTokenPrivileges(token, FALSE, &debug, 0, nullptr, nullptr) &&
                     GetLastError() == ERROR_SUCCESS; /* ERROR_NOT_ALL_ASSIGNED: not in the token */
    CloseHandle(token);
    return set;
}

/* True if the process runs under WOW64. IsWow64Process2 is looked up at runtime: it's missing on some Server 2016
 * builds. */
inline bool is_wow64(HANDLE process) {
    using Fn2 = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    using Fn1 = BOOL(WINAPI*)(HANDLE, PBOOL);

    FARPROC proc2 = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2");
    if (proc2 != nullptr) {
        Fn2 fn = nullptr;
        std::memcpy(&fn, &proc2, sizeof(fn));
        USHORT machine = 0;
        return fn(process, &machine, nullptr) && machine != IMAGE_FILE_MACHINE_UNKNOWN;
    }

    FARPROC proc1 = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process");
    if (proc1 != nullptr) {
        Fn1 fn = nullptr;
        std::memcpy(&fn, &proc1, sizeof(fn));
        BOOL wow64 = FALSE;
        return fn(process, &wow64) && wow64 != FALSE;
    }
    return false;
}

/*
 * This process's token, one integrity level lower (medium, or low for a medium one), for a caller with fewer rights
 * than the processes this one starts. The caller closes it. nullptr if there is no lower level, or on an error.
 */
inline HANDLE lowered_token() {
    HANDLE own = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &own)) {
        return nullptr;
    }
    alignas(TOKEN_MANDATORY_LABEL) BYTE now[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    alignas(DWORD) BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    DWORD sid_size = sizeof(sid);
    HANDLE lower = nullptr;
    bool ok = GetTokenInformation(own, TokenIntegrityLevel, now, sizeof(now), &size) != FALSE;
    const DWORD level = ok ? *GetSidSubAuthority(reinterpret_cast<TOKEN_MANDATORY_LABEL*>(now)->Label.Sid, 0) : 0;
    ok = level > SECURITY_MANDATORY_LOW_RID &&
         CreateWellKnownSid(level > SECURITY_MANDATORY_MEDIUM_RID ? WinMediumLabelSid : WinLowLabelSid, nullptr, sid,
                            &sid_size) &&
         DuplicateTokenEx(own, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, nullptr,
                          SecurityImpersonation, TokenPrimary, &lower);
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Sid = sid;
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    ok = ok && SetTokenInformation(lower, TokenIntegrityLevel, &label, sizeof(label) + sid_size);
    if (!ok && lower != nullptr) {
        CloseHandle(lower);
        lower = nullptr;
    }
    CloseHandle(own);
    return lower;
}

/*
 * Runs the CLI with its stdout in `out` (a file), with no console; returns its exit code (-1 on a timeout). With
 * `token`, as that token instead of this process's own.
 */
inline long run_cli_to_file(const std::wstring& exe, const std::wstring& args, const std::wstring& out,
                            HANDLE token = nullptr) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE file = CreateFileW(out.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return -2;
    }
    std::wstring command = L"\"" + exe + L"\" " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = file;
    startup.hStdError = file;
    PROCESS_INFORMATION info{};
    const BOOL started = token != nullptr
                             ? CreateProcessAsUserW(token, exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                                    CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)
                             : CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                              nullptr, nullptr, &startup, &info);
    CloseHandle(file);
    if (!started) {
        return -2;
    }
    DWORD code = 0;
    const bool exited = WaitForSingleObject(info.hProcess, kExitTimeoutMs) == WAIT_OBJECT_0;
    if (!exited) {
        TerminateProcess(info.hProcess, 1);
    }
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return exited ? static_cast<long>(code) : -1;
}

/* The start of a file (up to 1023 bytes), which is then deleted; empty if it can't be read. */
inline std::string take_text(const std::wstring& path) {
    char text[1024] = {0};
    DWORD read = 0;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        ReadFile(file, text, sizeof(text) - 1, &read, nullptr);
        CloseHandle(file);
    }
    DeleteFileW(path.c_str());
    return std::string(text, read);
}

} // namespace wk_test

/* Records a failed check in wk_test::failures and prints the expression. */
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);                                     \
            ++wk_test::failures;                                                                                       \
        }                                                                                                              \
    } while (0)

#endif
