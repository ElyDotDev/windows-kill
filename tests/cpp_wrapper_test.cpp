/*
 * Tests for the C++ wrapper (windows_kill.hpp). Built as C++17 to check the header's language
 * floor. Sends no real signal, so it runs on any platform; the Windows integration test
 * (helper_attach_test) also sends one through the wrapper.
 */
#include "windows_kill.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <utility>

namespace {

int failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                              \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

/* The wrapper's values are the C API's values. */
static_assert(static_cast<int>(wk::signal::sigint) == WK_SIGINT);
static_assert(static_cast<int>(wk::signal::sigterm) == WK_SIGTERM);
static_assert(static_cast<int>(wk::status::requested) == WK_REQUESTED);
static_assert(static_cast<int>(wk::status::buffer_too_small) == WK_ERR_BUFFER_TOO_SMALL);
static_assert(static_cast<int>(wk::status::cancelled) == WK_ERR_CANCELLED);
static_assert(static_cast<int>(wk::reason::helper_mismatch) == WK_REASON_HELPER_MISMATCH);
static_assert(static_cast<std::uint32_t>(wk::method::defaults) == WK_METHOD_DEFAULT);
static_assert(static_cast<std::uint32_t>(wk::method::helper_attach | wk::method::terminate) ==
              (WK_METHOD_HELPER_ATTACH | WK_METHOD_TERMINATE));
static_assert(static_cast<std::uint32_t>(wk::flag::allow_terminate | wk::flag::debug_trace) ==
              (WK_FLAG_ALLOW_TERMINATE | WK_FLAG_DEBUG_TRACE));
static_assert(std::is_base_of_v<std::runtime_error, wk::error>);
/* wk::descendants owns handles: it moves, but never copies. */
static_assert(static_cast<std::uint32_t>(wk::flag::ctrl_c_exit_code) == WK_FLAG_CTRL_C_EXIT_CODE);
static_assert(!std::is_copy_constructible_v<wk::cancel> && std::is_nothrow_move_constructible_v<wk::cancel>);
static_assert(std::is_base_of_v<wk::result, wk::process_result>);
static_assert(!std::is_copy_constructible_v<wk::descendants> && !std::is_copy_assignable_v<wk::descendants>);
static_assert(std::is_nothrow_move_constructible_v<wk::descendants> &&
              std::is_nothrow_move_assignable_v<wk::descendants>);

void test_version() {
    const wk::version_info v = wk::version();
    CHECK(v.major == WK_VERSION_MAJOR);
    CHECK(((v.major << 16) | (v.minor << 8) | v.patch) == wk_version());
    CHECK(std::string(wk::version_string()) == wk_version_string());
}

void test_default_options() {
    const wk::options opts;
    CHECK(opts.methods == wk::method::defaults);
    CHECK(opts.flags == wk::flag::none);
}

void test_result_states() {
    wk::result ok;
    CHECK(ok.succeeded());
    CHECK(!ok.requested());
    CHECK(static_cast<bool>(ok));

    wk::result requested;
    requested.status = wk::status::requested;
    CHECK(requested.succeeded());
    CHECK(requested.requested());

    wk::result failed;
    failed.status = wk::status::no_such_process;
    CHECK(!failed);
}

/* try_send reports; send throws with the same result. */
void test_invalid_pid() {
    const wk::result r = wk::try_send(0, wk::signal::sigint);
    CHECK(r.status == wk::status::invalid_argument);
    CHECK(!r);

    bool thrown = false;
    try {
        wk::send(0, wk::signal::sigint);
    } catch (const wk::error& e) {
        thrown = true;
        CHECK(e.status() == wk::status::invalid_argument);
        CHECK(e.result().status == wk::status::invalid_argument);
        CHECK(std::strstr(e.what(), "invalid argument") != nullptr);
    }
    CHECK(thrown);
}

/* process_exists: a PID with its low bits set throws; a missing process is false; this one is true. */
void test_process_exists() {
    bool threw = false;
    try {
        static_cast<void>(wk::process_exists(5));
    } catch (const wk::error& e) {
        threw = e.status() == wk::status::invalid_argument;
    }
    CHECK(threw);
#if defined(_WIN32)
    CHECK(!wk::process_exists(0x7FFFFFF0u)); /* the largest valid PID: no process has it */
    CHECK(wk::process_exists(4));            /* System: exists, though this process may not open it */
#else
    CHECK(wk::try_process_exists(4).status == wk::status::method_unavailable);
#endif
}

/* A null handle is an invalid argument, on every platform. */
void test_null_handle() {
    CHECK(wk::try_send_handle(nullptr, wk::signal::sigint).status == wk::status::invalid_argument);
    bool thrown = false;
    try {
        wk::send_handle(nullptr, wk::signal::sigint);
    } catch (const wk::error& e) {
        thrown = true;
        CHECK(e.status() == wk::status::invalid_argument);
    }
    CHECK(thrown);
}

/* explain reports as wk_explain does, and never throws. */
void test_explain() {
    static_assert(noexcept(wk::explain(1236, wk::signal::sigint)));
    static_assert(static_cast<std::uint32_t>(wk::check::refused) == WK_CHECK_REFUSED);
    const wk::explanation bad = wk::explain(0, wk::signal::sigint);
    CHECK(bad.status == wk::status::invalid_argument);
    CHECK(!bad);
    CHECK(!bad.ignores_ctrl_c.has_value() && !bad.others_on_console.has_value());
    const wk::explanation none = wk::explain(0x7FFFFFF0u, wk::signal::sigint);
#if defined(_WIN32)
    CHECK(none.status == wk::status::no_such_process);
    CHECK(none.kernel32.check == wk::check::not_tried);
#else
    CHECK(none.status == wk::status::method_unavailable);
    CHECK(none.reason == wk::reason::not_supported);
    CHECK(none.kernel32.check == wk::check::refused);
#endif
    CHECK(none.terminate.check == wk::check::not_tried);
}

/* An empty method list is refused rather than read as the default set. */
void test_empty_method_list() {
    wk::options opts;
    opts.methods = wk::method::none;
    CHECK(wk::try_send(0xFFFFFFF0u, wk::signal::sigint, opts).status == wk::status::invalid_argument);
}

/* close_end_ms goes with sigclose only; with another signal the error says invalid argument. */
void test_close_end_needs_sigclose() {
    wk::options opts;
    opts.close_end_ms = 1000;
    CHECK(wk::try_send(0x7FFFFFF0u, wk::signal::sigint, opts).status == wk::status::invalid_argument);
    CHECK(wk::try_send(0x7FFFFFF0u, wk::signal::sigclose, opts).status != wk::status::invalid_argument);
    CHECK(wk::try_send_wait(0x7FFFFFF0u, wk::signal::sigterm, opts).status == wk::status::invalid_argument);
}

/* The error message names the status, the reason, and the Win32 error. */
void test_error_message() {
    wk::result r;
    r.status = wk::status::method_unavailable;
    r.reason = wk::reason::flag_required;
    r.win32_error = 5;
    const wk::error e(r);
    CHECK(std::strstr(e.what(), wk::to_string(wk::status::method_unavailable)) != nullptr);
    CHECK(std::strstr(e.what(), wk::to_string(wk::reason::flag_required)) != nullptr);
    CHECK(std::strstr(e.what(), "win32 error 5") != nullptr);
    CHECK(e.win32_error() == 5);
    CHECK(e.reason() == wk::reason::flag_required);
}

} // namespace

