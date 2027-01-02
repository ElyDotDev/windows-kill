#include "process_util.hpp"

#if defined(_WIN32)
#  include <windows.h>
#endif

#include <atomic>
#include <cstring>
#include <cwchar>
#include <cwctype>

#include "windows_kill.h"

#include "../common/helper_codes.hpp"
#include "../common/function_cast.hpp"
#include "../common/unique_handle.hpp"

namespace wk::core {

bool is_helper_directory_path(std::wstring_view value) {
    const bool drive = value.size() >= 3 && ((value[0] | 0x20) >= L'a' && (value[0] | 0x20) <= L'z') &&
                       value[1] == L':' && (value[2] == L'\\' || value[2] == L'/');
    const auto separator = [](wchar_t c) {
        return c == L'\\' || c == L'/';
    };
    /* \\server\share at least: a server alone would make the helper's name the share. */
    bool unc = value.size() >= 5 && separator(value[0]) && separator(value[1]) && !separator(value[2]);
    if (unc) {
        std::size_t i = 2;
        while (i < value.size() && !separator(value[i])) {
            ++i;
        }
        /* \\?\ and \\.\ are device paths, not a server: refused, as the helper's path is built by joining. */
        const bool device = i == 3 && (value[2] == L'?' || value[2] == L'.');
        unc = !device && i + 1 < value.size() && !separator(value[i + 1]);
    }
    return (drive || unc) && value.size() < 32767;
}

bool started_before(const std::vector<ProcessStart>& starts, std::uint32_t pid, std::uint64_t time) {
    for (const ProcessStart& start : starts) {
        if (start.pid == pid) {
            return start.started != 0 && start.started < time;
        }
    }
    return false;
}

bool g_self_helper = false;

bool (*g_query_critical)(void* process, bool& critical, std::uint32_t& error) = [](void* process, bool& critical,
                                                                                   std::uint32_t& error) {
#if defined(_WIN32)
    BOOL answer = FALSE;
    if (!IsProcessCritical(process, &answer)) {
        error = GetLastError();
        return false;
    }
    critical = answer != FALSE;
#else
    static_cast<void>(process);
    static_cast<void>(error);
    critical = false;
#endif
    return true;
};

bool refused_as_critical(void* process, std::uint32_t& error) {
    error = 0;
    if (process == nullptr) {
        return false;
    }
    bool critical = false;
    if (g_query_critical(process, critical, error)) {
        error = 0;
        return critical;
    }
    if (target_exited(process)) {
        error = 0;
        return false;
    }
    return true; /* not known: refused, as a wrong guess would crash Windows */
}

namespace {
std::atomic<std::uint32_t> g_helper_timeout_ms{wk::common::kHelperTimeoutMs};
} // namespace

bool set_helper_timeout(std::uint32_t ms) {
    if (ms > WK_CLOSE_END_MS_MAX) {
        return false;
    }
    g_helper_timeout_ms.store(ms == 0 ? wk::common::kHelperTimeoutMs : ms);
    return true;
}

std::uint32_t helper_timeout_ms() {
    return g_helper_timeout_ms.load();
}

namespace {

/* Whether two variable names are the same, as Windows compares them: case ignored, by its own table. */
bool same_name(const wchar_t* a, std::size_t a_length, const wchar_t* b, std::size_t b_length) {
#if defined(_WIN32)
    return CompareStringOrdinal(a, static_cast<int>(a_length), b, static_cast<int>(b_length), TRUE) == CSTR_EQUAL;
#else
    /* shortcut: off Windows (the unit tests only) case is folded with towupper, not Windows' table; fine for them */
    if (a_length != b_length) {
        return false;
    }
    for (std::size_t i = 0; i < a_length; ++i) {
        if (std::towupper(static_cast<wint_t>(a[i])) != std::towupper(static_cast<wint_t>(b[i]))) {
            return false;
        }
    }
    return true;
#endif
}

} // namespace

int env_block_match(const wchar_t* block, std::size_t length, std::wstring_view name,
                    std::optional<std::wstring_view> value) {
    std::size_t at = 0;
    while (at < length) {
        if (block[at] == L'\0') {
            return 0; /* the empty entry that ends the block */
        }
        std::size_t end = at;
        while (end < length && block[end] != L'\0') {
            ++end;
        }
        if (end == length) {
            return -1; /* cut off */
        }
        /* The name ends at the first = after its first character: "=C:=C:\\dir" is the variable "=C:". */
        std::size_t equals = at + 1;
        while (equals < end && block[equals] != L'=') {
            ++equals;
        }
        if (equals < end && same_name(block + at, equals - at, name.data(), name.size())) {
            return !value || *value == std::wstring_view(block + equals + 1, end - equals - 1) ? 1 : 0;
        }
        at = end + 1;
    }
    return -1;
}

std::size_t measure_env_block(std::uintptr_t address, ReadMemoryFn read, void* context) {
    constexpr std::uintptr_t kPage = 4096;
    unsigned char page[kPage];
    bool low_zero = false;  /* the first byte of the character being read, which a page's end may have cut */
    bool last_zero = false; /* the character before it was \0 */
    std::size_t result = 0;
    for (std::uintptr_t at = address; at - address < kEnvironmentCap && result == 0;) {
        /* Up to the page's end, as the next page may not be there, and never past the cap. */
        const std::size_t room = kEnvironmentCap - (at - address);
        const std::size_t chunk = kPage - (at % kPage) < room ? kPage - (at % kPage) : room;
        if (!read(context, at, page, chunk)) {
            break;
        }
        for (std::size_t i = 0; i < chunk; ++i) {
            const std::size_t offset = at - address + i; /* characters are counted from `address`, odd or not */
            if (offset % 2 == 0) {
                low_zero = page[i] == 0;
                continue;
            }
            const bool zero = low_zero && page[i] == 0;
            if (zero && last_zero) {
                result = offset + 1;
                break;
            }
            last_zero = zero;
        }
        at += chunk;
    }
    for (volatile unsigned char& byte : page) { /* an environment can hold secrets; volatile, so it isn't left out */
        byte = 0;
    }
    return result;
}

namespace {

/* A block read from another process, wiped when it goes: an environment can hold secrets. */
struct WipedBlock {
    std::vector<wchar_t> chars;
    WipedBlock() = default;
    WipedBlock(const WipedBlock&) = delete;
    WipedBlock& operator=(const WipedBlock&) = delete;
    ~WipedBlock() {
        for (volatile wchar_t& c : chars) { /* volatile, so it isn't left out */
            c = 0;
        }
    }
};

} // namespace

int env_match_from(EnvLocationFn locate, ReadMemoryFn read, void* context, std::wstring_view name,
                   std::optional<std::wstring_view> value) {
    /*
     * Once more if the copy fails, the size is 0 (when it can't be measured) or out of range, the copy has no \0\0, or
     * Environment or EnvironmentSize has changed once the copy is made: a block freed, cut short or replaced by another
     * as it was read. A block changed in place, at the same address and with the same size, isn't seen: a copy that is
     * well formed but mixes the block before and after a change is taken as it is. That affects only whether it
     * matches, never memory safety, as every read is bounded.
     */
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::uintptr_t environment = 0;
        std::size_t stated = 0; /* EnvironmentSize */
        if (!locate(context, environment, stated)) {
            return -1;
        }
        const std::size_t size =
            stated == 0 && environment != 0 ? measure_env_block(environment, read, context) : stated;
        if (environment == 0 || size < 2 * sizeof(wchar_t) || size > kEnvironmentCap) {
            continue;
        }
        WipedBlock block;
        block.chars.resize(size / sizeof(wchar_t));
        if (!read(context, environment, block.chars.data(), block.chars.size() * sizeof(wchar_t))) {
            continue;
        }
        std::uintptr_t environment_after = 0;
        std::size_t stated_after = 0;
        if (!locate(context, environment_after, stated_after)) {
            return -1;
        }
        if (environment_after != environment || stated_after != stated) {
            continue;
        }
        const int found = env_block_match(block.chars.data(), block.chars.size(), name, value);
        if (found >= 0) {
            return found;
        }
    }
    return -1;
}

} // namespace wk::core

