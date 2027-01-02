/*
 * wk_open_matching: processes found by name, path, folder, command line text or listening TCP port, as held handles.
 *
 *   1. The caller's ancestors are found first: from this process up, each parent PID read through a handle, kept only
 *      if that parent started before its child (else the PID was reused and the real parent has exited).
 *   2. A Toolhelp snapshot lists every process with its file name, and the TCP table its listeners. Each process that
 *      can still match is opened and held.
 *   3. Through each handle, its full path and command line are read, and the TCP table again: what is checked is the
 *      process held, not an earlier one that had its PID.
 *      For a search by environment, each is opened with PROCESS_VM_READ too, its environment read from its memory
 *      (environment_match), and the handle returned without that right.
 *   4. If a match is this process, an ancestor, PID 0 or 4, or (without WK_MATCH_ALLOW_CRITICAL) a critical process,
 *      nothing is returned (WK_ERR_PROTECTED_MATCH). A search by
 *      command line or environment skips this process and its ancestors instead: the search text is in their command
 *      lines, and the variable usually in their environments. A search by environment skips console hosts too: by the
 *      listing's name, then by the path read through the handle, as a console host may have taken a listed PID.
 *
 * The walk in 1 ends early under Git Bash, MSYS2 and Cygwin, which start a program through a process that exits soon
 * after: see WK_MATCH_ALLOW_UNKNOWN_ANCESTORS in windows_kill.h.
 */
#include "windows_kill.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <optional>
#include <string>
#include <vector>

#include "abi.hpp"
#include "matching.hpp"
#include "process_util.hpp"

#if defined(_WIN32)
#  include <windows.h>
#  include <tlhelp32.h>

#  include "../common/function_cast.hpp"
#  include "../common/unique_handle.hpp"
#endif

