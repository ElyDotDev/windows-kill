#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "windows_kill.h"

#if defined(_WIN32)
#  include <windows.h>
#  include <io.h>
#  include <sddl.h>
#else
#  include <unistd.h>
#endif

#include "../src/common/console_join.hpp"
#include "../src/common/helper_codes.hpp"
#include "../src/core/abi.hpp"
#include "../src/core/descendants.hpp"
#include "../src/core/dispatch.hpp"
#include "../src/core/matching.hpp"
#include "../src/core/process_util.hpp"
#include "../src/core/strategies.hpp"
#include "../src/core/helper_outcome.hpp"
#if defined(_WIN32)
#  include "../src/common/function_cast.hpp"
#  include "../src/common/routine_check.hpp"
#endif

namespace {

int failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);                                     \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

/* wk_send / wk_send_handle with the full result returned, as the tests check its fields. */
inline wk_result send_pid(uint32_t pid, wk_signal sig, const wk_options* opts) {
    wk_result r{};
    const wk_status status = wk_send(pid, sig, opts, &r);
    if (status != r.status) {
        r.status = -1; /* the returned status must match the filled-in one */
    }
    return r;
}

inline wk_result send_handle(void* process, wk_signal sig, const wk_options* opts) {
    wk_result r{};
    const wk_status status = wk_send_handle(process, sig, opts, &r);
    if (status != r.status) {
        r.status = -1;
    }
    return r;
}

void test_version() {
    CHECK(wk_version() == WK_VERSION);
    /* Each part comes back out of WK_VERSION, so none overflows into its neighbour. */
    static_assert((WK_VERSION >> 16) == WK_VERSION_MAJOR && ((WK_VERSION >> 8) & 0xFF) == WK_VERSION_MINOR &&
                  (WK_VERSION & 0xFF) == WK_VERSION_PATCH);
    CHECK(wk_succeeded(WK_OK) && wk_succeeded(WK_REQUESTED));
    CHECK(!wk_succeeded(WK_ERR_SYSTEM) && !wk_succeeded(WK_ERR_INVALID_ARGUMENT) && !wk_succeeded(99));
    /* The status is evaluated once, so wk_succeeded(wk_send(...)) sends once. */
    int calls = 0;
    const auto counted = [&calls]() {
        ++calls;
        return static_cast<wk_status>(WK_REQUESTED);
    };
    CHECK(wk_succeeded(counted()));
    CHECK(calls == 1);
}

void test_status_strings() {
    CHECK(std::strcmp(wk_status_string(WK_OK), "ok") == 0);
    CHECK(std::strcmp(wk_status_string(WK_ERR_BUFFER_TOO_SMALL), "buffer too small") == 0);
    CHECK(!wk_succeeded(WK_ERR_BUFFER_TOO_SMALL) && !wk_succeeded(WK_ERR_CANCELLED));
    CHECK(wk_status_string(WK_ERR_SYSTEM) != nullptr);
    CHECK(std::strcmp(wk_status_string(999), "unknown status") == 0);
}

/* The tests/vectors folder: WK_VECTORS_DIR in the environment (the VM runs copy it next to the binaries), else the
 * source tree's, fixed at build time. */
const char* vectors_dir() {
    const char* dir = std::getenv("WK_VECTORS_DIR");
    return dir != nullptr && *dir != '\0' ? dir : WK_VECTORS_DIR;
}

/* A tests/vectors file's text; empty where the folder isn't there. */
std::string vector_file(const char* name) {
    std::ifstream in(std::string(vectors_dir()) + "/" + name, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

/* A JSON string's text, with the \uXXXX escapes (below U+0800) the vectors use as UTF-8. */
std::string json_text(const std::string& raw) {
    std::string out;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && raw[i + 1] == 'u') {
            const unsigned long c = std::stoul(raw.substr(i + 2, 4), nullptr, 16);
            if (c < 0x80) {
                out += static_cast<char>(c);
            } else {
                out += static_cast<char>(0xC0 | (c >> 6));
                out += static_cast<char>(0x80 | (c & 0x3F));
            }
            i += 5;
        } else if (raw[i] == '\\') {
            out += raw[++i];
        } else {
            out += raw[i];
        }
    }
    return out;
}

/* The vectors' flat parts: "key": {"name": value, ...} as text pairs, and "key": ["text", ...]. */
std::vector<std::pair<std::string, std::string>> vector_object(const std::string& file, const char* key) {
    const std::size_t start = file.find(std::string("\"") + key + "\": {");
    CHECK(start != std::string::npos);
    const std::size_t first = file.find('{', start) + 1;
    const std::string body = file.substr(first, file.find('}', first) - first);
    static const std::regex pair(R"re("((?:[^"\\]|\\.)*)"\s*:\s*(?:"((?:[^"\\]|\\.)*)"|(-?\d+)))re");
    std::vector<std::pair<std::string, std::string>> out;
    for (auto m = std::sregex_iterator(body.begin(), body.end(), pair); m != std::sregex_iterator(); ++m) {
        out.emplace_back(json_text((*m)[1]), (*m)[2].matched ? json_text((*m)[2]) : (*m)[3].str());
    }
    return out;
}

std::vector<std::string> vector_list(const std::string& file, const char* key) {
    const std::size_t start = file.find(std::string("\"") + key + "\": [");
    CHECK(start != std::string::npos);
    const std::size_t first = file.find('[', start) + 1;
    const std::string body = file.substr(first, file.find(']', first) - first);
    static const std::regex text(R"re("((?:[^"\\]|\\.)*)")re");
    std::vector<std::string> out;
    for (auto m = std::sregex_iterator(body.begin(), body.end(), text); m != std::sregex_iterator(); ++m) {
        out.push_back(json_text((*m)[1]));
    }
    return out;
}

bool named(const char* name, const std::string& expected) {
    return name != nullptr && expected == name;
}

/* wk_status_name and the others: tests/vectors/result-names.json and names.json. */
void check_names() {
    const std::string results = vector_file("result-names.json");
    const std::string names = vector_file("names.json");
    if (results.empty() || names.empty()) {
        std::printf("names: skipped, no tests/vectors at %s\n", vectors_dir());
        return;
    }
    const auto statuses = vector_object(results, "statuses");
    const auto reasons = vector_object(results, "reasons");
    CHECK(statuses.size() == 11 && reasons.size() == 9);
    for (const auto& [value, name] : statuses) {
        CHECK(named(wk_status_name(std::stoi(value)), name));
    }
    for (const auto& [value, name] : reasons) {
        CHECK(named(wk_reason_name(std::stoi(value)), name));
    }
    /* The two the packages leave out (see result-names.json), and the ends. */
    CHECK(named(wk_status_name(WK_ERR_BUFFER_TOO_SMALL), "buffer-too-small"));
    CHECK(named(wk_status_name(WK_ERR_CANCELLED), "cancelled"));
    CHECK(wk_status_name(-1) == nullptr && wk_status_name(13) == nullptr);
    CHECK(wk_reason_name(WK_REASON_NONE) == nullptr && wk_reason_name(10) == nullptr && wk_reason_name(-1) == nullptr);

    const auto signals = vector_object(names, "signals");
    CHECK(signals.size() == 6);
    for (const auto& [name, value] : signals) {
        CHECK(named(wk_signal_name(std::stoi(value)), name));
        CHECK(wk_signal_from_name(name.c_str()) == std::stoi(value));
    }
    CHECK(wk_signal_name(0) == nullptr && wk_signal_name(1) == nullptr && wk_signal_name(0x103) == nullptr);
    for (const auto& [spelling, value] : vector_object(names, "spellings")) {
        CHECK(wk_signal_from_name(spelling.c_str()) == std::stoi(value));
    }
    const auto not_signals = vector_list(names, "not_signals");
    CHECK(not_signals.size() > 10);
    for (const std::string& text : not_signals) {
        CHECK(wk_signal_from_name(text.c_str()) == 0);
    }
    CHECK(wk_signal_from_name(nullptr) == 0);

    for (const auto& [bit, name] : vector_object(names, "methods")) {
        CHECK(wk_method_from_name(name.c_str()) == std::stoul(bit));
    }
    for (const auto& [bit, name] : vector_object(names, "result_methods")) {
        CHECK(named(wk_method_name(static_cast<wk_method>(std::stoul(bit))), name));
    }
    for (const std::string& text : vector_list(names, "not_methods")) {
        CHECK(wk_method_from_name(text.c_str()) == WK_METHOD_NONE);
    }
    CHECK(wk_method_from_name(nullptr) == WK_METHOD_NONE);
    CHECK(wk_method_name(WK_METHOD_NONE) == nullptr && wk_method_name(WK_METHOD_DEFAULT) == nullptr &&
          wk_method_name(WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP) == nullptr);

    const auto exit_codes = vector_object(names, "exit_codes");
    CHECK(exit_codes.size() == 15);
    for (const auto& [status, code] : exit_codes) {
        CHECK(wk_exit_code(std::stoi(status)) == std::stoi(code));
    }
}

void test_names() {
    try {
        check_names();
    } catch (const std::exception& e) { /* a vector file this reader can't read */
        std::fprintf(stderr, "FAILED names: %s\n", e.what());
        ++failures;
    }
}

/*
 * A PID no process has, for tests that must get past option checks without signaling anything:
 * on Windows the call stops at WK_ERR_NO_SUCH_PROCESS, elsewhere no method exists.
 */
constexpr std::uint32_t kNoSuchPid = 0x7FFFFFF0u;
/* INVALID_HANDLE_VALUE, off Windows too. */
void* const kInvalidHandle = reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));

void test_rejects_pid_zero() {
    wk_result r = send_pid(0, WK_SIGINT, nullptr);
    CHECK(r.status == WK_ERR_INVALID_ARGUMENT);
}

/*
 * A PID with either low bit set is refused before anything runs: Windows would open the process
 * whose PID has them clear. The same PID with the bits clear gets past the check.
 */
void test_rejects_pid_with_low_bits() {
    for (const std::uint32_t bits : {1u, 2u, 3u}) {
        CHECK(send_pid(kNoSuchPid | bits, WK_SIGINT, nullptr).status == WK_ERR_INVALID_ARGUMENT);
    }
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, nullptr).status != WK_ERR_INVALID_ARGUMENT);
}

void test_rejects_unknown_signal() {
    wk_result r = send_pid(kNoSuchPid, 42, nullptr);
    CHECK(r.status == WK_ERR_INVALID_ARGUMENT);
    /* 1, 3 and 6 were SIGBREAK, SIGCLOSE and SIGSHUTDOWN before 4.0.0-beta.22; the rest are around the others. */
    for (const wk_signal unknown : {0, 1, 3, 6, 20, 22, 0x100, 0x103}) {
        CHECK(send_pid(kNoSuchPid, unknown, nullptr).status == WK_ERR_INVALID_ARGUMENT);
    }
    for (const wk_signal known : {WK_SIGBREAK, WK_SIGCLOSE, WK_SIGSHUTDOWN}) {
        CHECK(send_pid(kNoSuchPid, known, nullptr).status != WK_ERR_INVALID_ARGUMENT);
    }
}

void test_rejects_short_options_struct() {
    wk_options opts{};
    opts.struct_size = 1; /* smaller than the struct: caller is from an incompatible ABI */
    opts.methods = WK_METHOD_DEFAULT;
    wk_result r = send_pid(kNoSuchPid, WK_SIGINT, &opts);
    CHECK(r.status == WK_ERR_INVALID_ARGUMENT);
}

/* The environment block parser: names as Windows compares them, exact values, the first entry, a cut-off block. */
void test_env_block_match() {
    using wk::core::env_block_match;
    const wchar_t block[] = L"=C:=C:\\dir\0Path=C:\\Windows\0MY_JOB=123\0my_job=456\0ODD\0EMPTY=\0\0";
    const std::size_t n = sizeof(block) / sizeof(wchar_t) - 1; /* without the literal's own NUL */
    CHECK(env_block_match(block, n, L"MY_JOB", L"123") == 1);
    CHECK(env_block_match(block, n, L"my_Job", L"123") == 1); /* case ignored in the name */
    CHECK(env_block_match(block, n, L"MY_JOB", L"456") == 0); /* the first entry of a name is the one */
    CHECK(env_block_match(block, n, L"MY_JOB", std::nullopt) == 1);
    CHECK(env_block_match(block, n, L"MY_JOB", L"12") == 0);
    CHECK(env_block_match(block, n, L"MY_JOB", L"1234") == 0);
    CHECK(env_block_match(block, n, L"Path", L"c:\\windows") == 0); /* case counts in the value */
    CHECK(env_block_match(block, n, L"=C:", std::nullopt) == 1);
    CHECK(env_block_match(block, n, L"C:", std::nullopt) == 0);
    CHECK(env_block_match(block, n, L"ODD", std::nullopt) == 0); /* no = in it: no variable */
    CHECK(env_block_match(block, n, L"EMPTY", std::nullopt) == 1);
    CHECK(env_block_match(block, n, L"EMPTY", L"x") == 0);
    CHECK(env_block_match(block, n, L"NOPE", std::nullopt) == 0);
    CHECK(env_block_match(block, n - 1, L"NOPE", std::nullopt) == -1); /* no terminator */
    CHECK(env_block_match(block, 12, L"NOPE", std::nullopt) == -1);    /* cut in an entry */
    CHECK(env_block_match(block, 12, L"=C:", std::nullopt) == 1);      /* known before the cut */
    CHECK(env_block_match(block, 0, L"NOPE", std::nullopt) == -1);
    CHECK(env_block_match(L"\0", 1, L"NOPE", std::nullopt) == 0); /* an empty environment */
#if defined(_WIN32)
    const wchar_t accented[] = L"caf\u00e9=1\0\0";
    CHECK(env_block_match(accented, 7, L"CAF\u00c9", L"1") == 1); /* Windows' case table, past ASCII */
#endif
}

/* Memory for measure_env_block: UTF-16LE `bytes` at `base`, then 'x' up to `end`, past which a read fails. */
struct FakeMemory {
    std::uintptr_t base = 0;
    std::uintptr_t end = 0;
    std::vector<unsigned char> bytes;
    std::size_t reads = 0;
    bool crossed_page = false; /* a read went past a page's end */
};

bool read_fake(void* context, std::uintptr_t at, void* into, std::size_t size) {
    FakeMemory& m = *static_cast<FakeMemory*>(context);
    ++m.reads;
    m.crossed_page = m.crossed_page || size == 0 || at % 4096 + size > 4096;
    if (at < m.base || at + size > m.end) {
        return false;
    }
    auto* out = static_cast<unsigned char*>(into);
    for (std::size_t i = 0; i < size; ++i) {
        const std::size_t offset = at - m.base + i;
        out[i] = offset < m.bytes.size() ? m.bytes[offset] : static_cast<unsigned char>('x');
    }
    return true;
}

std::size_t measure_fake(const std::u16string& block, std::uintptr_t base, FakeMemory& m) {
    m = FakeMemory{};
    m.base = base;
    m.end = base + (std::size_t{8} << 20);
    for (const char16_t c : block) {
        m.bytes.push_back(static_cast<unsigned char>(c & 0xFF));
        m.bytes.push_back(static_cast<unsigned char>(c >> 8));
    }
    return wk::core::measure_env_block(base, read_fake, &m);
}

/* measure_env_block: the block's end found across pages, from an odd address too, and never a \0\0 out of step. */
void test_measure_env_block() {
    using namespace std::string_literals;
    FakeMemory m;
    const std::u16string two = u"A=1\0B=22\0\0"s;
    CHECK(measure_fake(two, 0x10000, m) == 20);
    CHECK(measure_fake(two, 0x10001, m) == 20);
    CHECK(measure_fake(u"\0\0"s, 0x10001, m) == 4); /* an empty environment */
    /* The last \0 cut by a page's end, at an odd address. */
    CHECK(measure_fake(u"ABCDEF=\0\0"s, 0x10000 + 4096 - 15, m) == 18);
    /* "1\0" then U+4100: four 0 bytes in a row, which a scan one byte out of step takes for the end. */
    CHECK(measure_fake(u"A=1\0\u4100=2\0\0"s, 0x10000 + 4096 - 1, m) == 18);
    /* Several pages, odd. */
    const std::u16string long_block = u"V="s + std::u16string(5000, u'a') + u"\0\0"s;
    CHECK(measure_fake(long_block, 0x20003, m) == 10008 && m.reads == 3 && !m.crossed_page);
    /* No end before a read fails, or in the cap: 0, and no read past it. */
    measure_fake(u"A=1"s, 0x10001, m);
    m.end = m.base + 9000;
    CHECK(wk::core::measure_env_block(m.base, read_fake, &m) == 0);
    CHECK(measure_fake(u"A=1"s, 0x10001, m) == 0 && !m.crossed_page && m.reads <= wk::core::kEnvironmentCap / 4096 + 2);
    /* An end at the cap is found; one 2 bytes past it isn't, though an unaligned start leaves it in the last page read.
     */
    const std::size_t cap_chars = wk::core::kEnvironmentCap / 2;
    CHECK(measure_fake(std::u16string(cap_chars - 2, u'a') + u"\0\0"s, 0x10000 + 4093, m) == wk::core::kEnvironmentCap);
    CHECK(measure_fake(std::u16string(cap_chars - 1, u'a') + u"\0\0"s, 0x10000 + 4093, m) == 0);
    CHECK(measure_fake(std::u16string(cap_chars - 1, u'a') + u"\0\0"s, 0x10000 + 4094, m) == 0);
}

/* A process for env_match_from: blocks at their addresses, and where its parameters point at each look. */
struct FakeEnvProcess {
    std::map<std::uintptr_t, std::wstring> blocks;
    std::vector<std::pair<std::uintptr_t, std::size_t>> looks; /* Environment and EnvironmentSize; the last repeats */
    std::size_t locates = 0;
    std::size_t fail_at = SIZE_MAX; /* the look that fails */
};

bool locate_fake_env(void* context, std::uintptr_t& environment, std::size_t& size) {
    FakeEnvProcess& p = *static_cast<FakeEnvProcess*>(context);
    const std::size_t look = p.locates++;
    if (look == p.fail_at) {
        return false;
    }
    std::tie(environment, size) = p.looks[look < p.looks.size() ? look : p.looks.size() - 1];
    return true;
}

bool read_fake_env(void* context, std::uintptr_t at, void* into, std::size_t bytes) {
    const auto& blocks = static_cast<FakeEnvProcess*>(context)->blocks;
    const auto block = blocks.find(at);
    if (block == blocks.end() || bytes > block->second.size() * sizeof(wchar_t)) {
        return false;
    }
    std::memcpy(into, block->second.data(), bytes);
    return true;
}

int match_fake_env(FakeEnvProcess& p, std::wstring_view name, std::optional<std::wstring_view> value) {
    p.locates = 0;
    return wk::core::env_match_from(locate_fake_env, read_fake_env, &p, name, value);
}

/* env_match_from: a block replaced as it is copied is read again, once, and the copy is matched only if it held. */
void test_env_match_from() {
    using namespace std::string_literals;
    constexpr std::uintptr_t a = 0x10000;
    constexpr std::uintptr_t b = 0x20000;
    const std::size_t a_size = 8 * sizeof(wchar_t);
    const std::size_t b_size = 9 * sizeof(wchar_t);
    FakeEnvProcess p;
    p.blocks = {{a, L"FOO=1\0\0\0"s}, {b, L"FOO=22\0\0\0"s}};
    p.looks = {{a, a_size}};
    CHECK(match_fake_env(p, L"FOO", L"1") == 1 && p.locates == 2); /* looked at before and after the copy */
    /* Replaced during the first copy: the second block is copied and matched, not the first. */
    p.looks = {{a, a_size}, {b, b_size}};
    CHECK(match_fake_env(p, L"FOO", L"22") == 1 && p.locates == 4);
    CHECK(match_fake_env(p, L"FOO", L"1") == 0);
    /* Only the size changed. */
    p.looks = {{a, a_size}, {a, a_size - sizeof(wchar_t)}};
    CHECK(match_fake_env(p, L"FOO", L"1") == 1 && p.locates == 4);
    /* Replaced during both copies: unreadable. */
    p.looks = {{a, a_size}, {b, b_size}, {b, b_size}, {a, a_size}};
    CHECK(match_fake_env(p, L"FOO", std::nullopt) == -1 && p.locates == 4);
    /* The look after the copy fails, as when the process ends: unreadable, not read again. */
    p.looks = {{a, a_size}};
    p.fail_at = 1;
    CHECK(match_fake_env(p, L"FOO", std::nullopt) == -1 && p.locates == 2);
    /* A failed copy is read again, as before. */
    p.fail_at = SIZE_MAX;
    p.looks = {{a, a_size + 64}, {a, a_size}};
    CHECK(match_fake_env(p, L"FOO", L"1") == 1 && p.locates == 3);
}

