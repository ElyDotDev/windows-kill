/*
 * The C API's argument rules, as include/windows_kill.h states them, against the library: wk_send and wk_send_wait
 * return WK_ERR_INVALID_ARGUMENT exactly when the rules below say so. Off Windows every check runs and nothing is
 * sent. Also: an invalid result struct is never written, a valid one only as far as its size, and nothing reads past
 * a struct_size (AddressSanitizer: each struct sits in a buffer of exactly its size).
 */
#include <fuzzer/FuzzedDataProvider.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "windows_kill.h"

namespace {

constexpr std::uint32_t kKnownMethods = WK_METHOD_DEFAULT | WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP |
                                        WK_METHOD_WINDOW_CLOSE | WK_METHOD_TERMINATE;
constexpr std::uint32_t kKnownFlags = WK_FLAG_DEBUG_TRACE | WK_FLAG_ALLOW_TERMINATE | WK_FLAG_ALLOW_CONSOLE_WIDE |
                                      WK_FLAG_ALLOW_END_SESSION | WK_FLAG_BREAK_IF_CTRL_C_IGNORED |
                                      WK_FLAG_CTRL_C_EXIT_CODE | WK_FLAG_ALLOW_THREAD_QUIT;

/* A struct of `size` bytes (a buffer of exactly that, at least the header's own): the first fields, then a tail. */
std::vector<std::uint8_t> make_struct(FuzzedDataProvider& in, std::uint32_t size, std::size_t own) {
    const std::size_t bytes = size <= 8192 && size > own ? size : own; /* larger: only the size field says so */
    std::vector<std::uint8_t> buffer(bytes, 0);
    std::memcpy(buffer.data(), &size, sizeof(size));
    const std::vector<std::uint8_t> fields = in.ConsumeBytes<std::uint8_t>(own - 4);
    if (!fields.empty()) {
        std::memcpy(buffer.data() + 4, fields.data(), fields.size());
    }
    if (bytes > own && in.ConsumeBool()) { /* mostly zero, the valid case; sometimes a set unknown field */
        buffer[in.ConsumeIntegralInRange<std::size_t>(own, bytes - 1)] = in.ConsumeIntegral<std::uint8_t>() | 1u;
    }
    return buffer;
}

std::uint32_t field(const std::vector<std::uint8_t>& s, std::size_t offset) {
    std::uint32_t v = 0;
    std::memcpy(&v, s.data() + offset, sizeof(v));
    return v;
}

bool tail_zero(const std::vector<std::uint8_t>& s, std::uint32_t size, std::size_t own) {
    for (std::size_t i = own; i < size && i < s.size(); ++i) {
        if (s[i] != 0) {
            return false;
        }
    }
    return true;
}

/* "Sizes below 12, above 4096, or not a multiple of 4"; fields past sizeof must be 0; close_end_ms only if covered,
   and only with WK_SIGCLOSE. */
bool options_valid(const std::vector<std::uint8_t>* o, wk_signal sig) {
    if (o == nullptr) {
        return true;
    }
    const std::uint32_t size = field(*o, 0);
    if (size < 12 || size > 4096 || size % 4 != 0 || !tail_zero(*o, size, sizeof(wk_options))) {
        return false;
    }
    const std::uint32_t close_end_ms = size >= 16 ? field(*o, offsetof(wk_options, close_end_ms)) : 0;
    if (close_end_ms > WK_CLOSE_END_MS_MAX || (close_end_ms != 0 && sig != WK_SIGCLOSE)) {
        return false;
    }
    const std::uint32_t methods = field(*o, offsetof(wk_options, methods));
    const std::uint32_t flags = field(*o, offsetof(wk_options, flags));
    return methods != WK_METHOD_NONE && (methods & ~kKnownMethods) == 0 && (flags & ~kKnownFlags) == 0;
}

/* An input struct: 0 or its 4.0 size and up, whole fields, at most 4096, unknown fields 0. */
bool sized(const std::vector<std::uint8_t>& s, std::uint32_t size_4_0, std::size_t own) {
    const std::uint32_t size = field(s, 0);
    return size == 0 || (size >= size_4_0 && size <= 4096 && size % 4 == 0 && tail_zero(s, size, own));
}

bool wait_valid(const std::vector<std::uint8_t>* w, wk_signal sig) {
    if (w == nullptr) {
        return true;
    }
    if (!sized(*w, WK_WAIT_OPTIONS_SIZE_4_0, sizeof(wk_wait_options)) ||
        field(*w, offsetof(wk_wait_options, tree_flags)) != 0) {
        return false;
    }
    const std::uint32_t wait = field(*w, offsetof(wk_wait_options, wait_ms));
    const std::uint32_t force = field(*w, offsetof(wk_wait_options, force_after_ms));
    return force == WK_NO_FORCE || (sig != WK_SIGKILL && force <= WK_MAX_WAIT && (wait == WK_NO_WAIT || wait >= force));
}

void check(bool ok) {
    if (!ok) {
        std::abort();
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    FuzzedDataProvider in(data, size);
    /* Mostly valid values, so the checks after the first one are reached too. */
    const std::uint32_t pid =
        in.ConsumeBool() ? in.ConsumeIntegral<std::uint32_t>() : 4 * (1 + in.ConsumeIntegral<std::uint16_t>());
    static constexpr wk_signal kSignals[] = {WK_SIGBREAK,    WK_SIGINT,  WK_SIGCLOSE,
                                             WK_SIGSHUTDOWN, WK_SIGKILL, WK_SIGTERM};
    const wk_signal sig =
        in.ConsumeBool() ? static_cast<wk_signal>(in.ConsumeIntegral<std::int32_t>()) : in.PickValueInArray(kSignals);
    const bool pid_ok = pid != 0 && pid % 4 == 0;
    bool sig_ok = false;
    for (const wk_signal s : kSignals) {
        sig_ok = sig_ok || s == sig;
    }
    auto struct_size = [&in](std::uint32_t own) {
        return in.ConsumeBool() ? in.ConsumeIntegral<std::uint32_t>()
                                : in.ConsumeIntegralInRange<std::uint32_t>(0, own + 16);
    };

    std::vector<std::uint8_t> opts_buffer;
    const bool with_opts = in.ConsumeBool();
    if (with_opts) {
        opts_buffer = make_struct(in, struct_size(sizeof(wk_options)), sizeof(wk_options));
    }
    const std::vector<std::uint8_t>* opts = with_opts ? &opts_buffer : nullptr;
    const auto* opts_ptr = with_opts ? reinterpret_cast<const wk_options*>(opts_buffer.data()) : nullptr;

    if (in.ConsumeBool()) {
        /* wk_send: "A non-zero size below WK_RESULT_SIZE_4_0, or not a multiple of 4": nothing written. */
        std::vector<std::uint8_t> result = make_struct(in, struct_size(sizeof(wk_result)), sizeof(wk_result));
        const std::uint32_t asked = field(result, 0);
        const bool result_ok = asked == 0 || (asked >= WK_RESULT_SIZE_4_0 && asked % 4 == 0);
        const std::vector<std::uint8_t> before = result;
        const wk_status status = wk_send(pid, sig, opts_ptr, reinterpret_cast<wk_result*>(result.data()));
        check((status == WK_ERR_INVALID_ARGUMENT) == !(result_ok && pid_ok && sig_ok && options_valid(opts, sig)));
        if (!result_ok) {
            check(result == before);
        } else {
            const std::uint32_t filled = asked == 0 || asked > sizeof(wk_result) ? sizeof(wk_result) : asked;
            check(field(result, 0) == filled && static_cast<wk_status>(field(result, 4)) == status);
            check(std::memcmp(result.data() + filled, before.data() + filled, result.size() - filled) == 0);
            check(wk_explain(pid, sig, opts_ptr, nullptr) == status); /* the same rules, and nothing runs here */
        }
    } else {
        std::vector<std::uint8_t> wait_buffer;
        const bool with_wait = in.ConsumeBool();
        if (with_wait) {
            wait_buffer = make_struct(in, struct_size(sizeof(wk_wait_options)), sizeof(wk_wait_options));
        }
        std::vector<std::uint8_t> result =
            make_struct(in, struct_size(sizeof(wk_process_result)), sizeof(wk_process_result));
        const wk_status status = wk_send_wait(
            pid, sig, opts_ptr, with_wait ? reinterpret_cast<const wk_wait_options*>(wait_buffer.data()) : nullptr,
            nullptr, reinterpret_cast<wk_process_result*>(result.data()));
        const std::uint32_t asked = field(result, 0); /* an output: no upper bound, its tail is the caller's */
        const bool valid = (asked == 0 || (asked >= WK_PROCESS_RESULT_SIZE_4_0 && asked % 4 == 0)) && pid_ok &&
                           sig_ok && options_valid(opts, sig) && wait_valid(with_wait ? &wait_buffer : nullptr, sig);
        check((status == WK_ERR_INVALID_ARGUMENT) == !valid);
    }
    return 0;
}
