/*
 * wk_open_descendants, wk_open_descendants_handle and wk_close_handles: a process's children,
 * grandchildren and so on, as handles that keep their PIDs from being reused while a caller signals
 * them one at a time with wk_send_handle.
 *
 * How a descendant is found, so that a PID reused by an unrelated process is never mistaken for one:
 *
 *   1. The target is held by a handle for the whole call, so its PID can't be given to another process.
 *   2. A Toolhelp snapshot lists every process with its parent's PID. A process is a child of a
 *      held parent only if its parent PID matches and it started no earlier than that parent:
 *      Windows doesn't update a process's parent PID when the parent exits, so a process whose parent
 *      PID matches but that started earlier is a child of an older process that had the same PID.
 *      The start time is read from a handle opened on the candidate, which is then held.
 *   3. A second snapshot, taken once every candidate is held, must show each one with the same
 *      parent PID: a candidate whose PID was reused between the snapshot and the open is dropped,
 *      with everything found under it.
 *
 * A descendant that can't be opened (an elevated process, say) is counted in `unopened`, and its own
 * children aren't looked for: without its start time, they can't be told from an older process's.
 * The caller itself is never returned, nor anything under it. Nor is a console host (conhost.exe,
 * OpenConsole.exe): since Windows 10 the host of a console is a child of the process that made the
 * console, and a Ctrl+C sent to it ends the console, not a program. A process started after the first
 * snapshot is not found.
 */
#include "windows_kill.h"

#include <cstdint>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {

/* As in api.cpp: Windows ignores a PID's two low bits when opening it, so such a PID is refused. */
constexpr std::uint32_t kPidIgnoredBits = 3;

#if defined(_WIN32)

constexpr DWORD kDescendantAccess = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;

/* One process found under the target. */
struct Node {
    HANDLE handle = nullptr;
    DWORD pid = 0;
    DWORD parent_pid = 0;
    std::size_t parent = 0; /* index of the parent in the list; the target's children use kNoParent */
    bool kept = true;
};
constexpr std::size_t kNoParent = static_cast<std::size_t>(-1);

/* The handles opened during a call, closed when it ends unless handed to the caller. */
class OpenedNodes {
public:
    OpenedNodes() = default;
    ~OpenedNodes() {
        for (Node& node : nodes) {
            if (node.handle != nullptr) {
                CloseHandle(node.handle);
            }
        }
    }
    OpenedNodes(const OpenedNodes&) = delete;
    OpenedNodes& operator=(const OpenedNodes&) = delete;
    OpenedNodes(OpenedNodes&&) = delete;
    OpenedNodes& operator=(OpenedNodes&&) = delete;

    std::vector<Node> nodes;
};

/* A process in a snapshot. */
struct Entry {
    DWORD pid;
    DWORD parent_pid;
    bool console_host;
};

/* The programs a console runs in: never signaled as a descendant (see the top of the file). */
bool is_console_host(const wchar_t* exe) {
    return _wcsicmp(exe, L"conhost.exe") == 0 || _wcsicmp(exe, L"OpenConsole.exe") == 0;
}

class Snapshot {
public:
    Snapshot() : handle_(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)) {}
    ~Snapshot() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
    }
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
    Snapshot(Snapshot&&) = delete;
    Snapshot& operator=(Snapshot&&) = delete;

    /* Every process. False if the snapshot couldn't be taken or read. */
    bool read(std::vector<Entry>& out) const {
        out.clear();
        if (handle_ == INVALID_HANDLE_VALUE) {
            return false;
        }
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (!Process32FirstW(handle_, &entry)) {
            return false;
        }
        do {
            out.push_back(Entry{entry.th32ProcessID, entry.th32ParentProcessID, is_console_host(entry.szExeFile)});
        } while (Process32NextW(handle_, &entry));
        return true;
    }

private:
    HANDLE handle_;
};

/* When `process` started, as a FILETIME in one number. False if it can't be read. */
bool start_time(HANDLE process, std::uint64_t& out) {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        return false;
    }
    out = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    return true;
}

bool already_found(const std::vector<Node>& nodes, DWORD pid) {
    for (const Node& node : nodes) {
        if (node.pid == pid) {
            return true;
        }
    }
    return false;
}

/*
 * Finds the target's descendants (see the top of the file). `nodes` gets every one opened, in the
 * order found (breadth first), with `kept` false for those the second snapshot dropped.
 */