/* wk_open_matching refuses bad arguments the same way on every platform, and clears its outputs. */
void test_open_matching_arguments() {
    std::uint32_t count = 7;
    std::uint32_t unopened = 7;
    void* handles[2] = {nullptr, nullptr};
    wk_match m{};
    m.name = L"wk-no-such-program.exe";
    m.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS; /* this test may run under Git Bash */
    CHECK(wk_open_matching(nullptr, handles, 2, &count, &unopened) == WK_ERR_INVALID_ARGUMENT);
    CHECK(count == 0 && unopened == 0);
    CHECK(wk_open_matching(&m, handles, 2, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_open_matching(&m, nullptr, 2, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    wk_match none{};
    CHECK(wk_open_matching(&none, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT); /* nothing to look for */
    wk_match bad = m;
    bad.port = 65536;
    CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    bad = m;
    bad.flags = 8;
    CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    for (const wchar_t* wk_match::* field :
         {&wk_match::name, &wk_match::path, &wk_match::directory, &wk_match::command_line}) {
        bad = m;
        bad.*field = L"";
        CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    }
    bad = m;
    bad.env_name = L"WK_X";
    bad.env_value = L""; /* empty, as for every text field */
    CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    bad.env_value = nullptr;
    for (const wchar_t* name : {L"", L"A=B", L"=C:"}) { /* empty, or an = in it */
        bad.env_name = name;
        CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    }
    bad = m;
    bad.env_value = L"1"; /* a value without a name */
    CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    /* The sizes refused include beta.22's and beta.23's, before env_name and env_value. */
    for (const std::uint32_t size : {4u, 6u, WK_MATCH_SIZE_4_0 - 4u, WK_MATCH_SIZE_4_0 + 2u, 4100u,
                                     static_cast<std::uint32_t>(sizeof(void*) == 8 ? 48u : 28u)}) {
        bad = m;
        bad.struct_size = size;
        CHECK(wk_open_matching(&bad, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    }
    /* A newer caller's larger struct: taken only if what this library doesn't know is 0. */
    struct Larger {
        wk_match match;
        std::uint32_t later;
    } larger{};
    larger.match = m;
    larger.match.struct_size = sizeof(larger);
    larger.later = 1;
    CHECK(wk_open_matching(&larger.match, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    larger.later = 0;
#if defined(_WIN32)
    CHECK(wk_open_matching(&larger.match, nullptr, 0, &count, nullptr) == WK_OK && count == 0); /* no match */
    m.struct_size = sizeof(m);
    m.port = 1; /* TCPMUX: nothing listens there */
    CHECK(wk_open_matching(&m, handles, 2, &count, &unopened) == WK_OK && count == 0 && unopened == 0);
#else
    CHECK(wk_open_matching(&larger.match, nullptr, 0, &count, nullptr) == WK_ERR_SYSTEM);
#endif
    wk_match by_env{};
    by_env.env_name = L"WK_NO_SUCH_VARIABLE_ANYWHERE";
    by_env.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS;
#if defined(_WIN32)
    CHECK(wk_open_matching(&by_env, nullptr, 0, &count, &unopened) ==
              (wk::core::self_is_wow64() ? WK_ERR_SYSTEM : WK_OK) &&
          count == 0 && unopened == 0);
#else
    CHECK(wk_open_matching(&by_env, nullptr, 0, &count, &unopened) == WK_ERR_SYSTEM);
#endif

    /* wk_send_matching: the search's argument rules, then wk_send_wait's; result and entries required. */
    wk_process_result sentinel{};
    wk_process_result* entries = &sentinel; /* set to NULL by every call */
    wk_tree_result t{};
    t.struct_size = sizeof(t);
    CHECK(wk_send_matching(&m, WK_SIGINT, nullptr, nullptr, nullptr, &entries, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(entries == nullptr);
    CHECK(wk_send_matching(&m, WK_SIGINT, nullptr, nullptr, nullptr, nullptr, &t) == WK_ERR_INVALID_ARGUMENT &&
          t.status == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_matching(nullptr, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_matching(&none, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_matching(&m, static_cast<wk_signal>(99), nullptr, nullptr, nullptr, &entries, &t) ==
          WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options tree_wait{sizeof(wk_wait_options), WK_NO_WAIT, WK_NO_FORCE, WK_TREE_DESCENDANTS_ONLY};
    CHECK(wk_send_matching(&m, WK_SIGINT, nullptr, &tree_wait, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options kill_force{sizeof(wk_wait_options), 5000, 1000, 0}; /* no force after SIGKILL */
    CHECK(wk_send_matching(&m, WK_SIGKILL, nullptr, &kill_force, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(entries == nullptr && t.count == 0 && t.entry_size == WK_PROCESS_RESULT_SIZE_4_0);
#if defined(_WIN32)
    m.port = 0;
    CHECK(wk_send_matching(&m, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_NO_SUCH_PROCESS &&
          entries == nullptr && t.count == 0);
#else
    CHECK(wk_send_matching(&m, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_SYSTEM &&
          entries == nullptr && t.status == WK_ERR_SYSTEM);
#endif
}

#if defined(_WIN32)
/* Runs a copy of this test at `exe` in its sleeping mode (--target), with `extra` after it. */
bool start_copy(const std::wstring& exe, const std::wstring& extra, PROCESS_INFORMATION& child,
                DWORD flags = CREATE_NO_WINDOW) {
    std::wstring command = L"\"" + exe + L"\" --target " + extra;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    return CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup,
                          &child) != FALSE;
}

/* wk_open_matching with `m`, the PIDs it found in `pids`; the handles are closed. */
wk_status match_pids(wk_match m, std::vector<std::uint32_t>& pids) {
    m.flags |= WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALL; /* this test may run under Git Bash */
    void* handles[8] = {};
    std::uint32_t count = 0;
    const wk_status status = wk_open_matching(&m, handles, 8, &count, nullptr);
    pids.clear();
    for (std::uint32_t i = 0; status == WK_OK && i < count; ++i) {
        pids.push_back(GetProcessId(handles[i]));
    }
    wk_close_handles(handles, count < 8 ? count : 8);
    return status;
}
#endif

/*
 * What a search finds: copies of this test with a name of their own, in a folder and in one whose name begins with that
 * folder's (C:\App and C:\App2), and never this process or its ancestors. Only the copies are ended.
 */
void test_open_matching_finds() {
#if defined(_WIN32)
    wk::core::Ancestry ancestry;
    wk::core::read_ancestry(ancestry);
    CHECK(!ancestry.pids.empty() && ancestry.pids[0] == GetCurrentProcessId());
    CHECK(ancestry.pids.size() >= 2); /* ctest, or the shell, is still running */
    const std::uint32_t self_pid = GetCurrentProcessId();
    const std::uint32_t parent_pid = ancestry.pids.size() >= 2 ? ancestry.pids[1] : self_pid;
    const std::uint32_t others[] = {kNoSuchPid, 4};
    CHECK(wk_check_not_protected(&self_pid, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_PROTECTED_MATCH);
    CHECK(wk_check_not_protected(&parent_pid, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_PROTECTED_MATCH);
    CHECK(wk_check_not_protected(others, 2, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_PROTECTED_MATCH); /* 4, last */
    CHECK(wk_check_not_protected(others, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_OK);
    const std::uint32_t zero = 0;
    const std::uint32_t self_plus_one = self_pid + 1; /* Windows would open this process */
    CHECK(wk_check_not_protected(&self_plus_one, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_check_not_protected(&zero, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_PROTECTED_MATCH);
    CHECK(wk_check_not_protected(nullptr, 0, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_OK);

    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    const std::wstring self_path = self;
    std::vector<std::uint32_t> pids;
    wk_match m{};
    m.path = self_path.c_str();
    CHECK(match_pids(m, pids) == WK_ERR_PROTECTED_MATCH); /* this process itself */
    m = wk_match{};
    m.name = self_path.c_str() + self_path.find_last_of(L'\\') + 1;
    CHECK(match_pids(m, pids) == WK_ERR_PROTECTED_MATCH);
    const std::wstring too_long(40000, L'a'); /* past what GetFullPathNameW makes full */
    m = wk_match{};
    m.path = too_long.c_str();
    CHECK(match_pids(m, pids) == WK_ERR_INVALID_ARGUMENT);

    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp) != 0);
    const std::wstring tag = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const std::wstring dir = std::wstring(temp) + L"wk-match-" + tag;
    const std::wstring sibling = dir + L"2"; /* C:\App2 next to C:\App */
    const std::wstring name = L"wkm" + tag + L".exe";
    const std::wstring first = dir + L"\\" + name;
    const std::wstring second = sibling + L"\\" + name;
    PROCESS_INFORMATION a{};
    PROCESS_INFORMATION b{};
    const std::wstring token = L"wk-token-" + tag;
    const bool ready = CreateDirectoryW(dir.c_str(), nullptr) && CreateDirectoryW(sibling.c_str(), nullptr) &&
                       CopyFileW(self, first.c_str(), TRUE) && CopyFileW(self, second.c_str(), TRUE) &&
                       start_copy(first, L"", a) && start_copy(second, token, b);
    CHECK(ready);
    if (ready) {
        Sleep(500); /* their command lines and paths are there from the start; this is for the loader only */
        m = wk_match{};
        m.name = name.c_str();
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 2);
        std::wstring upper = name;
        for (wchar_t& c : upper) {
            c = static_cast<wchar_t>(c >= L'a' && c <= L'z' ? c - L'a' + L'A' : c);
        }
        m.name = upper.c_str(); /* case ignored */
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 2);
        void* one[1] = {nullptr};
        void* two[2] = {nullptr, nullptr};
        std::uint32_t count = 0;
        m.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS; /* without WK_MATCH_ALL: several are refused, nothing open */
        CHECK(wk_open_matching(&m, two, 2, &count, nullptr) == WK_ERR_SEVERAL_MATCHES && count == 2 &&
              two[0] == nullptr && two[1] == nullptr);
        CHECK(wk_open_matching(&m, nullptr, 0, &count, nullptr) == WK_ERR_SEVERAL_MATCHES && count == 2);
        m.flags |= WK_MATCH_ALL;
        CHECK(wk_open_matching(&m, one, 1, &count, nullptr) == WK_ERR_BUFFER_TOO_SMALL && count == 2 &&
              one[0] == nullptr);
        CHECK(wk_open_matching(&m, nullptr, 0, &count, nullptr) == WK_OK && count == 2);
        m = wk_match{};
        m.path = first.c_str();
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 1 && pids[0] == a.dwProcessId);
        m = wk_match{};
        m.directory = dir.c_str();
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 1 && pids[0] == a.dwProcessId);
        const std::wstring with_slash = dir + L"\\";
        m.directory = with_slash.c_str();
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 1 && pids[0] == a.dwProcessId);
        m = wk_match{};
        m.command_line = token.c_str();
        const wk_status by_text = match_pids(m, pids);
        CHECK(by_text == WK_OK && pids.size() == 1 && pids[0] == b.dwProcessId);
        if (by_text != WK_OK || pids.size() != 1) {
            std::printf("command line search: status %d, %u found (the copy is %lu):", static_cast<int>(by_text),
                        static_cast<unsigned>(pids.size()), b.dwProcessId);
            for (const std::uint32_t pid : pids) {
                std::printf(" %u", pid);
            }
            std::printf("\n");
        }
        m.name = name.c_str();
        m.path = first.c_str(); /* every field must match: the token is the other copy's */
        CHECK(match_pids(m, pids) == WK_OK && pids.empty());
        m = wk_match{};
        m.directory = temp;
        m.name = name.c_str();
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 2); /* at any depth */

        /* wk_send_matching: several without WK_MATCH_ALL are their PIDs, nothing sent; with it, each ended. */
        m = wk_match{};
        m.name = name.c_str();
        m.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS;
        const wk_options terminate{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
        const wk_wait_options wait{sizeof(wk_wait_options), 5000, WK_NO_FORCE, 0};
        wk_process_result* entries = nullptr;
        wk_tree_result t{};
        t.struct_size = sizeof(t);
        t.entry_size = sizeof(wk_process_result);
        CHECK(wk_send_matching(&m, WK_SIGKILL, &terminate, &wait, nullptr, &entries, &t) == WK_ERR_SEVERAL_MATCHES &&
              t.count == 2 && entries != nullptr);
        for (std::uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
            CHECK(entries[i].status == WK_ERR_SEVERAL_MATCHES && entries[i].method_used == 0 &&
                  entries[i].exited == -1 && (entries[i].pid == a.dwProcessId || entries[i].pid == b.dwProcessId));
        }
        wk_free_results(entries);
        CHECK(WaitForSingleObject(a.hProcess, 0) == WAIT_TIMEOUT && WaitForSingleObject(b.hProcess, 0) == WAIT_TIMEOUT);
        m.flags |= WK_MATCH_ALL;
        CHECK(wk_send_matching(&m, WK_SIGKILL, &terminate, &wait, nullptr, &entries, &t) == WK_OK && t.count == 2 &&
              entries != nullptr);
        for (std::uint32_t i = 0; entries != nullptr && i < t.count; ++i) {
            CHECK(entries[i].status == WK_OK && entries[i].method_used == WK_METHOD_TERMINATE &&
                  entries[i].exited == 1);
        }
        wk_free_results(entries);
        CHECK(WaitForSingleObject(a.hProcess, 0) == WAIT_OBJECT_0 &&
              WaitForSingleObject(b.hProcess, 0) == WAIT_OBJECT_0);
    }
    for (PROCESS_INFORMATION* child : {&a, &b}) {
        if (child->hProcess != nullptr) {
            TerminateProcess(child->hProcess, 0);
            WaitForSingleObject(child->hProcess, 5000);
            CloseHandle(child->hThread);
            CloseHandle(child->hProcess);
        }
    }
    DeleteFileW(first.c_str());
    DeleteFileW(second.c_str());
    RemoveDirectoryW(dir.c_str());
    RemoveDirectoryW(sibling.c_str());
#endif
}

/* wk_open_descendants refuses bad arguments the same way on every platform, and clears its outputs. */
void test_open_descendants_arguments() {
    std::uint32_t count = 7;
    std::uint32_t unopened = 7;
    void* handles[2] = {nullptr, nullptr};
    CHECK(wk_open_descendants(0, handles, 2, &count, &unopened) == WK_ERR_INVALID_ARGUMENT);
    CHECK(count == 0 && unopened == 0);
    CHECK(wk_open_descendants(kNoSuchPid | 1u, handles, 2, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_open_descendants(kNoSuchPid, handles, 2, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_open_descendants(kNoSuchPid, nullptr, 2, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_open_descendants_handle(nullptr, handles, 2, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    count = 7;
    CHECK(wk_open_descendants_handle(kInvalidHandle, handles, 2, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(count == 0);
#if defined(_WIN32)
    CHECK(wk_open_descendants(kNoSuchPid, nullptr, 0, &count, nullptr) == WK_ERR_NO_SUCH_PROCESS);
#endif
    wk_close_handles(nullptr, 3); /* no-op */
    wk_close_handles(handles, 2); /* NULL entries are skipped */
    CHECK(handles[0] == nullptr && handles[1] == nullptr);
}

/* wk_tree_result.ok: the rule every package and the CLI used to keep their own copy of. */
void test_tree_ok() {
    const auto entry = [](wk_status status, int32_t exited, uint32_t skipped = 0) {
        wk_process_result e{};
        e.struct_size = sizeof(wk_process_result);
        e.pid = 8;
        e.status = status;
        e.exited = exited;
        e.skipped = skipped;
        return e;
    };
    const auto ok = [](std::vector<wk_process_result> entries, uint32_t unopened = 0, wk_status status = WK_OK) {
        wk_tree_result t{};
        t.status = status;
        t.count = static_cast<uint32_t>(entries.size());
        t.unopened = unopened;
        t.entry_size = sizeof(wk_process_result);
        return wk::core::tree_ok(t, entries.empty() ? nullptr : entries.data());
    };
    CHECK(ok({}) == 1);
    CHECK(ok({entry(WK_OK, -1), entry(WK_OK, 1), entry(WK_REQUESTED, 1), entry(WK_ERR_NO_SUCH_PROCESS, -1)}) == 1);
    CHECK(ok({entry(WK_OK, 1, 1)}) == 1);               /* a skipped cmd.exe that exited */
    CHECK(ok({entry(WK_OK, 1), entry(WK_OK, 0)}) == 0); /* still running after the wait */
    CHECK(ok({entry(WK_OK, 0, 1)}) == 0);               /* a skipped one too */
    CHECK(ok({entry(WK_OK, 1), entry(WK_ERR_PERMISSION, -1)}) == 0);
    CHECK(ok({entry(WK_ERR_SYSTEM, -1)}) == 0);    /* pid 0: a look for later children failed */
    CHECK(ok({entry(WK_OK, 1)}, 1) == 0);          /* an unopened descendant */
    CHECK(ok({}, 0, WK_ERR_SEVERAL_MATCHES) == 0); /* nothing sent */
    /* close_end_ms couldn't end it: a failure unless it was seen to exit, with or without a wait. */
    wk_process_result not_ended = entry(WK_OK, -1);
    not_ended.notes = WK_NOTE_PROCESS_NOT_ENDED;
    CHECK(ok({not_ended}) == 0);
    not_ended.exited = 0;
    CHECK(ok({not_ended}) == 0);
    not_ended.exited = 1;
    CHECK(ok({not_ended}) == 1);

    /* Entries entry_size apart, as a caller with a larger struct asks. */
    std::vector<unsigned char> wide(std::size_t{3} * 48);
    const wk_process_result sent = entry(WK_OK, 1);
    const wk_process_result running = entry(WK_OK, 0);
    std::memcpy(wide.data(), &sent, sizeof sent);
    std::memcpy(wide.data() + 48, &sent, sizeof sent);
    std::memcpy(wide.data() + 96, &running, sizeof running);
    wk_tree_result t{};
    t.count = 2;
    t.entry_size = 48;
    CHECK(wk::core::tree_ok(t, reinterpret_cast<const wk_process_result*>(wide.data())) == 1);
    t.count = 3;
    CHECK(wk::core::tree_ok(t, reinterpret_cast<const wk_process_result*>(wide.data())) == 0);

    /* Filled by the call, 0 for one that sent nothing, also with struct_size 0 (the 4.0 layout has it). */
    wk_process_result* entries = nullptr;
    for (const uint32_t size : {0u, static_cast<uint32_t>(sizeof(wk_tree_result))}) {
        wk_tree_result filled{};
        filled.struct_size = size;
        filled.ok = 7;
        CHECK(wk_send_tree(0, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &filled) == WK_ERR_INVALID_ARGUMENT);
        CHECK(filled.struct_size == WK_TREE_RESULT_SIZE_4_0 && filled.ok == 0);
    }
    /* The beta layout without ok (24 bytes) is too small now: refused, and nothing written. */
    wk_tree_result old{};
    old.struct_size = 24;
    old.ok = 7;
    CHECK(wk_send_tree(kNoSuchPid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &old) == WK_ERR_INVALID_ARGUMENT);
    CHECK(old.struct_size == 24 && old.status == WK_OK && old.ok == 7);
}

/* close_end_ms above WK_CLOSE_END_MS_MAX is rejected before anything is sent. */
void test_rejects_close_end_ms_over_max() {
    wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, 0, WK_CLOSE_END_MS_MAX + 1};
    CHECK(send_pid(kNoSuchPid, WK_SIGCLOSE, &opts).status == WK_ERR_INVALID_ARGUMENT);
}

/* close_end_ms is for WK_SIGCLOSE: with another signal it is refused by every call, 0 (off) never. */
void test_close_end_ms_needs_sigclose() {
    wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, 0, 1};
    int not_a_process = 0; /* never looked at: the options come first */
    for (const wk_signal sig : {WK_SIGBREAK, WK_SIGINT, WK_SIGSHUTDOWN, WK_SIGTERM, WK_SIGKILL}) {
        for (const std::uint32_t ms : {1u, WK_CLOSE_END_MS_MAX}) {
            opts.close_end_ms = ms;
            wk_process_result r{};
            wk_process_result* entries = nullptr;
            wk_tree_result t{};
            CHECK(send_pid(kNoSuchPid, sig, &opts).status == WK_ERR_INVALID_ARGUMENT);
            CHECK(send_handle(&not_a_process, sig, &opts).status == WK_ERR_INVALID_ARGUMENT);
            CHECK(wk_send_wait(kNoSuchPid, sig, &opts, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
            CHECK(wk_send_wait_handle(&not_a_process, sig, &opts, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
            CHECK(wk_send_tree(kNoSuchPid, sig, &opts, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
            CHECK(wk_send_tree_handle(&not_a_process, sig, &opts, nullptr, nullptr, &entries, &t) ==
                  WK_ERR_INVALID_ARGUMENT);
        }
        opts.close_end_ms = 0;
        CHECK(send_pid(kNoSuchPid, sig, &opts).status != WK_ERR_INVALID_ARGUMENT);
    }
    for (const std::uint32_t ms : {0u, 1u, WK_CLOSE_END_MS_MAX}) {
        opts.close_end_ms = ms;
        CHECK(send_pid(kNoSuchPid, WK_SIGCLOSE, &opts).status != WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_wait(kNoSuchPid, WK_SIGCLOSE, &opts, nullptr, nullptr, nullptr) != WK_ERR_INVALID_ARGUMENT);
    }
}

/*
 * A caller built against the first, 3-field wk_options passes struct_size 12. It is accepted, and
 * close_end_ms (past its struct) is not read: garbage there must not be rejected. 11 is too small.
 */
void test_accepts_older_options_size() {
    wk_options opts{12, WK_METHOD_DEFAULT, 0, WK_CLOSE_END_MS_MAX + 1};
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &opts).status != WK_ERR_INVALID_ARGUMENT);
    CHECK(send_pid(kNoSuchPid, WK_SIGCLOSE, &opts).status != WK_ERR_INVALID_ARGUMENT);
    opts.struct_size = 11;
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &opts).status == WK_ERR_INVALID_ARGUMENT);
}

/* A struct_size that ends inside a field (13 to 15 cover part of close_end_ms) is refused. */
void test_rejects_partial_field_sizes() {
    for (const std::uint32_t size : {13u, 14u, 15u}) {
        wk_options opts{size, WK_METHOD_DEFAULT, 0, 0};
        CHECK(send_pid(kNoSuchPid, WK_SIGINT, &opts).status == WK_ERR_INVALID_ARGUMENT);
    }
    for (const std::uint32_t size : {25u, 26u, 27u}) {
        wk_result result{};
        result.struct_size = size;
        result.status = 77;
        CHECK(wk_send(kNoSuchPid, WK_SIGINT, nullptr, &result) == WK_ERR_INVALID_ARGUMENT);
        CHECK(result.struct_size == size); /* untouched */
        CHECK(result.status == 77);
    }
}

void test_valid_request_reports_no_method_off_windows() {
#if !defined(_WIN32)
    /* Off Windows no method exists, so a valid request can't be delivered. Never run on Windows:
     * a real send there would signal whatever process has this PID. */
    wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, 0, 0};
    wk_result r = send_pid(kNoSuchPid, WK_SIGINT, &opts);
    CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
    CHECK(r.method_used == 0);
#endif
}

void test_send_validates_signal() {
    CHECK(send_pid(kNoSuchPid, 0, nullptr).status == WK_ERR_INVALID_ARGUMENT);
    CHECK(send_handle(nullptr, WK_SIGINT, nullptr).status == WK_ERR_INVALID_ARGUMENT);
    wk_options bad{1, WK_METHOD_DEFAULT, 0, 0};
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &bad).status == WK_ERR_INVALID_ARGUMENT);
}

/* A PID that doesn't exist is reported as such on Windows, before any method runs. */
void test_send_to_missing_pid() {
#if defined(_WIN32)
    const wk_result r = send_pid(kNoSuchPid, WK_SIGINT, nullptr);
    CHECK(r.status == WK_ERR_NO_SUCH_PROCESS);
    CHECK(r.method_used == 0);
#endif
}

/* The helper exit-code decoder is plain logic, so it runs here on every platform. */
wk::core::Outcome exited(std::uint32_t code) {
    return wk::core::helper_run_outcome(wk::core::HelperResult{true, 0, code});
}

void test_helper_decoder() {
    using namespace wk::core;
    using namespace wk::common;

    /* Not launched: nothing sent. A missing helper is NotAttempted, so the next method may run. */
    const Outcome missing = helper_run_outcome(HelperResult{false, 2, 0});
    CHECK(missing.attempt == Attempt::NotAttempted);
    CHECK(missing.reason == WK_REASON_HELPER_MISSING);
    for (const std::uint32_t error : {3u, 5u, 193u, 1260u, 4551u}) { /* can't start: blocked, denied, damaged */
        const Outcome blocked = helper_run_outcome(HelperResult{false, error, 0});
        CHECK(blocked.attempt == Attempt::NotAttempted && blocked.reason == WK_REASON_HELPER_MISSING);
        CHECK(blocked.win32_error == error);
    }

    /* The helper's own codes come first, although their high bits are set. */
    const Outcome unknown = helper_run_outcome(HelperResult{true, kWinErrorTimeout, kHelperOutcomeUnknown});
    CHECK(unknown.attempt == Attempt::Unknown);
    CHECK(unknown.win32_error == kWinErrorTimeout);
    CHECK(exited(kHelperSharedConsole).attempt == Attempt::NotAttempted);
    CHECK(exited(kHelperSharedConsole).reason == WK_REASON_SHARED_CONSOLE);
    CHECK(exited(kHelperProtocolMismatch).attempt == Attempt::NotAttempted);
    CHECK(exited(kHelperProtocolMismatch).reason == WK_REASON_HELPER_MISMATCH);
    CHECK(exited(kHelperRoutineMismatch).attempt == Attempt::NotAttempted);
    CHECK(exited(kHelperRoutineMismatch).reason == WK_REASON_ROUTINE_MISMATCH);
    const Outcome attach = exited(helper_attach_failure_code(6));
    CHECK(attach.attempt == Attempt::Failed);
    CHECK(attach.win32_error == 6);
    CHECK(attach.not_attached);
    const Outcome end_failed = exited(helper_end_failure_code(5));
    CHECK(end_failed.attempt == Attempt::Delivered);
    CHECK(end_failed.win32_error == 5);
    CHECK(end_failed.notes == WK_NOTE_PROCESS_NOT_ENDED);

    CHECK(exited(kHelperAttachFailedBase).attempt == Attempt::Unknown); /* the helper never writes a 0 low half */
    CHECK(exited(kHelperEndFailedBase).attempt == Attempt::Unknown);

    /* Sent: exact values only. The others-joined note is carried; other 0xFFFB.... values are Unknown. */
    const Outcome sent = exited(kHelperSent);
    CHECK(sent.attempt == Attempt::Delivered);
    CHECK(sent.notes == 0);
    const Outcome joined = exited(kHelperSentOthersJoined);
    CHECK(joined.attempt == Attempt::Delivered);
    CHECK(joined.notes == WK_NOTE_OTHERS_MAY_HAVE_RECEIVED);
    CHECK(exited(0xFFFB0002u).attempt == Attempt::Unknown);
    CHECK(exited(0xFFFBFFFFu).attempt == Attempt::Unknown);

    /* An error before sending, marked: Failed, so the next method may run. */
    const Outcome error = exited(helper_error_code(87));
    CHECK(error.attempt == Attempt::Failed);
    CHECK(error.win32_error == 87);
    CHECK(!error.not_attached);
    CHECK(exited(kHelperErrorBase).attempt == Attempt::Unknown);

    /*
     * Not the helper's codes, so Unknown: the helper was ended from outside (taskkill /F and Task
     * Manager exit with 1) or crashed, possibly after sending. 0 and bare Win32 errors included.
     */
    CHECK(exited(0).attempt == Attempt::Unknown);
    CHECK(exited(1).attempt == Attempt::Unknown);
    CHECK(exited(87).attempt == Attempt::Unknown);
    CHECK(exited(0xFFFFu).attempt == Attempt::Unknown);
    CHECK(exited(0xC0000005u).attempt == Attempt::Unknown); /* access violation */
    CHECK(exited(0xC0000005u).win32_error == 0xC0000005u);
    CHECK(exited(kStatusControlCExit).attempt == Attempt::Unknown);
    CHECK(exited(0x80000003u).attempt == Attempt::Unknown); /* breakpoint */
    CHECK(exited(0xE06D7363u).attempt == Attempt::Unknown); /* unhandled C++ exception */
    CHECK(exited(0x10000u).attempt == Attempt::Unknown);
    CHECK(exited(0xFFFF00FFu).attempt == Attempt::Unknown);

    /* The loader ended the helper before wmain (a missing runtime DLL, say): nothing was sent. */
    for (const std::uint32_t loader : {0xC0000135u, 0xC0000139u, 0xC000007Bu, 0xC0000142u}) {
        CHECK(exited(loader).attempt == Attempt::NotAttempted);
        CHECK(exited(loader).reason == WK_REASON_HELPER_MISSING);
        CHECK(exited(loader).win32_error == loader);
    }
}

/*
 * Marked codes never carry 0 in the low half: an error whose low 16 bits are 0 (0, or an
 * HRESULT-style 0x80070000) is written as ERROR_GEN_FAILURE (31), so it can't read as "error 0".
 */
void test_marked_codes() {
    using namespace wk::common;
    CHECK(helper_error_code(5) == 0xFFFC0005u);
    CHECK(helper_error_code(0) == (kHelperErrorBase | kWinErrorGenFailure));
    CHECK(helper_error_code(0x80070000u) == (kHelperErrorBase | kWinErrorGenFailure));
    CHECK(helper_attach_failure_code(0) == (kHelperAttachFailedBase | kWinErrorGenFailure));
    CHECK(helper_end_failure_code(0x10000u) == (kHelperEndFailedBase | kWinErrorGenFailure));
    CHECK(in_marked_range(helper_error_code(0), kHelperErrorBase));
}

/* Joined processes are found by PID, not by count. */
void test_others_joined() {
    using wk::common::others_joined;
    const std::vector<std::uint32_t> before{100, 200, 300};
    CHECK(!others_joined(before, before));
    CHECK(!others_joined(before, std::vector<std::uint32_t>{100, 300})); /* one left */
    CHECK(others_joined(before, std::vector<std::uint32_t>{100, 200, 300, 400}));
    CHECK(others_joined(before, std::vector<std::uint32_t>{100, 300, 400})); /* same count: one left, one joined */
    CHECK(others_joined(std::vector<std::uint32_t>{}, std::vector<std::uint32_t>{1}));
}

/*
 * wk_result.struct_size: 0 is the 4.0 layout; a non-zero size below it is refused before anything
 * is sent, with nothing written; the exact size is filled; a larger size (a caller built against a
 * newer header) gets this library's fields and its size back, and the rest is left alone.
 */
void test_result_struct_size() {
    struct Bigger {
        wk_result base;
        std::uint32_t future_field;
    };
    wk_result zero{};
    CHECK(wk_send(0, WK_SIGINT, nullptr, &zero) == WK_ERR_INVALID_ARGUMENT);
    CHECK(zero.struct_size == WK_RESULT_SIZE_4_0);
    CHECK(zero.status == WK_ERR_INVALID_ARGUMENT);

    wk_result too_small{};
    too_small.struct_size = 8;
    too_small.status = 77;
    CHECK(wk_send(kNoSuchPid, WK_SIGINT, nullptr, &too_small) == WK_ERR_INVALID_ARGUMENT);
    CHECK(too_small.struct_size == 8); /* untouched */
    CHECK(too_small.status == 77);

    wk_result exact{};
    exact.struct_size = sizeof(wk_result);
    exact.notes = 5;
    CHECK(wk_send(0, WK_SIGINT, nullptr, &exact) == WK_ERR_INVALID_ARGUMENT);
    CHECK(exact.struct_size == sizeof(wk_result));
    CHECK(exact.notes == 0);

    Bigger bigger{};
    bigger.base.struct_size = sizeof(Bigger);
    bigger.future_field = 0xABCD;
    CHECK(wk_send(0, WK_SIGINT, nullptr, &bigger.base) == WK_ERR_INVALID_ARGUMENT);
    CHECK(bigger.base.struct_size == sizeof(wk_result));
    CHECK(bigger.base.status == WK_ERR_INVALID_ARGUMENT);
    CHECK(bigger.future_field == 0xABCD);
}

/* Strategies for the dispatch-loop tests. They record how often they ran. */
int g_later_calls = 0;

wk::core::Outcome timing_out(const wk::core::Request&) {
    return {wk::core::Attempt::Unknown, 0};
}

wk::core::Outcome counting_later(const wk::core::Request&) {
    ++g_later_calls;
    return {wk::core::Attempt::Delivered, 0};
}

/* A helper timeout means the outcome is unknown: report WK_ERR_SYSTEM and do not try later methods. */
void test_timeout_stops_the_chain() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_HELPER_ATTACH, "timing-out", timing_out},
        {WK_METHOD_KERNEL32_LOOKUP, "later", counting_later},
    };
    g_later_calls = 0;
    const wk_result r =
        dispatch_send_with(Request{1234, WK_SIGINT, 0}, WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP, table, 2);
    CHECK(r.status == WK_ERR_SYSTEM);
    CHECK(r.win32_error == 1460); /* ERROR_TIMEOUT */
    CHECK(r.method_used == WK_METHOD_HELPER_ATTACH);
    CHECK(r.reason == WK_REASON_NONE);
    CHECK(g_later_calls == 0);
}

wk::core::Outcome unreadable_exit_code(const wk::core::Request&) {
    return {wk::core::Attempt::Unknown, 6}; /* ERROR_INVALID_HANDLE from GetExitCodeProcess */
}

/* An unreadable helper exit code is unknown too: report its error and do not try later methods. */
void test_unreadable_exit_code_stops_the_chain() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_HELPER_ATTACH, "unreadable", unreadable_exit_code},
        {WK_METHOD_KERNEL32_LOOKUP, "later", counting_later},
    };
    g_later_calls = 0;
    const wk_result r =
        dispatch_send_with(Request{1234, WK_SIGINT, 0}, WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP, table, 2);
    CHECK(r.status == WK_ERR_SYSTEM);
    CHECK(r.win32_error == 6);
    CHECK(r.method_used == WK_METHOD_HELPER_ATTACH);
    CHECK(g_later_calls == 0);
}

/* A delivered result reports the delivering method's error, not one left by an earlier failed method. */
void test_delivered_result_drops_earlier_error() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_HELPER_ATTACH, "denied",
         [](const Request&) {
             return Outcome{Attempt::Failed, 5};
         }},
        {WK_METHOD_KERNEL32_LOOKUP, "later", counting_later},
    };
    const wk_result r =
        dispatch_send_with(Request{1234, WK_SIGINT, 0}, WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP, table, 2);
    CHECK(r.status == WK_OK);
    CHECK(r.win32_error == 0);
}

/* Without a timeout, a later method that delivers is still reached. */
void test_chain_reaches_later_method() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_HELPER_ATTACH, "not-attempted",
         [](const Request&) {
             return Outcome{Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
         }},
        {WK_METHOD_KERNEL32_LOOKUP, "later", counting_later},
    };
    g_later_calls = 0;
    const wk_result r =
        dispatch_send_with(Request{1234, WK_SIGINT, 0}, WK_METHOD_HELPER_ATTACH | WK_METHOD_KERNEL32_LOOKUP, table, 2);
    CHECK(r.status == WK_OK);
    CHECK(r.method_used == WK_METHOD_KERNEL32_LOOKUP);
    CHECK(g_later_calls == 1);
}

/* Machine matching: known types are compared; an unknown type on ARM64 Windows is never a match. */
void test_machines_match() {
    using wk::core::machines_match;
    constexpr unsigned short amd64 = 0x8664;
    constexpr unsigned short i386 = 0x014c;
    constexpr unsigned short arm64 = wk::core::kMachineArm64;
    CHECK(machines_match(amd64, amd64, amd64, false, false));
    CHECK(!machines_match(amd64, i386, amd64, false, true));
    /* x64 caller under emulation and a native ARM64 target, both known (Windows 11). */
    CHECK(!machines_match(amd64, arm64, arm64, false, false));
    /* ARM64 Windows without ProcessMachineTypeInfo: the target's type is unknown, so no match. */
    CHECK(!machines_match(amd64, 0, arm64, false, false));
    CHECK(!machines_match(0, 0, arm64, false, false));
    /* x64 Windows, one type known and the other not (its query failed): never assumed to match. */
    CHECK(!machines_match(amd64, 0, amd64, false, false));
    CHECK(!machines_match(0, amd64, amd64, false, false));
    CHECK(!machines_match(i386, 0, amd64, true, true));
    /* Old x64 Windows without IsWow64Process2: the WOW64 flags decide. */
    CHECK(machines_match(0, 0, 0, false, false));
    CHECK(!machines_match(0, 0, 0, false, true));
}

/* Windows without IsWow64Process2 (Server 2016): IsWow64Process and the native architecture. */
void test_machine_from_wow64() {
    using wk::core::machine_from_wow64;
    using wk::core::machine_of_architecture;
    constexpr unsigned short amd64 = 0x8664;
    constexpr unsigned short i386 = 0x014c;
    constexpr unsigned short arm64 = wk::core::kMachineArm64;
    CHECK(machine_of_architecture(9) == amd64);
    CHECK(machine_of_architecture(0) == i386);
    CHECK(machine_of_architecture(12) == arm64);
    CHECK(machine_of_architecture(5) == 0);      /* ARM32 */
    CHECK(machine_of_architecture(0xFFFF) == 0); /* PROCESSOR_ARCHITECTURE_UNKNOWN */
    CHECK(machine_from_wow64(amd64, false) == amd64);
    CHECK(machine_from_wow64(amd64, true) == i386);
    CHECK(machine_from_wow64(i386, false) == i386);
    CHECK(machine_from_wow64(i386, true) == 0);
    /* ARM64: x64 emulated and native ARM64 aren't WOW64, and a WOW64 one may be x86 or ARM32. */
    CHECK(machine_from_wow64(arm64, false) == 0);
    CHECK(machine_from_wow64(arm64, true) == 0);
    CHECK(machine_from_wow64(0, false) == 0);
#if defined(_WIN32)
    /* This Windows has IsWow64Process2: the fallback must give its answers. Exact on x64 and x86 Windows only. */
    const unsigned short native = wk::core::native_machine();
    if (native == amd64 || native == i386) {
        CHECK(wk::core::native_machine_without_wow64_2() == native);
        CHECK(wk::core::running_machine_without_wow64_2(GetCurrentProcess()) == wk::core::self_machine());
    } else {
        std::printf("machine fallback against IsWow64Process2: skipped, not x64 or x86 Windows\n");
    }
#endif
}

/*
 * Method and flag bits this version doesn't define, the reserved ones of removed methods included,
 * are refused before anything runs. The defined ones get past the check.
 */
void test_rejects_unknown_bits() {
    for (const std::uint32_t method : {0x04u, 0x08u, 0x40u, 0x40000000u}) {
        wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT | method, 0, 0};
        CHECK(send_pid(kNoSuchPid, WK_SIGINT, &opts).status == WK_ERR_INVALID_ARGUMENT);
    }
    for (const std::uint32_t flag : {0x02u, 0x04u, 0x400u, 0x80000000u}) {
        wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, flag, 0};
        CHECK(send_pid(kNoSuchPid, WK_SIGINT, &opts).status == WK_ERR_INVALID_ARGUMENT);
    }
    wk_options all{sizeof(wk_options), WK_METHOD_DEFAULT | WK_METHOD_TERMINATE,
                   WK_FLAG_ALLOW_TERMINATE | WK_FLAG_ALLOW_CONSOLE_WIDE | WK_FLAG_ALLOW_END_SESSION |
                       WK_FLAG_BREAK_IF_CTRL_C_IGNORED | WK_FLAG_CTRL_C_EXIT_CODE | WK_FLAG_ALLOW_THREAD_QUIT |
                       WK_FLAG_ALLOW_CRITICAL,
                   0};
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &all).status != WK_ERR_INVALID_ARGUMENT);
}

/* Strategies see the enabled methods, so one that reuses another's mechanism can check for it. */
std::uint32_t g_seen_methods = 0;

void test_strategies_see_enabled_methods() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_WINDOW_CLOSE, "records",
         [](const Request& request) {
             g_seen_methods = request.methods;
             return Outcome{Attempt::NotAttempted, 0, WK_REASON_NO_WINDOW};
         }},
    };
    g_seen_methods = 0;
    dispatch_send_with(Request{1234, WK_SIGTERM, 0}, WK_METHOD_WINDOW_CLOSE, table, 1);
    CHECK(g_seen_methods == WK_METHOD_WINDOW_CLOSE);
    dispatch_send_with(Request{1234, WK_SIGTERM, 0}, kDefaultMethods, table, 1);
    CHECK(g_seen_methods == kDefaultMethods);
}

/* The subsystem is read through a handle with only PROCESS_QUERY_LIMITED_INFORMATION. */
void test_console_program() {
#if defined(_WIN32)
    HANDLE self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    CHECK(self != nullptr);
    if (self != nullptr) {
        CHECK(wk::core::is_console_program(self)); /* this test is a console program */
        CloseHandle(self);
    }
#endif
}

/*
 * wk_send returns the status and fills the result only when one is given: NULL is allowed, and the
 * returned status is the one in the result.
 */
void test_result_out_parameter() {
    CHECK(wk_send(0, WK_SIGINT, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_handle(nullptr, WK_SIGINT, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    wk_result r{};
    r.reason = 77;
    CHECK(wk_send(0, WK_SIGINT, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CHECK(r.status == WK_ERR_INVALID_ARGUMENT);
    CHECK(r.reason == WK_REASON_NONE); /* the whole result is written */
    CHECK(std::strcmp(wk_reason_string(WK_REASON_ROUTINE_MISMATCH), "unknown reason") != 0);
    CHECK(std::strcmp(wk_reason_string(-1), "unknown reason") == 0);
}

/*
 * The CtrlRoutine check compares the routine's bytes in this process and the target. Checked
 * against a copy of this test that only sleeps (--target): CtrlRoutine (in kernelbase.dll, loaded
 * at the same address in every process of this boot) compares the same once the copy has loaded
 * it; a page only this process has allocated compares different. Nothing is started either way.
 */
void test_routine_check() {
#if defined(_WIN32)
    using wk::common::RoutineCheck;
    wchar_t path[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, path, MAX_PATH) != 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    wchar_t command[] = L"wk_unit_tests --target";
    if (!CreateProcessW(path, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) {
        std::fprintf(stderr, "could not start the target: %lu\n", GetLastError());
        ++failures;
        return;
    }

    DWORD error = 0;
    const FARPROC routine = GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CtrlRoutine");
    if (routine != nullptr) {
        const auto address = wk::common::function_cast<std::uintptr_t>(routine);
        /* Until the copy's loader has mapped kernelbase.dll, the address reads as Different. */
        RoutineCheck check = RoutineCheck::Different;
        for (int i = 0; i < 100 && check != RoutineCheck::Same; ++i) {
            check = wk::common::check_routine_in_target(child.hProcess, address, &error);
            if (check != RoutineCheck::Same) {
                Sleep(50);
            }
        }
        CHECK(check == RoutineCheck::Same);
    }

    /* High in the address space and filled with a pattern: the child has nothing there. */
    void* page = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN, PAGE_READWRITE);
    CHECK(page != nullptr);
    if (page != nullptr) {
        std::memset(page, 0xA5, 4096);
        const auto address = reinterpret_cast<std::uintptr_t>(page);
        CHECK(wk::common::check_routine_in_target(child.hProcess, address, &error) == RoutineCheck::Different);
        VirtualFree(page, 0, MEM_RELEASE);
    }

    TerminateProcess(child.hProcess, 0);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
#endif
}

/*
 * Every reason has a rank above 0 (or the dispatcher would drop it for NOT_SUPPORTED) and a string.
 * This stands in for the missing-case warning an enum switch would give. The value after the last
 * has neither, so a reason added without updating kLastReason fails here too.
 */
void test_every_reason_is_handled() {
    using wk::core::kLastReason;
    using wk::core::reason_rank;
    CHECK(reason_rank(WK_REASON_NONE) == 0);
    for (wk_reason reason = WK_REASON_NOT_SUPPORTED; reason <= kLastReason; ++reason) {
        CHECK(reason_rank(reason) > 0);
        CHECK(std::strcmp(wk_reason_string(reason), "unknown reason") != 0);
        if (reason_rank(reason) <= 0) {
            std::fprintf(stderr, "  reason %d has no rank\n", static_cast<int>(reason));
        }
    }
    CHECK(reason_rank(kLastReason + 1) == 0);
    CHECK(std::strcmp(wk_reason_string(kLastReason + 1), "unknown reason") == 0);
}

/* A helper that can't start with ACCESS_DENIED says so (HELPER_MISSING), not WK_ERR_PERMISSION: the target was never
   touched. */
void test_helper_launch_denied_is_not_permission() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_HELPER_ATTACH, "denied",
         [](const Request&) {
             return Outcome{Attempt::NotAttempted, 5, WK_REASON_HELPER_MISSING};
         }},
    };
#if defined(_WIN32)
    const std::uint32_t pid = GetCurrentProcessId();
#else
    const std::uint32_t pid = 1234;
#endif
    const wk_result r = dispatch_send_with(Request{pid, WK_SIGINT, 0}, WK_METHOD_HELPER_ATTACH, table, 1);
    CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
    CHECK(r.reason == WK_REASON_HELPER_MISSING && r.win32_error == 5);
}

/* The target refusing kernel32's thread is WK_ERR_PERMISSION, though the helper tried next is missing. */
void test_target_denied_outlasts_helper_missing() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_KERNEL32_LOOKUP, "denied",
         [](const Request&) {
             return Outcome{Attempt::Failed, 5, WK_REASON_NONE};
         }},
        {WK_METHOD_HELPER_ATTACH, "missing",
         [](const Request&) {
             return Outcome{Attempt::NotAttempted, 2, WK_REASON_HELPER_MISSING};
         }},
    };
#if defined(_WIN32)
    const std::uint32_t pid = GetCurrentProcessId();
#else
    const std::uint32_t pid = 1234;
#endif
    const wk_result r =
        dispatch_send_with(Request{pid, WK_SIGINT, 0}, WK_METHOD_KERNEL32_LOOKUP | WK_METHOD_HELPER_ATTACH, table, 2);
    CHECK(r.status == WK_ERR_PERMISSION);
    CHECK(r.reason == WK_REASON_NONE && r.win32_error == 5);
}

/* A method's ROUTINE_MISMATCH survives the chain: it is reported, not replaced by NOT_SUPPORTED. */
void test_routine_mismatch_is_reported() {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_KERNEL32_LOOKUP, "mismatch",
         [](const Request&) {
             return Outcome{Attempt::NotAttempted, 0, WK_REASON_ROUTINE_MISMATCH};
         }},
        {WK_METHOD_HELPER_ATTACH, "unsupported",
         [](const Request&) {
             return Outcome{Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
         }},
    };
    /* This process's PID: when nothing is sent, Windows reports a PID that doesn't exist as such. */
#if defined(_WIN32)
    const std::uint32_t pid = GetCurrentProcessId();
#else
    const std::uint32_t pid = 1234;
#endif
    const wk_result r =
        dispatch_send_with(Request{pid, WK_SIGINT, 0}, WK_METHOD_KERNEL32_LOOKUP | WK_METHOD_HELPER_ATTACH, table, 2);
    CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
    CHECK(r.reason == WK_REASON_ROUTINE_MISMATCH);
}

/*
 * SIGKILL without WK_FLAG_ALLOW_TERMINATE says that the flag is required only if adding it would help: with the default
 * methods, or a list with TERMINATE in it. Nothing can be sent: without the flag, terminate itself refuses.
 */
void test_sigkill_without_flag() {
    using namespace wk::core;
    const auto unsupported = [](const Request&) {
        return Outcome{Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
    };
    const Strategy table[] = {
        {WK_METHOD_KERNEL32_LOOKUP, "unsupported", unsupported},
        {WK_METHOD_TERMINATE, "terminate",
         [](const Request& request) {
             return Outcome{Attempt::NotAttempted, 0,
                            (request.flags & WK_FLAG_ALLOW_TERMINATE) == 0 ? WK_REASON_FLAG_REQUIRED
                                                                           : WK_REASON_NOT_SUPPORTED};
         }},
    };
#if defined(_WIN32)
    const std::uint32_t pid = GetCurrentProcessId();
#else
    const std::uint32_t pid = 1234;
#endif
    const struct {
        std::uint32_t methods;
        std::uint32_t flags;
        wk_reason reason;
    } cases[] = {
        {WK_METHOD_DEFAULT, 0, WK_REASON_FLAG_REQUIRED},
        {WK_METHOD_KERNEL32_LOOKUP | WK_METHOD_TERMINATE, 0, WK_REASON_FLAG_REQUIRED},
        {WK_METHOD_KERNEL32_LOOKUP, 0, WK_REASON_NOT_SUPPORTED},
        {kDefaultMethods, 0, WK_REASON_NOT_SUPPORTED}, /* the same methods as the default, but as a list */
        {WK_METHOD_KERNEL32_LOOKUP, WK_FLAG_ALLOW_TERMINATE, WK_REASON_NOT_SUPPORTED},
    };
    for (const auto& c : cases) {
        const wk_options opts{sizeof(wk_options), c.methods, c.flags, 0};
        std::uint32_t methods = 0;
        std::uint32_t flags = 0;
        std::uint32_t close_end_ms = 0;
        CHECK(resolve_options(&opts, WK_SIGKILL, methods, flags, close_end_ms));
        const wk_result r = dispatch_send_with(Request{pid, WK_SIGKILL, flags}, methods, table, 2);
        CHECK(r.status == WK_ERR_METHOD_UNAVAILABLE);
        CHECK(r.reason == c.reason);
    }
}

/*
 * wk_send_handle uses the access the caller's handle carries. The target denies every open by PID
 * (an empty DACL), as a process a broker hands a handle to might; the handle from CreateProcess
 * still has full access, so SIGKILL through it works where the same send by PID is refused.
 */
#if defined(_WIN32)
/*
 * Starts this test as a sleeping target (--target) whose process object carries `sddl`, so opens of
 * it by PID get only what that DACL grants. The handle from CreateProcess still has full access.
 * `parent`: the process it is a child of, instead of this one.
 */
bool start_locked_target(const wchar_t* sddl, PROCESS_INFORMATION& child, HANDLE parent = nullptr) {
    wchar_t path[MAX_PATH];
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) {
        return false;
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    SECURITY_ATTRIBUTES locked{sizeof(locked), sd, FALSE};
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> list(size);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    wchar_t command[] = L"wk_unit_tests --target";
    const BOOL listed = InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size);
    const BOOL started =
        listed &&
        (parent == nullptr ||
         UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &parent,
                                   sizeof(parent), nullptr, nullptr)) &&
        CreateProcessW(path, command, &locked, nullptr, FALSE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                       nullptr, &startup.StartupInfo, &child);
    LocalFree(sd);
    if (!started) {
        std::fprintf(stderr, "could not start a locked target: %lu\n", GetLastError());
        ++failures;
    }
    if (listed) {
        DeleteProcThreadAttributeList(startup.lpAttributeList);
    }
    return started != FALSE;
}

void end_target(PROCESS_INFORMATION& child) {
    TerminateProcess(child.hProcess, 1);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
}

/* True if this process can open any process (an elevated run with SeDebugPrivilege enabled). */
bool opens_everything(DWORD pid) {
    const HANDLE probe = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (probe != nullptr) {
        CloseHandle(probe);
        return true;
    }
    return false;
}
#endif

/*
 * A target that denies every open by PID (an empty DACL), as a process a broker hands a handle to
 * might. By PID, no handle can be held, so nothing is sent: WK_ERR_PERMISSION before any method
 * runs, the target untouched. Through the CreateProcess handle, which has full access, SIGKILL works.
 */
void test_send_handle_uses_its_access() {
#if defined(_WIN32)
    PROCESS_INFORMATION child{};
    if (!start_locked_target(L"D:", child)) {
        return;
    }
    if (opens_everything(child.dwProcessId)) {
        std::printf("locked target: skipped, this process may open any process\n");
        end_target(child);
        return;
    }
    wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    for (const wk_signal sig : {WK_SIGINT, WK_SIGBREAK, WK_SIGTERM, WK_SIGKILL}) {
        const wk_result by_pid = send_pid(child.dwProcessId, sig, &opts);
        CHECK(by_pid.status == WK_ERR_PERMISSION);
        CHECK(by_pid.win32_error == ERROR_ACCESS_DENIED);
        CHECK(by_pid.method_used == 0);
    }
    CHECK(WaitForSingleObject(child.hProcess, 500) == WAIT_TIMEOUT);

    /* WINDOW_CLOSE run without a held handle reports the refused open rather than "no window". */
    wk::core::Request bare{child.dwProcessId, WK_SIGTERM, 0, 0};
    bare.methods = wk::core::kDefaultMethods;
    const wk::core::Outcome closed = wk::core::window_close(bare);
    CHECK(closed.attempt == wk::core::Attempt::Failed);
    CHECK(closed.win32_error == ERROR_ACCESS_DENIED);

    const wk_result by_handle = send_handle(child.hProcess, WK_SIGKILL, &opts);
    CHECK(by_handle.status == WK_OK);
    CHECK(by_handle.method_used == WK_METHOD_TERMINATE);
    CHECK(WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0);
    end_target(child);
#endif
}

/*
 * A target that grants query access but not SYNCHRONIZE: the call still holds a handle on it (query
 * access alone keeps the PID). A caller's handle without SYNCHRONIZE is refused by wk_send_handle,
 * since an exit with code 259 couldn't be told from running.
 */
void test_held_handle_access() {
#if defined(_WIN32)
    using namespace wk::core;
    PROCESS_INFORMATION child{};
    if (!start_locked_target(L"D:(A;;0x1000;;;WD)", child)) { /* PROCESS_QUERY_LIMITED_INFORMATION to Everyone */
        return;
    }
    const HANDLE sync_probe = OpenProcess(SYNCHRONIZE, FALSE, child.dwProcessId);
    if (sync_probe != nullptr) {
        CloseHandle(sync_probe);
        std::printf("query-only target: skipped, this process may open any process\n");
    } else {
        std::uint32_t error = 0;
        void* held = open_target(child.dwProcessId, error);
        CHECK(held != nullptr);
        if (held != nullptr) {
            CHECK(poll_target(held) == WaitState::CannotWait);
            CHECK(!target_exited(held));
            close_target(held);
        }
    }

    const HANDLE query_only = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, child.dwProcessId);
    CHECK(query_only != nullptr);
    if (query_only != nullptr) {
        CHECK(send_handle(query_only, WK_SIGINT, nullptr).status == WK_ERR_INVALID_ARGUMENT);
        CloseHandle(query_only);
    }
    CHECK(WaitForSingleObject(child.hProcess, 200) == WAIT_TIMEOUT);
    end_target(child);
#endif
}

