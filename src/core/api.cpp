#include "windows_kill.h"

#include <cstddef>
#include <optional>
#include <string>

#include "abi.hpp"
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
                  WK_REQUESTED == 7 && WK_ERR_BUFFER_TOO_SMALL == 8 && WK_ERR_CANCELLED == 9 &&
                  WK_ERR_PROTECTED_MATCH == 10 && WK_ERR_ANCESTORS_UNKNOWN == 11 && WK_ERR_SEVERAL_MATCHES == 12,
              "wk_status values are ABI");
static_assert(WK_REASON_NONE == 0 && WK_REASON_NOT_SUPPORTED == 1 && WK_REASON_FLAG_REQUIRED == 2 &&
                  WK_REASON_HELPER_MISSING == 3 && WK_REASON_SHARED_CONSOLE == 4 && WK_REASON_NO_WINDOW == 5 &&
                  WK_REASON_HELPER_MISMATCH == 6 && WK_REASON_OTHERS_ON_CONSOLE == 7 &&
                  WK_REASON_ROUTINE_MISMATCH == 8 && WK_REASON_OTHER_SESSION == 9,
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
constexpr std::uint32_t kKnownFlags = WK_FLAG_DEBUG_TRACE | WK_FLAG_ALLOW_TERMINATE | WK_FLAG_ALLOW_CONSOLE_WIDE |
                                      WK_FLAG_ALLOW_END_SESSION | WK_FLAG_BREAK_IF_CTRL_C_IGNORED |
                                      WK_FLAG_CTRL_C_EXIT_CODE | WK_FLAG_ALLOW_THREAD_QUIT | WK_FLAG_ALLOW_CRITICAL;

using wk::core::whole_fields;

} // namespace

bool wk::core::valid_signal(wk_signal sig) {
    return sig == WK_SIGBREAK || sig == WK_SIGINT || sig == WK_SIGCLOSE || sig == WK_SIGSHUTDOWN || sig == WK_SIGTERM ||
           sig == WK_SIGKILL;
}

/* Returns false if the options struct is malformed or asks for what `sig` can't do; the outputs are filled otherwise.
 */
bool wk::core::resolve_options(const wk_options* opts, wk_signal sig, std::uint32_t& methods, std::uint32_t& flags,
                               std::uint32_t& close_end_ms) {
    return options_problem(opts, sig, methods, flags, close_end_ms) == WK_OPTION_OK;
}

wk_option_problem wk::core::options_problem(const wk_options* opts, wk_signal sig, std::uint32_t& methods,
                                            std::uint32_t& flags, std::uint32_t& close_end_ms) {
    close_end_ms = 0;
    if (opts == nullptr) {
        flags = 0;
        methods = wk::core::enabled_methods(WK_METHOD_DEFAULT, flags, sig);
        return WK_OPTION_OK;
    }
    /*
     * Callers built against an older, smaller wk_options pass a smaller struct_size. Accept any size
     * from the first three fields up, and read a later field only when struct_size covers it.
     */
    if (opts->struct_size < kMinOptionsSize || !whole_fields(opts->struct_size) ||
        !wk::core::tail_is_zero(opts, opts->struct_size, sizeof(wk_options))) {
        return WK_OPTION_STRUCT_SIZE;
    }
    /* An empty list is refused, not read as the default set: WK_METHOD_DEFAULT asks for that. */
    if (opts->methods == WK_METHOD_NONE || (opts->methods & ~kKnownMethods) != 0) {
        return WK_OPTION_METHODS;
    }
    if ((opts->flags & ~kKnownFlags) != 0) {
        return WK_OPTION_FLAGS;
    }
    if (opts->struct_size >= offsetof(wk_options, close_end_ms) + sizeof(opts->close_end_ms)) {
        if (opts->close_end_ms > WK_CLOSE_END_MS_MAX) {
            return WK_OPTION_CLOSE_END_RANGE;
        }
        if (opts->close_end_ms != 0 && sig != WK_SIGCLOSE) {
            return WK_OPTION_CLOSE_END_SIGNAL;
        }
        close_end_ms = opts->close_end_ms;
    }
    flags = opts->flags;
    methods = wk::core::enabled_methods(opts->methods, flags, sig);
    return WK_OPTION_OK;
}

