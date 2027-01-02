#ifndef WK_CORE_PROCESS_UTIL_HPP
#define WK_CORE_PROCESS_UTIL_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wk::core {

/* Result of launching a helper process. */
struct HelperResult {
    bool launched;              /* false if the helper could not be started */
    std::uint32_t launch_error; /* Win32 error when !launched, or why the outcome is unknown */
    std::uint32_t exit_code;    /* helper's exit code when launched; kHelperOutcomeUnknown if unknown */
};

/*
 * Directory of the running module (this DLL or EXE), with a trailing backslash: of the file itself,
 * with a symbolic link to it followed, since the helpers sit next to the file. Returns 0, or the
 * Win32 error that kept it from being found (never 0 then); `out` is set only on success.
 */
std::uint32_t module_directory(std::wstring& out);

/*
 * wk_set_helper_dir: the folder the helpers are looked up in instead of module_directory, with a trailing
 * backslash; empty for module_directory. Returns false for a relative or too long path.
 */
bool set_helper_directory(const wchar_t* directory);

/* wk_set_helper_timeout: false above WK_CLOSE_END_MS_MAX; 0 is the default (kHelperTimeoutMs). Portable. */
bool set_helper_timeout(std::uint32_t ms);

/* How long run_helper waits for a helper before ending it, as wk_set_helper_timeout set it. */
std::uint32_t helper_timeout_ms();

/*
 * The check set_helper_directory makes: a drive path ("C:\...") or a UNC path with a server and a share
 * ("\\server\share..."), under 32767 characters. Portable, so it can be tested and fuzzed anywhere.
 * Exported as wk_check_helper_dir.
 */
bool is_helper_directory_path(std::wstring_view value);

/*
 * Which helper a method runs.
 *   Native: one for this build's machine. That is wk-helper-x64.exe, wk-helper-x86.exe or
 *           wk-helper-arm64.exe from the module directory; with g_self_helper set (the
 *           command-line tool), the running executable itself, in its helper mode.
 *   X86:    wk-helper-x86.exe from the module directory, for 32-bit targets of a 64-bit caller.
 */
enum class HelperProgram { Native, X86 };

/*
 * Set by a program that is its own native helper (windows-kill.exe, first thing in wmain): Native then runs that
 * program with --wk-helper, not wk-helper-*.exe. The library never sets it.
 */
extern bool g_self_helper;

/* True if the process is a 32-bit process running under WOW64 on 64-bit Windows. */
bool process_is_wow64(void* process);

/*
 * Asks Windows whether `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION) is critical: false, with `error`
 * set, if it can't be told. IsProcessCritical; a variable only so that a unit test can have a critical process without
 * one.
 */
extern bool (*g_query_critical)(void* process, bool& critical, std::uint32_t& error);

/*
 * Whether `process` must not be signaled without WK_FLAG_ALLOW_CRITICAL: it is critical, so its end crashes Windows, or
 * that can't be told, with the query's error in `error` (0 otherwise). False for nullptr and for one that has exited.
 */
bool refused_as_critical(void* process, std::uint32_t& error);

/* True if this process is running under WOW64. */
bool self_is_wow64();

/* IMAGE_FILE_MACHINE_ARM64, AMD64 and I386, kept here so the portable code below does not need windows.h. */
constexpr unsigned short kMachineArm64 = 0xAA64;
constexpr unsigned short kMachineAmd64 = 0x8664;
constexpr unsigned short kMachineI386 = 0x014C;

/* GetNativeSystemInfo's wProcessorArchitecture as a machine type (x86, x64 or ARM64), or 0 for any other. */
constexpr unsigned short machine_of_architecture(unsigned short architecture) {
    switch (architecture) {
        case 0: /* PROCESSOR_ARCHITECTURE_INTEL */
            return kMachineI386;
        case 9: /* PROCESSOR_ARCHITECTURE_AMD64 */
            return kMachineAmd64;
        case 12: /* PROCESSOR_ARCHITECTURE_ARM64 */
            return kMachineArm64;
        default:
            return 0;
    }
}

/*
 * A process's machine type from the native one and IsWow64Process, where kernel32.dll has no
 * IsWow64Process2 (Windows Server 2016, build 14393). Exact on x64 and x86 Windows; 0 on
 * any other, as on ARM64 Windows a WOW64 process may be x86 or ARM32, and x64 runs emulated.
 */
constexpr unsigned short machine_from_wow64(unsigned short native, bool wow64) {
    if (native == kMachineAmd64) {
        return wow64 ? kMachineI386 : kMachineAmd64;
    }
    return native == kMachineI386 && !wow64 ? kMachineI386 : 0;
}

/* The system's native machine type (IsWow64Process2, or GetNativeSystemInfo), or 0 if the system cannot tell. */
unsigned short native_machine();