/* Allow flags add their method only to the default list; a narrowed list is used as given. */
void test_enabled_methods() {
    using wk::core::enabled_methods;
    using wk::core::kDefaultMethods;
    /* The marker means this library's default set, expanded at run time. An empty list stays empty. */
    CHECK(enabled_methods(WK_METHOD_DEFAULT, 0, WK_SIGINT) == kDefaultMethods);
    CHECK(enabled_methods(WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, WK_SIGINT) ==
          (kDefaultMethods | WK_METHOD_TERMINATE));
    CHECK(enabled_methods(WK_METHOD_NONE, WK_FLAG_ALLOW_TERMINATE, WK_SIGINT) == WK_METHOD_NONE);
    /* Bits OR-ed with the marker add to the default set; the marker itself never reaches a method. */
    CHECK(enabled_methods(WK_METHOD_DEFAULT | WK_METHOD_TERMINATE, 0, WK_SIGINT) ==
          (kDefaultMethods | WK_METHOD_TERMINATE));
    CHECK((enabled_methods(WK_METHOD_DEFAULT, 0, WK_SIGINT) & WK_METHOD_DEFAULT) == 0);
    /* --method=helper --allow-terminate: only helper. A list without the marker is used as given. */
    CHECK(enabled_methods(WK_METHOD_HELPER_ATTACH, WK_FLAG_ALLOW_TERMINATE, WK_SIGINT) == WK_METHOD_HELPER_ATTACH);
    CHECK(enabled_methods(WK_METHOD_HELPER_ATTACH | WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE, WK_SIGINT) ==
          (WK_METHOD_HELPER_ATTACH | WK_METHOD_TERMINATE));
    /* SIGKILL's one method comes with the default set, so that it says itself that the flag is missing. */
    CHECK(enabled_methods(WK_METHOD_DEFAULT, 0, WK_SIGKILL) == (kDefaultMethods | WK_METHOD_TERMINATE));
    CHECK(enabled_methods(WK_METHOD_HELPER_ATTACH, 0, WK_SIGKILL) == WK_METHOD_HELPER_ATTACH);
    /* The marker is a bit of its own, not a combination of method bits a caller could narrow to. */
    static_assert((WK_METHOD_DEFAULT & kDefaultMethods) == 0);
}