namespace {

/* What the caller asked for, its paths made full. Empty strings for the fields not set. */
struct Criteria {
    std::uint32_t flags = 0;
    std::uint32_t port = 0;
    std::wstring name;
    std::wstring path;
    std::wstring directory; /* with a trailing backslash */
    std::wstring command_line;
    std::wstring env_name;
    std::optional<std::wstring> env_value; /* nullopt: any value */
};

#if defined(_WIN32)

bool contains_pid(const std::vector<std::uint32_t>& pids, std::uint32_t pid) {
    return std::find(pids.begin(), pids.end(), pid) != pids.end();
}

using wk::common::UniqueHandle;

constexpr DWORD kMatchAccess = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;

bool same_text(const wchar_t* a, std::size_t a_length, const wchar_t* b, std::size_t b_length) {
    return CompareStringOrdinal(a, static_cast<int>(a_length), b, static_cast<int>(b_length), TRUE) == CSTR_EQUAL;
}

bool same_text(const std::wstring& a, const std::wstring& b) {
    return same_text(a.data(), a.size(), b.data(), b.size());
}

/* Whether `text` contains `part`, case ignored. */
bool contains_text(const std::wstring& text, const std::wstring& part) {
    for (std::size_t i = 0; i + part.size() <= text.size(); ++i) {
        if (same_text(text.data() + i, part.size(), part.data(), part.size())) {
            return true;
        }
    }
    return false;
}

/* `path` made full, as GetFullPathNameW makes it; false if it can't be. */
bool full_path(const wchar_t* path, std::wstring& out) {
    const DWORD needed = GetFullPathNameW(path, 0, nullptr, nullptr);
    if (needed == 0) {
        return false;
    }
    out.assign(needed, L'\0');
    const DWORD length = GetFullPathNameW(path, needed, out.data(), nullptr);
    if (length == 0 || length >= needed) {
        return false;
    }
    out.resize(length);
    return true;
}

/*
 * Whether `process` runs an MSYS2 or Cygwin program: one with the runtime DLL next to it, as in Git's usr\bin, MSYS2's
 * usr\bin and Cygwin's bin. shortcut: a program whose runtime DLL is elsewhere on PATH isn't recognized; read its
 * loaded modules if one turns up.
 */
bool is_msys_program(HANDLE process) {
    std::wstring path;
    if (!wk::core::process_image_path(process, path)) {
        return false;
    }
    const std::size_t slash = path.find_last_of(L'\\');
    if (slash == std::wstring::npos) {
        return false;
    }
    path.resize(slash + 1);
    for (const wchar_t* runtime : {L"msys-2.0.dll", L"cygwin1.dll"}) {
        if (GetFileAttributesW((path + runtime).c_str()) != INVALID_FILE_ATTRIBUTES) {
            return true;
        }
    }
    return false;
}

/* One row of GetExtendedTcpTable's TCP_TABLE_OWNER_PID_LISTENER tables (MIB_TCPROW_OWNER_PID, MIB_TCP6ROW_OWNER_PID).
 */
struct Tcp4Row {
    DWORD state;
    DWORD local_address;
    DWORD local_port;
    DWORD remote_address;
    DWORD remote_port;
    DWORD owner;
};
struct Tcp6Row {
    unsigned char local_address[16];
    DWORD local_scope;
    DWORD local_port;
    unsigned char remote_address[16];
    DWORD remote_scope;
    DWORD remote_port;
    DWORD state;
    DWORD owner;
};

using GetExtendedTcpTableFn = DWORD(WINAPI*)(PVOID, PDWORD, BOOL, ULONG, int, ULONG);
constexpr ULONG kInet = 2;   /* AF_INET, without the Winsock headers */
constexpr ULONG kInet6 = 23; /* AF_INET6 */

GetExtendedTcpTableFn tcp_table_fn() {
    static const GetExtendedTcpTableFn fn = [] {
        /* From System32 only, never the program's folder or the current one. Kept loaded, as the function is. */
        const HMODULE iphlpapi = LoadLibraryExW(L"iphlpapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return iphlpapi != nullptr
                   ? wk::common::function_cast<GetExtendedTcpTableFn>(GetProcAddress(iphlpapi, "GetExtendedTcpTable"))
                   : nullptr;
    }();
    return fn;
}

/* The listeners of one address family's table on `port`, added to `out`. False if the table can't be read. */
template <typename Row> bool add_listeners(ULONG family, std::uint32_t port, std::vector<std::uint32_t>& out) {
    constexpr int kOwnerPidListener = 3; /* TCP_TABLE_OWNER_PID_LISTENER */
    const GetExtendedTcpTableFn get = tcp_table_fn();
    if (get == nullptr) {
        return false;
    }
    std::vector<unsigned char> table(16384);
    for (int attempt = 0; attempt < 5; ++attempt) {
        auto size = static_cast<DWORD>(table.size());
        const DWORD error = get(table.data(), &size, FALSE, family, kOwnerPidListener, 0);
        if (error == ERROR_INSUFFICIENT_BUFFER) {
            table.resize(size + 4096); /* more may listen by the next look */
            continue;
        }
        if (error != NO_ERROR) {
            /* No IPv6 on this machine: nothing listens there. */
            return family == kInet6 && (error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_PARAMETER);
        }
        DWORD rows = 0;
        std::memcpy(&rows, table.data(), sizeof(rows));
        const std::size_t first = alignof(Row) > sizeof(DWORD) ? alignof(Row) : sizeof(DWORD);
        for (DWORD i = 0; i < rows && first + (i + 1) * sizeof(Row) <= size; ++i) {
            Row row{};
            std::memcpy(&row, table.data() + first + i * sizeof(Row), sizeof(row));
            const std::uint32_t row_port = ((row.local_port & 0xFFu) << 8) | ((row.local_port >> 8) & 0xFFu);
            if (row_port == port) {
                out.push_back(row.owner);
            }
        }
        return true;
    }
    return false;
}

/* The PIDs that listen on `port`, IPv4 or IPv6. False if a table can't be read. */
bool listeners(std::uint32_t port, std::vector<std::uint32_t>& out) {
    out.clear();
    return add_listeners<Tcp4Row>(kInet, port, out) && add_listeners<Tcp6Row>(kInet6, port, out);
}

struct Listed {
    DWORD pid;
    std::wstring exe; /* the file name */
};

bool list_with_names(std::vector<Listed>& out) {
    const HANDLE raw = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (raw == INVALID_HANDLE_VALUE) { /* not nullptr, which UniqueHandle takes for empty */
        return false;
    }
    const UniqueHandle snapshot{raw};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot.get(), &entry)) {
        return false;
    }
    do {
        out.push_back(Listed{entry.th32ProcessID, entry.szExeFile});
    } while (Process32NextW(snapshot.get(), &entry));
    return true;
}