#if defined(_WIN32)

#  include <windows.h>

#  include <algorithm>
#  include <cstddef>
#  include <cstring>

namespace wk::core {

namespace {

using IsWow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
using IsWow64ProcessFn = BOOL(WINAPI*)(HANDLE, PBOOL);
using GetNativeSystemInfoFn = void(WINAPI*)(LPSYSTEM_INFO);

/*
 * A kernel32 function that not every supported Windows has, looked up at run time; nullptr if
 * missing. Linking it directly would stop the library from loading there (STATUS_ENTRYPOINT_NOT_FOUND):
 * IsWow64Process2, for one, isn't on every Windows Server 2016 build, and GetProcessInformation's
 * machine class is Windows 11's.
 */
template <typename Fn> Fn load_kernel32(const char* name) {
    const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    return kernel32 != nullptr ? wk::common::function_cast<Fn>(GetProcAddress(kernel32, name)) : nullptr;
}

/* GetProcessInformation and its ProcessMachineTypeInfo class (9), declared here for older SDK headers. */
using GetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
constexpr int kProcessMachineTypeInfo = 9;
struct MachineTypeInfo {
    USHORT process_machine;
    USHORT reserved;
    ULONG machine_attributes;
};

/* A path, or an empty path and the Win32 error (never 0) of the step that failed. */
struct PathOrError {
    std::wstring path;
    DWORD error = 0;
};

DWORD error_or(DWORD fallback) {
    const DWORD error = GetLastError();
    return error != 0 ? error : fallback;
}

/*
 * The file `path` really is: through a symbolic link, the link's target. A link to windows-kill.exe
 * (winget makes one for a portable package) would otherwise make the module's folder the link's,
 * where wk-helper-x86.exe isn't. Returns `path` unchanged if it can't be resolved.
 */
std::wstring final_path(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return path;
    }
    const wk::common::UniqueHandle closer{file};
    std::wstring out(MAX_PATH, L'\0');
    DWORD length = GetFinalPathNameByHandleW(file, out.data(), static_cast<DWORD>(out.size()), FILE_NAME_NORMALIZED);
    if (length >= out.size()) {
        /* Too small: length is the size needed, terminator included. */
        out.resize(length);
        length = GetFinalPathNameByHandleW(file, out.data(), static_cast<DWORD>(out.size()), FILE_NAME_NORMALIZED);
    }
    if (length == 0 || length >= out.size()) {
        return path;
    }
    out.resize(length);
    /* The result is "\\?\C:\..." or "\\?\UNC\server\share\...": back to the usual forms. */
    if (out.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        return L"\\\\" + out.substr(8);
    }
    if (out.rfind(L"\\\\?\\", 0) == 0) {
        return out.substr(4);
    }
    return out;
}

/*
 * The full path of `dll` (nullptr: the executable), with symbolic links followed, or an empty
 * path and the Win32 error (never 0).
 */
PathOrError module_path(HMODULE dll) {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(dll, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            return {{}, error_or(ERROR_PATH_NOT_FOUND)};
        }
        if (length < path.size() - 1) {
            path.resize(length);
            return {final_path(path), 0};
        }
        path.resize(path.size() * 2);
    }
}

