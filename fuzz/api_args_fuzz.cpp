/*
 * The C API's argument rules, as include/windows_kill.h states them, against the library: wk_send, wk_send_wait,
 * wk_send_tree, wk_send_tree_handle and wk_stop_service return WK_ERR_INVALID_ARGUMENT exactly when the rules below
 * say so. Off Windows every check runs, and nothing is sent or stopped. Also: an invalid result struct is never
 * written, a valid one only as far as its size, and nothing reads past a struct_size (AddressSanitizer: each struct
 * sits in a buffer of exactly its size).
 */
#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "windows_kill.h"

#if defined(_WIN32)
#  error "Not on Windows: the calls that pass the checks would signal, end or stop what the random PID or name hits."
#endif

namespace {

constexpr std::uint32_t kKnownMethods = WK_METHOD_DEFAULT | WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP |
                                        WK_METHOD_WINDOW_CLOSE | WK_METHOD_TERMINATE;
constexpr std::uint32_t kKnownFlags = WK_FLAG_DEBUG_TRACE | WK_FLAG_ALLOW_TERMINATE | WK_FLAG_ALLOW_CONSOLE_WIDE |
                                      WK_FLAG_ALLOW_END_SESSION | WK_FLAG_BREAK_IF_CTRL_C_IGNORED |
                                      WK_FLAG_CTRL_C_EXIT_CODE | WK_FLAG_ALLOW_THREAD_QUIT | WK_FLAG_ALLOW_CRITICAL;

/* A struct of `size` bytes (a buffer of exactly that, at least the header's own): the first fields, then a tail. */
std::vector<std::uint8_t> make_struct(FuzzedDataProvider& in, std::uint32_t size, std::size_t own) {
    const std::size_t bytes = size <= 8192 && size > own ? size : own; /* larger: only the size field says so */
    std::vector<std::uint8_t> buffer(bytes, 0);
    std::memcpy(buffer.data(), &size, sizeof(size));
    for (std::size_t offset = 4; offset < own;
         offset += 4) { /* one bit, a flag or a method that may be valid, or any */
        const std::uint32_t value =
            in.ConsumeBool() ? 1u << in.ConsumeIntegralInRange<int>(0, 31) : in.ConsumeIntegral<std::uint32_t>();
        std::memcpy(buffer.data() + offset, &value, sizeof(value));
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

bool wait_valid(const std::vector<std::uint8_t>* w, wk_signal sig, std::uint32_t tree_flags = 0) {
    if (w == nullptr) {
        return true;
    }
    if (!sized(*w, WK_WAIT_OPTIONS_SIZE_4_0, sizeof(wk_wait_options)) ||
        (field(*w, offsetof(wk_wait_options, tree_flags)) & ~tree_flags) != 0) {
        return false;
    }
    const std::uint32_t wait = field(*w, offsetof(wk_wait_options, wait_ms));
    const std::uint32_t force = field(*w, offsetof(wk_wait_options, force_after_ms));
    return force == WK_NO_FORCE || (sig != WK_SIGKILL && force <= WK_MAX_WAIT && (wait == WK_NO_WAIT || wait >= force));
}

/* An output struct: 0 or its 4.0 size and up, whole fields; no upper bound, its tail is the caller's. */
bool out_size_ok(std::uint32_t size, std::uint32_t size_4_0) {
    return size == 0 || (size >= size_4_0 && size % 4 == 0);
}

void check(bool ok) {
    if (!ok) {
        std::abort();
    }
}

/* An output struct after a call: nothing written when its size was refused; else its size and the returned status, and
   its tail left alone. */
void check_output(const std::vector<std::uint8_t>& result, const std::vector<std::uint8_t>& before,
                  std::uint32_t size_4_0, std::uint32_t own, std::size_t status_offset, wk_status status) {
    const std::uint32_t asked = field(before, 0);
    if (!out_size_ok(asked, size_4_0)) {
        check(result == before);
        return;
    }
    const std::uint32_t filled = asked == 0 ? size_4_0 : std::min(asked, own);
    check(field(result, 0) == filled && static_cast<wk_status>(field(result, status_offset)) == status);
    check(std::memcmp(result.data() + filled, before.data() + filled, result.size() - filled) == 0);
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
    const bool pid_ok = pid != 0 && pid != 4 && pid % 4 == 0; /* 4: System, refused as 0 is */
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

    enum Call { Send, SendWait, Tree, TreeHandle, StopService };
    const int call = in.ConsumeIntegralInRange<int>(Send, StopService);
    if (call == Send) {
        /* wk_send: "A non-zero size below WK_RESULT_SIZE_4_0, or not a multiple of 4": nothing written. */
        std::vector<std::uint8_t> result = make_struct(in, struct_size(sizeof(wk_result)), sizeof(wk_result));
        const bool result_ok = out_size_ok(field(result, 0), WK_RESULT_SIZE_4_0);
        const std::vector<std::uint8_t> before = result;
        const wk_status status = wk_send(pid, sig, opts_ptr, reinterpret_cast<wk_result*>(result.data()));
        const bool args_ok = pid_ok && sig_ok && options_valid(opts, sig);
        check((status == WK_ERR_INVALID_ARGUMENT) == !(result_ok && args_ok));
        check_output(result, before, WK_RESULT_SIZE_4_0, sizeof(wk_result), offsetof(wk_result, status), status);

        /* wk_explain: the same rules, and nothing runs here. */
        std::vector<std::uint8_t> explanation =
            make_struct(in, struct_size(sizeof(wk_explanation)), sizeof(wk_explanation));
        const bool explanation_ok = out_size_ok(field(explanation, 0), WK_EXPLANATION_SIZE_4_0);
        const std::vector<std::uint8_t> explanation_before = explanation;
        const wk_status explained =
            wk_explain(pid, sig, opts_ptr, reinterpret_cast<wk_explanation*>(explanation.data()));
        check((explained == WK_ERR_INVALID_ARGUMENT) == !(explanation_ok && args_ok));
        check(!result_ok || !explanation_ok || explained == status);
        check_output(explanation, explanation_before, WK_EXPLANATION_SIZE_4_0, sizeof(wk_explanation),
                     offsetof(wk_explanation, status), explained);
        if (result_ok) {
            check(wk_explain(pid, sig, opts_ptr, nullptr) == status);
        }
        return 0;
    }

    std::vector<std::uint8_t> wait_buffer;
    const bool with_wait = in.ConsumeBool();
    if (with_wait) {
        wait_buffer = make_struct(in, struct_size(sizeof(wk_wait_options)), sizeof(wk_wait_options));
    }
    const std::vector<std::uint8_t>* wait = with_wait ? &wait_buffer : nullptr;
    const auto* wait_ptr = with_wait ? reinterpret_cast<const wk_wait_options*>(wait_buffer.data()) : nullptr;

    if (call == Tree || call == TreeHandle) {
        std::vector<std::uint8_t> result = make_struct(in, struct_size(sizeof(wk_tree_result)), sizeof(wk_tree_result));
        const std::uint32_t entry_size = field(result, offsetof(wk_tree_result, entry_size));
        const std::vector<std::uint8_t> before = result;
        const bool with_process = in.ConsumeBool();
        int not_a_handle = 0; /* never looked at off Windows, only compared with NULL */
        wk_process_result unset{};
        wk_process_result* entries = &unset;
        auto* tree = reinterpret_cast<wk_tree_result*>(result.data());
        const wk_status status = call == Tree ? wk_send_tree(pid, sig, opts_ptr, wait_ptr, nullptr, &entries, tree)
                                              : wk_send_tree_handle(with_process ? &not_a_handle : nullptr, sig,
                                                                    opts_ptr, wait_ptr, nullptr, &entries, tree);
        const bool result_ok = out_size_ok(field(before, 0), WK_TREE_RESULT_SIZE_4_0);
        /* "opts' close_end_ms and WK_FLAG_ALLOW_CONSOLE_WIDE are not for trees" */
        const bool opts_ok =
            options_valid(opts, sig) &&
            (opts == nullptr || ((field(*opts, offsetof(wk_options, flags)) & WK_FLAG_ALLOW_CONSOLE_WIDE) == 0 &&
                                 (field(*opts, 0) < 16 || field(*opts, offsetof(wk_options, close_end_ms)) == 0)));
        const bool valid = result_ok && out_size_ok(entry_size, WK_PROCESS_RESULT_SIZE_4_0) && entry_size <= 4096 &&
                           (call == Tree ? pid_ok : with_process) && sig_ok && opts_ok &&
                           wait_valid(wait, sig, WK_TREE_DESCENDANTS_ONLY | WK_TREE_END_BATCH_PROMPT);
        check(status == (valid ? WK_ERR_SYSTEM : WK_ERR_INVALID_ARGUMENT)); /* "WK_ERR_SYSTEM off Windows" */
        check(entries == nullptr);
        check_output(result, before, WK_TREE_RESULT_SIZE_4_0, sizeof(wk_tree_result), offsetof(wk_tree_result, status),
                     status);
        return 0;
    }

    std::vector<std::uint8_t> result =
        make_struct(in, struct_size(sizeof(wk_process_result)), sizeof(wk_process_result));
    const bool result_ok = out_size_ok(field(result, 0), WK_PROCESS_RESULT_SIZE_4_0);
    const std::vector<std::uint8_t> before = result;
    auto* result_ptr = reinterpret_cast<wk_process_result*>(result.data());
    wk_status status = WK_OK;
    if (call == SendWait) {
        status = wk_send_wait(pid, sig, opts_ptr, wait_ptr, nullptr, result_ptr);
        const bool valid = result_ok && pid_ok && sig_ok && options_valid(opts, sig) && wait_valid(wait, sig);
        check((status == WK_ERR_INVALID_ARGUMENT) == !valid);
    } else {
        /* A name of exactly its length: a read past its end shows. Off Windows it is only compared with "". */
        std::vector<wchar_t> name(in.ConsumeIntegralInRange<std::size_t>(0, 300), L'a');
        name.push_back(L'\0');
        const bool with_name = in.ConsumeBool();
        status = wk_stop_service(with_name ? name.data() : nullptr, opts_ptr, wait_ptr, nullptr, result_ptr);
        /* "methods must be WK_METHOD_DEFAULT and close_end_ms 0; of the flags, only ..." */
        const bool opts_ok =
            options_valid(opts, WK_SIGTERM) &&
            (opts == nullptr ||
             (field(*opts, offsetof(wk_options, methods)) == WK_METHOD_DEFAULT &&
              (field(*opts, offsetof(wk_options, flags)) & ~(WK_FLAG_DEBUG_TRACE | WK_FLAG_CTRL_C_EXIT_CODE)) == 0));
        const bool valid = result_ok && with_name && name.size() > 1 && opts_ok && wait_valid(wait, WK_SIGTERM);
        check(status == (valid ? WK_ERR_SYSTEM : WK_ERR_INVALID_ARGUMENT)); /* off Windows there is no service */
    }
    check_output(result, before, WK_PROCESS_RESULT_SIZE_4_0, sizeof(wk_process_result),
                 offsetof(wk_process_result, status), status);
    return 0;
}