/*
 * A larger wk_options (a caller built against a newer header): accepted only if every byte past what
 * this library knows is 0, so an option it can't apply is refused, not dropped. Sizes over 4096 are
 * refused too.
 */
/* NULL options and the marker resolve to the expanded default set, never the bare marker; 0 is refused. */
void test_resolve_options_expands_defaults() {
    using namespace wk::core;
    std::uint32_t methods = 0, flags = 0, close_end_ms = 0;
    CHECK(resolve_options(nullptr, WK_SIGINT, methods, flags, close_end_ms));
    CHECK(methods == kDefaultMethods);
    wk_options zero{sizeof(wk_options), WK_METHOD_NONE, 0, 0};
    CHECK(!resolve_options(&zero, WK_SIGINT, methods, flags, close_end_ms));
    wk_options marker{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    CHECK(resolve_options(&marker, WK_SIGINT, methods, flags, close_end_ms));
    CHECK(methods == (kDefaultMethods | WK_METHOD_TERMINATE));
    wk_options narrowed{sizeof(wk_options), WK_METHOD_WINDOW_CLOSE, 0, 0};
    CHECK(resolve_options(&narrowed, WK_SIGINT, methods, flags, close_end_ms));
    CHECK(methods == WK_METHOD_WINDOW_CLOSE);
}

void test_options_unknown_tail() {
    struct Bigger {
        wk_options base;
        std::uint32_t future_option;
    };
    Bigger bigger{};
    bigger.base.struct_size = sizeof(Bigger);
    bigger.base.methods = WK_METHOD_DEFAULT;
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &bigger.base).status != WK_ERR_INVALID_ARGUMENT);
    bigger.future_option = 1;
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &bigger.base).status == WK_ERR_INVALID_ARGUMENT);

    alignas(wk_options) static unsigned char huge[8192] = {0};
    wk_options* too_large = reinterpret_cast<wk_options*>(huge);
    too_large->methods = WK_METHOD_DEFAULT;
    too_large->struct_size = 4100;
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, too_large).status == WK_ERR_INVALID_ARGUMENT);
    too_large->struct_size = 4096;
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, too_large).status != WK_ERR_INVALID_ARGUMENT);

    /* An empty method list is refused: a zeroed struct needs WK_METHOD_DEFAULT to get the default set. */
    wk_options zeroed{};
    zeroed.struct_size = sizeof(wk_options);
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &zeroed).status == WK_ERR_INVALID_ARGUMENT);
    zeroed.methods = WK_METHOD_DEFAULT;
    CHECK(send_pid(kNoSuchPid, WK_SIGINT, &zeroed).status != WK_ERR_INVALID_ARGUMENT);
}

} // namespace

/* wk_set_helper_dir: absolute paths only; NULL and "" go back to the library's own folder. */
void test_set_helper_dir() {
#if defined(_WIN32)
    CHECK(wk_set_helper_dir(L"relative\\helpers") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(L"\\no-drive") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(L"C:") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(std::wstring(32767, L'a').insert(0, L"C:\\").c_str()) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(L"C:\\helpers") == WK_OK);
    CHECK(wk_set_helper_dir(L"\\\\server\\share\\helpers\\") == WK_OK);
    CHECK(wk_set_helper_dir(L"\\\\server\\share") == WK_OK);
    CHECK(wk_set_helper_dir(L"\\\\server") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(L"\\\\server\\") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(L"\\\\\\share") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_dir(L"") == WK_OK);
    CHECK(wk_set_helper_dir(nullptr) == WK_OK);
#else
    CHECK(wk_set_helper_dir(nullptr) == WK_ERR_INVALID_ARGUMENT);
#endif
}

/* wk_set_helper_timeout: 10 s by default, 0 goes back to it, one hour at most; on every platform. */
void test_set_helper_timeout() {
    CHECK(wk::core::helper_timeout_ms() == 10000);
    CHECK(wk_set_helper_timeout(250) == WK_OK);
    CHECK(wk::core::helper_timeout_ms() == 250);
    CHECK(wk_set_helper_timeout(WK_CLOSE_END_MS_MAX) == WK_OK);
    CHECK(wk::core::helper_timeout_ms() == WK_CLOSE_END_MS_MAX);
    CHECK(wk_set_helper_timeout(WK_CLOSE_END_MS_MAX + 1) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_set_helper_timeout(0xFFFFFFFFu) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk::core::helper_timeout_ms() == WK_CLOSE_END_MS_MAX); /* a refused value changes nothing */
    CHECK(wk_set_helper_timeout(0) == WK_OK);
    CHECK(wk::core::helper_timeout_ms() == wk::common::kHelperTimeoutMs);
}

/* UTF-8 as UTF-16 code units, one per wchar_t also where it has 32 bits, so a path's length counts as on Windows. */
std::wstring utf16(const std::string& text) {
    std::wstring out;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const int extra = lead < 0x80 ? 0 : lead < 0xE0 ? 1 : lead < 0xF0 ? 2 : 3;
        std::uint32_t c = extra == 0 ? lead : lead & (0x3Fu >> extra);
        for (int k = 1; k <= extra; ++k) {
            c = (c << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
        }
        i += 1 + extra;
        if (c >= 0x10000) {
            out += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10));
            out += static_cast<wchar_t>(0xDC00 + (c & 0x3FF));
        } else {
            out += static_cast<wchar_t>(c);
        }
    }
    return out;
}

/*
 * The path check behind wk_set_helper_dir and wk_check_helper_dir, on every platform (the fuzzer runs it on Linux),
 * against tests/vectors/helper-dirs.json, which Go's and Java's copies of it are held to too.
 */