PathOrError compute_module_directory() {
    HMODULE dll = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&module_directory), &dll)) {
        return {{}, error_or(ERROR_MOD_NOT_FOUND)};
    }

    PathOrError found = module_path(dll);
    if (found.error != 0) {
        return found;
    }
    const std::size_t slash = found.path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {{}, ERROR_PATH_NOT_FOUND};
    }
    return {found.path.substr(0, slash + 1), 0};
}

/* The helper file for this build's machine. */
const wchar_t* native_helper_name() {
#  if defined(_M_ARM64) || defined(__aarch64__)
    return L"wk-helper-arm64.exe";
#  elif defined(_WIN64)
    return L"wk-helper-x64.exe";
#  else
    return L"wk-helper-x86.exe";
#  endif
}

} // namespace

namespace {

/* wk_set_helper_dir's folder, empty for the module's own. */
SRWLOCK g_helper_directory_lock = SRWLOCK_INIT;
std::wstring g_helper_directory;

/* The folder the helpers are in: wk_set_helper_dir's, or the module's. */
std::uint32_t helper_directory(std::wstring& out) {
    AcquireSRWLockShared(&g_helper_directory_lock);
    try {
        out = g_helper_directory;
    } catch (...) { /* std::bad_alloc: release the lock, or a later wk_set_helper_dir waits forever */
        ReleaseSRWLockShared(&g_helper_directory_lock);
        throw;
    }
    ReleaseSRWLockShared(&g_helper_directory_lock);
    return out.empty() ? module_directory(out) : 0;
}

} // namespace

bool set_helper_directory(const wchar_t* directory) {
    std::wstring value = directory != nullptr ? directory : L"";
    if (!value.empty() && !is_helper_directory_path(value)) {
        return false;
    }
    if (!value.empty() && value.back() != L'\\' && value.back() != L'/') {
        value += L'\\';
    }
    AcquireSRWLockExclusive(&g_helper_directory_lock);
    g_helper_directory.swap(value);
    ReleaseSRWLockExclusive(&g_helper_directory_lock);
    return true;
}

std::uint32_t module_directory(std::wstring& out) {
    /*
     * Looked up once: the module does not move while the process runs. The error is kept with it,
     * since a later call runs no Win32 function that would set the thread's last error.
     */
    static const PathOrError cached = compute_module_directory();
    if (cached.error != 0) {
        return cached.error;
    }
    out = cached.path;
    return 0;
}

bool process_is_wow64(void* process) {
    const HANDLE handle = static_cast<HANDLE>(process);

    static const auto is_wow64_2_fn = load_kernel32<IsWow64Process2Fn>("IsWow64Process2");
    if (const auto is_wow64_2 = is_wow64_2_fn) {
        USHORT machine = 0;
        if (!is_wow64_2(handle, &machine, nullptr)) {
            return false;
        }
        return machine != IMAGE_FILE_MACHINE_UNKNOWN;
    }

    static const auto is_wow64_fn = load_kernel32<IsWow64ProcessFn>("IsWow64Process");
    if (const auto is_wow64 = is_wow64_fn) {
        BOOL wow64 = FALSE;
        if (!is_wow64(handle, &wow64)) {
            return false;
        }
        return wow64 != FALSE;
    }

    return false;
}

using wk::common::UniqueHandle;

void* open_target(std::uint32_t pid, std::uint32_t& error) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (process == nullptr && GetLastError() == ERROR_ACCESS_DENIED) {
        /*
         * A process may grant query access but not SYNCHRONIZE; any handle keeps the PID. Other
         * errors (no such PID) would only fail again.
         */
        process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    }
    error = process == nullptr ? GetLastError() : 0;
    return process;
}

void* open_for(std::uint32_t pid, void* held, std::uint32_t access, std::uint32_t& error) {
    HANDLE copy = nullptr;
    if (held != nullptr &&
        DuplicateHandle(GetCurrentProcess(), static_cast<HANDLE>(held), GetCurrentProcess(), &copy, access, FALSE, 0)) {
        error = 0;
        return copy;
    }
    HANDLE process = OpenProcess(access, FALSE, pid);
    error = process == nullptr ? GetLastError() : 0;
    return process;
}

void close_target(void* process) {
    if (process != nullptr) {
        CloseHandle(static_cast<HANDLE>(process));
    }
}

WaitState poll_target(void* process) {
    switch (WaitForSingleObject(static_cast<HANDLE>(process), 0)) {
        case WAIT_OBJECT_0:
            return WaitState::Exited;
        case WAIT_FAILED:
            return WaitState::CannotWait;
        default:
            return WaitState::Running;
    }
}