wk_status find_descendants(HANDLE target, OpenedNodes& opened, std::uint32_t& unopened) {
    unopened = 0;
    const DWORD target_pid = GetProcessId(target);
    std::uint64_t target_start = 0;
    if (target_pid == 0 || !start_time(target, target_start)) {
        return WK_ERR_INVALID_ARGUMENT; /* not a process handle, or no PROCESS_QUERY_LIMITED_INFORMATION */
    }
    const DWORD self = GetCurrentProcessId();

    std::vector<Entry> first;
    if (!Snapshot().read(first)) {
        return WK_ERR_SYSTEM;
    }

    std::vector<Node>& nodes = opened.nodes;
    std::vector<std::uint64_t> starts;
    /* Breadth first: the target's children, then theirs. `next` walks the parents still to look under. */
    std::size_t next = 0;
    bool target_done = false;
    while (!target_done || next < nodes.size()) {
        std::size_t parent_index = kNoParent;
        DWORD parent_pid = target_pid;
        std::uint64_t parent_start = target_start;
        if (target_done) {
            parent_index = next++;
            parent_pid = nodes[parent_index].pid;
            parent_start = starts[parent_index];
        }
        target_done = true;

        for (const auto& [pid, ppid, console_host] : first) {
            if (ppid != parent_pid || pid == parent_pid || pid == 0 || pid == target_pid || pid == self ||
                console_host || already_found(nodes, pid)) {
                continue; /* already_found: parent PIDs that loop, which reused PIDs can make */
            }
            HANDLE handle = OpenProcess(kDescendantAccess, FALSE, pid);
            if (handle == nullptr) {
                if (GetLastError() != ERROR_INVALID_PARAMETER) {
                    ++unopened; /* it exists, but this process can't open it */
                }
                continue; /* ERROR_INVALID_PARAMETER: it has exited since the snapshot */
            }
            std::uint64_t started = 0;
            if (!start_time(handle, started) || started < parent_start) {
                CloseHandle(handle); /* a child of an older process that had the parent's PID */
                continue;
            }
            try {
                nodes.push_back(Node{handle, pid, ppid, parent_index, true});
            } catch (...) {
                CloseHandle(handle);
                throw;
            }
            starts.push_back(started);
        }
    }

    if (nodes.empty()) {
        return WK_OK;
    }
    std::vector<Entry> second;
    if (!Snapshot().read(second)) {
        return WK_ERR_SYSTEM;
    }
    for (Node& node : nodes) {
        bool same_parent = false;
        for (const Entry& entry : second) {
            if (entry.pid == node.pid) {
                same_parent = entry.parent_pid == node.parent_pid && !entry.console_host;
                break;
            }
        }
        /* Parents come before their children, so a dropped parent is already marked. */
        const bool parent_kept = node.parent == kNoParent || nodes[node.parent].kept;
        node.kept = same_parent && parent_kept;
    }
    return WK_OK;
}

wk_status open_descendants(HANDLE target, void** handles, std::uint32_t capacity, std::uint32_t* count,
                           std::uint32_t* unopened) {
    std::uint32_t not_opened = 0;
    OpenedNodes opened;
    const wk_status status = find_descendants(target, opened, not_opened);
    if (unopened != nullptr) {
        *unopened = not_opened;
    }
    if (status != WK_OK) {
        return status;
    }

    std::uint32_t found = 0;
    for (const Node& node : opened.nodes) {
        found += node.kept ? 1u : 0u;
    }
    *count = found;
    if (capacity == 0) {
        return WK_OK; /* only the count was asked for */
    }
    if (found > capacity) {
        return WK_ERR_BUFFER_TOO_SMALL; /* `count` says how many are needed; nothing is handed out */
    }
    /* Found breadth first, so backwards is deepest first. */
    std::uint32_t out = 0;
    for (auto node = opened.nodes.rbegin(); node != opened.nodes.rend(); ++node) {
        if (node->kept) {
            handles[out++] = node->handle;
            node->handle = nullptr; /* the caller's now */
        }
    }
    return WK_OK;
}

#endif

/* The arguments every platform checks the same way. */
bool arguments_ok(void** handles, std::uint32_t capacity, const std::uint32_t* count) {
    return count != nullptr && (capacity == 0 || handles != nullptr);
}

void clear_outputs(std::uint32_t* count, std::uint32_t* unopened) {
    if (count != nullptr) {
        *count = 0;
    }
    if (unopened != nullptr) {
        *unopened = 0;
    }
}

} // namespace

extern "C" {

wk_status WK_CALL wk_open_descendants(uint32_t pid, void** handles, uint32_t capacity, uint32_t* count,
                                      uint32_t* unopened) {
    clear_outputs(count, unopened);
    if (pid == 0 || (pid & kPidIgnoredBits) != 0 || !arguments_ok(handles, capacity, count)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
#if defined(_WIN32)
    /* Held for the whole call, so the PID can't be given to another process while its children are found. */
    const HANDLE target = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (target == nullptr) {
        const DWORD error = GetLastError();
        return error == ERROR_INVALID_PARAMETER ? WK_ERR_NO_SUCH_PROCESS
               : error == ERROR_ACCESS_DENIED   ? WK_ERR_PERMISSION
                                                : WK_ERR_SYSTEM;
    }
    wk_status status = WK_ERR_SYSTEM;
    try {
        status = open_descendants(target, handles, capacity, count, unopened);
    } catch (...) {
        status = WK_ERR_SYSTEM; /* out of memory; every handle opened was closed */
    }
    CloseHandle(target);
    return status;
#else
    return WK_ERR_SYSTEM; /* no processes to look through off Windows */
#endif
}

wk_status WK_CALL wk_open_descendants_handle(void* process, void** handles, uint32_t capacity, uint32_t* count,
                                             uint32_t* unopened) {
    clear_outputs(count, unopened);
    if (process == nullptr || !arguments_ok(handles, capacity, count)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
#if defined(_WIN32)
    try {
        return open_descendants(static_cast<HANDLE>(process), handles, capacity, count, unopened);
    } catch (...) {
        return WK_ERR_SYSTEM;
    }
#else
    return WK_ERR_SYSTEM;
#endif
}

void WK_CALL wk_close_handles(void** handles, uint32_t count) {
    if (handles == nullptr) {
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
#if defined(_WIN32)
        if (handles[i] != nullptr) {
            CloseHandle(static_cast<HANDLE>(handles[i]));
        }
#endif
        handles[i] = nullptr;
    }
}

} // extern "C"