/* The programs a console runs in, which have the environment of the program that made the console. */
bool is_console_host(const std::wstring& exe) {
    return _wcsicmp(exe.c_str(), L"conhost.exe") == 0 || _wcsicmp(exe.c_str(), L"OpenConsole.exe") == 0;
}

enum class Held { No, Yes, Unreadable };

/* Whether the held `process` matches what can be read through its handle; Unreadable: all but its environment. */
Held held_matches(HANDLE process, const Criteria& c, const std::vector<std::uint32_t>& listening) {
    if (c.port != 0 && !contains_pid(listening, GetProcessId(process))) {
        return Held::No;
    }
    if (!c.command_line.empty()) {
        std::wstring text;
        if (!wk::core::process_command_line(process, text) || !contains_text(text, c.command_line)) {
            return Held::No;
        }
    }
    if (!c.name.empty() || !c.path.empty() || !c.directory.empty() || !c.env_name.empty()) {
        std::wstring path;
        if (!wk::core::process_image_path(process, path)) {
            /* Read only for the console host check: counted as an environment that can't be read is. */
            return c.name.empty() && c.path.empty() && c.directory.empty() ? Held::Unreadable : Held::No;
        }
        const std::size_t slash = path.find_last_of(L'\\');
        const std::wstring exe = slash == std::wstring::npos ? path : path.substr(slash + 1);
        /* The listing's name was another process's if a console host has taken its PID since. */
        if ((!c.env_name.empty() && is_console_host(exe)) || (!c.name.empty() && !same_text(exe, c.name)) ||
            (!c.path.empty() && !same_text(path, c.path)) ||
            (!c.directory.empty() &&
             (path.size() <= c.directory.size() ||
              !same_text(path.data(), c.directory.size(), c.directory.data(), c.directory.size())))) {
            return Held::No;
        }
    }
    if (!c.env_name.empty()) {
        const int found = wk::core::environment_match(process, c.env_name, c.env_value);
        return found < 0 ? Held::Unreadable : found > 0 ? Held::Yes : Held::No;
    }
    return Held::Yes;
}

/* A process held, with the access it was opened with. */
struct HeldProcess {
    UniqueHandle handle;
    DWORD access = 0;
};

/* `p` again without PROCESS_VM_READ, which the caller of wk_open_matching wasn't promised; false if it can't be. */
bool drop_vm_read(HeldProcess& p) {
    if ((p.access & PROCESS_VM_READ) == 0) {
        return true;
    }
    HANDLE narrower = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), p.handle.get(), GetCurrentProcess(), &narrower,
                         p.access & ~static_cast<DWORD>(PROCESS_VM_READ), FALSE, 0)) {
        return false;
    }
    p.handle.reset(narrower);
    return true;
}