/*
 * The machine type a process runs (AMD64, ARM64, I386, ...), or 0 if the system cannot tell.
 * Uses GetProcessInformation(ProcessMachineTypeInfo) where it exists (Windows 11 and later), which
 * tells an x64 process under ARM64 emulation from a native ARM64 one. Elsewhere it uses
 * IsWow64Process2, which cannot tell those apart on ARM64 Windows, so a non-WOW64 process there
 * is reported as 0; and without it, IsWow64Process (machine_from_wow64).
 */
unsigned short running_machine(void* process);

/* What native_machine and running_machine fall back to without IsWow64Process2 (the unit tests compare them). */
unsigned short native_machine_without_wow64_2();
unsigned short running_machine_without_wow64_2(void* process);

/* running_machine of this process, looked up once. */
unsigned short self_machine();

/*
 * Whether two processes run the same machine code, from their machine types (0 = unknown), the
 * native machine, and their WOW64 flags. Known types are compared; if only one is known, the other
 * couldn't be queried, so the answer is false (never assume a match). With both unknown (both
 * queries failed), ARM64 Windows gives false (x64 emulation makes the WOW64 flags
 * unreliable there); other systems compare the WOW64 flags, since they run only x64 and x86 code.
 */
constexpr bool machines_match(unsigned short self, unsigned short target, unsigned short native, bool self_wow64,
                              bool target_wow64) {
    if (self != 0 || target != 0) {
        return self != 0 && self == target;
    }
    if (native == kMachineArm64) {
        return false;
    }
    return self_wow64 == target_wow64;
}

/*
 * How code for `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION) can be run: from this
 * process when both run the same machine code; through wk-helper-x86.exe for a 32-bit (I386) target
 * of an AMD64 caller (or, without machine types on old Windows, a WOW64 target of a 64-bit caller,
 * except on ARM64 Windows, where a WOW64 target may be ARM32); otherwise not at all.
 */
enum class TargetRoute { SameMachine, ViaX86Helper, Unsupported };
TargetRoute route_to_target(void* process);

/*
 * The handle a call holds on its target from start to end. While any handle to a process is open,
 * Windows doesn't give its PID to another process, so every later open by PID in the same call
 * reaches the same process. Opened with PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, or, if
 * the process refuses SYNCHRONIZE, with query access alone (any handle keeps the PID). Returns
 * nullptr if both opens fail, with `error` set to the last GetLastError().
 */
void* open_target(std::uint32_t pid, std::uint32_t& error);
void close_target(void* process);

/*
 * A new handle (the caller closes it) to the target with `access`. Duplicated from `held`, the
 * call's handle (the caller's own, for wk_send_handle), when that gives the access: a handle handed
 * over by a broker may carry rights an open by PID would be refused. Otherwise opened by `pid`.
 * Returns nullptr if neither works, with `error` set to the open's GetLastError().
 */
void* open_for(std::uint32_t pid, void* held, std::uint32_t access, std::uint32_t& error);

/*
 * One look at `process` (a HANDLE) with a zero wait: running, exited, or CannotWait when the
 * handle lacks SYNCHRONIZE access (or isn't a waitable handle).
 */
enum class WaitState { Running, Exited, CannotWait };
WaitState poll_target(void* process);

/*
 * True if `process` (a HANDLE) has exited. Exact with SYNCHRONIZE; with only
 * PROCESS_QUERY_LIMITED_INFORMATION, a process that exited with code 259 reads as running.
 */
bool target_exited(void* process);

/* The PID of `process` (a HANDLE), or 0 if it can't be read (needs PROCESS_QUERY_LIMITED_INFORMATION). */
std::uint32_t target_pid(void* process);

/* When `process` started, as a FILETIME in one number, and when it exited (0 while it runs). False if unreadable. */
bool process_start_time(void* process, std::uint64_t& out, std::uint64_t* exited = nullptr);

/* When the process with this PID started, as process_start_time gives it (0 if not known), and its parent's PID. */
struct ProcessStart {
    std::uint32_t pid;
    std::uint64_t started;
    std::uint32_t parent_pid = 0;
};

/*
 * Every process's start time, without opening any: for those this process may not open. False, with `out` empty, if
 * Windows doesn't tell, or what it says of this process is wrong. Doesn't throw. Windows only.
 */
bool list_process_starts(std::vector<ProcessStart>& out) noexcept;

/* True only if `starts` says that `pid` started before `time`; false when its start isn't known. */
bool started_before(const std::vector<ProcessStart>& starts, std::uint32_t pid, std::uint64_t time);

/*
 * The PID `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION) names as its parent's, or 0 if it can't be
 * read. Read through the handle, so it is this process's, not one of an earlier process with its PID.
 */
std::uint32_t parent_pid(void* process);