namespace {
using wk::core::resolve_options;
using wk::core::valid_signal;

static_assert(sizeof(wk_result) == WK_RESULT_SIZE_4_0, "wk_result grew: add a WK_RESULT_SIZE_ for the new layout");
static_assert(sizeof(wk_explanation) == WK_EXPLANATION_SIZE_4_0 && sizeof(wk_method_check) == 12);
static_assert(sizeof(wk_process_details) == WK_PROCESS_DETAILS_SIZE_4_0 && offsetof(wk_process_details, started) == 24);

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
/* The target couldn't be opened at all, so no handle can keep its PID: nothing is sent. */
wk_result open_failed(std::uint32_t error) {
    wk_result r = with_status(wk::core::open_error_status(error));
    r.win32_error = r.status == WK_ERR_NO_SUCH_PROCESS ? 0 : error;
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

/* A caller's result struct is usable: none, or a size the library can fill. */
bool result_size_ok(const wk_result* out) {
    return out == nullptr || wk::core::size_ok(out->struct_size, WK_RESULT_SIZE_4_0);
}

/* Copies the result out, if the caller asked for it, and returns its status. Every send ends here. */
wk_status deliver(const wk_result& r, wk_result* out) {
    if (out != nullptr) {
        wk::core::copy_out(r, out, out->struct_size, WK_RESULT_SIZE_4_0);
    }
    return r.status;
}

/*
 * What a send by PID and its explanation share: the arguments, then the target, opened and running. `then` gets the
 * request, with the target held until it returns, and the methods; its result is the call's.
 */
template <typename Then> wk_result with_target(std::uint32_t pid, wk_signal sig, const wk_options* opts, Then then) {
    if (!wk::core::valid_pid(pid) || !valid_signal(sig)) {
        return invalid();
    }

    std::uint32_t methods = 0;
    std::uint32_t flags = 0;
    std::uint32_t close_end_ms = 0;
    if (!resolve_options(opts, sig, methods, flags, close_end_ms)) {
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
        return open_failed(open_error);
    }
#endif
    /* Off Windows there is nothing to open, and no method runs: the stub's nullptr is let through. */
    const HeldTarget held(process);
    if (process != nullptr && wk::core::target_exited(process)) {
        return no_such_process();
    }

    wk::core::Request request{pid, sig, flags, close_end_ms};
    request.process = process;
    return then(request, methods);
}

} // namespace

wk_result wk::core::send_by_pid(std::uint32_t pid, wk_signal sig, const wk_options* opts,
                                const std::atomic<bool>* cancelled) {
    return with_target(pid, sig, opts, [cancelled](const Request& request, std::uint32_t methods) {
        return cancelled != nullptr && *cancelled ? with_status(WK_ERR_CANCELLED) : dispatch_send(request, methods);
    });
}

namespace {

/* wk_explain: what send_by_pid would do. `out` is zeroed but for what starts as unknown. */
void explain_by_pid(uint32_t pid, wk_signal sig, const wk_options* opts, wk_explanation& out) {
    const wk_result result =
        with_target(pid, sig, opts, [&out](const wk::core::Request& request, std::uint32_t methods) {
            out.machine = wk::core::running_machine(request.process);
            out.subsystem = wk::core::image_subsystem(request.process);
            if (const std::optional<bool> ignored = wk::core::target_ignores_ctrl_c(request)) {
                out.ignores_ctrl_c = *ignored ? 1 : 0;
            }
            wk::core::dispatch_explain(request, methods, out);
            return wk_result{0, out.status, out.method, out.win32_error, out.reason, out.notes};
        });
    out.status = result.status; /* or why the target never got as far */
    out.win32_error = result.win32_error;
}

/* wk_process_exists: open the process as a send would, and see that it hasn't exited. Nothing is sent. */
wk_result exists_by_pid(uint32_t pid) {
    if (!wk::core::valid_pid(pid) && pid != 4) { /* 4 (System) is answered: nothing is sent */
        return invalid();
    }
#if defined(_WIN32)
    std::uint32_t open_error = 0;
    void* process = wk::core::open_target(pid, open_error);
    if (process == nullptr) {
        return open_failed(open_error); /* ACCESS_DENIED: it exists, but can't be opened (WK_ERR_PERMISSION) */
    }
    const HeldTarget held(process);
    return wk::core::target_exited(process) ? no_such_process() : with_status(WK_OK);
#else
    wk_result r = with_status(WK_ERR_METHOD_UNAVAILABLE);
    r.reason = WK_REASON_NOT_SUPPORTED;
    return r;
#endif
}

/* wk_open_process: exists_by_pid's answer, with the handle kept in `process` when it can be waited on. */
wk_result open_by_pid(uint32_t pid, [[maybe_unused]] void*& process) {
#if defined(_WIN32)
    if (!wk::core::valid_pid(pid) && pid != 4) {
        return invalid();
    }
    std::uint32_t open_error = 0;
    void* opened = wk::core::open_target(pid, open_error);
    if (opened == nullptr) {
        return open_failed(open_error);
    }
    const wk::core::WaitState state = wk::core::poll_target(opened);
    if (state == wk::core::WaitState::Running) {
        process = opened;
        return with_status(WK_OK);
    }
    const HeldTarget held(opened);
    return state == wk::core::WaitState::CannotWait && !wk::core::target_exited(opened)
               ? open_failed(5) /* ERROR_ACCESS_DENIED: opened without SYNCHRONIZE, which it refused */
               : no_such_process();
#else
    return exists_by_pid(pid);
#endif
}

wk_process_details unknown_details() {
    wk_process_details d{};
    d.elevated = -1;
    d.session = WK_SESSION_UNKNOWN;
    d.exited = -1;
    return d;
}

#if defined(_WIN32)
/* wk_get_process_details: what can be read of `process`, the rest left unknown. Throws std::bad_alloc. */
void read_details(void* process, wk_process_details& d, std::wstring& path) {
    d.machine = wk::core::running_machine(process);
    d.subsystem = wk::core::image_subsystem(process);
    if (const std::optional<bool> elevated = wk::core::process_elevated(process)) {
        d.elevated = *elevated ? 1 : 0;
    }
    d.session = wk::core::process_session(process).value_or(WK_SESSION_UNKNOWN);
    d.parent_pid = wk::core::parent_pid(process);
    if (!wk::core::process_start_time(process, d.started)) {
        d.started = 0;
    }
    if (wk::core::process_image_path(process, path)) {
        d.path_size = static_cast<std::uint32_t>(path.size() + 1);
    }
    /* Last: a process still running now was running while the rest was read. */
    const wk::core::WaitState state = wk::core::poll_target(process);
    if (state != wk::core::WaitState::CannotWait) {
        d.exited = state == wk::core::WaitState::Exited ? 1 : 0;
    }
}
#endif

wk_result send_by_handle(void* process, wk_signal sig, const wk_options* opts) {
    if (!wk::core::valid_handle(process) || !valid_signal(sig)) {
        return invalid();
    }

    std::uint32_t methods = 0;
    std::uint32_t flags = 0;
    std::uint32_t close_end_ms = 0;
    if (!resolve_options(opts, sig, methods, flags, close_end_ms)) {
        return invalid();
    }

    /* The caller's handle keeps the PID from being reused; it stays the caller's to close. */
    const std::uint32_t pid = wk::core::target_pid(process);
    if (pid == 0 || pid == 4) {
        return invalid(); /* not a process handle, no PROCESS_QUERY_LIMITED_INFORMATION access, or System */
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

namespace {

/* By value. The names are public: tests/vectors/result-names.json and names.json pin them. */
constexpr const char* kStatusNames[] = {"ok",
                                        "invalid-argument",
                                        "no-such-process",
                                        "permission",
                                        "not-attached",
                                        "method-unavailable",
                                        "system",
                                        "requested",
                                        "buffer-too-small",
                                        "cancelled",
                                        "protected-match",
                                        "ancestors-unknown",
                                        "several-matches"};
constexpr const char* kReasonNames[] = {
    nullptr,     "not-supported",   "flag-required",     "helper-missing",   "shared-console",
    "no-window", "helper-mismatch", "others-on-console", "routine-mismatch", "other-session"};

struct SignalName {
    wk_signal sig;
    const char* name;
    const char* number; /* as written; nullptr in windows-kill's own range, which no other system has (wk_signal) */
};
constexpr SignalName kSignalNames[] = {{WK_SIGINT, "SIGINT", "2"},         {WK_SIGKILL, "SIGKILL", "9"},
                                       {WK_SIGTERM, "SIGTERM", "15"},      {WK_SIGBREAK, "SIGBREAK", "21"},
                                       {WK_SIGCLOSE, "SIGCLOSE", nullptr}, {WK_SIGSHUTDOWN, "SIGSHUTDOWN", nullptr}};

struct MethodName {
    wk_method method;
    const char* name;
};
constexpr MethodName kMethodNames[] = {{WK_METHOD_HELPER_ATTACH, "helper"},
                                       {WK_METHOD_KERNEL32_LOOKUP, "kernel32"},
                                       {WK_METHOD_WINDOW_CLOSE, "window"},
                                       {WK_METHOD_TERMINATE, "terminate"},
                                       {WK_METHOD_SERVICE_CONTROL, "service"}};

template <std::size_t N> const char* name_at(const char* const (&names)[N], std::int32_t value) {
    return value >= 0 && static_cast<std::size_t>(value) < N ? names[value] : nullptr;
}

/* ASCII only, so no locale can change what a name matches. */
char upper(char c) {
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
}

bool same_ignoring_case(const char* a, const char* b) {
    for (; *a != '\0' && upper(*a) == upper(*b); ++a, ++b) {
    }
    return upper(*a) == upper(*b);
}

bool same(const char* a, const char* b) {
    for (; *a != '\0' && *a == *b; ++a, ++b) {
    }
    return *a == *b;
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
        return deliver(wk::core::send_by_pid(pid, sig, opts), result);
    } catch (...) {
        return deliver(out_of_memory(), result);
    }
}

wk_status WK_CALL wk_process_exists(uint32_t pid, wk_result* result) {
    if (!result_size_ok(result)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    return deliver(exists_by_pid(pid), result);
}

wk_status WK_CALL wk_open_process(uint32_t pid, void** process, wk_result* result) {
    if (process != nullptr) {
        *process = nullptr;
    }
    if (!result_size_ok(result)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    return deliver(process != nullptr ? open_by_pid(pid, *process) : invalid(), result);
}

wk_status WK_CALL wk_explain(uint32_t pid, wk_signal sig, const wk_options* opts, wk_explanation* explanation) {
    if (explanation != nullptr && !wk::core::size_ok(explanation->struct_size, WK_EXPLANATION_SIZE_4_0)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    wk_explanation own{};
    own.ignores_ctrl_c = -1;
    own.others_on_console = -1;
    try {
        explain_by_pid(pid, sig, opts, own);
    } catch (...) { /* std::bad_alloc */
        const wk_result failed = out_of_memory();
        own.status = failed.status;
        own.win32_error = failed.win32_error;
    }
    if (explanation != nullptr) {
        wk::core::copy_out(own, explanation, explanation->struct_size, WK_EXPLANATION_SIZE_4_0);
    }
    return own.status;
}

wk_status WK_CALL wk_get_process_details(void* process, wk_process_details* details, wchar_t* path, uint32_t capacity) {
    if (details == nullptr || !wk::core::size_ok(details->struct_size, WK_PROCESS_DETAILS_SIZE_4_0) ||
        (capacity != 0 && path == nullptr) || !wk::core::valid_handle(process)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    wk_process_details own = unknown_details();
    wk_status status = WK_ERR_SYSTEM; /* off Windows, or out of memory */
    std::wstring text;
#if defined(_WIN32)
    const std::uint32_t pid = wk::core::target_pid(process);
    if (pid == 0 || pid == 4) {
        return WK_ERR_INVALID_ARGUMENT; /* as send_by_handle */
    }
    try {
        read_details(process, own, text);
        status = capacity != 0 && own.path_size > capacity ? WK_ERR_BUFFER_TOO_SMALL : WK_OK;
    } catch (...) { /* std::bad_alloc */
        own = unknown_details();
    }
#endif
    if (capacity != 0) {
        const std::size_t length = status == WK_OK ? text.copy(path, capacity - 1) : 0;
        path[length] = L'\0';
    }
    wk::core::copy_out(own, details, details->struct_size, WK_PROCESS_DETAILS_SIZE_4_0);
    return status;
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
        case WK_REASON_NONE:
            return "none";
        case WK_REASON_NOT_SUPPORTED:
            return "signal or target not supported by any enabled method";
        case WK_REASON_FLAG_REQUIRED:
            return "an opt-in flag is required (see WK_FLAG_ALLOW_*)";
        case WK_REASON_HELPER_MISSING:
            return "a helper executable is missing next to the library, or can't start (win32_error says why)";
        case WK_REASON_SHARED_CONSOLE:
            return "the caller shares the target's console";
        case WK_REASON_NO_WINDOW:
            return "the target has no top-level window";
        case WK_REASON_OTHERS_ON_CONSOLE:
            return "other processes share the target's console and would be signaled too (WK_FLAG_ALLOW_CONSOLE_WIDE "
                   "allows it)";
        case WK_REASON_HELPER_MISMATCH:
            return "a helper executable next to the library is from another version; install the helpers that came "
                   "with this library";
        case WK_REASON_ROUTINE_MISMATCH:
            return "the Ctrl handler routine is at a different address in the target (another kernelbase.dll, such as "
                   "in a container)";
        case WK_REASON_OTHER_SESSION:
            return "the target runs in another session, whose windows can't be reached from this one";
    }
    return "unknown reason";
}

const char* WK_CALL wk_status_string(wk_status status) {
    switch (status) {
        case WK_OK:
            return "ok";
        case WK_ERR_INVALID_ARGUMENT:
            return "invalid argument";
        case WK_ERR_NO_SUCH_PROCESS:
            return "no such process";
        case WK_ERR_PERMISSION:
            return "permission denied";
        case WK_ERR_NOT_ATTACHED:
            return "target is not attached to a console";
        case WK_ERR_METHOD_UNAVAILABLE:
            return "no delivery method succeeded";
        case WK_ERR_SYSTEM:
            return "system error";
        case WK_REQUESTED:
            return "requested (the target may still refuse)";
        case WK_ERR_BUFFER_TOO_SMALL:
            return "buffer too small";
        case WK_ERR_CANCELLED:
            return "cancelled, nothing sent";
        case WK_ERR_PROTECTED_MATCH:
            return "refused for safety: a critical system process, whose end crashes Windows, or a match is this "
                   "process, one of its ancestors, or PID 0 or 4; nothing sent or returned";
        case WK_ERR_ANCESTORS_UNKNOWN:
            return "who started this process can't be told (Git Bash, MSYS2, Cygwin); nothing returned";
        case WK_ERR_SEVERAL_MATCHES:
            return "more than one process matches, and WK_MATCH_ALL isn't set; nothing returned or sent";
    }
    return "unknown status";
}

const char* WK_CALL wk_status_name(wk_status status) {
    return name_at(kStatusNames, status);
}

const char* WK_CALL wk_reason_name(wk_reason reason) {
    return name_at(kReasonNames, reason);
}

const char* WK_CALL wk_signal_name(wk_signal sig) {
    for (const SignalName& s : kSignalNames) {
        if (s.sig == sig) {
            return s.name;
        }
    }
    return nullptr;
}

const char* WK_CALL wk_method_name(wk_method method) {
    for (const MethodName& m : kMethodNames) {
        if (m.method == method) {
            return m.name;
        }
    }
    return nullptr;
}

wk_signal WK_CALL wk_signal_from_name(const char* name) {
    if (name == nullptr || *name == '\0') {
        return 0;
    }
    const char* bare = upper(name[0]) == 'S' && upper(name[1]) == 'I' && upper(name[2]) == 'G' ? name + 3 : name;
    for (const SignalName& s : kSignalNames) {
        if ((s.number != nullptr && same(name, s.number)) || (*bare != '\0' && same_ignoring_case(bare, s.name + 3))) {
            return s.sig;
        }
    }
    return 0;
}

wk_method WK_CALL wk_method_from_name(const char* name) {
    for (const MethodName& m : kMethodNames) {
        if (name != nullptr && m.method != WK_METHOD_SERVICE_CONTROL && same(name, m.name)) {
            return m.method;
        }
    }
    return WK_METHOD_NONE;
}

std::int32_t WK_CALL wk_exit_code(wk_status status) {
    switch (status) {
        case WK_OK:
        case WK_REQUESTED:
            return 0;
        case WK_ERR_INVALID_ARGUMENT:
        case WK_ERR_NO_SUCH_PROCESS:
        case WK_ERR_PERMISSION:
        case WK_ERR_NOT_ATTACHED:
        case WK_ERR_METHOD_UNAVAILABLE:
        case WK_ERR_SYSTEM:
            return status + 1;
        case WK_ERR_PROTECTED_MATCH:
        case WK_ERR_ANCESTORS_UNKNOWN:
        case WK_ERR_SEVERAL_MATCHES:
            return 9;
    }
    return 7; /* a system error, as the command line reports a status it doesn't know */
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

wk_status WK_CALL wk_check_helper_dir(const wchar_t* directory) {
    return directory != nullptr && wk::core::is_helper_directory_path(directory) ? WK_OK : WK_ERR_INVALID_ARGUMENT;
}

wk_status WK_CALL wk_set_helper_timeout(uint32_t ms) {
    return wk::core::set_helper_timeout(ms) ? WK_OK : WK_ERR_INVALID_ARGUMENT;
}

void WK_CALL wk_set_trace(wk_trace_fn fn, void* context) {
    wk::core::set_trace(fn, context);
}

} // extern "C"