/* The search itself (see the top of the file). `found` gets the matches' handles, which the caller then owns. */
wk_status find_matches(const Criteria& c, std::vector<UniqueHandle>& found, std::uint32_t& unopened,
                       std::uint32_t& error) {
    wk::core::Ancestry ancestry;
    wk::core::read_ancestry(ancestry);
    if (ancestry.unknown && (c.flags & WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == 0) {
        return WK_ERR_ANCESTORS_UNKNOWN;
    }
    std::vector<std::uint32_t> listening;
    if (c.port != 0 && !listeners(c.port, listening)) {
        return WK_ERR_SYSTEM;
    }
    std::vector<Listed> list;
    if (!list_with_names(list)) {
        return WK_ERR_SYSTEM;
    }
    /* Only the name and the port can be checked without a handle: the rest can't for PID 0 and 4, which have none. */
    const bool checked_unopened = !c.name.empty() || c.port != 0;
    const bool by_environment = !c.env_name.empty();
    const bool needs_handle = !c.path.empty() || !c.directory.empty() || !c.command_line.empty() || by_environment;
    /* windows-kill's own command line holds the text, and so does a parent's (bash -c, cmd /c): skipped, not refused.
       The same for a variable, which the caller usually inherited from the same parents. */
    const bool skip_ancestors = !c.command_line.empty() || by_environment;
    bool protected_match = false;
    std::vector<HeldProcess> held;
    for (const Listed& entry : list) {
        if ((!c.name.empty() && !same_text(entry.exe, c.name)) ||
            (c.port != 0 && !contains_pid(listening, entry.pid))) {
            continue;
        }
        if (entry.pid == 0 || entry.pid == 4) {
            protected_match = protected_match || !needs_handle;
            continue;
        }
        if ((skip_ancestors && contains_pid(ancestry.pids, entry.pid)) ||
            (by_environment && is_console_host(entry.exe))) {
            continue;
        }
        /* PROCESS_TERMINATE too where it is given, for wk_send_wait_handle's force_after_ms and SIGKILL;
           PROCESS_VM_READ to read an environment, dropped before the handle is returned. */
        const DWORD read = by_environment ? PROCESS_VM_READ : 0;
        const DWORD tries[] = {kMatchAccess | PROCESS_TERMINATE | read, kMatchAccess | read,
                               kMatchAccess | PROCESS_TERMINATE, kMatchAccess};
        HeldProcess process;
        for (std::size_t i = 0; !process.handle && i < (by_environment ? 4u : 2u); ++i) {
            process.access = tries[i];
            process.handle.reset(OpenProcess(process.access, FALSE, entry.pid));
        }
        if (!process.handle) {
            if (GetLastError() != ERROR_INVALID_PARAMETER && checked_unopened) { /* ERROR_INVALID_PARAMETER: exited */
                if (contains_pid(ancestry.pids, entry.pid) && !needs_handle) {
                    protected_match = true;
                } else {
                    ++unopened;
                }
            }
            continue;
        }
        held.push_back(std::move(process));
    }
    if (c.port != 0 && !listeners(c.port, listening)) { /* again, now that they are held */
        return WK_ERR_SYSTEM;
    }
    for (HeldProcess& process : held) {
        const Held matched = held_matches(process.handle.get(), c, listening);
        if (matched == Held::Unreadable && checked_unopened) {
            ++unopened;
        }
        if (matched != Held::Yes) {
            continue;
        }
        protected_match =
            protected_match || contains_pid(ancestry.pids, GetProcessId(process.handle.get())) ||
            ((c.flags & WK_MATCH_ALLOW_CRITICAL) == 0 && wk::core::refused_as_critical(process.handle.get(), error));
        if (!drop_vm_read(process)) {
            found.clear();
            return WK_ERR_SYSTEM;
        }
        found.push_back(std::move(process.handle));
    }
    if (protected_match) {
        found.clear();
        unopened = 0;
        return WK_ERR_PROTECTED_MATCH;
    }
    return WK_OK;
}

wk_status open_matching(const wk_match& match, void** handles, std::uint32_t capacity, std::uint32_t* count,
                        std::uint32_t* unopened) {
    std::vector<UniqueHandle> found;
    std::uint32_t not_opened = 0;
    std::uint32_t error = 0; /* not reported: there is no result to put it in */
    const wk_status status = wk::core::find_matching(match, found, not_opened, error);
    if (status != WK_OK && status != WK_ERR_SEVERAL_MATCHES) {
        return status;
    }
    if (unopened != nullptr) {
        *unopened = not_opened;
    }
    *count = static_cast<std::uint32_t>(found.size());
    if (status != WK_OK || capacity == 0) {
        return status; /* only the count was asked for, or several without WK_MATCH_ALL: nothing handed out */
    }
    if (found.size() > capacity) {
        return WK_ERR_BUFFER_TOO_SMALL; /* `count` says how many are needed; nothing is handed out */
    }
    for (std::size_t i = 0; i < found.size(); ++i) {
        handles[i] = found[i].release(); /* the caller's now */
    }
    return WK_OK;
}

#endif

} // namespace