/* The full path of the program `process` (a HANDLE) runs; false if it can't be read. Windows only. */
bool process_image_path(void* process, std::wstring& out);

/* Whether `process` (a HANDLE) runs elevated (TokenElevation); empty if that can't be read. Windows only. */
std::optional<bool> process_elevated(void* process);

/* The Windows session `process` (a HANDLE) runs in; empty if that can't be read. Windows only. */
std::optional<std::uint32_t> process_session(void* process);

/*
 * The command line of `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION), read through the handle; false if it
 * can't be read. Throws std::bad_alloc.
 */
bool process_command_line(void* process, std::wstring& out);

/*
 * Whether the Windows environment block `block` ("NAME=VALUE\0...\0\0", `length` characters, perhaps more than the
 * block) has the variable `name` (case ignored, as Windows looks it up: the first entry of that name) with `value`
 * (exact; nullopt: any): 1 if it has, 0 if not, -1 if the block ends before that is known (no terminator). Portable.
 */
int env_block_match(const wchar_t* block, std::size_t length, std::wstring_view name,
                    std::optional<std::wstring_view> value);

/* The largest environment block read, in bytes: a larger one counts as unreadable. */
constexpr std::size_t kEnvironmentCap = std::size_t{4} << 20;

/* Fills `into` with the `bytes` bytes at `at` in the memory `context` stands for; false unless all of them are read. */
using ReadMemoryFn = bool (*)(void* context, std::uintptr_t at, void* into, std::size_t bytes);

/*
 * The size in bytes, up to and with its \0\0, of the UTF-16 environment block at `address`, for a process whose
 * EnvironmentSize isn't set: read by `read` a page at a time, none past a page's end before that page is needed and
 * none past kEnvironmentCap bytes. Any address, an odd one too. 0 if a read fails or no \0\0 is found in those bytes.
 * Portable.
 */
std::size_t measure_env_block(std::uintptr_t address, ReadMemoryFn read, void* context);

/* Sets `environment` and `size` to Environment and EnvironmentSize (bytes; 0: not set) of the process `context`. */
using EnvLocationFn = bool (*)(void* context, std::uintptr_t& environment, std::size_t& size);

/*
 * environment_match's reading, through `locate` and `read` on the process `context`: the block at `environment`,
 * `size` bytes long (measure_env_block when that's 0), copied and then given to env_block_match. -1 if `locate` fails,
 * or if no well-formed copy is made in two attempts. What is read is wiped before the return. Throws std::bad_alloc.
 * Portable.
 */
int env_match_from(EnvLocationFn locate, ReadMemoryFn read, void* context, std::wstring_view name,
                   std::optional<std::wstring_view> value);

/*
 * env_block_match on the environment of `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION and
 * PROCESS_VM_READ), read from its memory: -1 if it can't be read (from a 32-bit process on 64-bit Windows, one whose
 * pointer size differs). What is read is wiped before the return. Throws std::bad_alloc.
 */
int environment_match(void* process, std::wstring_view name, std::optional<std::wstring_view> value);

/*
 * True if `process` (a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION) was started from a console
 * program (subsystem IMAGE_SUBSYSTEM_WINDOWS_CUI). Read from the image as loaded, not from the file,
 * which may be unreadable to the caller or replaced since. False if it isn't, or if that can't be read.
 */
bool is_console_program(void* process);

/* The subsystem of the image `process` was started from (IMAGE_SUBSYSTEM_*), as loaded; 0 if it can't be read. */
std::uint32_t image_subsystem(void* process);

/* True only if `process` is known to be a GUI program (IMAGE_SUBSYSTEM_WINDOWS_GUI); false if unreadable. */
bool is_gui_program(void* process);

/*
 * Whether Windows may refuse this process's window messages to `process` (UIPI): true if its integrity level is higher
 * than this process's (an elevated one, say), or if either can't be read.
 */
bool may_refuse_messages(void* process);

/*
 * Whether `process` (a handle with PROCESS_QUERY_LIMITED_INFORMATION and PROCESS_VM_READ) ignores
 * Ctrl+C; empty when that can't be read. See WK_NOTE_CTRL_C_IGNORED.
 */
std::optional<bool> ignores_ctrl_c(void* process);

/*
 * Launches the helper with the protocol version and `args`, waits for it, and returns its exit code.
 * `extra_wait_ms` is added to the usual helper timeout, for a helper that waits on purpose.
 */
HelperResult run_helper(HelperProgram program, const std::wstring& args, std::uint32_t extra_wait_ms = 0);

/*
 * The launch_error run_helper would give because the helper's file isn't where it looks for it; 0 if the file is there,
 * or that can't be told. Starts nothing.
 */
std::uint32_t missing_helper_error(HelperProgram program);

} // namespace wk::core

#endif