bool target_exited(void* process) {
    const HANDLE handle = static_cast<HANDLE>(process);
    const WaitState state = poll_target(process);
    if (state != WaitState::CannotWait) {
        return state == WaitState::Exited;
    }
    /*
     * No SYNCHRONIZE: only the library's own handle, opened with query access alone (wk_send_handle
     * refuses a caller's handle without it). The exit code tells, except for a process that exited
     * with 259 (STILL_ACTIVE), which reads as running. Harmless: the handle keeps its PID from being
     * reused, so the methods reach that exited process and fail; only the status is less exact.
     */
    DWORD code = 0;
    return GetExitCodeProcess(handle, &code) && code != STILL_ACTIVE;
}

namespace {

/*
 * SECTION_IMAGE_INFORMATION, which NtQueryInformationProcess returns for ProcessImageInformation:
 * the image the process was started from, as loaded, not the file now on disk.
 */
struct SectionImageInformation {
    void* transfer_address;
    ULONG zero_bits;
    SIZE_T maximum_stack_size;
    SIZE_T committed_stack_size;
    ULONG subsystem_type;
    ULONG subsystem_version;
    ULONG operating_system_version;
    USHORT image_characteristics;
    USHORT dll_characteristics;
    USHORT machine;
    BOOLEAN image_contains_code;
    UCHAR image_flags;
    ULONG loader_flags;
    ULONG image_file_size;
    ULONG checksum;
};

constexpr int kProcessImageInformation = 37;

using NtQueryInformationProcessFn = LONG(WINAPI*)(HANDLE, int, PVOID, ULONG, PULONG);

NtQueryInformationProcessFn query_process_fn() {
    static const NtQueryInformationProcessFn fn = [] {
        NtQueryInformationProcessFn result = nullptr;
        if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
            result = wk::common::function_cast<NtQueryInformationProcessFn>(
                GetProcAddress(ntdll, "NtQueryInformationProcess"));
        }
        return result;
    }();
    return fn;
}

} // namespace

std::uint32_t image_subsystem(void* process) {
    const NtQueryInformationProcessFn query = query_process_fn();
    if (query == nullptr) {
        return 0;
    }
    SectionImageInformation info{};
    if (query(static_cast<HANDLE>(process), kProcessImageInformation, &info, sizeof(info), nullptr) < 0) {
        return 0;
    }
    return info.subsystem_type;
}

bool is_console_program(void* process) {
    return image_subsystem(process) == IMAGE_SUBSYSTEM_WINDOWS_CUI;
}

bool is_gui_program(void* process) {
    return image_subsystem(process) == IMAGE_SUBSYSTEM_WINDOWS_GUI;
}

namespace {

/* The integrity level of `process` (SECURITY_MANDATORY_*_RID); empty if it can't be read. */
std::optional<DWORD> integrity_level(HANDLE process) {
    HANDLE opened = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &opened)) {
        return std::nullopt;
    }
    const wk::common::UniqueHandle token{opened};
    alignas(TOKEN_MANDATORY_LABEL) BYTE label[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenIntegrityLevel, label, sizeof(label), &size)) {
        return std::nullopt;
    }
    const PSID sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(label)->Label.Sid;
    return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1u);
}

} // namespace

bool may_refuse_messages(void* process) {
    const std::optional<DWORD> own = integrity_level(GetCurrentProcess());
    const std::optional<DWORD> target = integrity_level(static_cast<HANDLE>(process));
    return !own || !target || *target > *own;
}

namespace {

/* Reads a T at `address` in `process`; false unless all of it was read. */
template <typename T> bool read_remote(HANDLE process, std::uintptr_t address, T& out) {
    SIZE_T read = 0;
    return address != 0 && ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), &out, sizeof(out), &read) &&
           read == sizeof(out);
}

constexpr int kProcessBasicInformation = 0;
constexpr int kProcessWow64Information = 26;

struct ProcessBasicInformation {
    LONG exit_status;
    void* peb;
    ULONG_PTR affinity;
    LONG base_priority;
    ULONG_PTR pid;
    ULONG_PTR parent_pid;
};

/*
 * Where the ConsoleFlags of RTL_USER_PROCESS_PARAMETERS are, and its pointer in the PEB, for a 64-bit
 * and a 32-bit process. Stable since Windows XP; bit 0 is "ignore Ctrl+C", which kernelbase's
 * CtrlRoutine checks before it runs any handler for CTRL_C_EVENT.
 */
constexpr std::uintptr_t kPebParameters64 = 0x20;
constexpr std::uintptr_t kConsoleFlags64 = 0x18;
constexpr std::uintptr_t kPebParameters32 = 0x10;
constexpr std::uintptr_t kConsoleFlags32 = 0x14;
constexpr ULONG kIgnoreCtrlC = 0x1;

} // namespace