#if defined(_WIN32)

wk_status wk::core::find_matching(const wk_match& match, std::vector<UniqueHandle>& found, std::uint32_t& unopened,
                                  std::uint32_t& error) {
    Criteria c;
    c.flags = match.flags;
    c.port = match.port;
    if (match.name != nullptr) {
        c.name = match.name;
    }
    if (match.command_line != nullptr) {
        c.command_line = match.command_line;
    }
    if (match.env_name != nullptr) {
        if (wk::core::self_is_wow64()) {
            return WK_ERR_SYSTEM; /* a 32-bit process on 64-bit Windows can't read 64-bit processes' environments */
        }
        c.env_name = match.env_name;
        if (match.env_value != nullptr) {
            c.env_value = match.env_value;
        }
    }
    if ((match.path != nullptr && !full_path(match.path, c.path)) ||
        (match.directory != nullptr && !full_path(match.directory, c.directory))) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    if (!c.directory.empty() && c.directory.back() != L'\\') {
        c.directory += L'\\'; /* so that C:\App2 isn't taken for C:\App */
    }
    unopened = 0;
    error = 0;
    const wk_status status = find_matches(c, found, unopened, error);
    if (status != WK_OK) {
        found.clear();
        unopened = 0;
        return status;
    }
    return found.size() > 1 && (c.flags & WK_MATCH_ALL) == 0 ? WK_ERR_SEVERAL_MATCHES : WK_OK;
}

void wk::core::read_ancestry(Ancestry& out) {
    out.pids.assign(1, GetCurrentProcessId());
    out.unknown = false;
    UniqueHandle current{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId())};
    for (int depth = 0; current && depth < 4096; ++depth) {
        const std::uint32_t parent = parent_pid(current.get());
        std::uint64_t started = 0;
        if (parent == 0 || parent == 4 || contains_pid(out.pids, parent) ||
            !process_start_time(current.get(), started)) {
            return; /* the top, a loop that reused PIDs make, or nothing more to read */
        }
        UniqueHandle next{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent)};
        bool exited = false;
        if (!next) {
            exited = GetLastError() == ERROR_INVALID_PARAMETER;
            if (!exited) {
                out.pids.push_back(parent); /* there, but can't be opened: still counted */
                return;
            }
        } else {
            std::uint64_t parent_started = 0;
            if (!process_start_time(next.get(), parent_started)) {
                out.pids.push_back(parent);
                return;
            }
            exited = parent_started > started; /* a later process with the parent's PID */
        }
        if (exited) {
            out.unknown = is_msys_program(current.get());
            return;
        }
        out.pids.push_back(parent);
        current = std::move(next);
    }
}

#else

void wk::core::read_ancestry(Ancestry& out) {
    out.pids.assign(1, static_cast<std::uint32_t>(0));
    out.unknown = false;
}

#endif