/* open_descendants throws wk::error with the library's status; an empty list is empty. */
void test_open_descendants_errors() {
    bool threw = false;
    try {
        (void)wk::open_descendants(0);
    } catch (const wk::error& e) {
        threw = e.status() == wk::status::invalid_argument;
    }
    CHECK(threw);

    threw = false;
    try {
        (void)wk::open_descendants_handle(nullptr);
    } catch (const wk::error& e) {
        threw = e.status() == wk::status::invalid_argument;
    }
    CHECK(threw);

    wk::descendants none;
    CHECK(none.empty() && none.size() == 0 && none.unopened() == 0);
    CHECK(none.begin() == none.end());
    wk::descendants moved = std::move(none);
    CHECK(moved.empty());
    CHECK(moved.release().empty());
}

/* The wait, tree, service and helper-folder wrappers pass the C API's answers through. */
void test_wait_tree_service() {
    CHECK(wk::try_send_wait(0, wk::signal::sigint).status == wk::status::invalid_argument);
    CHECK(wk::try_send_wait_handle(nullptr, wk::signal::sigint).status == wk::status::invalid_argument);
    bool threw = false;
    try {
        (void)wk::send_wait(0, wk::signal::sigint, {}, {1000, WK_NO_FORCE, 0});
    } catch (const wk::process_error& e) {
        threw =
            e.status() == wk::status::invalid_argument && e.process_result().exited == -1 && !e.process_result().forced;
    }
    CHECK(threw);

    threw = false;
    try {
        (void)wk::send_tree(0, wk::signal::sigint);
    } catch (const wk::error& e) {
        threw = e.status() != wk::status::ok;
    }
    CHECK(threw);

    threw = false;
    try {
        (void)wk::send_tree_handle(nullptr, wk::signal::sigint);
    } catch (const wk::error& e) {
        threw = e.status() == wk::status::invalid_argument;
    }
    CHECK(threw);

    threw = false;
    try {
        wk::set_helper_dir(L"relative\\folder");
    } catch (const wk::error& e) {
        threw = e.status() == wk::status::invalid_argument;
    }
    CHECK(threw);

#if defined(_WIN32)
    wk::set_helper_dir(nullptr); /* back to the library's folder */
    const wk::process_result missing = wk::try_stop_service(L"wk-no-such-service-for-the-wrapper-test");
    CHECK(missing.status == wk::status::no_such_process &&
          missing.win32_error == 1060); /* ERROR_SERVICE_DOES_NOT_EXIST */
    CHECK(!missing && missing.exited == -1 && !missing.forced);

    wk::cancel first;
    CHECK(first.get() != nullptr);
    wk::cancel second = std::move(first);
    CHECK(second.get() != nullptr);
    second.set();
#else
    CHECK(wk::try_stop_service(L"x").status == wk::status::system);
#endif
}

int main() {
    try {
        test_wait_tree_service();
        test_process_exists();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "unexpected exception: %s\n", e.what());
        ++failures;
    }
    test_version();
    test_default_options();
    test_result_states();
    test_invalid_pid();
    test_null_handle();
    test_empty_method_list();
    test_explain();
    test_close_end_needs_sigclose();
    test_error_message();
    test_open_descendants_errors();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("C++ wrapper tests passed\n");
    return 0;
}