std::optional<bool> ignores_ctrl_c(void* process) {
    const HANDLE handle = static_cast<HANDLE>(process);
    const NtQueryInformationProcessFn query = query_process_fn();
    if (query == nullptr) {
        return std::nullopt;
    }
    ULONG flags = 0;
    switch (route_to_target(process)) {
        case TargetRoute::SameMachine: {
            /* Our own pointer size: a WOW64 caller gets a WOW64 target's 32-bit PEB here. */
            ProcessBasicInformation info{};
            if (query(handle, kProcessBasicInformation, &info, sizeof(info), nullptr) < 0) {
                return std::nullopt;
            }
            const std::uintptr_t peb = reinterpret_cast<std::uintptr_t>(info.peb);
            constexpr bool wide = sizeof(void*) == 8;
            std::uintptr_t parameters = 0;
            if (!read_remote(handle, peb + (wide ? kPebParameters64 : kPebParameters32), parameters) ||
                !read_remote(handle, parameters + (wide ? kConsoleFlags64 : kConsoleFlags32), flags)) {
                return std::nullopt;
            }
            break;
        }
        case TargetRoute::ViaX86Helper: {
            /* A 32-bit target of this 64-bit process: its 32-bit PEB, which its 32-bit kernelbase reads. */
            ULONG_PTR peb32 = 0;
            if (query(handle, kProcessWow64Information, &peb32, sizeof(peb32), nullptr) < 0) {
                return std::nullopt;
            }
            std::uint32_t parameters = 0;
            if (!read_remote(handle, peb32 + kPebParameters32, parameters) ||
                !read_remote(handle, std::uintptr_t{parameters} + kConsoleFlags32, flags)) {
                return std::nullopt;
            }
            break;
        }
        case TargetRoute::Unsupported:
            return std::nullopt;
    }
    return (flags & kIgnoreCtrlC) != 0;
}

namespace {

/*
 * Where Environment and EnvironmentSize (in bytes) of RTL_USER_PROCESS_PARAMETERS are, for a 64-bit and a 32-bit
 * process; stable since Windows Vista, as kConsoleFlags64 is.
 */
constexpr std::uintptr_t kEnvironment64 = 0x80;
constexpr std::uintptr_t kEnvironmentSize64 = 0x3F0;
constexpr std::uintptr_t kEnvironment32 = 0x48;
constexpr std::uintptr_t kEnvironmentSize32 = 0x290;

/* The process environment_match reads, as the context of env_match_from's callbacks. */
struct EnvTarget {
    HANDLE handle;
    NtQueryInformationProcessFn query;
    bool wow64; /* a 32-bit process of this 64-bit one */
};

/* EnvLocationFn: Environment and EnvironmentSize of the EnvTarget `context`, from its PEB's process parameters. */
bool locate_env(void* context, std::uintptr_t& environment, std::size_t& size) {
    const EnvTarget& target = *static_cast<const EnvTarget*>(context);
    constexpr bool wide = sizeof(void*) == 8;
    if (target.wow64) {
        /* A 32-bit process of this 64-bit one: its 32-bit PEB and parameters, which its own code uses. */
        ULONG_PTR peb32 = 0;
        std::uint32_t parameters = 0;
        std::uint32_t environment32 = 0;
        std::uint32_t size32 = 0;
        if (target.query(target.handle, kProcessWow64Information, &peb32, sizeof(peb32), nullptr) < 0 ||
            !read_remote(target.handle, peb32 + kPebParameters32, parameters) ||
            !read_remote(target.handle, std::uintptr_t{parameters} + kEnvironment32, environment32) ||
            !read_remote(target.handle, std::uintptr_t{parameters} + kEnvironmentSize32, size32)) {
            return false;
        }
        environment = environment32;
        size = size32;
        return true;
    }
    /* The same pointer size (x64, ARM64 and x64 emulated on ARM64 share the 64-bit layout). */
    ProcessBasicInformation info{};
    std::uintptr_t parameters = 0;
    return target.query(target.handle, kProcessBasicInformation, &info, sizeof(info), nullptr) >= 0 &&
           read_remote(target.handle,
                       reinterpret_cast<std::uintptr_t>(info.peb) + (wide ? kPebParameters64 : kPebParameters32),
                       parameters) &&
           read_remote(target.handle, parameters + (wide ? kEnvironment64 : kEnvironment32), environment) &&
           read_remote(target.handle, parameters + (wide ? kEnvironmentSize64 : kEnvironmentSize32), size);
}

/* ReadMemoryFn: `bytes` bytes of the EnvTarget `context` at `at`, all of them or false. */
bool read_whole(void* context, std::uintptr_t at, void* into, std::size_t bytes) {
    SIZE_T read = 0;
    return ReadProcessMemory(static_cast<const EnvTarget*>(context)->handle, reinterpret_cast<LPCVOID>(at), into, bytes,
                             &read) &&
           read == bytes;
}

} // namespace

int environment_match(void* process, std::wstring_view name, std::optional<std::wstring_view> value) {
    EnvTarget target{static_cast<HANDLE>(process), query_process_fn(), false};
    if (target.query == nullptr || self_is_wow64()) {
        return -1; /* a 32-bit process on 64-bit Windows can't read a 64-bit one (wk_open_matching refuses first) */
    }
    if constexpr (sizeof(void*) == 8) {
        target.wow64 = process_is_wow64(process);
    }
    return env_match_from(locate_env, read_whole, &target, name, value);
}

std::uint32_t parent_pid(void* process) {
    const NtQueryInformationProcessFn query = query_process_fn();
    ProcessBasicInformation info{};
    if (query == nullptr ||
        query(static_cast<HANDLE>(process), kProcessBasicInformation, &info, sizeof(info), nullptr) < 0) {
        return 0;
    }
    return static_cast<std::uint32_t>(info.parent_pid);
}

bool process_image_path(void* process, std::wstring& out) {
    out.assign(32768, L'\0');
    auto size = static_cast<DWORD>(out.size());
    if (!QueryFullProcessImageNameW(static_cast<HANDLE>(process), 0, out.data(), &size)) {
        out.clear();
        return false;
    }
    out.resize(size);
    return true;
}

