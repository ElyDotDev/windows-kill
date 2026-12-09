#include "windows_kill.h"

#include <cstddef>
#include <cstring>

#include "dispatch.hpp"
#include "process_util.hpp"

namespace {

constexpr std::uint32_t kVersion = WK_VERSION;

/* wk_version_string's text, built at compile time from the header: "4.0.0", plus "-label" if there is one. */
#define WK_STRINGIFY2(x) #x
#define WK_STRINGIFY(x) WK_STRINGIFY2(x)
struct VersionText {
    char text[64];
};
constexpr VersionText make_version_text() {
    constexpr char numbers[] =
        WK_STRINGIFY(WK_VERSION_MAJOR) "." WK_STRINGIFY(WK_VERSION_MINOR) "." WK_STRINGIFY(WK_VERSION_PATCH);
    constexpr char label[] = WK_VERSION_PRERELEASE;
    static_assert(sizeof numbers + sizeof label < sizeof(VersionText::text), "version text too long");
    VersionText version{};
    std::size_t n = 0;
    for (std::size_t i = 0; numbers[i] != '\0'; ++i) {
        version.text[n++] = numbers[i];
    }
    if (label[0] != '\0') {
        version.text[n++] = '-';
        for (std::size_t i = 0; label[i] != '\0'; ++i) {
            version.text[n++] = label[i];
        }
    }
    return version;
}
constexpr VersionText kVersionText = make_version_text();
#undef WK_STRINGIFY
#undef WK_STRINGIFY2

/*
 * The public structs' layouts are the ABI: a swapped or resized field breaks every compiled caller
 * while keeping the size. Pinned field by field.
 */
static_assert(offsetof(wk_options, struct_size) == 0);
static_assert(offsetof(wk_options, methods) == 4);
static_assert(offsetof(wk_options, flags) == 8);
static_assert(offsetof(wk_options, close_end_ms) == 12);
static_assert(sizeof(wk_options) == 16);
static_assert(offsetof(wk_result, struct_size) == 0);
static_assert(offsetof(wk_result, status) == 4);
static_assert(offsetof(wk_result, method_used) == 8);
static_assert(offsetof(wk_result, win32_error) == 12);
static_assert(offsetof(wk_result, reason) == 16);
static_assert(offsetof(wk_result, notes) == 20);
static_assert(sizeof(wk_result) == 24);
static_assert(sizeof(wk_signal) == 4 && sizeof(wk_status) == 4 && sizeof(wk_reason) == 4);
/* The status values are ABI too: callers compare them as numbers. */
static_assert(WK_OK == 0 && WK_ERR_INVALID_ARGUMENT == 1 && WK_ERR_NO_SUCH_PROCESS == 2 && WK_ERR_PERMISSION == 3 &&
              WK_ERR_NOT_ATTACHED == 4 && WK_ERR_METHOD_UNAVAILABLE == 5 && WK_ERR_SYSTEM == 6 &&
              WK_REQUESTED == 7 && WK_ERR_BUFFER_TOO_SMALL == 8,
              "wk_status values are ABI");
static_assert(WK_REASON_NONE == 0 && WK_REASON_NOT_SUPPORTED == 1 && WK_REASON_FLAG_REQUIRED == 2 &&
              WK_REASON_HELPER_MISSING == 3 && WK_REASON_SHARED_CONSOLE == 4 && WK_REASON_NO_WINDOW == 5 &&
              WK_REASON_HELPER_MISMATCH == 6 && WK_REASON_OTHERS_ON_CONSOLE == 7 && WK_REASON_ROUTINE_MISMATCH == 8,
              "wk_reason values are ABI");

/* struct_size of the first wk_options layout: struct_size, methods, flags. */
constexpr std::size_t kMinOptionsSize = offsetof(wk_options, close_end_ms);
static_assert(kMinOptionsSize == 12);

/*
 * The method and flag bits this version knows. Others, including the reserved ones of removed methods,
 * are refused rather than ignored, so a bit can be given a meaning later without changing what an
 * existing caller gets.
 */
constexpr std::uint32_t kKnownMethods = WK_METHOD_DEFAULT | WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP |
                                       WK_METHOD_WINDOW_CLOSE | WK_METHOD_TERMINATE;
constexpr std::uint32_t kKnownFlags = WK_FLAG_DEBUG_TRACE | WK_FLAG_ALLOW_TERMINATE | WK_FLAG_ALLOW_CONSOLE_WIDE;

/* Larger option structs are refused: no real caller's struct comes near it, and it bounds the scan below. */
constexpr std::uint32_t kMaxOptionsSize = 4096;

/*
 * A caller built against a newer header passes a larger struct. Its fields this library doesn't know
 * must all be 0 (the "unset" value of every option), or the call is refused: an option the caller
 * set but this library can't apply is never silently dropped. The rule Linux uses for openat2.
 */
bool unknown_tail_is_zero(const wk_options* opts) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(opts);
    for (std::uint32_t i = sizeof(wk_options); i < opts->struct_size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

/*
 * Every field of wk_options and wk_result is 4 bytes, so a real struct_size is a multiple of 4. Any
 * other size ends inside a field (13 covers one byte of close_end_ms) and is refused, not rounded.
 */
constexpr bool whole_fields(std::uint32_t struct_size) {
    return struct_size % 4 == 0;
}

} // namespace

bool wk::core::valid_signal(wk_signal sig) {
    return sig == WK_SIGBREAK || sig == WK_SIGINT || sig == WK_SIGCLOSE || sig == WK_SIGTERM || sig == WK_SIGKILL;
}

/* Returns false if the options struct is malformed; the outputs are filled otherwise. */
bool wk::core::resolve_options(const wk_options* opts, std::uint32_t& methods, std::uint32_t& flags,
                               std::uint32_t& close_end_ms) {
    close_end_ms = 0;
    if (opts == nullptr) {
        flags = 0;
        methods = wk::core::enabled_methods(WK_METHOD_DEFAULT, flags);
        return true;
    }
    /*
     * Callers built against an older, smaller wk_options pass a smaller struct_size. Accept any size
     * from the first three fields up, and read a later field only when struct_size covers it.
     */
    if (opts->struct_size < kMinOptionsSize || opts->struct_size > kMaxOptionsSize ||
        !whole_fields(opts->struct_size) || !unknown_tail_is_zero(opts)) {
        return false;
    }
    if (opts->struct_size >= offsetof(wk_options, close_end_ms) + sizeof(opts->close_end_ms)) {
        if (opts->close_end_ms > WK_CLOSE_END_MS_MAX) {
            return false;
        }
        close_end_ms = opts->close_end_ms;
    }
    /* An empty list is refused, not read as the default set: WK_METHOD_DEFAULT asks for that. */
    if (opts->methods == WK_METHOD_NONE || (opts->methods & ~kKnownMethods) != 0 ||
        (opts->flags & ~kKnownFlags) != 0) {
        return false;
    }
    flags = opts->flags;
    methods = wk::core::enabled_methods(opts->methods, flags);
    return true;
}

namespace {
using wk::core::resolve_options;
using wk::core::valid_signal;

static_assert(sizeof(wk_result) == WK_RESULT_SIZE_4_0, "wk_result grew: add a WK_RESULT_SIZE_ for the new layout");

wk_result with_status(wk_status status) {
    wk_result r{};
    r.status = status;
    r.reason = WK_REASON_NONE;
    return r;
}

wk_result invalid() {
    return with_status(WK_ERR_INVALID_ARGUMENT);
}

wk_result no_such_process() {
    return with_status(WK_ERR_NO_SUCH_PROCESS);
}

/* An exception (only std::bad_alloc is possible) never leaves a C function: it becomes this. */
wk_result out_of_memory() {
    wk_result r = with_status(WK_ERR_SYSTEM);
    r.win32_error = 8; /* ERROR_NOT_ENOUGH_MEMORY */
    return r;
}

#if defined(_WIN32)
/* ERROR_INVALID_PARAMETER from OpenProcess: no process has this PID. */
constexpr std::uint32_t kNoSuchPid = 87;

/* The target couldn't be opened at all, so no handle can keep its PID: nothing is sent. */
wk_result open_failed(std::uint32_t error) {
    wk_result r = with_status(error == 5 /* ERROR_ACCESS_DENIED */ ? WK_ERR_PERMISSION : WK_ERR_SYSTEM);
    r.win32_error = error;
    return r;
}
#endif

/* The handle held on the target for a call, closed however the call ends. */
class HeldTarget {
public:
    explicit HeldTarget(void* process) noexcept : process_(process) {}
    ~HeldTarget() { wk::core::close_target(process_); }
    HeldTarget(const HeldTarget&) = delete;
    HeldTarget& operator=(const HeldTarget&) = delete;
    HeldTarget(HeldTarget&&) = delete;
    HeldTarget& operator=(HeldTarget&&) = delete;

private:
    void* process_;
};

/*
 * A caller's result struct is usable: none, or a struct_size of 0 (the 4.0 layout), or at least that
 * and made of whole fields.
 */
bool result_size_ok(const wk_result* out) {
    return out == nullptr || out->struct_size == 0 ||
           (out->struct_size >= WK_RESULT_SIZE_4_0 && whole_fields(out->struct_size));
}

/*
 * Copies the result out, if the caller asked for it, and returns its status. Fills as much as both
 * sides know: struct_size 0 means the 4.0 layout; a larger size than this library's gets this
 * library's fields. struct_size is written back as the bytes filled. Every send ends here.
 */
wk_status deliver(const wk_result& r, wk_result* out) {
    if (out != nullptr) {
        const std::uint32_t asked = out->struct_size == 0 ? WK_RESULT_SIZE_4_0 : out->struct_size;
        const std::uint32_t filled = asked < sizeof(wk_result) ? asked : static_cast<std::uint32_t>(sizeof(wk_result));
        wk_result copy = r;
        copy.struct_size = filled;
        std::memcpy(out, &copy, filled);
    }
    return r.status;
}

/*
 * Windows ignores a PID's two low bits when opening a process, so 1233 opens process 1232, while
 * every other use of the PID (the console's process list, a window's owner) compares it exactly.
 * No process is given such an ID, so one is a caller's mistake: refused, not resolved to whichever
 * process it aliases.
 */
constexpr std::uint32_t kPidIgnoredBits = 3;

wk_result send_by_pid(uint32_t pid, wk_signal sig, const wk_options* opts) {
    if (pid == 0 || (pid & kPidIgnoredBits) != 0 || !valid_signal(sig)) {
        return invalid();
    }

    std::uint32_t methods = 0;
    std::uint32_t flags = 0;
    std::uint32_t close_end_ms = 0;
    if (!resolve_options(opts, methods, flags, close_end_ms)) {
        return invalid();
    }

    /*
     * Hold one handle on the target for the whole call, so its PID can't be given to another process
     * while the methods run. Without one, nothing is sent: a method that works by PID (console
     * attach, a window's owner) could reach a new process given the PID if the target exited.
     */
    std::uint32_t open_error = 0;
    void* process = wk::core::open_target(pid, open_error);
#if defined(_WIN32)
    if (process == nullptr) {
        return open_error == kNoSuchPid ? no_such_process() : open_failed(open_error);
    }
#endif
    /* Off Windows there is nothing to open, and no method runs: the stub's nullptr is let through. */
    const HeldTarget held(process);
    if (process != nullptr && wk::core::target_exited(process)) {
        return no_such_process();
    }

    wk::core::Request request{pid, sig, flags, close_end_ms};
    request.process = process;
    return wk::core::dispatch_send(request, methods);
}

wk_result send_by_handle(void* process, wk_signal sig, const wk_options* opts) {
    if (process == nullptr || !valid_signal(sig)) {
        return invalid();
    }

    std::uint32_t methods = 0;
    std::uint32_t flags = 0;
    std::uint32_t close_end_ms = 0;
    if (!resolve_options(opts, methods, flags, close_end_ms)) {
        return invalid();
    }

    /* The caller's handle keeps the PID from being reused; it stays the caller's to close. */
    const std::uint32_t pid = wk::core::target_pid(process);
    if (pid == 0) {
        return invalid(); /* not a process handle, or no PROCESS_QUERY_LIMITED_INFORMATION access */
    }
    switch (wk::core::poll_target(process)) {
    case wk::core::WaitState::CannotWait:
        return invalid(); /* no SYNCHRONIZE: whether it has exited can't be told for sure */
    case wk::core::WaitState::Exited:
        return no_such_process();
    case wk::core::WaitState::Running:
        break;
    }

    wk::core::Request request{pid, sig, flags, close_end_ms};
    request.process = process;
    return wk::core::dispatch_send(request, methods);
}

} // namespace

extern "C" {

wk_status WK_CALL wk_send(uint32_t pid, wk_signal sig, const wk_options* opts, wk_result* result) {
    if (!result_size_ok(result)) {
        return WK_ERR_INVALID_ARGUMENT; /* checked before sending; the caller's struct is too small to fill */
    }
    /*
     * Allocation (building a helper's command line) is the only thing that can throw, and only before
     * a method sends: a method that sent ends the chain at once. So an error is a truthful answer.
     */
    try {
        return deliver(send_by_pid(pid, sig, opts), result);
    } catch (...) {
        return deliver(out_of_memory(), result);
    }
}

wk_status WK_CALL wk_send_handle(void* process, wk_signal sig, const wk_options* opts, wk_result* result) {
    if (!result_size_ok(result)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    try {
        return deliver(send_by_handle(process, sig, opts), result);
    } catch (...) {
        return deliver(out_of_memory(), result);
    }
}

const char* WK_CALL wk_reason_string(wk_reason reason) {
    switch (reason) {
        case WK_REASON_NONE:              return "none";
        case WK_REASON_NOT_SUPPORTED:     return "signal or target not supported by any enabled method";
        case WK_REASON_FLAG_REQUIRED:     return "an opt-in flag is required (see WK_FLAG_ALLOW_*)";
        case WK_REASON_HELPER_MISSING:    return "a helper executable is missing next to the library, or can't start";
        case WK_REASON_SHARED_CONSOLE:    return "the caller shares the target's console";
        case WK_REASON_NO_WINDOW:         return "the target has no top-level window";
        case WK_REASON_OTHERS_ON_CONSOLE: return "other processes share the target's console and would be signaled too (WK_FLAG_ALLOW_CONSOLE_WIDE allows it)";
        case WK_REASON_HELPER_MISMATCH:   return "a helper executable next to the library is from another version; install the helpers that came with this library";
        case WK_REASON_ROUTINE_MISMATCH:  return "the Ctrl handler routine is at a different address in the target (another kernelbase.dll, such as in a container)";
    }
    return "unknown reason";
}

const char* WK_CALL wk_status_string(wk_status status) {
    switch (status) {
        case WK_OK:                       return "ok";
        case WK_ERR_INVALID_ARGUMENT:     return "invalid argument";
        case WK_ERR_NO_SUCH_PROCESS:      return "no such process";
        case WK_ERR_PERMISSION:           return "permission denied";
        case WK_ERR_NOT_ATTACHED:         return "target is not attached to a console";
        case WK_ERR_METHOD_UNAVAILABLE:   return "no delivery method succeeded";
        case WK_ERR_SYSTEM:               return "system error";
        case WK_REQUESTED:                return "requested (the target may still refuse)";
        case WK_ERR_BUFFER_TOO_SMALL:     return "buffer too small";
    }
    return "unknown status";
}

uint32_t WK_CALL wk_version(void) {
    return kVersion;
}

const char* WK_CALL wk_version_string(void) {
    return kVersionText.text;
}

wk_status WK_CALL wk_set_helper_dir(const wchar_t* directory) {
    try {
        return wk::core::set_helper_directory(directory) ? WK_OK : WK_ERR_INVALID_ARGUMENT;
    } catch (...) { /* std::bad_alloc: nothing changed */
        return WK_ERR_SYSTEM;
    }
}

} // extern "C"