bool wk::core::valid_match(const wk_match* match, wk_match& out) {
    if (match == nullptr) {
        return false;
    }
    const std::uint32_t size = match->struct_size == 0 ? WK_MATCH_SIZE_4_0 : match->struct_size;
    if (size < WK_MATCH_SIZE_4_0 || !wk::core::whole_fields(size) ||
        !wk::core::tail_is_zero(match, size, sizeof(wk_match))) {
        return false;
    }
    out = wk_match{};
    std::memcpy(&out, match, size < sizeof(wk_match) ? size : sizeof(wk_match));
    const auto empty = [](const wchar_t* text) {
        return text != nullptr && *text == L'\0';
    };
    const bool none = out.port == 0 && out.name == nullptr && out.path == nullptr && out.directory == nullptr &&
                      out.command_line == nullptr && out.env_name == nullptr;
    const bool env_ok = out.env_name != nullptr ? std::wcschr(out.env_name, L'=') == nullptr : out.env_value == nullptr;
    return (out.flags & ~(WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALL | WK_MATCH_ALLOW_CRITICAL)) == 0 &&
           out.port <= 65535 && !none && !empty(out.name) && !empty(out.path) && !empty(out.directory) &&
           !empty(out.command_line) && !empty(out.env_name) && !empty(out.env_value) && env_ok;
}

extern "C" {

wk_status WK_CALL wk_open_matching(const wk_match* match, void** handles, uint32_t capacity, uint32_t* count,
                                   uint32_t* unopened) {
    if (count != nullptr) {
        *count = 0;
    }
    if (unopened != nullptr) {
        *unopened = 0;
    }
    wk_match m{};
    if (count == nullptr || (capacity != 0 && handles == nullptr) || !wk::core::valid_match(match, m)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
#if defined(_WIN32)
    try {
        const wk_status status = open_matching(m, handles, capacity, count, unopened);
        if (status != WK_OK && status != WK_ERR_BUFFER_TOO_SMALL && status != WK_ERR_SEVERAL_MATCHES) {
            *count = 0;
        }
        return status;
    } catch (...) {
        *count = 0;
        if (unopened != nullptr) {
            *unopened = 0;
        }
        return WK_ERR_SYSTEM; /* out of memory; every handle opened was closed */
    }
#else
    return WK_ERR_SYSTEM; /* no processes to look through off Windows */
#endif
}

wk_status WK_CALL wk_check_not_protected(const uint32_t* pids, uint32_t count, uint32_t flags) {
    if ((count != 0 && pids == nullptr) ||
        (flags & ~(WK_MATCH_ALLOW_UNKNOWN_ANCESTORS | WK_MATCH_ALLOW_CRITICAL)) != 0) {
        return WK_ERR_INVALID_ARGUMENT;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if ((pids[i] & 3u) != 0) { /* Windows opens PID 5 as 4, and an ancestor's PID + 1 as that ancestor */
            return WK_ERR_INVALID_ARGUMENT;
        }
    }
#if defined(_WIN32)
    try {
        /* No handle needed: an ancestor started before this process and still runs, so its PID names no other. */
        wk::core::Ancestry ancestry;
        wk::core::read_ancestry(ancestry);
        if (ancestry.unknown && (flags & WK_MATCH_ALLOW_UNKNOWN_ANCESTORS) == 0) {
            return WK_ERR_ANCESTORS_UNKNOWN;
        }
        for (uint32_t i = 0; i < count; ++i) {
            if (pids[i] == 0 || pids[i] == 4 || contains_pid(ancestry.pids, pids[i])) {
                return WK_ERR_PROTECTED_MATCH;
            }
            if ((flags & WK_MATCH_ALLOW_CRITICAL) == 0) {
                std::uint32_t error = 0; /* one that can't be opened can't be signaled: the send says so */
                const UniqueHandle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[i])};
                if (wk::core::refused_as_critical(process.get(), error)) {
                    return WK_ERR_PROTECTED_MATCH;
                }
            }
        }
        return WK_OK;
    } catch (...) {
        return WK_ERR_SYSTEM; /* out of memory */
    }
#else
    return WK_ERR_SYSTEM; /* no ancestors to look up off Windows */
#endif
}

} // extern "C"