namespace {

/* A DWORD-sized fact from the token of `process`; empty if it can't be read. */
std::optional<DWORD> token_value(void* process, TOKEN_INFORMATION_CLASS what) {
    HANDLE opened = nullptr;
    if (!OpenProcessToken(static_cast<HANDLE>(process), TOKEN_QUERY, &opened)) {
        return std::nullopt;
    }
    const wk::common::UniqueHandle token{opened};
    DWORD value = 0;
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), what, &value, sizeof(value), &size)) {
        return std::nullopt;
    }
    return value;
}

} // namespace

std::optional<bool> process_elevated(void* process) {
    static_assert(sizeof(TOKEN_ELEVATION) == sizeof(DWORD));
    const std::optional<DWORD> elevated = token_value(process, TokenElevation);
    return elevated ? std::optional<bool>(*elevated != 0) : std::nullopt;
}

std::optional<std::uint32_t> process_session(void* process) {
    if (const std::optional<DWORD> session = token_value(process, TokenSessionId)) {
        return *session;
    }
    /* Another account's process may refuse its token. By PID then: the handle keeps it from being reused. */
    DWORD session = 0;
    return ProcessIdToSessionId(target_pid(process), &session) ? std::optional<std::uint32_t>(session) : std::nullopt;
}

bool process_command_line(void* process, std::wstring& out) {
    constexpr int kProcessCommandLineInformation = 60; /* a UNICODE_STRING and its text; Windows 8.1 and later */
    struct UnicodeString {
        USHORT length; /* in bytes */
        USHORT maximum_length;
        PWSTR buffer;
    };
    const NtQueryInformationProcessFn query = query_process_fn();
    if (query == nullptr) {
        return false;
    }
    std::vector<unsigned char> buffer(sizeof(UnicodeString) + 1024);
    for (int attempt = 0; attempt < 3; ++attempt) {
        ULONG needed = 0;
        const LONG status = query(static_cast<HANDLE>(process), kProcessCommandLineInformation, buffer.data(),
                                  static_cast<ULONG>(buffer.size()), &needed);
        if (status >= 0) {
            UnicodeString text{};
            std::memcpy(&text, buffer.data(), sizeof(text));
            const auto at = reinterpret_cast<std::uintptr_t>(text.buffer);
            const auto start = reinterpret_cast<std::uintptr_t>(buffer.data());
            if (at < start + sizeof(text) || at + text.length > start + buffer.size()) {
                return false; /* it should point into `buffer`, after the UNICODE_STRING */
            }
            out.assign(text.buffer, text.length / sizeof(wchar_t));
            return true;
        }
        /* A UNICODE_STRING holds at most 65535 bytes: anything more (seen from 32-bit callers) isn't a real size. */
        if (needed <= buffer.size() || needed > sizeof(UnicodeString) + 65536u) {
            return false; /* not a size the next try could fix */
        }
        buffer.resize(needed);
    }
    return false;
}

std::uint32_t target_pid(void* process) {
    return GetProcessId(static_cast<HANDLE>(process));
}

bool process_start_time(void* process, std::uint64_t& out, std::uint64_t* exited) {
    FILETIME created{};
    FILETIME ended{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(static_cast<HANDLE>(process), &created, &ended, &kernel, &user)) {
        return false;
    }
    out = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    if (exited != nullptr) {
        *exited = (static_cast<std::uint64_t>(ended.dwHighDateTime) << 32) | ended.dwLowDateTime;
    }
    return true;
}

namespace {

/*
 * The start of SYSTEM_PROCESS_INFORMATION, which NtQuerySystemInformation returns for SystemProcessInformation, one
 * for each process. Microsoft documents the call, the class and the other fields used here, but not create_time and
 * parent_pid: they are in what it calls Reserved1 and Reserved2, so list_process_starts checks them.
 */
struct SystemProcessInformation {
    ULONG next_entry_offset; /* 0 in the last one */
    ULONG number_of_threads;
    std::uint64_t reserved[3];
    std::uint64_t create_time;
    std::uint64_t user_time;
    std::uint64_t kernel_time;
    USHORT image_name_length;
    USHORT image_name_maximum_length;
    void* image_name;
    LONG base_priority;
    ULONG_PTR pid;
    ULONG_PTR parent_pid;
};
static_assert(offsetof(SystemProcessInformation, create_time) == 32);
static_assert(offsetof(SystemProcessInformation, image_name_length) == 56); /* 8 + Reserved1[48] */
static_assert(offsetof(SystemProcessInformation, pid) == (sizeof(void*) == 8 ? 80 : 68));

constexpr int kSystemProcessInformation = 5;
constexpr LONG kInfoLengthMismatch = static_cast<LONG>(0xC0000004); /* STATUS_INFO_LENGTH_MISMATCH */

using NtQuerySystemInformationFn = LONG(WINAPI*)(int, PVOID, ULONG, PULONG);

/* Fills `buffer` with those structures. Returns their length in bytes, 0 if the call fails. */
ULONG query_processes(std::vector<std::uint64_t>& buffer) {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query =
        ntdll == nullptr
            ? nullptr
            : wk::common::function_cast<NtQuerySystemInformationFn>(GetProcAddress(ntdll, "NtQuerySystemInformation"));
    /* The first call, with no buffer, asks for the size; processes can start between two calls. */
    for (int attempt = 0; query != nullptr && attempt < 5; ++attempt) {
        const auto given = static_cast<ULONG>(buffer.size() * sizeof(std::uint64_t));
        ULONG size = 0;
        const LONG status = query(kSystemProcessInformation, buffer.data(), given, &size);
        if (status != kInfoLengthMismatch) {
            return status >= 0 && size <= given ? size : 0;
        }
        buffer.resize(size / sizeof(std::uint64_t) + 8192); /* 64 KiB more than it needs */
    }
    return 0;
}

} // namespace