void check_helper_dirs() {
    using wk::core::is_helper_directory_path;
    const std::string file = vector_file("helper-dirs.json");
    if (file.empty()) {
        std::printf("helper-dirs: skipped, no tests/vectors at %s\n", vectors_dir());
    } else {
        std::size_t checked = 0;
        for (const std::string& path : vector_list(file, "accepted")) {
            CHECK(is_helper_directory_path(utf16(path)));
            ++checked;
        }
        for (const std::string& path : vector_list(file, "refused")) {
            CHECK(!is_helper_directory_path(utf16(path)));
            ++checked;
        }
        static const std::regex length(R"re(\{"fill": "([^"]+)", "count": (\d+), "accepted": (true|false)\})re");
        for (auto m = std::sregex_iterator(file.begin(), file.end(), length); m != std::sregex_iterator(); ++m) {
            const std::wstring fill = utf16((*m)[1]);
            std::wstring path = L"C:\\";
            for (int n = std::stoi((*m)[2]); n > 0; --n) {
                path += fill;
            }
            CHECK(is_helper_directory_path(path) == ((*m)[3] == "true"));
            ++checked;
        }
        CHECK(checked >= 30);
    }
}

void test_helper_directory_path() {
    try {
        check_helper_dirs();
    } catch (const std::exception& e) { /* a vector file this reader can't read */
        std::fprintf(stderr, "FAILED helper-dirs: %s\n", e.what());
        ++failures;
    }
    /* The export: the same rule, with NULL and "" refused (wk_set_helper_dir takes them as "its own folder"). */
    CHECK(wk_check_helper_dir(L"C:\\helpers") == WK_OK);
    CHECK(wk_check_helper_dir(L"\\\\?\\C:\\helpers") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_check_helper_dir(L"") == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_check_helper_dir(nullptr) == WK_ERR_INVALID_ARGUMENT);
}

/* wk_check_not_protected's argument rules, on every platform; off Windows it has no ancestors to look up. */
void test_check_not_protected_arguments() {
    const std::uint32_t pid = kNoSuchPid;
    CHECK(wk_check_not_protected(nullptr, 1, 0) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_check_not_protected(&pid, 1, WK_MATCH_ALL) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_check_not_protected(&pid, 1, 0x80000000u) == WK_ERR_INVALID_ARGUMENT);
    /* Not a multiple of 4: Windows would open 1 to 3 as PID 0, and 5 as 4 (System). Refused before anything else. */
    const std::uint32_t rounded[] = {1, 3, 5, kNoSuchPid + 1};
    for (const std::uint32_t one : rounded) {
        CHECK(wk_check_not_protected(&one, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_INVALID_ARGUMENT);
    }
    const std::uint32_t valid_then_rounded[] = {kNoSuchPid, 4, 5};
    CHECK(wk_check_not_protected(valid_then_rounded, 3, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_INVALID_ARGUMENT);
#if !defined(_WIN32)
    CHECK(wk_check_not_protected(&pid, 1, 0) == WK_ERR_SYSTEM);
#endif
}

/* wk_send_wait and wk_send_tree refuse bad wait options before anything is sent. */
/* wk_process_exists: refused PIDs, a missing one, this process and an exited child that is still held. */
void test_process_exists() {
    wk_result r{};
    CHECK(wk_process_exists(0, &r) == WK_ERR_INVALID_ARGUMENT && r.struct_size == sizeof(wk_result));
    CHECK(wk_process_exists(1234 + 1, nullptr) == WK_ERR_INVALID_ARGUMENT);
#if defined(_WIN32)
    CHECK(wk_process_exists(0x7FFFFFF0u, &r) == WK_ERR_NO_SUCH_PROCESS && r.win32_error == 0);
    CHECK(wk_process_exists(GetCurrentProcessId(), &r) == WK_OK);
    const wk_status system = wk_process_exists(4, &r); /* System: OK elevated, PERMISSION otherwise */
    CHECK(system == WK_OK || (system == WK_ERR_PERMISSION && r.win32_error == ERROR_ACCESS_DENIED));
    /* A child that exited, while this test still holds its handle (so the PID isn't reused): gone. */
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    wchar_t command[] = L"cmd.exe /c exit 0";
    if (CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 10000);
        CHECK(wk_process_exists(pi.dwProcessId, &r) == WK_ERR_NO_SUCH_PROCESS);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    CHECK(wk_process_exists(1236, &r) == WK_ERR_METHOD_UNAVAILABLE && r.reason == WK_REASON_NOT_SUPPORTED);
#endif
}

/* wk_check_options: tests/vectors/options.json, which Python and npm check their own option checks against too. */
void check_options_vectors() {
    const std::string file = vector_file("options.json");
    if (file.empty()) {
        std::printf("options: skipped, no tests/vectors at %s\n", vectors_dir());
        return;
    }
    static const std::map<std::string, wk_option_problem> problems = {{"ok", WK_OPTION_OK},
                                                                      {"close-end-range", WK_OPTION_CLOSE_END_RANGE},
                                                                      {"close-end-signal", WK_OPTION_CLOSE_END_SIGNAL},
                                                                      {"force-with-kill", WK_OPTION_FORCE_WITH_KILL},
                                                                      {"wait-below-force", WK_OPTION_WAIT_BELOW_FORCE},
                                                                      {"tree-only", WK_OPTION_TREE_ONLY},
                                                                      {"not-for-tree", WK_OPTION_NOT_FOR_TREE}};
    static const std::regex line(R"re(\{"name": [^\n]*\})re");
    static const std::regex pair(R"re("(\w+)": ("[^"]*"|\w+))re");
    int cases = 0;
    for (auto c = std::sregex_iterator(file.begin(), file.end(), line); c != std::sregex_iterator(); ++c, ++cases) {
        const std::string text = c->str();
        std::map<std::string, std::string> k;
        for (auto m = std::sregex_iterator(text.begin(), text.end(), pair); m != std::sregex_iterator(); ++m) {
            const std::string v = (*m)[2];
            k[(*m)[1]] = v.front() == '"' ? v.substr(1, v.size() - 2) : v;
        }
        const auto number = [&](const char* key, std::uint32_t absent) {
            return k.count(key) != 0 && k[key] != "null" ? static_cast<std::uint32_t>(std::stoul(k[key])) : absent;
        };
        const wk_signal sig = wk_signal_from_name(k["signal"].c_str());
        const wk_options opts{sizeof(wk_options), WK_METHOD_DEFAULT,
                              k["allow_console_wide"] == "true" ? WK_FLAG_ALLOW_CONSOLE_WIDE : 0u,
                              number("close_end_ms", 0)};
        const wk_wait_options wait{sizeof(wk_wait_options), number("wait_ms", WK_NO_WAIT),
                                   number("force_after_ms", WK_NO_FORCE),
                                   (k["descendants_only"] == "true" ? WK_TREE_DESCENDANTS_ONLY : 0u) |
                                       (k["end_batch_prompt"] == "true" ? WK_TREE_END_BATCH_PROMPT : 0u)};
        wk_option_check check{sizeof(check), 99, 0};
        const wk_status status =
            wk_check_options(sig, &opts, &wait, k["call"] == "tree" ? WK_FOR_TREE : WK_FOR_SEND, &check);
        const wk_option_problem expected = problems.at(k["problem"]);
        const bool right = check.problem == expected &&
                           status == (expected == WK_OPTION_OK ? WK_OK : WK_ERR_INVALID_ARGUMENT) &&
                           (expected != WK_OPTION_OK || check.wait_ms == number("wait", WK_NO_WAIT)) &&
                           check.struct_size == sizeof(check);
        if (!right) {
            std::fprintf(stderr, "FAILED options case %s: status %d, problem %u, wait %u\n", k["name"].c_str(),
                         static_cast<int>(status), check.problem, check.wait_ms);
            ++failures;
        }
        /* The sends agree: each refuses what the check refuses (and nothing more) before it looks at the target. */
        if (expected != WK_OPTION_OK && k["call"] == "send") {
            wk_process_result r{};
            CHECK(wk_send_wait(kNoSuchPid, sig, &opts, &wait, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
        }
        if (expected != WK_OPTION_OK && k["call"] == "tree") {
            wk_process_result* entries = nullptr;
            wk_tree_result t{};
            CHECK(wk_send_tree(kNoSuchPid, sig, &opts, &wait, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
        }
    }
    CHECK(cases >= 20);
}

void test_check_options_vectors() {
    try {
        check_options_vectors();
    } catch (const std::exception& e) { /* a vector file this reader can't read */
        std::fprintf(stderr, "FAILED options: %s\n", e.what());
        ++failures;
    }
}

/* The arguments wk_check_options checks itself, past the vectors. */
void test_check_options_arguments() {
    CHECK(wk_check_options(WK_SIGINT, nullptr, nullptr, WK_FOR_SEND, nullptr) == WK_OK);
    wk_option_check check{}; /* struct_size 0: the 4.0 layout */
    CHECK(wk_check_options(WK_SIGTERM, nullptr, nullptr, WK_FOR_TREE, &check) == WK_OK);
    CHECK(check.struct_size == WK_OPTION_CHECK_SIZE_4_0 && check.problem == WK_OPTION_OK &&
          check.wait_ms == WK_NO_WAIT);
    check = wk_option_check{3, 99, 99}; /* refused: nothing written */
    CHECK(wk_check_options(WK_SIGINT, nullptr, nullptr, WK_FOR_SEND, &check) == WK_ERR_INVALID_ARGUMENT);
    CHECK(check.struct_size == 3 && check.problem == 99 && check.wait_ms == 99);
    check = wk_option_check{};
    CHECK(wk_check_options(0, nullptr, nullptr, WK_FOR_SEND, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_SIGNAL && check.wait_ms == WK_NO_WAIT);
    CHECK(wk_check_options(WK_SIGINT, nullptr, nullptr, 2, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_CALL);
    const wk_options too_small{8, WK_METHOD_DEFAULT, 0, 0};
    CHECK(wk_check_options(WK_SIGINT, &too_small, nullptr, WK_FOR_SEND, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_STRUCT_SIZE);
    const wk_options no_methods{sizeof(wk_options), WK_METHOD_NONE, 0, 0};
    CHECK(wk_check_options(WK_SIGINT, &no_methods, nullptr, WK_FOR_SEND, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_METHODS);
    const wk_options unknown_flag{sizeof(wk_options), WK_METHOD_DEFAULT, 0x80000000u, 0};
    CHECK(wk_check_options(WK_SIGINT, &unknown_flag, nullptr, WK_FOR_SEND, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_FLAGS);
    const wk_wait_options unknown_tree_flag{0, WK_NO_WAIT, WK_NO_FORCE, 4};
    CHECK(wk_check_options(WK_SIGINT, nullptr, &unknown_tree_flag, WK_FOR_TREE, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_TREE_FLAGS);
    const wk_wait_options short_wait{8, 1000, WK_NO_FORCE, 0};
    CHECK(wk_check_options(WK_SIGINT, nullptr, &short_wait, WK_FOR_SEND, &check) == WK_ERR_INVALID_ARGUMENT &&
          check.problem == WK_OPTION_STRUCT_SIZE);
}

void test_wait_arguments() {
    const uint32_t pid = 0x7FFFFFF0u; /* no such process, and a valid PID */
    wk_process_result r{};
    const wk_wait_options kill_forced{sizeof(wk_wait_options), 5000, 100, 0};
    CHECK(wk_send_wait(pid, WK_SIGKILL, nullptr, &kill_forced, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CHECK(r.struct_size == sizeof(wk_process_result) && r.exited == -1 && r.pid == pid);
    const wk_wait_options short_wait{sizeof(wk_wait_options), 100, 200, 0};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &short_wait, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options tree_flag{sizeof(wk_wait_options), WK_NO_WAIT, WK_NO_FORCE, WK_TREE_DESCENDANTS_ONLY};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &tree_flag, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options odd_size{6, 0, 0, 0};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &odd_size, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options unknown_flag{sizeof(wk_wait_options), WK_NO_WAIT, WK_NO_FORCE, 4};
    wk_tree_result t{};
    wk_process_result* entries = nullptr;
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, &unknown_flag, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, nullptr) == WK_ERR_INVALID_ARGUMENT);
    /* entries is required, and the result says so. */
    t = {};
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, nullptr, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(t.status == WK_ERR_INVALID_ARGUMENT && t.struct_size == WK_TREE_RESULT_SIZE_4_0);
    wk_tree_result by_handle{};
    CHECK(wk_send_tree_handle(&t, WK_SIGINT, nullptr, nullptr, nullptr, nullptr, &by_handle) ==
          WK_ERR_INVALID_ARGUMENT);
    CHECK(by_handle.status == WK_ERR_INVALID_ARGUMENT);
    const wk_options close_end{sizeof(wk_options), WK_METHOD_DEFAULT, 0, 1000};
    CHECK(wk_send_tree(pid, WK_SIGCLOSE, &close_end, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    const wk_options console_wide{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_CONSOLE_WIDE, 0};
    CHECK(wk_send_tree(pid, WK_SIGINT, &console_wide, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(t.struct_size == WK_TREE_RESULT_SIZE_4_0 && t.entry_size == sizeof(wk_process_result));
    CHECK(entries == nullptr);
    wk_free_results(nullptr);

    /* Without a wait, the send is wk_send's. */
    wk_result plain{};
    const wk_status sent = wk_send(pid, WK_SIGINT, nullptr, &plain);
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, nullptr, nullptr, &r) == sent && r.exited == -1);
#if defined(_WIN32)
    const wk_wait_options waiting{sizeof(wk_wait_options), 100, WK_NO_FORCE, 0};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &waiting, nullptr, &r) == WK_ERR_NO_SUCH_PROCESS);
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_NO_SUCH_PROCESS);
#else
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_SYSTEM);
#endif

    wk_cancel* cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    wk_cancel_set(cancel);
    wk_cancel_set(cancel);
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, nullptr, cancel, &r) == WK_ERR_CANCELLED);
    CHECK(r.status == WK_ERR_CANCELLED && r.pid == pid && r.method_used == 0 && r.exited == -1);
    wk_cancel_free(cancel);
    wk_cancel_set(nullptr);
    wk_cancel_free(nullptr);
}

/*
 * With a cancel already set, every call checks in one order: invalid arguments, then the cancel, then the target,
 * which is missing here. The same with a wait, a force and neither.
 */
void test_cancelled_before_the_call() {
    const uint32_t pid = kNoSuchPid;
    const auto bad_signal = static_cast<wk_signal>(99);
    const wchar_t* service = L"wk-unit-no-such-service";
    int not_a_process = 0; /* never looked at: the cancel comes before the handle */
    wk_cancel* cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    wk_process_result unset{}; /* one that isn't set changes nothing */
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, nullptr, cancel, &unset) == send_pid(pid, WK_SIGINT, nullptr).status);
    CHECK(unset.status != WK_ERR_CANCELLED && unset.pid == pid && unset.exited == -1);
    wk_cancel_set(cancel);
    const wk_wait_options waiting{sizeof(wk_wait_options), 100, WK_NO_FORCE, 0};
    const wk_wait_options forcing{sizeof(wk_wait_options), 200, 100, 0};
    const wk_wait_options* const waits[] = {nullptr, &waiting, &forcing};
    for (const wk_wait_options* wait : waits) {
        wk_process_result r{};
        CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, wait, cancel, &r) == WK_ERR_CANCELLED);
        CHECK(r.status == WK_ERR_CANCELLED && r.pid == pid && r.win32_error == 0 && r.exited == -1);
        CHECK(wk_send_wait(0, WK_SIGINT, nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_wait(pid | 1u, WK_SIGINT, nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_wait(pid, bad_signal, nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);

        CHECK(wk_send_wait_handle(nullptr, WK_SIGINT, nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_wait_handle(&not_a_process, bad_signal, nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);
#if !defined(_WIN32) /* a made-up handle; send_wait_test has real ones */
        CHECK(wk_send_wait_handle(&not_a_process, WK_SIGINT, nullptr, wait, cancel, &r) == WK_ERR_CANCELLED);
#endif

        wk_process_result* entries = nullptr;
        wk_tree_result t{};
        CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, wait, cancel, &entries, &t) == WK_ERR_CANCELLED);
        CHECK(t.status == WK_ERR_CANCELLED && t.win32_error == 0 && t.count == 0 && entries == nullptr);
        CHECK(wk_send_tree(pid | 2u, WK_SIGINT, nullptr, wait, cancel, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_tree(pid, bad_signal, nullptr, wait, cancel, &entries, &t) == WK_ERR_INVALID_ARGUMENT);

        CHECK(wk_send_tree_handle(nullptr, WK_SIGINT, nullptr, wait, cancel, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_tree_handle(&not_a_process, bad_signal, nullptr, wait, cancel, &entries, &t) ==
              WK_ERR_INVALID_ARGUMENT);
#if !defined(_WIN32)
        CHECK(wk_send_tree_handle(&not_a_process, WK_SIGINT, nullptr, wait, cancel, &entries, &t) == WK_ERR_CANCELLED);
        CHECK(t.status == WK_ERR_CANCELLED && t.win32_error == 0 && t.count == 0 && entries == nullptr);
#endif

        CHECK(wk_stop_service(service, nullptr, wait, cancel, &r) == WK_ERR_CANCELLED);
        CHECK(r.status == WK_ERR_CANCELLED && r.pid == 0 && r.win32_error == 0 && r.exited == -1);
        CHECK(wk_stop_service(L"", nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_stop_service(nullptr, nullptr, wait, cancel, &r) == WK_ERR_INVALID_ARGUMENT);
    }
    const wk_wait_options short_wait{sizeof(wk_wait_options), 100, 200, 0};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &short_wait, cancel, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_stop_service(service, nullptr, &short_wait, cancel, nullptr) == WK_ERR_INVALID_ARGUMENT);
    wk_cancel_free(cancel);
}

/* Every status has its own text, and so does "no reason". */
void test_every_status_has_text() {
    const wk_status all[] = {WK_OK,
                             WK_ERR_INVALID_ARGUMENT,
                             WK_ERR_NO_SUCH_PROCESS,
                             WK_ERR_PERMISSION,
                             WK_ERR_NOT_ATTACHED,
                             WK_ERR_METHOD_UNAVAILABLE,
                             WK_ERR_SYSTEM,
                             WK_REQUESTED,
                             WK_ERR_BUFFER_TOO_SMALL,
                             WK_ERR_CANCELLED,
                             WK_ERR_PROTECTED_MATCH,
                             WK_ERR_ANCESTORS_UNKNOWN,
                             WK_ERR_SEVERAL_MATCHES};
    std::vector<std::string> seen;
    for (const wk_status status : all) {
        const std::string text = wk_status_string(status);
        CHECK(text != "unknown status");
        for (const std::string& other : seen) {
            CHECK(text != other);
        }
        seen.push_back(text);
    }
    CHECK(std::strcmp(wk_reason_string(WK_REASON_NONE), "none") == 0);
}

/*
 * A later 4.x library, whose structs have a field more than its caller's: a 4.0 caller (its size, or 0) gets the 4.0
 * fields and nothing after them, in a struct of its own and in an array it steps through by the 4.0 size.
 */
template <typename T> void check_newer_library(std::uint32_t size_4_0) {
    struct Newer : T {
        std::uint32_t added;
    };
    CHECK(sizeof(Newer) > size_4_0);
    Newer from{};
    from.status = WK_ERR_SYSTEM;
    from.added = 0x5555u;
    for (const std::uint32_t asked : {0u, size_4_0}) {
        CHECK(wk::core::size_ok(asked, size_4_0));
        std::vector<std::uint32_t> array(size_4_0 / 4 * 2 + 1, 0xABCDu); /* two entries and a field after them */
        wk::core::copy_out(from, array.data(), asked, size_4_0);
        CHECK(array[0] == size_4_0);
        for (std::size_t i = size_4_0 / 4; i < array.size(); ++i) {
            CHECK(array[i] == 0xABCDu);
        }
    }
    /* Its own callers get the new field. */
    Newer to{};
    wk::core::copy_out(from, &to, sizeof(Newer), size_4_0);
    CHECK(to.struct_size == sizeof(Newer) && to.status == WK_ERR_SYSTEM && to.added == 0x5555u);
}

void test_newer_library_older_caller() {
    check_newer_library<wk_result>(WK_RESULT_SIZE_4_0);
    check_newer_library<wk_process_result>(WK_PROCESS_RESULT_SIZE_4_0);
    check_newer_library<wk_tree_result>(WK_TREE_RESULT_SIZE_4_0);

    /* An input: the bytes after a 4.0 caller's struct are not read as an unknown field. */
    const std::uint32_t options[] = {WK_WAIT_OPTIONS_SIZE_4_0, 0, 0, 0, 1};
    CHECK(wk::core::tail_is_zero(options, WK_WAIT_OPTIONS_SIZE_4_0, sizeof(options)));
}

/*
 * The struct sizes the wait functions take: 0 or at least the 4.0 size, in whole fields, with an unknown tail of
 * zeros. A result struct they refuse is left as the caller had it; a larger one is filled as far as this library knows.
 */
void test_wait_struct_sizes() {
    const uint32_t pid = kNoSuchPid;
    wk_process_result short_struct{};
    short_struct.struct_size = 4;
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, nullptr, nullptr, &short_struct) == WK_ERR_INVALID_ARGUMENT);
    CHECK(short_struct.struct_size == 4 && short_struct.pid == 0);
    CHECK(wk_send_wait_handle(nullptr, WK_SIGINT, nullptr, nullptr, nullptr, &short_struct) == WK_ERR_INVALID_ARGUMENT);
    wk_process_result odd{};
    odd.struct_size = sizeof(wk_process_result) + 2;
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, nullptr, nullptr, &odd) == WK_ERR_INVALID_ARGUMENT);
    CHECK(odd.pid == 0);

    struct {
        wk_process_result r;
        uint32_t extra;
    } big{};
    /* The 4.0 size, or 0 for it: filled, and nothing after it. One field less is refused. */
    for (const uint32_t size : {0u, WK_PROCESS_RESULT_SIZE_4_0}) {
        big.r = wk_process_result{};
        big.r.struct_size = size;
        big.extra = 0xABCDu;
        CHECK(wk_send_wait(pid, WK_SIGKILL, nullptr, nullptr, nullptr, &big.r) != WK_ERR_INVALID_ARGUMENT);
        CHECK(big.r.struct_size == WK_PROCESS_RESULT_SIZE_4_0 && big.r.pid == pid && big.extra == 0xABCDu);
    }
    short_struct.struct_size = WK_PROCESS_RESULT_SIZE_4_0 - 4;
    CHECK(wk_send_wait(pid, WK_SIGKILL, nullptr, nullptr, nullptr, &short_struct) == WK_ERR_INVALID_ARGUMENT);
    CHECK(short_struct.pid == 0);

    big.r.struct_size = sizeof(big);
    big.extra = 0xABCDu;
    CHECK(wk_send_wait(0, WK_SIGINT, nullptr, nullptr, nullptr, &big.r) == WK_ERR_INVALID_ARGUMENT); /* pid 0 */
    CHECK(big.r.struct_size == sizeof(wk_process_result) && big.r.status == WK_ERR_INVALID_ARGUMENT);
    CHECK(big.extra == 0xABCDu);

    for (const uint32_t size : {4u, WK_WAIT_OPTIONS_SIZE_4_0 - 4, WK_WAIT_OPTIONS_SIZE_4_0 + 2}) {
        const wk_wait_options bad_size{size, WK_NO_WAIT, WK_NO_FORCE, 0};
        CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &bad_size, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    }
    for (const uint32_t size : {0u, WK_WAIT_OPTIONS_SIZE_4_0}) {
        wk_wait_options w{size, WK_NO_WAIT, WK_NO_FORCE, 0};
        CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &w, nullptr, nullptr) != WK_ERR_INVALID_ARGUMENT);
        w.tree_flags = WK_TREE_DESCENDANTS_ONLY; /* the last 4.0 field is read: not for wk_send_wait */
        CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &w, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    }
    struct {
        wk_wait_options w;
        uint32_t extra;
    } longer{{sizeof(longer), WK_NO_WAIT, WK_NO_FORCE, 0}, 1};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &longer.w, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    longer.extra = 0;
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &longer.w, nullptr, nullptr) != WK_ERR_INVALID_ARGUMENT);

    /* force_after alone sets a wait past it, up to the longest wait; nothing here waits, as the PID is gone. */
    const wk_wait_options force_only{sizeof(wk_wait_options), WK_NO_WAIT, 100, 0};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &force_only, nullptr, nullptr) != WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options force_longest{sizeof(wk_wait_options), WK_NO_WAIT, WK_MAX_WAIT, 0};
    CHECK(wk_send_wait(pid, WK_SIGINT, nullptr, &force_longest, nullptr, nullptr) != WK_ERR_INVALID_ARGUMENT);

    /* Options a send would refuse are refused before a wait opens anything. */
    const wk_options no_methods{sizeof(wk_options), 0, 0, 0};
    wk_process_result r{};
    CHECK(wk_send_wait(pid, WK_SIGINT, &no_methods, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CHECK(r.pid == pid && r.exited == -1);
    const wk_wait_options waiting{sizeof(wk_wait_options), 100, WK_NO_FORCE, 0};
    CHECK(wk_send_wait(pid | 1u, WK_SIGINT, nullptr, &waiting, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_wait(pid, static_cast<wk_signal>(99), nullptr, &waiting, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
}

/* wk_send_tree's own sizes: its result, and each entry's (entry_size), as the caller's layout. */
void test_tree_struct_sizes() {
    const uint32_t pid = kNoSuchPid;
    wk_process_result* entries = nullptr;
    wk_tree_result short_struct{};
    short_struct.struct_size = 4;
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &short_struct) == WK_ERR_INVALID_ARGUMENT);
    CHECK(short_struct.struct_size == 4 && entries == nullptr);
    for (const uint32_t size : {WK_TREE_RESULT_SIZE_4_0 - 4, WK_TREE_RESULT_SIZE_4_0 + 2}) {
        short_struct.struct_size = size;
        CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &short_struct) ==
              WK_ERR_INVALID_ARGUMENT);
        CHECK(short_struct.struct_size == size && short_struct.status == WK_OK); /* untouched */
    }

    wk_tree_result t{};
    t.entry_size = WK_PROCESS_RESULT_SIZE_4_0 - 4;
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    t = wk_tree_result{};
    t.entry_size = sizeof(wk_process_result) + 2; /* not whole fields */
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(t.status == WK_ERR_INVALID_ARGUMENT && t.struct_size == WK_TREE_RESULT_SIZE_4_0);
    t = wk_tree_result{};
    t.entry_size = 4100; /* over the largest struct the ABI allows */
    CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    t = wk_tree_result{};
    CHECK(wk_send_tree(pid | 2u, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    t = wk_tree_result{};
    CHECK(wk_send_tree(pid, static_cast<wk_signal>(99), nullptr, nullptr, nullptr, &entries, &t) ==
          WK_ERR_INVALID_ARGUMENT);

    struct {
        wk_tree_result t;
        uint32_t extra;
    } big{};
    big.t.struct_size = sizeof(big);
    big.extra = 0xABCDu;
    CHECK(wk_send_tree(0, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &big.t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(big.t.struct_size == sizeof(wk_tree_result) && big.extra == 0xABCDu);
    /* The 4.0 sizes, or 0 for them: taken, and nothing written after the result. */
    for (const bool zero : {true, false}) {
        big.t = wk_tree_result{};
        big.t.struct_size = zero ? 0 : WK_TREE_RESULT_SIZE_4_0;
        big.t.entry_size = zero ? 0 : WK_PROCESS_RESULT_SIZE_4_0;
        CHECK(wk_send_tree(pid, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &big.t) != WK_ERR_INVALID_ARGUMENT);
        CHECK(big.t.struct_size == WK_TREE_RESULT_SIZE_4_0 && big.t.entry_size == WK_PROCESS_RESULT_SIZE_4_0);
        CHECK(big.extra == 0xABCDu);
    }
    CHECK(entries == nullptr);

    /* wk_send_tree_handle shares these checks: a refused layout, and a NULL handle told in the result. */
    int not_a_process = 0; /* never looked at: the arguments come first */
    short_struct.struct_size = 4;
    CHECK(wk_send_tree_handle(&not_a_process, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &short_struct) ==
          WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_tree_handle(&not_a_process, WK_SIGINT, nullptr, nullptr, nullptr, nullptr, &t) ==
          WK_ERR_INVALID_ARGUMENT);
    t = wk_tree_result{};
    CHECK(wk_send_tree_handle(nullptr, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(t.status == WK_ERR_INVALID_ARGUMENT && t.count == 0 && entries == nullptr);
#if !defined(_WIN32)
    CHECK(wk_send_tree_handle(&not_a_process, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_SYSTEM);
#endif
}

/* wk_stop_service takes a name, a wait and the trace and Ctrl+C-exit-code flags; anything else is refused. */
void test_stop_service_arguments() {
    wk_process_result r{};
    CHECK(wk_stop_service(nullptr, nullptr, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CHECK(r.exited == -1 && r.pid == 0);
    CHECK(wk_stop_service(L"", nullptr, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wchar_t* name = L"wk-unit-no-such-service";
    wk_process_result short_struct{};
    short_struct.struct_size = 4;
    CHECK(wk_stop_service(name, nullptr, nullptr, nullptr, &short_struct) == WK_ERR_INVALID_ARGUMENT &&
          short_struct.pid == 0);
    const wk_wait_options tree{sizeof(wk_wait_options), WK_NO_WAIT, WK_NO_FORCE, WK_TREE_DESCENDANTS_ONLY};
    CHECK(wk_stop_service(name, nullptr, &tree, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wk_wait_options short_wait{sizeof(wk_wait_options), 100, 200, 0};
    CHECK(wk_stop_service(name, nullptr, &short_wait, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wk_options no_methods{sizeof(wk_options), 0, 0, 0};
    CHECK(wk_stop_service(name, &no_methods, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wk_options methods{sizeof(wk_options), WK_METHOD_KERNEL32_LOOKUP, 0, 0};
    CHECK(wk_stop_service(name, &methods, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wk_options close_end{sizeof(wk_options), WK_METHOD_DEFAULT, 0, 1000};
    CHECK(wk_stop_service(name, &close_end, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const wk_options console_wide{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_CONSOLE_WIDE, 0};
    CHECK(wk_stop_service(name, &console_wide, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);

    const wk_options allowed{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_CTRL_C_EXIT_CODE, 0};
#if defined(_WIN32)
    CHECK(wk_stop_service(name, &allowed, nullptr, nullptr, &r) == WK_ERR_NO_SUCH_PROCESS);
#else
    CHECK(wk_stop_service(name, &allowed, nullptr, nullptr, &r) == WK_ERR_SYSTEM);
#endif
}

/* The result sizes and the handle checks of wk_process_exists and wk_send_handle, before anything is sent. */
void test_handle_and_exists_arguments() {
    wk_result short_struct{};
    short_struct.struct_size = 4;
    CHECK(wk_process_exists(kNoSuchPid, &short_struct) == WK_ERR_INVALID_ARGUMENT && short_struct.status == WK_OK);
    CHECK(wk_send_handle(nullptr, WK_SIGINT, nullptr, &short_struct) == WK_ERR_INVALID_ARGUMENT &&
          short_struct.status == WK_OK);
    wk_result r{};
    CHECK(wk_send_handle(nullptr, WK_SIGINT, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
#if defined(_WIN32)
    const HANDLE self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, GetCurrentProcessId());
    CHECK(self != nullptr);
    /* Checked before the handle is used: the caller is never signaled by a bad call. */
    const wk_options no_methods{sizeof(wk_options), 0, 0, 0};
    CHECK(wk_send_handle(self, WK_SIGINT, &no_methods, &r) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_send_handle(self, static_cast<wk_signal>(99), nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr); /* a handle, but not a process's */
    CHECK(event != nullptr);
    CHECK(wk_send_handle(event, WK_SIGINT, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    CloseHandle(event);
    CloseHandle(self);
#endif
}

/*
 * INVALID_HANDLE_VALUE, which is also GetCurrentProcess(), is refused by every function that takes a process handle, as
 * an argument: before a set cancel. A real handle to this process is not, but for a tree. WK_SIGKILL without its flag
 * sends nothing whatever the answer, so this process is safe also from a library that takes the value.
 */
void test_invalid_handle_value() {
    wk_cancel* const cancel = wk_cancel_create();
    CHECK(cancel != nullptr);
    wk_cancel_set(cancel);
    CHECK(send_handle(kInvalidHandle, WK_SIGKILL, nullptr).status == WK_ERR_INVALID_ARGUMENT);
    for (wk_cancel* const by : {static_cast<wk_cancel*>(nullptr), cancel}) {
        wk_process_result r{};
        CHECK(wk_send_wait_handle(kInvalidHandle, WK_SIGKILL, nullptr, nullptr, by, &r) == WK_ERR_INVALID_ARGUMENT);
        CHECK(r.status == WK_ERR_INVALID_ARGUMENT && r.pid == 0 && r.method_used == 0 && r.exited == -1);
        wk_process_result* entries = nullptr;
        wk_tree_result t{};
        CHECK(wk_send_tree_handle(kInvalidHandle, WK_SIGKILL, nullptr, nullptr, by, &entries, &t) ==
              WK_ERR_INVALID_ARGUMENT);
        CHECK(t.count == 0 && entries == nullptr);
    }
    wk_cancel_free(cancel);
#if defined(_WIN32)
    CHECK(kInvalidHandle == INVALID_HANDLE_VALUE && kInvalidHandle == GetCurrentProcess());
    const HANDLE self = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, GetCurrentProcessId());
    CHECK(self != nullptr);
    const wk_result by_handle = send_handle(self, WK_SIGKILL, nullptr);
    CHECK(by_handle.status == WK_ERR_METHOD_UNAVAILABLE && by_handle.reason == WK_REASON_FLAG_REQUIRED);
    wk_process_result r{};
    CHECK(wk_send_wait_handle(self, WK_SIGKILL, nullptr, nullptr, nullptr, &r) == WK_ERR_METHOD_UNAVAILABLE);
    CHECK(r.reason == WK_REASON_FLAG_REQUIRED && r.pid == GetCurrentProcessId());
    std::uint32_t count = 0;
    CHECK(wk_open_descendants_handle(self, nullptr, 0, &count, nullptr) == WK_OK);
    CloseHandle(self);
#endif
}

/*
 * PID 4 (System), as a PID or a handle, is refused by every call but wk_process_exists, before anything is opened: so
 * these send nothing, elevated or not. SIGINT, and a handle without PROCESS_TERMINATE: harmless even if a check broke.
 */
void test_system_pid_refused() {
    wk_result sent{};
    CHECK(wk_send(4, WK_SIGINT, nullptr, &sent) == WK_ERR_INVALID_ARGUMENT && sent.method_used == 0);
    wk_process_result r{};
    CHECK(wk_send_wait(4, WK_SIGINT, nullptr, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    CHECK(wk_send_tree(4, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) == WK_ERR_INVALID_ARGUMENT &&
          entries == nullptr);
    wk_explanation e{};
    CHECK(wk_explain(4, WK_SIGINT, nullptr, &e) == WK_ERR_INVALID_ARGUMENT);
    std::uint32_t count = 0;
    CHECK(wk_open_descendants(4, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk::core::valid_pid(8) && !wk::core::valid_pid(4) && !wk::core::valid_pid(0));
#if defined(_WIN32)
    /* Elevated (CI), System opens for query; unelevated it doesn't, and there is no handle to try. */
    const HANDLE system = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 4);
    if (system != nullptr) {
        CHECK(send_handle(system, WK_SIGINT, nullptr).status == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_wait_handle(system, WK_SIGINT, nullptr, nullptr, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
        CHECK(wk_send_tree_handle(system, WK_SIGINT, nullptr, nullptr, nullptr, &entries, &t) ==
                  WK_ERR_INVALID_ARGUMENT &&
              entries == nullptr);
        CHECK(wk_open_descendants_handle(system, nullptr, 0, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
        wk_process_details d{};
        CHECK(wk_get_process_details(system, &d, nullptr, 0) == WK_ERR_INVALID_ARGUMENT);
        /* System is what a look at the handle tells: after the cancel (see wk_cancel), as for any other handle. */
        wk_cancel* cancel = wk_cancel_create();
        CHECK(cancel != nullptr);
        wk_cancel_set(cancel);
        CHECK(wk_send_wait_handle(system, WK_SIGINT, nullptr, nullptr, cancel, &r) == WK_ERR_CANCELLED);
        CHECK(wk_send_tree_handle(system, WK_SIGINT, nullptr, nullptr, cancel, &entries, &t) == WK_ERR_CANCELLED &&
              entries == nullptr);
        wk_cancel_free(cancel);
        CloseHandle(system);
    } else {
        std::printf("System handle: skipped, this process can't open PID 4\n");
    }
#endif
}

#if defined(_WIN32)
std::vector<wk::core::Entry> g_processes;

bool made_up_list(std::vector<wk::core::Entry>& out) {
    out = g_processes;
    return true;
}

bool failed_list(std::vector<wk::core::Entry>&) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return false;
}

/* made_up_list, which then empties it: the next call fails. */
bool list_once(std::vector<wk::core::Entry>& out) {
    out.swap(g_processes);
    g_processes.clear();
    return !out.empty();
}

/* g_processes, then g_second: a walk's two lists. */
std::vector<wk::core::Entry> g_second;
bool two_lists(std::vector<wk::core::Entry>& out) {
    out = g_processes;
    g_processes = g_second;
    return true;
}

std::vector<wk::core::ProcessStart> g_starts;
bool made_up_starts(std::vector<wk::core::ProcessStart>& out) {
    out = g_starts;
    return !out.empty();
}
#endif

/*
 * A process keeps its parent's PID after the parent has exited, and Windows gives that PID to a new process. The list
 * says so of `older`, which started before the `parent` it names, and can't be opened: it is no child, so not one that
 * couldn't be opened. `newer`, which can't be opened either, started after the parent, and counts.
 */
void test_reused_parent_pid() {
#if defined(_WIN32)
    using namespace wk::core;
    HANDLE token = nullptr; /* without its privileges, an elevated run can't open the locked ones either */
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token));
    CHECK(AdjustTokenPrivileges(token, TRUE, nullptr, 0, nullptr, nullptr));
    CloseHandle(token);

    PROCESS_INFORMATION older{};
    PROCESS_INFORMATION parent{};
    PROCESS_INFORMATION child{};
    PROCESS_INFORMATION newer{};
    const bool older_started = start_locked_target(L"D:", older);
    Sleep(100); /* start times have the clock's resolution, 16 ms at worst */
    const bool parent_started = start_locked_target(L"D:", parent);
    Sleep(100);
    const bool child_started = start_locked_target(L"D:(A;;0x101000;;;WD)", child); /* SYNCHRONIZE and query */
    const bool newer_started = start_locked_target(L"D:", newer);
    if (older_started && parent_started && child_started && newer_started) {
        CHECK(!opens_everything(older.dwProcessId) && !opens_everything(newer.dwProcessId));
        const std::uint32_t pid = parent.dwProcessId;
        const Entry root{pid, GetCurrentProcessId(), false, false};
        const Entry opened{child.dwProcessId, pid, false, false};
        const Entry reused{older.dwProcessId, pid, false, false};
        const Entry real{newer.dwProcessId, pid, false, false};
        const Entry exited{kNoSuchPid, pid, false, false}; /* since the list was made: no child, and not counted */
        const std::vector<std::uint32_t> none;
        const std::vector<std::uint32_t> only_newer{newer.dwProcessId};

        g_processes = {root, reused, exited};
        Tree alone;
        CHECK(walk_tree(parent.hProcess, alone, made_up_list) == WK_OK);
        CHECK(alone.handles.empty() && alone.unopened == none && !alone.root_untracked_children);
        CHECK(!has_running_child(parent.hProcess, made_up_list));

        g_processes = {root, opened, reused, exited}; /* with a child held, the walk looks at a second list */
        Tree without;
        CHECK(walk_tree(parent.hProcess, without, made_up_list) == WK_OK);
        CHECK(without.handles.size() == 1 && without.unopened == none && !without.root_untracked_children);

        g_processes = {root, opened, reused, real, exited};
        Tree with;
        CHECK(walk_tree(parent.hProcess, with, made_up_list) == WK_OK);
        CHECK(with.handles.size() == 1 && with.unopened == only_newer && with.root_untracked_children);

        /* `child` has the PID of an exited process with the same parent, so it is looked under twice: counted once. */
        std::uint64_t parent_start = 0;
        CHECK(process_start_time(parent.hProcess, parent_start));
        g_processes = {root, opened, Entry{newer.dwProcessId, child.dwProcessId, false, false}};
        g_starts = {{child.dwProcessId, parent_start, pid}};
        Tree twice;
        CHECK(walk_tree(parent.hProcess, twice, made_up_list, made_up_starts) == WK_OK);
        CHECK(twice.handles.size() == 1 && twice.unopened == only_newer);
        g_processes = {root, opened, reused, real, exited};

        /* A forced end's look. `opened` itself names another parent, this process, so it isn't handed out. */
        std::vector<void*> found;
        std::vector<std::uint32_t> unopened;
        CHECK(open_new_children({parent.hProcess}, {}, parent.hProcess, found, 8, unopened, made_up_list) == 0);
        CHECK(found.empty() && unopened == only_newer);

        g_processes = {root, reused, real};
        CHECK(has_running_child(parent.hProcess, made_up_list));

        /* The second list fails: an error, with no count of what the first one left out. */
        g_processes = {root, opened, real};
        Tree half;
        CHECK(walk_tree(parent.hProcess, half, list_once) == WK_ERR_SYSTEM);
        CHECK(half.handles.empty() && half.unopened == none);

        /* Without a list nothing is known: an error, and "running" rather than none. */
        Tree unlisted;
        CHECK(walk_tree(parent.hProcess, unlisted, failed_list) == WK_ERR_SYSTEM);
        CHECK(has_running_child(parent.hProcess, failed_list));
        CHECK(open_new_children({parent.hProcess}, {}, parent.hProcess, found, 8, unopened, failed_list) ==
              ERROR_NOT_ENOUGH_MEMORY);
    }
    for (PROCESS_INFORMATION* process : {&older, &parent, &child, &newer}) {
        if (process->hProcess != nullptr) {
            end_target(*process);
        }
    }
#endif
}

/*
 * wk_escalate on the trees of a process and of its child, which can't be opened by its PID: signaled through the
 * caller's handle, so not counted in unopened. With WK_TREE_DESCENDANTS_ONLY it isn't signaled, and counts.
 */
void test_root_under_another() {
#if defined(_WIN32)
    PROCESS_INFORMATION parent{};
    PROCESS_INFORMATION child{};
    if (start_locked_target(L"D:(A;;GA;;;WD)", parent) && start_locked_target(L"D:", child, parent.hProcess)) {
        CHECK(!opens_everything(child.dwProcessId));
        /* The parent twice: what its two walks can't open counts once. */
        void* const roots[3] = {parent.hProcess, child.hProcess, parent.hProcess};
        const wk_step step{WK_SIGKILL, 10000};
        const wk_options opts{sizeof(wk_options), WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE, 0};
        wk_process_result* rows = nullptr;
        wk_tree_result t{};
        t.struct_size = sizeof(t);
        CHECK(wk_escalate(roots, 3, &step, 1, &opts, WK_FOR_TREE, WK_TREE_DESCENDANTS_ONLY, nullptr, &rows, &t) ==
              WK_OK);
        CHECK(t.count == 0 && t.unopened == 1 && t.ok == 0);
        CHECK(WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT);
        wk_free_results(rows);

        t = {};
        t.struct_size = sizeof(t);
        CHECK(wk_escalate(roots, 3, &step, 1, &opts, WK_FOR_TREE, 0, nullptr, &rows, &t) == WK_OK);
        CHECK(t.count == 2 && t.unopened == 0 && t.ok == 1);
        wk_free_results(rows);
    }
    for (PROCESS_INFORMATION* process : {&child, &parent}) {
        if (process->hProcess != nullptr) {
            end_target(*process);
        }
    }
#endif
}

/*
 * A process that exits while its tree is listed: what it started is still found, if the list of starts shows that it
 * was the target's descendant. If not, it is counted, never taken for a descendant nor left out without a word.
 */
void test_exited_during_walk() {
#if defined(_WIN32)
    using namespace wk::core;
    constexpr const wchar_t* kOpen = L"D:(A;;GA;;;WD)";
    PROCESS_INFORMATION root{};
    PROCESS_INFORMATION middle{};
    PROCESS_INFORMATION leaf{};
    PROCESS_INFORMATION newest{};
    bool started = start_locked_target(kOpen, root) && start_locked_target(kOpen, middle);
    Sleep(100); /* so that `leaf` has a later start time */
    started = started && start_locked_target(kOpen, leaf) && start_locked_target(kOpen, newest);
    std::uint64_t root_start = 0;
    std::uint64_t middle_start = 0;
    std::uint64_t leaf_start = 0;
    if (started && process_start_time(root.hProcess, root_start) && process_start_time(middle.hProcess, middle_start) &&
        process_start_time(leaf.hProcess, leaf_start)) {
        const std::uint32_t top = root.dwProcessId;
        const std::uint32_t last = leaf.dwProcessId;
        bool in_first = true;
        const auto walk = [&](std::uint32_t between, bool in_second, std::vector<ProcessStart> starts,
                              std::size_t handles, const std::vector<std::uint32_t>& unopened) {
            const Entry above{top, GetCurrentProcessId(), false, false};
            const Entry gone{between, top, false, false};
            const Entry below{last, between, false, false};
            g_second = {above, below};
            g_processes = g_second;
            if (in_first) {
                g_processes.push_back(gone);
            }
            if (in_second) {
                g_second.push_back(Entry{between, GetCurrentProcessId(), false, false}); /* another process's now */
            }
            g_starts = std::move(starts);
            Tree tree;
            CHECK(walk_tree(root.hProcess, tree, two_lists, made_up_starts) == WK_OK);
            CHECK(tree.handles.size() == handles && tree.unopened == unopened);
            CHECK(handles == 0 || (GetProcessId(tree.handles[0]) == last && tree.parent[0] == Tree::kExited));
        };

        /* Exited before it could be opened. */
        const ProcessStart leaf_known{last, leaf_start, kNoSuchPid};
        walk(kNoSuchPid, false, {{kNoSuchPid, middle_start, top}, leaf_known}, 1, {});
        walk(kNoSuchPid, false, {{kNoSuchPid, root_start - 1, top}, leaf_known}, 0, {}); /* an older one's child */
        walk(kNoSuchPid, false, {{kNoSuchPid, leaf_start + 1, top}, leaf_known}, 0, {}); /* the leaf's is older */
        walk(kNoSuchPid, false, {{kNoSuchPid, middle_start, 4}, leaf_known}, 0, {kNoSuchPid});
        walk(kNoSuchPid, false, {{kNoSuchPid, middle_start, top}}, 0, {last});
        walk(kNoSuchPid, false, {}, 0, {kNoSuchPid});

        /* Exited once it was open: gone from the second list. */
        const std::uint32_t held = middle.dwProcessId;
        walk(held, false, {{held, middle_start, top}}, 1, {});
        walk(held, false, {}, 0, {last});
        walk(held, true, {{held, middle_start, top}}, 0, {}); /* there, with another parent: no descendant */

        /* Exited after the list of starts, before the first list of processes. */
        in_first = false;
        walk(kNoSuchPid, false, {{kNoSuchPid, middle_start, top}, leaf_known}, 1, {});
        walk(kNoSuchPid, false, {{kNoSuchPid, middle_start, top}}, 0, {last});
        walk(kNoSuchPid, false, {{kNoSuchPid, root_start - 1, top}, leaf_known}, 0, {});

        /* The same, and a new process under `middle` has its PID by then: that one is found too. */
        g_processes = {Entry{top, GetCurrentProcessId(), false, false}, Entry{held, top, false, false},
                       Entry{last, held, false, false}, Entry{kNoSuchPid, last, false, false}};
        g_second = g_processes;
        g_starts = {{held, middle_start, top}, {last, root_start, top}};
        Tree reused;
        CHECK(walk_tree(root.hProcess, reused, two_lists, made_up_starts) == WK_OK);
        CHECK(reused.handles.size() == 2 && reused.unopened.empty());
        CHECK(reused.handles.size() == 2 && GetProcessId(reused.handles[0]) == last && reused.parent[0] == 1);

        /* `leaf` is now the new process with the PID, and `middle`, older than it, what the exited one started. */
        const auto both_found = [&] {
            g_second = g_processes;
            Tree tree;
            CHECK(walk_tree(root.hProcess, tree, two_lists, made_up_starts) == WK_OK);
            CHECK(tree.handles.size() == 2 && tree.unopened.empty());
            CHECK(tree.handles.size() == 2 && GetProcessId(tree.handles[0]) == held && tree.parent[0] == Tree::kExited);
            CHECK(tree.handles.size() == 2 && GetProcessId(tree.handles[1]) == last && tree.parent[1] == Tree::kTarget);
        };
        const Entry above{top, GetCurrentProcessId(), false, false};
        /* The same parent started both. */
        g_processes = {above, Entry{last, top, false, false}, Entry{held, last, false, false}};
        g_starts = {{last, root_start, top}, {held, middle_start, last}};
        both_found();
        /* Another parent, which has exited too, started the first one; the new one is seen before it. */
        g_processes = {above, Entry{last, top, false, false}, Entry{kNoSuchPid, top, false, false},
                       Entry{held, last, false, false}};
        g_starts = {{kNoSuchPid, root_start, top}, {last, root_start, kNoSuchPid}, {held, middle_start, last}};
        both_found();

        /* What the new process with the PID started, or what either did, is found once and not counted as unopened. */
        const auto finds = [&](std::vector<Entry> processes, std::vector<ProcessStart> starts, std::size_t handles) {
            g_processes = std::move(processes);
            g_second = g_processes;
            g_starts = std::move(starts);
            Tree tree;
            CHECK(walk_tree(root.hProcess, tree, two_lists, made_up_starts) == WK_OK);
            CHECK(tree.handles.size() == handles && tree.unopened.empty());
        };
        const Entry again{held, top, false, false};
        const ProcessStart earlier{held, root_start, top};
        finds({above, again}, {earlier}, 1);
        finds({above, again, Entry{last, held, false, false}}, {earlier}, 2);
        finds({above, again, Entry{kNoSuchPid, held, false, false}, Entry{last, kNoSuchPid, false, false}},
              {earlier, {kNoSuchPid, middle_start, held}, leaf_known}, 2);
        /* Looked under the exited one first, where nothing shows whose child `newest` is. */
        finds({above, again, Entry{last, held, false, false}, Entry{newest.dwProcessId, last, false, false}},
              {{held, middle_start, top}, {last, root_start, top}}, 3);
    }
    for (PROCESS_INFORMATION* process : {&root, &middle, &leaf, &newest}) {
        if (process->hProcess != nullptr) {
            end_target(*process);
        }
    }
#endif
}

/*
 * A forced end's look never takes a console host for a child, also when the list has another name for it: the PID was
 * another process's when the list was made. Since Windows 10 a console's host is a child of the program in it.
 */
void test_late_console_host() {
#if defined(_WIN32)
    using namespace wk::core;
    PROCESS_INFORMATION child{};
    if (!start_locked_target(L"D:(A;;GA;;;WD)", child)) {
        return;
    }
    std::uint32_t host = 0;
    for (int tries = 0; host == 0 && tries < 100; ++tries) {
        Sleep(50);
        std::vector<Entry> list;
        CHECK(list_processes(list));
        for (const Entry& entry : list) {
            if (entry.parent_pid == child.dwProcessId && entry.console_host) {
                host = entry.pid;
            }
        }
    }
    CHECK(host != 0);
    g_processes = {Entry{host, child.dwProcessId, false, false}};
    std::vector<void*> found;
    std::vector<std::uint32_t> unopened;
    CHECK(open_new_children({child.hProcess}, {}, child.hProcess, found, 8, unopened, made_up_list) == 0);
    CHECK(found.empty() && unopened.empty());
    wk_close_handles(found.data(), static_cast<std::uint32_t>(found.size()));
    end_target(child);
#endif
}

/* An integrity level that can't be read counts as one that may refuse. explain_test has a higher one. */
void test_may_refuse_messages() {
    CHECK(wk::core::may_refuse_messages(nullptr));
#if defined(_WIN32)
    CHECK(!wk::core::may_refuse_messages(GetCurrentProcess()));
#endif
}

/*
 * wk_send_wait's second look at the cancel, without a wait: once the target is open. No caller can time a cancel to
 * come between the two looks, so this calls the function that has the second one.
 */
void test_cancelled_once_open() {
    using wk::core::send_by_pid;
    const std::atomic<bool> set{true};
#if defined(_WIN32)
    const wk_options opts{sizeof(wk_options), WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE, 0};
    PROCESS_INFORMATION child{};
    if (start_locked_target(L"D:(A;;GA;;;WD)", child)) {
        const std::atomic<bool> unset{false};
        CHECK(send_by_pid(child.dwProcessId, WK_SIGKILL, &opts, &set).status == WK_ERR_CANCELLED);
        CHECK(WaitForSingleObject(child.hProcess, 200) == WAIT_TIMEOUT);
        CHECK(send_by_pid(child.dwProcessId, WK_SIGKILL, &opts, &unset).status == WK_OK);
        end_target(child);
    }
    CHECK(send_by_pid(kNoSuchPid, WK_SIGKILL, &opts, &set).status == WK_ERR_NO_SUCH_PROCESS); /* opened first */
#else
    CHECK(send_by_pid(kNoSuchPid, WK_SIGINT, nullptr, &set).status == WK_ERR_CANCELLED);
#endif
}

/* A process whose start isn't known never counts as started before another, so no real child is left out. */
void test_process_starts() {
    using namespace wk::core;
    const std::vector<ProcessStart> starts{{8, 100}, {12, 0}};
    CHECK(started_before(starts, 8, 101));
    CHECK(!started_before(starts, 8, 100) && !started_before(starts, 8, 99) && !started_before(starts, 8, 0));
    CHECK(!started_before(starts, 12, 101)); /* listed, without a start time */
    CHECK(!started_before(starts, 16, 101) && !started_before({}, 8, 101));

    std::vector<ProcessStart> listed{{8, 100}};
#if defined(_WIN32)
    /* The list, from a field Microsoft doesn't document, agrees with GetProcessTimes on another process too. */
    PROCESS_INFORMATION child{};
    if (!start_locked_target(L"D:", child)) {
        return;
    }
    std::uint64_t started = 0;
    CHECK(process_start_time(child.hProcess, started));
    CHECK(list_process_starts(listed));
    CHECK(started_before(listed, child.dwProcessId, started + 1) &&
          !started_before(listed, child.dwProcessId, started));
    CHECK(std::any_of(listed.begin(), listed.end(), [&child](const ProcessStart& s) {
        return s.pid == child.dwProcessId && s.parent_pid == GetCurrentProcessId();
    }));
    end_target(child);
#else
    CHECK(!list_process_starts(listed) && listed.empty());
#endif
}

/* wk_explain takes the arguments wk_send takes, and fills its struct by the same struct_size rules. */
void test_explain_arguments() {
    wk_explanation e{};
    CHECK(wk_explain(0, WK_SIGINT, nullptr, &e) == WK_ERR_INVALID_ARGUMENT);
    CHECK(e.status == WK_ERR_INVALID_ARGUMENT && e.struct_size == sizeof(wk_explanation));
    CHECK(e.method == 0 && e.kernel32.check == WK_CHECK_NOT_TRIED);
    CHECK(e.ignores_ctrl_c == -1 && e.others_on_console == -1);
    CHECK(wk_explain(1233, WK_SIGINT, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_explain(1236, static_cast<wk_signal>(0), nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    wk_options close_end{};
    close_end.methods = WK_METHOD_DEFAULT;
    close_end.close_end_ms = 1000;
    CHECK(wk_explain(1236, WK_SIGINT, &close_end, nullptr) == WK_ERR_INVALID_ARGUMENT);

    struct Bigger {
        wk_explanation base;
        std::uint32_t future_field;
    } bigger{};
    bigger.base.struct_size = sizeof(Bigger);
    bigger.future_field = 0xABCD;
    CHECK(wk_explain(0, WK_SIGINT, nullptr, &bigger.base) == WK_ERR_INVALID_ARGUMENT);
    CHECK(bigger.base.struct_size == sizeof(wk_explanation) && bigger.future_field == 0xABCD);

    wk_explanation too_small{};
    too_small.struct_size = WK_EXPLANATION_SIZE_4_0 - 4;
    too_small.status = 77;
    CHECK(wk_explain(1236, WK_SIGINT, nullptr, &too_small) == WK_ERR_INVALID_ARGUMENT);
    CHECK(too_small.status == 77); /* untouched */

    /* No process has this PID; off Windows no method runs. */
    wk_explanation missing{};
#if defined(_WIN32)
    CHECK(wk_explain(0x7FFFFFF0u, WK_SIGINT, nullptr, &missing) == WK_ERR_NO_SUCH_PROCESS);
    CHECK(missing.machine == 0 && missing.kernel32.check == WK_CHECK_NOT_TRIED);
#else
    CHECK(wk_explain(0x7FFFFFF0u, WK_SIGINT, nullptr, &missing) == WK_ERR_METHOD_UNAVAILABLE);
    CHECK(missing.reason == WK_REASON_NOT_SUPPORTED);
#endif
}

/* wk_open_process and wk_wait_handles refuse bad arguments on every platform, with nothing written. */
void test_wait_handles_arguments() {
    int not_a_handle = 0;
    void* process = &not_a_handle;
    wk_result r{};
    CHECK(wk_open_process(0, &process, &r) == WK_ERR_INVALID_ARGUMENT && process == nullptr);
    CHECK(r.status == WK_ERR_INVALID_ARGUMENT && r.struct_size == sizeof(wk_result));
    CHECK(wk_open_process(1236, nullptr, &r) == WK_ERR_INVALID_ARGUMENT);
    r.struct_size = 4;
    CHECK(wk_open_process(1236, &process, &r) == WK_ERR_INVALID_ARGUMENT && process == nullptr);

    void* handles[2] = {nullptr, kInvalidHandle};
    std::int32_t exited[2] = {77, 77};
    CHECK(wk_wait_handles(nullptr, 1, 0, nullptr, exited) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_wait_handles(handles, 1, 0, nullptr, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_wait_handles(handles, 1, WK_NO_WAIT, nullptr, exited) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_wait_handles(handles, 2, 0, nullptr, exited) == WK_ERR_INVALID_ARGUMENT);
    CHECK(exited[0] == 77 && exited[1] == 77);
#if defined(_WIN32)
    CHECK(wk_wait_handles(nullptr, 0, 0, nullptr, nullptr) == WK_OK);
    CHECK(wk_wait_handles(handles, 1, 0, nullptr, exited) == WK_OK && exited[0] == -1 && exited[1] == 77);
#else
    CHECK(wk_wait_handles(handles, 1, 0, nullptr, exited) == WK_ERR_SYSTEM && exited[0] == 77);
    wk_result none{};
    CHECK(wk_open_process(1236, &process, &none) == WK_ERR_METHOD_UNAVAILABLE && process == nullptr &&
          none.reason == WK_REASON_NOT_SUPPORTED);
#endif
}

/* wk_open_process and wk_wait_handles on two copies of this test that it starts: one exits during the wait. */
void test_wait_handles() {
#if defined(_WIN32)
    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    PROCESS_INFORMATION a{};
    PROCESS_INFORMATION b{};
    const bool started = start_copy(self, L"", a) && start_copy(self, L"", b);
    CHECK(started);
    if (!started) {
        if (a.hProcess != nullptr) {
            TerminateProcess(a.hProcess, 1);
        }
        return;
    }
    wk_result r{};
    void* handles[3] = {};
    CHECK(wk_open_process(a.dwProcessId, &handles[0], &r) == WK_OK && r.status == WK_OK && handles[0] != nullptr);
    CHECK(wk_open_process(b.dwProcessId, &handles[2], nullptr) == WK_OK);
    CHECK(GetProcessId(handles[0]) == a.dwProcessId);
    std::int32_t exited[3] = {77, 77, 77};
    CHECK(wk_wait_handles(handles, 3, 0, nullptr, exited) == WK_OK);
    CHECK(exited[0] == 0 && exited[1] == -1 && exited[2] == 0);

    /* The second exits during a wait for it, however late: the wait ends. */
    std::thread ends([&b] {
        Sleep(200);
        TerminateProcess(b.hProcess, 0);
    });
    ULONGLONG began = GetTickCount64();
    CHECK(wk_wait_handles(&handles[2], 1, 60000, nullptr, &exited[2]) == WK_OK && exited[2] == 1);
    CHECK(GetTickCount64() - began < 30000);
    ends.join();

    /* With the first, which runs until the time is up: both are told. */
    began = GetTickCount64();
    exited[2] = 77;
    CHECK(wk_wait_handles(handles, 3, 500, nullptr, exited) == WK_OK);
    CHECK(GetTickCount64() - began >= 400);
    CHECK(exited[0] == 0 && exited[1] == -1 && exited[2] == 1);

    /* A cancel ends the wait at once, and the answers are still there; also one set before the call. */
    wk_cancel* cancel = wk_cancel_create();
    std::thread cancels([cancel] {
        Sleep(200);
        wk_cancel_set(cancel);
    });
    began = GetTickCount64();
    exited[2] = 77;
    CHECK(wk_wait_handles(handles, 3, 60000, cancel, exited) == WK_ERR_CANCELLED && exited[0] == 0 && exited[2] == 1);
    CHECK(GetTickCount64() - began < 30000);
    cancels.join();
    CHECK(wk_wait_handles(&handles[2], 1, 60000, cancel, exited) == WK_OK && exited[0] == 1); /* the exit wins */
    wk_cancel_free(cancel);

    /* A handle that can't be waited on, or can't be asked for its PID, is refused, with nothing written. */
    exited[0] = 77;
    for (const DWORD access : {DWORD{PROCESS_QUERY_LIMITED_INFORMATION}, DWORD{SYNCHRONIZE}}) {
        void* lacking = OpenProcess(access, FALSE, a.dwProcessId);
        CHECK(lacking != nullptr && wk_wait_handles(&lacking, 1, 0, nullptr, exited) == WK_ERR_INVALID_ARGUMENT);
        wk_close_handles(&lacking, 1);
    }
    CHECK(exited[0] == 77);

    /* Exited, and its PID still held by this test: gone, as for wk_process_exists. */
    void* gone = nullptr;
    CHECK(wk_open_process(b.dwProcessId, &gone, &r) == WK_ERR_NO_SUCH_PROCESS && gone == nullptr);
    TerminateProcess(a.hProcess, 0);
    CHECK(wk_wait_handles(handles, 3, 10000, nullptr, exited) == WK_OK && exited[0] == 1 && exited[2] == 1);
    wk_close_handles(handles, 3);
    for (const PROCESS_INFORMATION& p : {a, b}) {
        CloseHandle(p.hThread);
        CloseHandle(p.hProcess);
    }
#endif
}

/* wk_escalate refuses bad arguments on every platform, with nothing sent; a cancel set before the call ends it. */
void test_escalate_arguments() {
    int not_a_handle = 0;
    void* const some[2] = {&not_a_handle, nullptr};
    const wk_step fine[2] = {{WK_SIGINT, 10}, {WK_SIGKILL, 10}};
    const wk_step kill_first[2] = {{WK_SIGKILL, 10}, {WK_SIGINT, 10}};
    const wk_step no_wait[1] = {{WK_SIGINT, WK_NO_WAIT}};
    const wk_step no_signal[1] = {{static_cast<wk_signal>(0), 10}};
    const wk_step no_flag[1] = {{WK_SIGSHUTDOWN, 10}};
    std::vector<wk_step> many(WK_MAX_STEPS + 1, wk_step{WK_SIGINT, 10});
    const wk_options kills{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
    const wk_options no_terminate{sizeof(wk_options), WK_METHOD_KERNEL32_LOOKUP, WK_FLAG_ALLOW_TERMINATE, 0};
    const wk_options close_end{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 1000};
    wk_process_result sentinel{};
    wk_process_result* entries = nullptr;
    wk_tree_result t{};
    wk_cancel* cancel = nullptr;
    const auto call = [&](void* const* handles, std::uint32_t count, const wk_step* steps, std::uint32_t step_count,
                          const wk_options* opts, std::uint32_t kind = WK_FOR_SEND, std::uint32_t tree_flags = 0) {
        entries = &sentinel; /* set to NULL by every call */
        t = {};
        t.struct_size = sizeof(t);
        const wk_status status =
            wk_escalate(handles, count, steps, step_count, opts, kind, tree_flags, cancel, &entries, &t);
        CHECK(status == t.status && entries == nullptr && t.count == 0 && t.ok == 0);
        return status;
    };
    CHECK(call(nullptr, 1, fine, 2, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 0, fine, 2, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 2, fine, 2, &kills) == WK_ERR_INVALID_ARGUMENT); /* a NULL handle */
    CHECK(call(some, 1, nullptr, 1, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, fine, 0, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, many.data(), WK_MAX_STEPS + 1, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, kill_first, 2, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, no_wait, 1, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, no_signal, 1, &kills) == WK_ERR_INVALID_ARGUMENT);
    /* SIGKILL without its flag or method: before the first signal, not once it is its turn. */
    CHECK(call(some, 1, fine, 2, nullptr) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, fine, 2, &no_terminate) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, fine, 2, &close_end) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, fine, 2, &kills, 77) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, fine, 2, &kills, WK_FOR_SEND, WK_TREE_DESCENDANTS_ONLY) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(some, 1, fine, 2, &kills, WK_FOR_TREE, 0x80000000u) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_escalate(some, 1, fine, 2, &kills, WK_FOR_SEND, 0, nullptr, nullptr, &t) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_escalate(some, 1, fine, 2, &kills, WK_FOR_SEND, 0, nullptr, &entries, nullptr) == WK_ERR_INVALID_ARGUMENT);
#if defined(_WIN32)
    static_cast<void>(no_flag);
    void* own = OpenProcess(PROCESS_ALL_ACCESS, FALSE, GetCurrentProcessId());
    CHECK(call(&own, 1, no_wait, 1, &kills) == WK_ERR_INVALID_ARGUMENT);
    CHECK(call(&own, 1, fine, 1, nullptr) == WK_ERR_INVALID_ARGUMENT); /* the calling process, with fine arguments */
    wk_close_handles(&own, 1);
#else
    CHECK(call(some, 1, fine, 2, &kills) == WK_ERR_SYSTEM);
    CHECK(call(some, 1, no_flag, 1, nullptr) == WK_ERR_SYSTEM); /* its own failure is in the step's result */
    CHECK(call(some, 1, many.data(), WK_MAX_STEPS, &kills) == WK_ERR_SYSTEM);
    cancel = wk_cancel_create();
    wk_cancel_set(cancel);
    CHECK(call(some, 1, fine, 2, &kills) == WK_ERR_CANCELLED);
    wk_cancel_free(cancel);
#endif
}

/*
 * wk_escalate on copies of this test that it starts, each on a hidden console of its own. SIGTERM can't be sent with
 * these methods, so its step fails and the next one runs at once; a Ctrl+Break ends a copy, which has no handler.
 */
void test_escalate() {
#if defined(_WIN32)
    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    const wk_options opts{sizeof(wk_options), WK_METHOD_KERNEL32_LOOKUP | WK_METHOD_TERMINATE, WK_FLAG_ALLOW_TERMINATE,
                          0};
    const auto run = [&](const std::vector<wk_step>& steps, void* const* handles, std::uint32_t count,
                         wk_cancel* cancel, wk_tree_result& t) {
        wk_process_result* entries = nullptr;
        t = {};
        t.struct_size = sizeof(t);
        t.entry_size = sizeof(wk_process_result);
        static_cast<void>(wk_escalate(handles, count, steps.data(), static_cast<std::uint32_t>(steps.size()), &opts,
                                      WK_FOR_SEND, 0, cancel, &entries, &t));
        const std::vector<wk_process_result> rows(entries, entries + (entries != nullptr ? t.count * steps.size() : 0));
        wk_free_results(entries);
        return rows;
    };
    PROCESS_INFORMATION kids[3]{};
    void* handles[4] = {};
    const std::wstring name = L"wk-escalate-ready-" + std::to_wstring(GetCurrentProcessId());
    const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, name.c_str());
    bool started = ready != nullptr;
    for (std::size_t i = 0; i < std::size(kids); ++i) {
        started = started && start_copy(self, name, kids[i]) && WaitForSingleObject(ready, 30000) == WAIT_OBJECT_0;
        handles[i] = kids[i].hProcess;
    }
    CHECK(started);
    if (started) {
        wk_tree_result t{};
        /* Two processes, one of them twice. The first step fails, the second ends both, the third is not run. */
        handles[3] = kids[0].hProcess;
        void* const pair[3] = {handles[0], handles[1], handles[3]};
        const ULONGLONG began = GetTickCount64();
        auto rows = run({{WK_SIGTERM, 60000}, {WK_SIGBREAK, 20000}, {WK_SIGKILL, 5000}}, pair, 3, nullptr, t);
        CHECK(GetTickCount64() - began < 50000); /* a step that reached no process doesn't wait */
        CHECK(t.status == WK_OK && t.ok == 1 && t.count == 2 && rows.size() == 6);
        for (std::size_t i = 0; rows.size() == 6 && i < 2; ++i) {
            const wk_process_result* row = &rows[i * 3];
            CHECK(row[0].struct_size == sizeof(wk_process_result) && row[0].pid == kids[i].dwProcessId);
            CHECK(!wk_succeeded(row[0].status) && row[0].exited == 0 && row[0].forced == 0);
            CHECK(row[1].status == WK_OK && row[1].exited == 1 && row[1].forced == 0);
            CHECK(row[2].struct_size == 0 && row[2].pid == 0);
            CHECK(WaitForSingleObject(kids[i].hProcess, 0) == WAIT_OBJECT_0);
        }

        /* Exited before the first step: that is its outcome, and it counts as done. */
        rows = run({{WK_SIGBREAK, 1000}}, handles, 1, nullptr, t);
        CHECK(t.status == WK_OK && t.ok == 1 && rows.size() == 1 && rows[0].status == WK_ERR_NO_SUCH_PROCESS &&
              rows[0].exited == -1);

        /* A cancel set before: nothing is sent. Then the last step ends the third one. */
        wk_cancel* cancel = wk_cancel_create();
        wk_cancel_set(cancel);
        rows = run({{WK_SIGKILL, 5000}}, &handles[2], 1, cancel, t);
        CHECK(t.status == WK_ERR_CANCELLED && rows.empty());
        CHECK(WaitForSingleObject(kids[2].hProcess, 200) == WAIT_TIMEOUT);
        wk_cancel_free(cancel);
        rows = run({{WK_SIGTERM, 60000}, {WK_SIGKILL, 10000}}, &handles[2], 1, nullptr, t);
        CHECK(t.ok == 1 && rows.size() == 2 && rows[1].status == WK_OK && rows[1].exited == 1 && rows[1].forced == 1);
    }
    for (const PROCESS_INFORMATION& p : kids) {
        if (p.hProcess != nullptr) {
            TerminateProcess(p.hProcess, 1);
            CloseHandle(p.hThread);
            CloseHandle(p.hProcess);
        }
    }
    if (ready != nullptr) {
        CloseHandle(ready);
    }
#endif
}

/* wk_get_process_details refuses bad arguments on every platform, with nothing written; off Windows it knows nothing.
 */
void test_process_details_arguments() {
    int not_a_handle = 0;
    void* const some = &not_a_handle;
    wchar_t path[4] = L"abc";
    wk_process_details d{};
    d.machine = 77;
    CHECK(wk_get_process_details(some, nullptr, path, 4) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_get_process_details(nullptr, &d, path, 4) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_get_process_details(kInvalidHandle, &d, path, 4) == WK_ERR_INVALID_ARGUMENT);
    CHECK(wk_get_process_details(some, &d, nullptr, 4) == WK_ERR_INVALID_ARGUMENT);
    for (const std::uint32_t size : {WK_PROCESS_DETAILS_SIZE_4_0 - 4, WK_PROCESS_DETAILS_SIZE_4_0 + 2}) {
        d.struct_size = size;
        CHECK(wk_get_process_details(some, &d, path, 4) == WK_ERR_INVALID_ARGUMENT);
    }
    CHECK(d.machine == 77 && path[0] == L'a');
#if !defined(_WIN32)
    struct Bigger {
        wk_process_details base;
        std::uint64_t future_field;
    } bigger{};
    bigger.base.struct_size = sizeof(Bigger);
    bigger.future_field = 0xABCD;
    CHECK(wk_get_process_details(some, &bigger.base, path, 4) == WK_ERR_SYSTEM && path[0] == L'\0');
    CHECK(bigger.base.struct_size == sizeof(wk_process_details) && bigger.future_field == 0xABCD);
    CHECK(bigger.base.machine == 0 && bigger.base.subsystem == 0 && bigger.base.elevated == -1);
    CHECK(bigger.base.session == WK_SESSION_UNKNOWN && bigger.base.parent_pid == 0 && bigger.base.started == 0);
    CHECK(bigger.base.exited == -1 && bigger.base.path_size == 0);
#endif
}

/* wk_get_process_details on a copy of this test that it starts: running, a buffer too small, then exited. */
void test_process_details() {
#if defined(_WIN32)
    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    PROCESS_INFORMATION child{};
    const bool started = start_copy(self, L"", child);
    CHECK(started);
    if (!started) {
        return;
    }
    FILETIME created{};
    FILETIME unused{};
    CHECK(GetProcessTimes(child.hProcess, &created, &unused, &unused, &unused) != FALSE);
    const std::uint64_t start = (std::uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
    DWORD session = 0;
    CHECK(ProcessIdToSessionId(GetCurrentProcessId(), &session) != FALSE);
    wchar_t file[MAX_PATH]; /* the path as Windows tells it of this process, which runs the same program */
    DWORD length = MAX_PATH;
    CHECK(QueryFullProcessImageNameW(GetCurrentProcess(), 0, file, &length) != FALSE);

    std::wstring path(32768, L'x');
    wk_process_details d{}; /* struct_size 0: the 4.0 layout */
    CHECK(wk_get_process_details(child.hProcess, &d, path.data(), 32768) == WK_OK);
    CHECK(d.struct_size == WK_PROCESS_DETAILS_SIZE_4_0);
    CHECK(d.machine == wk::core::self_machine() && d.subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI);
    CHECK(d.elevated == (wk::core::process_elevated(GetCurrentProcess()).value_or(false) ? 1 : 0));
    CHECK(d.session == session && d.parent_pid == GetCurrentProcessId() && d.started == start && d.exited == 0);
    CHECK(d.path_size == length + 1 && std::wcscmp(path.c_str(), file) == 0);

    /* The exact size fits; one less doesn't, and the rest is told all the same; 0 only asks for the size. */
    CHECK(wk_get_process_details(child.hProcess, &d, path.data(), length + 1) == WK_OK && path.c_str()[0] != L'\0');
    path.assign(path.size(), L'x');
    wk_process_details partial{};
    CHECK(wk_get_process_details(child.hProcess, &partial, path.data(), length) == WK_ERR_BUFFER_TOO_SMALL);
    CHECK(path[0] == L'\0' && path[1] == L'x' && partial.path_size == length + 1 && partial.started == start);
    CHECK(wk_get_process_details(child.hProcess, &partial, nullptr, 0) == WK_OK && partial.path_size == length + 1);

    /* Without SYNCHRONIZE, whether it has exited isn't known; without query access, the handle is refused. */
    const HANDLE query = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, child.dwProcessId);
    CHECK(query != nullptr && wk_get_process_details(query, &partial, nullptr, 0) == WK_OK && partial.exited == -1 &&
          partial.started == start);
    CloseHandle(query);
    const HANDLE wait_only = OpenProcess(SYNCHRONIZE, FALSE, child.dwProcessId);
    CHECK(wait_only != nullptr && wk_get_process_details(wait_only, &partial, nullptr, 0) == WK_ERR_INVALID_ARGUMENT);
    CloseHandle(wait_only);

    CHECK(TerminateProcess(child.hProcess, 0) != FALSE);
    CHECK(WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0);
    wk_process_details gone{};
    CHECK(wk_get_process_details(child.hProcess, &gone, path.data(), 32768) == WK_OK);
    CHECK(gone.exited == 1 && gone.started == start && gone.parent_pid == GetCurrentProcessId());
    CHECK((gone.path_size == 0) == (path[0] == L'\0')); /* Windows may no longer tell it */
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
#endif
}

/* An explanation runs the methods' checks, never the methods, and decides as a send whose attempts end that way. */
void test_explain_only_checks() {
    using namespace wk::core;
    const auto denied = [](const Request&) {
        return Outcome{Attempt::Failed, 5};
    };
    const auto unsure = [](const Request&) {
        Outcome outcome{Attempt::Delivered, 0};
        outcome.unsure = true;
        return outcome;
    };
    const auto flag_required = [](const Request&) {
        return Outcome{Attempt::NotAttempted, 0, WK_REASON_FLAG_REQUIRED};
    };
    const auto requested = [](const Request&) {
        return Outcome{Attempt::Requested, 0};
    };
    const Strategy would_send[] = {
        {WK_METHOD_KERNEL32_LOOKUP, "denied", counting_later, denied},
        {WK_METHOD_HELPER_ATTACH, "unsure", counting_later, unsure},
        {WK_METHOD_WINDOW_CLOSE, "requested", counting_later, requested},
        {WK_METHOD_TERMINATE, "not enabled", counting_later, requested},
    };
    g_later_calls = 0;
    wk_explanation e{};
    dispatch_explain_with(Request{1236, WK_SIGINT, 0}, kDefaultMethods, would_send, 4, e);
    CHECK(e.status == WK_OK && e.method == WK_METHOD_HELPER_ATTACH && e.win32_error == 0);
    CHECK(e.kernel32.check == WK_CHECK_REFUSED && e.kernel32.win32_error == 5);
    CHECK(e.helper.check == WK_CHECK_UNSURE);
    CHECK(e.window.check == WK_CHECK_PASSED); /* checked too, though the helper goes first */
    CHECK(e.terminate.check == WK_CHECK_NOT_TRIED);

    const Strategy would_fail[] = {
        {WK_METHOD_KERNEL32_LOOKUP, "denied", counting_later, denied},
        {WK_METHOD_WINDOW_CLOSE, "flag", counting_later, flag_required},
    };
    wk_explanation failing{};
    dispatch_explain_with(Request{1236, WK_SIGTERM, 0}, kDefaultMethods, would_fail, 2, failing);
    CHECK(failing.status == WK_ERR_PERMISSION && failing.method == 0 && failing.win32_error == 5);
    CHECK(failing.window.check == WK_CHECK_REFUSED && failing.window.reason == WK_REASON_FLAG_REQUIRED);
    wk_explanation flag{};
    dispatch_explain_with(Request{1236, WK_SIGTERM, 0}, WK_METHOD_WINDOW_CLOSE, would_fail, 2, flag);
    CHECK(flag.status == WK_ERR_METHOD_UNAVAILABLE && flag.reason == WK_REASON_FLAG_REQUIRED);
    CHECK(flag.kernel32.check == WK_CHECK_NOT_TRIED);
    CHECK(g_later_calls == 0);
}

/* The handle the fake query calls critical, the one it can't tell of, and whether it was asked at all. */
const void* g_critical = nullptr;
std::uint32_t g_critical_pid = 0;
std::uint32_t g_query_error = 0;
int g_queries = 0;

bool fake_critical(void* process, bool& critical, std::uint32_t& error) {
    ++g_queries;
    error = g_query_error;
    critical = process == g_critical || (g_critical_pid != 0 && wk::core::target_pid(process) == g_critical_pid);
    return g_query_error == 0;
}

/* The query replaced while it lives: no test signals, or even looks for, a process that is really critical. */
struct FakeCritical {
    FakeCritical() { wk::core::g_query_critical = fake_critical; }
    ~FakeCritical() {
        wk::core::g_query_critical = real;
        g_critical = nullptr;
        g_critical_pid = 0;
        g_query_error = 0;
    }
    FakeCritical(const FakeCritical&) = delete;
    FakeCritical& operator=(const FakeCritical&) = delete;
    decltype(wk::core::g_query_critical) real = wk::core::g_query_critical;
};

/* A critical process gets no signal at all: no method is run or checked. WK_FLAG_ALLOW_CRITICAL, and nothing is asked.
 */
void test_critical_is_refused() {
    using namespace wk::core;
    const auto sends = [](const Request&) {
        return Outcome{Attempt::Delivered, 0};
    };
    const Strategy table[] = {{WK_METHOD_KERNEL32_LOOKUP, "counts", counting_later, sends}};
#if defined(_WIN32)
    void* target = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, GetCurrentProcessId());
    bool critical = true;
    std::uint32_t query_error = 0;
    CHECK(g_query_critical(target, critical, query_error) && !critical); /* the real one, on this process */
#else
    int not_a_handle = 0;
    void* target = &not_a_handle;
#endif
    const FakeCritical fake;
    for (const wk_signal sig : {WK_SIGINT, WK_SIGBREAK, WK_SIGCLOSE, WK_SIGSHUTDOWN, WK_SIGTERM, WK_SIGKILL}) {
        for (const std::uint32_t error : {0u, 5u}) { /* critical, and not known */
            g_critical = error == 0 ? target : nullptr;
            g_query_error = error;
            Request request{1236, sig, WK_FLAG_ALLOW_TERMINATE};
            request.process = target;
            g_later_calls = 0;
            const wk_result refused = dispatch_send_with(request, WK_METHOD_KERNEL32_LOOKUP, table, 1);
            CHECK(refused.status == WK_ERR_PROTECTED_MATCH && refused.method_used == 0 &&
                  refused.win32_error == error && refused.reason == WK_REASON_NONE);
            wk_explanation e{};
            dispatch_explain_with(request, WK_METHOD_KERNEL32_LOOKUP, table, 1, e);
            CHECK(e.status == WK_ERR_PROTECTED_MATCH && e.method == 0 && e.win32_error == error &&
                  e.kernel32.check == WK_CHECK_NOT_TRIED);
            CHECK(g_later_calls == 0);

            g_queries = 0;
            request.flags |= WK_FLAG_ALLOW_CRITICAL;
            static_cast<void>(dispatch_send_with(request, WK_METHOD_KERNEL32_LOOKUP, table, 1));
            wk_explanation allowed{};
            dispatch_explain_with(request, WK_METHOD_KERNEL32_LOOKUP, table, 1, allowed);
            CHECK(g_later_calls == 1 && allowed.status == WK_OK && g_queries == 0);
        }
    }
    g_critical = nullptr;
    g_query_error = 0;
    Request other{1236, WK_SIGINT, 0};
    other.process = target;
    g_later_calls = 0;
    static_cast<void>(dispatch_send_with(other, WK_METHOD_KERNEL32_LOOKUP, table, 1));
    CHECK(g_later_calls == 1); /* any other process gets its signal */
#if defined(_WIN32)
    CloseHandle(target);
#endif
}

/*
 * Every call that sends, on two copies of this test, one of them critical as far as the library can tell: neither gets
 * anything from a call for both, and the flag lets it through. Only the copies are signaled.
 */
void test_critical_in_every_call() {
#if defined(_WIN32)
    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp) != 0);
    const std::wstring tag = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const std::wstring name = L"wkc" + tag + L".exe";
    const std::wstring copy = std::wstring(temp) + name;
    PROCESS_INFORMATION plain{};
    PROCESS_INFORMATION critical{};
    const bool ready =
        CopyFileW(self, copy.c_str(), TRUE) && start_copy(copy, L"", plain) && start_copy(copy, L"", critical);
    CHECK(ready);
    if (ready) {
        const FakeCritical fake;
        g_critical_pid = critical.dwProcessId;
        const wk_options kill{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_ALLOW_TERMINATE, 0};
        const wk_options allowed{sizeof(wk_options), WK_METHOD_DEFAULT,
                                 WK_FLAG_ALLOW_TERMINATE | WK_FLAG_ALLOW_CRITICAL, 0};
        const wk_wait_options wait{sizeof(wk_wait_options), 5000, WK_NO_FORCE, 0};
        const auto both_running = [&] {
            return WaitForSingleObject(plain.hProcess, 0) == WAIT_TIMEOUT &&
                   WaitForSingleObject(critical.hProcess, 0) == WAIT_TIMEOUT;
        };
        CHECK(send_pid(critical.dwProcessId, WK_SIGKILL, &kill).status == WK_ERR_PROTECTED_MATCH);
        CHECK(send_handle(critical.hProcess, WK_SIGINT, nullptr).status == WK_ERR_PROTECTED_MATCH);
        CHECK(wk_send_wait(critical.dwProcessId, WK_SIGKILL, &kill, &wait, nullptr, nullptr) == WK_ERR_PROTECTED_MATCH);
        CHECK(wk_explain(critical.dwProcessId, WK_SIGKILL, &kill, nullptr) == WK_ERR_PROTECTED_MATCH);

        wk_process_result* entries = nullptr;
        wk_tree_result t{};
        t.struct_size = sizeof(t);
        t.entry_size = sizeof(wk_process_result);
        CHECK(wk_send_tree_handle(critical.hProcess, WK_SIGKILL, &kill, nullptr, nullptr, &entries, &t) ==
                  WK_ERR_PROTECTED_MATCH &&
              entries == nullptr && t.count == 0 && t.ok == 0);
        void* const pair[] = {plain.hProcess, critical.hProcess};
        const wk_step step{WK_SIGKILL, 5000};
        CHECK(wk_escalate(pair, 2, &step, 1, &kill, WK_FOR_SEND, 0, nullptr, &entries, &t) == WK_ERR_PROTECTED_MATCH &&
              entries == nullptr && t.count == 0);

        wk_match m{};
        m.name = name.c_str();
        std::vector<std::uint32_t> pids;
        CHECK(match_pids(m, pids) == WK_ERR_PROTECTED_MATCH);
        m.flags = WK_MATCH_ALLOW_CRITICAL;
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 2);
        m.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALL;
        CHECK(wk_send_matching(&m, WK_SIGKILL, &kill, nullptr, nullptr, &entries, &t) == WK_ERR_PROTECTED_MATCH &&
              entries == nullptr && t.count == 0);
        CHECK(t.win32_error == 0);
        g_query_error = 5; /* it can't be told of any: the result says why */
        CHECK(wk_send_matching(&m, WK_SIGKILL, &kill, nullptr, nullptr, &entries, &t) == WK_ERR_PROTECTED_MATCH &&
              entries == nullptr && t.win32_error == 5);
        g_query_error = 0;
        m.flags |= WK_MATCH_ALLOW_CRITICAL; /* without the send's flag it changes nothing: none is signaled */
        CHECK(wk_send_matching(&m, WK_SIGKILL, &kill, nullptr, nullptr, &entries, &t) == WK_ERR_PROTECTED_MATCH &&
              entries == nullptr && t.count == 0);
        m.flags &= ~WK_MATCH_ALLOW_CRITICAL;
        const std::uint32_t given[] = {plain.dwProcessId, critical.dwProcessId};
        CHECK(wk_check_not_protected(given, 2, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_ERR_PROTECTED_MATCH);
        CHECK(wk_check_not_protected(given, 1, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == WK_OK);
        CHECK(wk_check_not_protected(given, 2, WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALLOW_CRITICAL) == WK_OK);
        CHECK(both_running());

        /* The send's flag alone is enough for a search. */
        CHECK(wk_send_matching(&m, WK_SIGKILL, &allowed, &wait, nullptr, &entries, &t) == WK_OK && t.count == 2 &&
              t.ok == 1);
        wk_free_results(entries);
        CHECK(WaitForSingleObject(critical.hProcess, 0) == WAIT_OBJECT_0);
        g_query_error = 5; /* one that has exited isn't refused, and leaves no error behind */
        std::uint32_t error = 77;
        CHECK(!wk::core::refused_as_critical(critical.hProcess, error) && error == 0);
    }
    for (PROCESS_INFORMATION* child : {&plain, &critical}) {
        if (child->hProcess != nullptr) {
            TerminateProcess(child->hProcess, 0);
            WaitForSingleObject(child->hProcess, 5000);
            CloseHandle(child->hThread);
            CloseHandle(child->hProcess);
        }
    }
    (void)DeleteFileW(copy.c_str());
#endif
}

/* stderr in a file while it lives; text() is what was written, with stderr back in place. */
class StderrToFile {
public:
    StderrToFile() {
        std::fflush(stderr);
#if defined(_WIN32)
        saved_ = _dup(_fileno(stderr));
#else
        saved_ = dup(fileno(stderr));
#endif
        std::FILE* file = open("w");
        redirected_ = file != nullptr && saved_ >= 0 && replace(file);
        if (file != nullptr) {
            std::fclose(file);
        }
    }
    ~StderrToFile() { restore(); }
    StderrToFile(const StderrToFile&) = delete;
    StderrToFile& operator=(const StderrToFile&) = delete;

    std::string text() {
        CHECK(redirected_); /* a failure that is itself written to the file still counts */
        restore();
        std::string out;
        if (std::FILE* file = open("r")) {
            char buffer[4096];
            std::size_t n = 0;
            do {
                n = std::fread(buffer, 1, sizeof(buffer), file);
                out.append(buffer, n);
            } while (n == sizeof(buffer));
            std::fclose(file);
        }
#if defined(_WIN32)
        (void)_wremove(path().c_str());
#else
        (void)std::remove(kPath);
#endif
        return out;
    }

private:
#if defined(_WIN32)
    /* In the user's temp folder, not the current one: a scheduled task starts in System32, which only an administrator
       may write to. The PID keeps the x86 and x64 runs apart. */
    static std::wstring path() {
        wchar_t temp[MAX_PATH + 1] = {0};
        const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
        return std::wstring(length > 0 && length <= MAX_PATH ? temp : L"") + L"wk_unit_tests_stderr_" +
               std::to_wstring(GetCurrentProcessId()) + L".txt";
    }
#else
    static constexpr const char* kPath = "wk_unit_tests_stderr.txt";
#endif

    static std::FILE* open(const char* mode) {
#if defined(_WIN32)
        std::FILE* file = nullptr; /* MSVC warns about fopen */
        return _wfopen_s(&file, path().c_str(), mode[0] == 'w' ? L"w" : L"r") == 0 ? file : nullptr;
#else
        return std::fopen(kPath, mode);
#endif
    }

    static bool replace(std::FILE* file) {
#if defined(_WIN32)
        return _dup2(_fileno(file), _fileno(stderr)) == 0;
#else
        return dup2(fileno(file), fileno(stderr)) >= 0;
#endif
    }

    void restore() {
        if (saved_ < 0) {
            return;
        }
        std::fflush(stderr);
#if defined(_WIN32)
        (void)_dup2(saved_, _fileno(stderr));
        (void)_close(saved_);
#else
        (void)dup2(saved_, fileno(stderr));
        (void)close(saved_);
#endif
        saved_ = -1;
    }

    int saved_ = -1;
    bool redirected_ = false;
};

struct TracedLine {
    wk_trace_event event;
    std::string text;
};

void WK_CALL keep_line(const wk_trace_event* event, void* context) {
    static_cast<std::vector<TracedLine>*>(context)->push_back({*event, event->text});
}

/* A send whose methods have each kind of outcome; the chain ends at `last`'s. */
void traced_send(std::uint32_t flags, wk_signal sig, wk::core::StrategyFn last) {
    using namespace wk::core;
    const Strategy table[] = {
        {WK_METHOD_KERNEL32_LOOKUP, "not-here",
         [](const Request&) {
             return Outcome{Attempt::NotAttempted, 0, WK_REASON_NOT_SUPPORTED};
         }},
        {WK_METHOD_HELPER_ATTACH, "denied",
         [](const Request&) {
             return Outcome{Attempt::Failed, 5};
         }},
        {WK_METHOD_WINDOW_CLOSE, "last", last},
    };
    dispatch_send_with(Request{1236, sig, flags}, kDefaultMethods, table, 3);
}

void traced_sends(std::uint32_t flags) {
    using namespace wk::core;
    traced_send(flags, WK_SIGINT, [](const Request&) {
        Outcome sent{Attempt::Delivered, 0};
        sent.notes = WK_NOTE_OTHERS_MAY_HAVE_RECEIVED;
        return sent;
    });
    traced_send(flags, WK_SIGTERM, [](const Request&) {
        return Outcome{Attempt::Requested, 0};
    });
    traced_send(flags, WK_SIGBREAK, [](const Request&) {
        return Outcome{Attempt::Unknown, 1460};
    });
}

/* The lines go to stderr as they always did, or, word for word, to wk_set_trace's callback and not to stderr. */
void test_trace() {
    const std::string not_here = "[windows-kill] method=not-here attempt=1 win32_error=0 notes=0x0\n";
    const std::string denied = "[windows-kill] method=denied attempt=2 win32_error=5 notes=0x0\n";
    const std::string expected = not_here + denied + "[windows-kill] method=last attempt=0 win32_error=0 notes=0x1\n" +
                                 not_here + denied + "[windows-kill] method=last attempt=3 win32_error=0 notes=0x0\n" +
                                 not_here + denied +
                                 "[windows-kill] method=last attempt=4 win32_error=1460 notes=0x0\n";
    {
        StderrToFile to_file;
        traced_sends(WK_FLAG_DEBUG_TRACE);
        CHECK(to_file.text() == expected);
    }

    std::vector<TracedLine> lines;
    {
        StderrToFile to_file;
        wk_set_trace(keep_line, &lines);
        traced_sends(0); /* not asked for: no line anywhere */
        const bool none = lines.empty();
        traced_sends(WK_FLAG_DEBUG_TRACE);
        CHECK(to_file.text().empty());
        CHECK(none);
    }
    std::string got;
    for (const TracedLine& line : lines) {
        got += line.text + "\n";
        CHECK(line.event.struct_size == sizeof(wk_trace_event) && line.event.pid == 1236);
    }
    CHECK(got == expected);
    CHECK(lines.size() == 9);
    if (lines.size() == 9) {
        const auto is = [&lines](std::size_t i, wk_signal sig, std::uint32_t method, wk_trace_outcome outcome,
                                 std::uint32_t error, std::uint32_t notes) {
            const wk_trace_event& e = lines[i].event;
            return e.signal == sig && e.method == method && e.outcome == outcome && e.win32_error == error &&
                   e.notes == notes;
        };
        CHECK(is(0, WK_SIGINT, WK_METHOD_KERNEL32_LOOKUP, WK_TRACE_NOT_ATTEMPTED, 0, 0));
        CHECK(is(1, WK_SIGINT, WK_METHOD_HELPER_ATTACH, WK_TRACE_FAILED, 5, 0));
        CHECK(is(2, WK_SIGINT, WK_METHOD_WINDOW_CLOSE, WK_TRACE_DELIVERED, 0, WK_NOTE_OTHERS_MAY_HAVE_RECEIVED));
        CHECK(is(5, WK_SIGTERM, WK_METHOD_WINDOW_CLOSE, WK_TRACE_REQUESTED, 0, 0));
        CHECK(is(8, WK_SIGBREAK, WK_METHOD_WINDOW_CLOSE, WK_TRACE_UNKNOWN, 1460, 0));
    }

    {
        StderrToFile to_file;
        wk_set_trace(nullptr, &lines); /* back to stderr */
        traced_sends(WK_FLAG_DEBUG_TRACE);
        CHECK(to_file.text() == expected);
        CHECK(lines.size() == 9);
    }
}

wk::core::Outcome counting_nothing(const wk::core::Request&) {
    return {wk::core::Attempt::Delivered, 0};
}

/* Two callbacks, each with a context of its own: neither may ever get the other's. */
struct TraceContext {
    int owner = 0;
    std::atomic<int> lines{0};
    std::atomic<int> wrong{0};
};
template <int Owner> void WK_CALL count_line(const wk_trace_event*, void* context) {
    auto* own = static_cast<TraceContext*>(context);
    ++own->lines;
    own->wrong += own->owner == Owner ? 0 : 1;
}

/* Sends on several threads while another changes the callback: each line comes out once, with a matching context. */
void test_trace_threads() {
    TraceContext one;
    one.owner = 1;
    TraceContext two;
    two.owner = 2;
    constexpr int kThreads = 4;
    constexpr int kSends = 2000;
    std::string text;
    {
        StderrToFile to_file;
        std::atomic<int> sending{kThreads};
        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&sending] {
                for (int i = 0; i < kSends; ++i) {
                    traced_send(WK_FLAG_DEBUG_TRACE, WK_SIGINT, counting_nothing);
                }
                --sending;
            });
        }
        while (sending != 0) {
            wk_set_trace(count_line<1>, &one);
            wk_set_trace(count_line<2>, &two);
            wk_set_trace(nullptr, nullptr);
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        text = to_file.text();
    }
    int on_stderr = 0;
    for (const char c : text) {
        on_stderr += c == '\n' ? 1 : 0;
    }
    std::printf("trace lines while the callback changes: %d and %d to the callbacks, %d to stderr\n", one.lines.load(),
                two.lines.load(), on_stderr);
    CHECK(one.wrong == 0 && two.wrong == 0);
    CHECK(one.lines + two.lines + on_stderr == kThreads * kSends * 3);
}

#if defined(_WIN32)
/*
 * This process's own Environment and EnvironmentSize, read at the offsets environment_match reads another process's
 * at: the size must cover the block, also once SetEnvironmentVariableW has made it larger (and moved it).
 */
void check_own_environment_size(const std::wstring& var) {
    using QueryFn = LONG(WINAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
    struct Basic {
        LONG exit_status;
        void* peb;
        ULONG_PTR affinity;
        LONG base_priority;
        ULONG_PTR pid;
        ULONG_PTR parent_pid;
    };
    const auto query =
        wk::common::function_cast<QueryFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    Basic info{};
    CHECK(query != nullptr && query(GetCurrentProcess(), 0, &info, sizeof(info), nullptr) >= 0);
    if (info.peb == nullptr) {
        return;
    }
    constexpr bool wide = sizeof(void*) == 8;
    const auto check = [&](const char* when) {
        const unsigned char* parameters = nullptr;
        std::memcpy(&parameters, static_cast<const unsigned char*>(info.peb) + (wide ? 0x20 : 0x10),
                    sizeof(parameters));
        const wchar_t* environment = nullptr;
        std::size_t size = 0;
        std::memcpy(&environment, parameters + (wide ? 0x80 : 0x48), sizeof(environment));
        std::memcpy(&size, parameters + (wide ? 0x3F0 : 0x290), sizeof(size));
        std::size_t used = 1;
        while (environment[used] != L'\0' || environment[used - 1] != L'\0') {
            ++used;
        }
        used = (used + 1) * sizeof(wchar_t);
        if (size < used) {
            std::fprintf(stderr, "EnvironmentSize %zu, block %zu bytes (%s)\n", size, used, when);
        }
        CHECK(size >= used);
    };
    check("at the start");
    const std::wstring large(100000, L'x'); /* past the room the block had */
    CHECK(SetEnvironmentVariableW(var.c_str(), large.c_str()));
    check("after SetEnvironmentVariableW");
    CHECK(SetEnvironmentVariableW(var.c_str(), nullptr));
}

/*
 * A search by environment, on copies of this test that inherit a variable of this run's: one plain, one still
 * suspended (its parameters as CreateProcess left them), one in a console of its own (whose host has the variable
 * too, and is never returned), one with another value, one that can be opened but not read. Never this process,
 * which has the variable as they start. Only the copies are ended.
 */
void test_open_matching_environment() {
    const std::wstring var =
        L"WK_TEST_ENV_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
    std::vector<std::uint32_t> pids;
    wk_match m{};
    m.env_name = var.c_str();
    if (wk::core::self_is_wow64()) {
        CHECK(match_pids(m, pids) == WK_ERR_SYSTEM); /* a 32-bit process can't read 64-bit ones */
        return;
    }
    check_own_environment_size(var);
    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    const std::wstring self_name = std::wstring(self).substr(std::wstring(self).find_last_of(L'\\') + 1);
    PROCESS_INFORMATION plain{};
    PROCESS_INFORMATION suspended{};
    PROCESS_INFORMATION console{};
    PROCESS_INFORMATION other{};
    PROCESS_INFORMATION locked{};
    CHECK(SetEnvironmentVariableW(var.c_str(), L"job-1"));
    CHECK(match_pids(m, pids) == WK_OK && pids.empty()); /* this process has it: skipped, not refused */
    bool ready = start_copy(self, L"", plain) &&
                 start_copy(self, L"", suspended, CREATE_NO_WINDOW | CREATE_SUSPENDED) &&
                 start_copy(self, L"", console, CREATE_NEW_CONSOLE);
    /* Query and wait only: no PROCESS_VM_READ, unless this process may open anything (SeDebugPrivilege). */
    ready = ready && start_locked_target(L"D:(A;;0x101000;;;WD)", locked);
    ready = ready && SetEnvironmentVariableW(var.c_str(), L"job-2") && start_copy(self, L"", other);
    CHECK(SetEnvironmentVariableW(var.c_str(), nullptr));
    CHECK(ready);
    const auto sorted = [](std::vector<std::uint32_t> list) {
        std::sort(list.begin(), list.end());
        return list;
    };
    if (ready) {
        Sleep(500);
        const HANDLE probe = OpenProcess(PROCESS_VM_READ, FALSE, locked.dwProcessId);
        const bool locked_readable = probe != nullptr;
        if (probe != nullptr) {
            CloseHandle(probe);
        }
        std::vector<std::uint32_t> job1 = {plain.dwProcessId, suspended.dwProcessId, console.dwProcessId};
        if (locked_readable) {
            job1.push_back(locked.dwProcessId);
        }
        job1 = sorted(job1);
        m.env_value = L"job-1";
        const wk_status status = match_pids(m, pids);
        CHECK(status == WK_OK && sorted(pids) == job1);
        if (status != WK_OK || sorted(pids) != job1) {
            std::printf("environment search: status %d, found", static_cast<int>(status));
            for (const std::uint32_t pid : pids) {
                std::printf(" %u", pid);
            }
            std::printf("; copies %lu %lu %lu, locked %lu\n", plain.dwProcessId, suspended.dwProcessId,
                        console.dwProcessId, locked.dwProcessId);
        }
        std::wstring upper = var;
        for (wchar_t& c : upper) {
            c = static_cast<wchar_t>(c >= L'a' && c <= L'z' ? c - L'a' + L'A' : c);
        }
        m.env_name = upper.c_str(); /* case ignored in the name */
        CHECK(match_pids(m, pids) == WK_OK && sorted(pids) == job1);
        m.env_name = var.c_str();
        m.env_value = L"JOB-1"; /* case counts in the value */
        CHECK(match_pids(m, pids) == WK_OK && pids.empty());
        m.env_value = L"job";
        CHECK(match_pids(m, pids) == WK_OK && pids.empty());
        m.env_value = L"job-2";
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 1 && pids[0] == other.dwProcessId);
        m.env_value = nullptr;
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == job1.size() + 1);
        /* With the name too: this process runs the same program, and is skipped, not refused; the locked copy counts
           in unopened, as it matches the name but can't be read. */
        m.env_value = L"job-1";
        m.name = self_name.c_str();
        CHECK(match_pids(m, pids) == WK_OK && sorted(pids) == job1);
        std::uint32_t count = 0;
        std::uint32_t unopened = 0;
        m.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALL;
        CHECK(wk_open_matching(&m, nullptr, 0, &count, &unopened) == WK_OK && count == job1.size() &&
              unopened == (locked_readable ? 0u : 1u));
        /* A handle returned has what the header promises, not PROCESS_VM_READ. */
        void* handles[8] = {};
        CHECK(wk_open_matching(&m, handles, 8, &count, nullptr) == WK_OK && count == job1.size());
        for (std::uint32_t i = 0; i < count && i < 8; ++i) {
            wchar_t probe_byte = 0;
            SIZE_T got = 0;
            CHECK(ReadProcessMemory(handles[i], reinterpret_cast<LPCVOID>(0x10000), &probe_byte, sizeof(probe_byte),
                                    &got) == FALSE &&
                  GetLastError() == ERROR_ACCESS_DENIED);
        }
        wk_close_handles(handles, count < 8 ? count : 8);
    }
    for (PROCESS_INFORMATION* child : {&plain, &suspended, &console, &other, &locked}) {
        if (child->hProcess != nullptr) {
            TerminateProcess(child->hProcess, 0);
            WaitForSingleObject(child->hProcess, 5000);
            CloseHandle(child->hThread);
            CloseHandle(child->hProcess);
        }
    }
}

/* Writes `value` into a child's RTL_USER_PROCESS_PARAMETERS at the offset environment_match reads for its bitness. */
bool set_parameter(HANDLE child, std::uintptr_t offset64, std::uintptr_t offset32, SIZE_T value) {
    using QueryFn = LONG(WINAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
    struct Basic {
        LONG exit_status;
        void* peb;
        ULONG_PTR affinity;
        LONG base_priority;
        ULONG_PTR pid;
        ULONG_PTR parent_pid;
    };
    const auto query =
        wk::common::function_cast<QueryFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    Basic info{};
    constexpr bool wide = sizeof(void*) == 8;
    std::uintptr_t parameters = 0;
    return query != nullptr && query(child, 0, &info, sizeof(info), nullptr) >= 0 &&
           ReadProcessMemory(child, static_cast<const unsigned char*>(info.peb) + (wide ? 0x20 : 0x10), &parameters,
                             sizeof(parameters), nullptr) &&
           WriteProcessMemory(child, reinterpret_cast<void*>(parameters + (wide ? offset64 : offset32)), &value,
                              sizeof(value), nullptr);
}

bool set_environment_size(HANDLE child, SIZE_T size) {
    return set_parameter(child, 0x3F0, 0x290, size);
}

/* Points a child's Environment at `address`. */
bool set_environment_pointer(HANDLE child, SIZE_T address) {
    return set_parameter(child, 0x80, 0x48, address);
}

/*
 * The EnvironmentSize edges, on suspended copies of this test whose size is rewritten before they run: 0 (some
 * processes have none), read page by page up to the block's end, and found; past the 4 MiB cap, unreadable, which
 * counts in unopened with a name; and a block at an address that isn't there, unreadable too, also when this process
 * may read any process. Only the copies are ended.
 */
void test_open_matching_environment_size() {
    if (wk::core::self_is_wow64()) {
        return; /* refused before any read: test_open_matching_environment */
    }
    const std::wstring var =
        L"WK_TEST_ENV_SIZE_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
    wchar_t self[MAX_PATH];
    CHECK(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    const std::wstring self_name = std::wstring(self).substr(std::wstring(self).find_last_of(L'\\') + 1);
    PROCESS_INFORMATION unsized{};
    PROCESS_INFORMATION oversized{};
    PROCESS_INFORMATION unmapped{};
    CHECK(SetEnvironmentVariableW(var.c_str(), L"edge"));
    const bool ready = start_copy(self, L"", unsized, CREATE_NO_WINDOW | CREATE_SUSPENDED) &&
                       start_copy(self, L"", oversized, CREATE_NO_WINDOW | CREATE_SUSPENDED) &&
                       start_copy(self, L"", unmapped, CREATE_NO_WINDOW | CREATE_SUSPENDED) &&
                       set_environment_size(unsized.hProcess, 0) &&
                       set_environment_size(oversized.hProcess, (SIZE_T{4} << 20) + 2) &&
                       set_environment_pointer(unmapped.hProcess, 0x10); /* the first page is never mapped */
    CHECK(SetEnvironmentVariableW(var.c_str(), nullptr));
    CHECK(ready);
    if (ready) {
        wk_match m{};
        m.env_name = var.c_str();
        m.env_value = L"edge";
        std::vector<std::uint32_t> pids;
        CHECK(match_pids(m, pids) == WK_OK && pids.size() == 1 && pids[0] == unsized.dwProcessId);
        m.name = self_name.c_str();
        m.flags = WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALL;
        std::uint32_t count = 0;
        std::uint32_t unopened = 0;
        CHECK(wk_open_matching(&m, nullptr, 0, &count, &unopened) == WK_OK && count == 1 && unopened == 2);
    }
    for (PROCESS_INFORMATION* child : {&unsized, &oversized, &unmapped}) {
        if (child->hProcess != nullptr) {
            TerminateProcess(child->hProcess, 0);
            WaitForSingleObject(child->hProcess, 5000);
            CloseHandle(child->hThread);
            CloseHandle(child->hProcess);
        }
    }
}
#else
void test_open_matching_environment() {}
void test_open_matching_environment_size() {}
#endif

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--target") == 0) {
#if defined(_WIN32)
        if (const HANDLE ready = argc > 2 ? OpenEventA(EVENT_MODIFY_STATE, FALSE, argv[2]) : nullptr) {
            SetEvent(ready); /* test_escalate's */
            CloseHandle(ready);
        }
        Sleep(30000); /* a target for test_routine_check, which ends it */
#endif
        return 0;
    }
    test_version();
    test_status_strings();
    test_names();
    test_rejects_pid_zero();
    test_rejects_pid_with_low_bits();
    test_rejects_unknown_signal();
    test_rejects_short_options_struct();
    test_rejects_close_end_ms_over_max();
    test_close_end_ms_needs_sigclose();
    test_accepts_older_options_size();
    test_valid_request_reports_no_method_off_windows();
    test_send_validates_signal();
    test_send_to_missing_pid();
    test_helper_decoder();
    test_timeout_stops_the_chain();
    test_unreadable_exit_code_stops_the_chain();
    test_chain_reaches_later_method();
    test_delivered_result_drops_earlier_error();
    test_machines_match();
    test_machine_from_wow64();
    test_enabled_methods();
    test_rejects_unknown_bits();
    test_strategies_see_enabled_methods();
    test_console_program();
    test_result_out_parameter();
    test_routine_check();
    test_every_reason_is_handled();
    test_set_helper_dir();
    test_set_helper_timeout();
    test_helper_directory_path();
    test_check_not_protected_arguments();
    test_wait_arguments();
    test_check_options_vectors();
    test_check_options_arguments();
    test_cancelled_before_the_call();
    test_cancelled_once_open();
    test_process_exists();
    test_routine_mismatch_is_reported();
    test_helper_launch_denied_is_not_permission();
    test_target_denied_outlasts_helper_missing();
    test_sigkill_without_flag();
    test_send_handle_uses_its_access();
    test_held_handle_access();
    test_marked_codes();
    test_others_joined();
    test_rejects_partial_field_sizes();
    test_result_struct_size();
    test_resolve_options_expands_defaults();
    test_options_unknown_tail();
    test_open_descendants_arguments();
    test_tree_ok();
    test_env_block_match();
    test_measure_env_block();
    test_env_match_from();
    test_open_matching_arguments();
    test_open_matching_finds();
    test_open_matching_environment();
    test_open_matching_environment_size();
    test_every_status_has_text();
    test_newer_library_older_caller();
    test_wait_struct_sizes();
    test_tree_struct_sizes();
    test_stop_service_arguments();
    test_handle_and_exists_arguments();
    test_invalid_handle_value();
    test_system_pid_refused();
    test_process_starts();
    test_process_details_arguments();
    test_process_details();
    test_wait_handles_arguments();
    test_wait_handles();
    test_escalate_arguments();
    test_escalate();
    test_explain_arguments();
    test_explain_only_checks();
    test_critical_is_refused();
    test_critical_in_every_call();
    test_trace();
    test_trace_threads();
    test_late_console_host();
    test_may_refuse_messages();
    test_exited_during_walk();
    test_reused_parent_pid();  /* late: it gives up this process's privileges */
    test_root_under_another(); /* after it: with them, an elevated run could open the child */

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all unit tests passed\n");
    return 0;
}