bool list_process_starts(std::vector<ProcessStart>& out) noexcept {
    out.clear();
    try {
        std::vector<std::uint64_t> buffer;
        const ULONG size = query_processes(buffer);
        const auto* const bytes = reinterpret_cast<const unsigned char*>(buffer.data());
        SystemProcessInformation info{};
        for (std::size_t at = 0; at + sizeof(info) <= size; at += info.next_entry_offset) {
            std::memcpy(&info, bytes + at, sizeof(info));
            out.push_back(ProcessStart{static_cast<std::uint32_t>(info.pid), info.create_time,
                                       static_cast<std::uint32_t>(info.parent_pid)});
            if (info.next_entry_offset == 0) {
                break;
            }
        }
        /* create_time and parent_pid aren't documented: trusted only while they are right about this process. */
        std::uint64_t self = 0;
        const std::uint32_t parent = parent_pid(GetCurrentProcess());
        const auto right = [&self, parent](const ProcessStart& start) {
            return start.pid == GetCurrentProcessId() && start.started == self && start.parent_pid == parent;
        };
        if (process_start_time(GetCurrentProcess(), self) && std::any_of(out.begin(), out.end(), right)) {
            return true;
        }
    } catch (...) { /* std::bad_alloc: not known, as when the call fails */
        out.clear();
        return false;
    }
    out.clear();
    return false;
}

/* This process's machine and WOW64 state never change, so they are looked up once. */
bool self_is_wow64() {
    static const bool cached = process_is_wow64(GetCurrentProcess());
    return cached;
}

namespace {

unsigned short native_machine_uncached() {
    static const auto is_wow64_2_fn = load_kernel32<IsWow64Process2Fn>("IsWow64Process2");
    if (const auto is_wow64_2 = is_wow64_2_fn) {
        USHORT process_machine = 0;
        USHORT native = 0;
        if (is_wow64_2(GetCurrentProcess(), &process_machine, &native)) {
            return native;
        }
    }
    return native_machine_without_wow64_2();
}

} // namespace

unsigned short native_machine_without_wow64_2() {
    static const auto get_native_fn = load_kernel32<GetNativeSystemInfoFn>("GetNativeSystemInfo");
    if (const auto get_native = get_native_fn) {
        SYSTEM_INFO info{};
        get_native(&info);
        return machine_of_architecture(info.wProcessorArchitecture);
    }
    return 0;
}

unsigned short running_machine_without_wow64_2(void* process) {
    static const auto is_wow64_fn = load_kernel32<IsWow64ProcessFn>("IsWow64Process");
    BOOL wow64 = FALSE;
    if (is_wow64_fn != nullptr && is_wow64_fn(static_cast<HANDLE>(process), &wow64)) {
        return machine_from_wow64(native_machine_without_wow64_2(), wow64 != FALSE);
    }
    return 0;
}

unsigned short native_machine() {
    static const unsigned short cached = native_machine_uncached();
    return cached;
}

unsigned short running_machine(void* process) {
    const HANDLE handle = static_cast<HANDLE>(process);
    /*
     * GetProcessInformation(ProcessMachineTypeInfo) gives the machine a process really runs, including
     * x64 under ARM64 emulation. It exists from Windows 11 (build 22000); older systems fail the call.
     */
    static const auto get_info_fn = load_kernel32<GetProcessInformationFn>("GetProcessInformation");
    if (const auto get_info = get_info_fn) {
        MachineTypeInfo info{};
        if (get_info(handle, kProcessMachineTypeInfo, &info, sizeof(info)) && info.process_machine != 0) {
            return info.process_machine;
        }
    }
    static const auto is_wow64_2_fn = load_kernel32<IsWow64Process2Fn>("IsWow64Process2");
    if (const auto is_wow64_2 = is_wow64_2_fn) {
        USHORT process_machine = 0;
        USHORT native = 0;
        if (!is_wow64_2(handle, &process_machine, &native)) {
            return 0;
        }
        if (process_machine != IMAGE_FILE_MACHINE_UNKNOWN) {
            return process_machine; /* a WOW64 process (x86 or ARM32) */
        }
        /*
         * Not WOW64. On ARM64 Windows that covers both native ARM64 and emulated x64 processes,
         * which IsWow64Process2 cannot tell apart. Report unknown rather than guess.
         */
        return native == kMachineArm64 ? 0 : native;
    }
    return running_machine_without_wow64_2(handle);
}

unsigned short self_machine() {
    static const unsigned short cached = running_machine(GetCurrentProcess());
    return cached;
}

TargetRoute route_to_target(void* process) {
    const unsigned short caller = self_machine();
    const unsigned short target = running_machine(process);
    const unsigned short native = native_machine();
    /* WOW64 state matters only when neither machine type is known (both queries failed). */
    const bool types_known = caller != 0 || target != 0;
    const bool caller_wow64 = !types_known && self_is_wow64();
    const bool target_wow64 = !types_known && process_is_wow64(process);
    if (machines_match(caller, target, native, caller_wow64, target_wow64)) {
        return TargetRoute::SameMachine;
    }
    if ((caller == IMAGE_FILE_MACHINE_AMD64 && target == IMAGE_FILE_MACHINE_I386) ||
        (!types_known && native != kMachineArm64 && !caller_wow64 && target_wow64)) {
        return TargetRoute::ViaX86Helper;
    }
    return TargetRoute::Unsupported;
}

namespace {

/* The helper's file, and the arguments that make it a helper. Returns 0, or the error that kept it from being found. */
std::uint32_t find_helper(HelperProgram program, std::wstring& path, std::wstring& mode_argument) {
    if (g_self_helper && program == HelperProgram::Native) {
        /*
         * The command-line tool is its own native helper: the same build, so the protocol always
         * matches, and nothing else needs to sit next to it. Looked up once, like the module directory.
         */
        static const PathOrError self = module_path(nullptr);
        if (self.error != 0) {
            return self.error;
        }
        path = self.path;
        mode_argument = std::wstring(wk::common::kHelperModeArgument) + L" ";
    }
    if (path.empty()) {
        std::wstring directory;
        if (const std::uint32_t error = helper_directory(directory); error != 0) {
            return error;
        }
        path = directory + (program == HelperProgram::X86 ? L"wk-helper-x86.exe" : native_helper_name());
    }
    return 0;
}

} // namespace

std::uint32_t missing_helper_error(HelperProgram program) {
    std::wstring path;
    std::wstring mode_argument;
    if (const std::uint32_t error = find_helper(program, path, mode_argument); error != 0) {
        return error;
    }
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return 0;
    }
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? error : 0;
}

HelperResult run_helper(HelperProgram program, const std::wstring& args, std::uint32_t extra_wait_ms) {
    std::wstring path;
    std::wstring mode_argument;
    if (const std::uint32_t error = find_helper(program, path, mode_argument); error != 0) {
        return {false, error, 0};
    }
    /* The protocol version goes first, so a helper from another version refuses (helper_codes.hpp). */
    std::wstring command_line =
        L"\"" + path + L"\" " + mode_argument + std::to_wstring(wk::common::kHelperProtocol) + L" " + args;

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};

    if (!CreateProcessW(path.c_str(), command_line.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &info)) {
        return {false, GetLastError(), 0};
    }
    const UniqueHandle helper_thread{info.hThread};
    const UniqueHandle helper{info.hProcess};

    if (WaitForSingleObject(helper.get(), helper_timeout_ms() + extra_wait_ms) != WAIT_OBJECT_0) {
        /* A stuck helper must not hang the caller. End it and report the timeout. */
        /* Best effort: the result is a timeout whether or not these succeed. */
        (void)TerminateProcess(helper.get(), 1);
        (void)WaitForSingleObject(helper.get(), 1000);
        /* The helper may already have sent its event, so the caller must not try another method. */
        return {true, wk::common::kWinErrorTimeout, wk::common::kHelperOutcomeUnknown};
    }
    DWORD exit_code = 0;
    if (!GetExitCodeProcess(helper.get(), &exit_code)) {
        /*
         * The helper ran, but without its exit code we cannot tell whether it sent the signal.
         * Report the outcome as unknown so no other method sends it a second time.
         */
        return {true, GetLastError(), wk::common::kHelperOutcomeUnknown};
    }

    return {true, 0, static_cast<std::uint32_t>(exit_code)};
}

} // namespace wk::core

#else

namespace wk::core {

std::uint32_t module_directory(std::wstring&) {
    return 50; /* ERROR_NOT_SUPPORTED */
}
bool set_helper_directory(const wchar_t*) {
    return false;
}
bool process_is_wow64(void*) {
    return false;
}
bool self_is_wow64() {
    return false;
}
unsigned short native_machine() {
    return 0;
}
unsigned short running_machine(void*) {
    return 0;
}
unsigned short native_machine_without_wow64_2() {
    return 0;
}
unsigned short running_machine_without_wow64_2(void*) {
    return 0;
}
unsigned short self_machine() {
    return 0;
}
TargetRoute route_to_target(void*) {
    return TargetRoute::Unsupported;
}
void* open_target(std::uint32_t, std::uint32_t& error) {
    error = 0;
    return nullptr;
}
void* open_for(std::uint32_t, void*, std::uint32_t, std::uint32_t& error) {
    error = 0;
    return nullptr;
}
void close_target(void*) {}
WaitState poll_target(void*) {
    return WaitState::Running;
}
bool target_exited(void*) {
    return false;
}
std::uint32_t parent_pid(void*) {
    return 0;
}
bool process_command_line(void*, std::wstring&) {
    return false;
}
int environment_match(void*, std::wstring_view, std::optional<std::wstring_view>) {
    return -1;
}
std::uint32_t target_pid(void*) {
    return 0;
}
bool process_start_time(void*, std::uint64_t&, std::uint64_t*) {
    return false;
}
bool list_process_starts(std::vector<ProcessStart>& out) noexcept {
    out.clear();
    return false;
}
bool is_console_program(void*) {
    return false;
}
bool may_refuse_messages(void*) {
    return true;
}
bool is_gui_program(void*) {
    return false;
}
std::uint32_t image_subsystem(void*) {
    return 0;
}
std::optional<bool> ignores_ctrl_c(void*) {
    return std::nullopt;
}
std::uint32_t missing_helper_error(HelperProgram) {
    return 0;
}
HelperResult run_helper(HelperProgram, const std::wstring&, std::uint32_t) {
    return {false, 0, 0};
}

} // namespace wk::core

#endif
