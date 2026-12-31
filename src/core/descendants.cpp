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
 * A process that exits during the walk has nothing to signal, but what it started may still run, and is looked for all
 * the same. No handle holds its PID, so a list of every process with its parent and start time, taken before the first
 * snapshot, has to show that it was the target's descendant and its child's parent (KnownStarts): both were in that
 * list at once, so the PID was the parent's when the child started. What the list can't show is counted in `unopened`.
 *
 * A descendant that can't be opened (an elevated process, say) is counted in `unopened`, and its own
 * children aren't looked for: with no handle to hold it, its PID can be reused meanwhile. Its start time comes
 * from a list of every process's instead (UnopenedStarts); if it isn't there, the process counts.
 * The caller itself is never returned, nor anything under it. Nor is a console host (conhost.exe,
 * OpenConsole.exe): since Windows 10 the host of a console is a child of the process that made the
 * console, and a Ctrl+C sent to it ends the console, not a program. A process started after the first
 * snapshot is not found; for a forced end, wk_send_tree looks again under what it ended (open_new_children).
 */
#include "windows_kill.h"

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "abi.hpp"
#include "descendants.hpp"
#include "process_util.hpp"

#if defined(_WIN32)
#  include <windows.h>
#  include <tlhelp32.h>
#endif

#if defined(_WIN32)

wk::core::Tree::~Tree() {
    for (void* handle : handles) {
        if (handle != nullptr) {
            CloseHandle(static_cast<HANDLE>(handle));
        }
    }
}

#else

wk::core::Tree::~Tree() = default;

bool wk::core::list_processes(std::vector<Entry>&) {
    return false;
}

wk_status wk::core::walk_tree(void*, Tree&, ListProcesses, ListStarts) {
    return WK_ERR_SYSTEM; /* no processes to look through off Windows */
}

bool wk::core::has_running_child(void*, ListProcesses) {
    return true;
}

std::uint32_t wk::core::open_new_children(const std::vector<void*>&, const std::vector<void*>&, void*,
                                          std::vector<void*>&, std::size_t, std::vector<std::uint32_t>&,
                                          ListProcesses) {
    return 0;
}

#endif

namespace {

#if defined(_WIN32)

constexpr DWORD kDescendantAccess = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;

/* One process found under the target. */
struct Node {
    HANDLE handle = nullptr;
    DWORD pid = 0;
    DWORD parent_pid = 0;
    std::size_t parent = 0;    /* index of the parent in the list; the target's children use kNoParent */
    bool kept = true;          /* running, or not seen to have exited, and a descendant */
    bool known = false;        /* the list of starts shows this process, with this parent */
    bool descendant = true;    /* what it started counts, also once it has exited itself */
    bool unsure = false;       /* it exited, and nothing shows that it was a descendant */
    bool shell = false;        /* cmd.exe */
    bool has_children = false; /* a kept child, one it couldn't open, or this process */
    bool untracked = false;    /* a child not in the list: one it couldn't open, a newer one, or this process */
};
constexpr std::size_t kNoParent = static_cast<std::size_t>(-1);

/* The handles opened during a call, closed when it ends unless handed on. */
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
    bool root_shell = false;
    bool root_has_children = false;
    bool root_untracked = false;
};

using wk::core::Entry;

/* The programs a console runs in: never signaled as a descendant (see the top of the file). */
bool is_console_host(const wchar_t* exe) {
    return _wcsicmp(exe, L"conhost.exe") == 0 || _wcsicmp(exe, L"OpenConsole.exe") == 0;
}

constexpr std::size_t kLongestPath = 32768;

/* Whether `process` runs one of them. False if it has no image name to read, which a console host has. `path` is room
   for kLongestPath characters: the caller's, so that nothing here throws. */
bool runs_console_host(HANDLE process, std::vector<wchar_t>& path) {
    auto size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &size)) {
        return false;
    }
    const wchar_t* const slash = std::wcsrchr(path.data(), L'\\');
    return is_console_host(slash != nullptr ? slash + 1 : path.data());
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
            out.push_back(Entry{entry.th32ProcessID, entry.th32ParentProcessID, is_console_host(entry.szExeFile),
                                _wcsicmp(entry.szExeFile, L"cmd.exe") == 0});
        } while (Process32NextW(handle_, &entry));
        return true;
    }

private:
    HANDLE handle_;
};

/*
 * The start times of processes that can't be opened. Read once, when first asked for, so for one snapshot, and after
 * it: if a PID in the snapshot has been reused since, its new process started later still, and isn't taken for an older
 * one.
 */
class UnopenedStarts {
public:
    /* Whether `pid` is known to have started before its parent did: a child of an older process that had the parent's
       PID. */
    bool before_parent(DWORD pid, std::uint64_t parent_start) {
        if (!read_) {
            read_ = true;
            (void)wk::core::list_process_starts(starts_); /* empty if it fails: nothing is known */
        }
        return wk::core::started_before(starts_, pid, parent_start);
    }

private:
    std::vector<wk::core::ProcessStart> starts_;
    bool read_ = false;
};

/* Every process's parent and start time from before the first snapshot; none if Windows doesn't tell. */
class KnownStarts {
public:
    explicit KnownStarts(wk::core::ListStarts list) {
        std::vector<wk::core::ProcessStart> all;
        if (list(all)) {
            for (const wk::core::ProcessStart& start : all) {
                by_pid_.emplace(start.pid, start);
            }
        }
    }

    /* When `pid` started, if it was then a child of `parent_pid`; else 0. */
    std::uint64_t started(DWORD pid, DWORD parent_pid) const {
        const auto at = by_pid_.find(pid);
        return at != by_pid_.end() && at->second.parent_pid == parent_pid ? at->second.started : 0;
    }

    /* Adds to `list`, a snapshot taken later, the processes that exited in between: what they started may be in it. Not
       one whose PID a new child of the same parent has: only its start tells, once it is open. */
    void add_exited(std::vector<Entry>& list) const {
        std::unordered_map<DWORD, DWORD> parent_of;
        for (const Entry& entry : list) {
            parent_of.emplace(entry.pid, entry.parent_pid);
        }
        for (const auto& [pid, start] : by_pid_) {
            const auto at = parent_of.find(pid);
            if (at == parent_of.end() || at->second != start.parent_pid) { /* another parent: the PID was reused */
                list.push_back(Entry{pid, start.parent_pid, false, false, true});
            }
        }
    }

private:
    std::unordered_map<DWORD, wk::core::ProcessStart> by_pid_;
};

/*
 * Finds the target's descendants (see the top of the file). `nodes` gets every one opened, in the
 * order found (breadth first), with `kept` false for those the second snapshot dropped, and those that exited before
 * they could be opened, which have no handle. One pass over each snapshot: the children of each parent come from a map
 * built once.
 */
wk_status find_descendants(HANDLE target, OpenedNodes& opened, std::vector<std::uint32_t>& unopened,
                           wk::core::ListProcesses list, wk::core::ListStarts list_starts) {
    unopened.clear();
    const DWORD target_pid = GetProcessId(target);
    std::uint64_t target_start = 0;
    if (target_pid == 0 || !wk::core::process_start_time(target, target_start)) {
        return WK_ERR_INVALID_ARGUMENT; /* not a process handle, or no PROCESS_QUERY_LIMITED_INFORMATION */
    }
    const DWORD self = GetCurrentProcessId();
    std::uint64_t self_start = 0;
    const bool self_start_known = wk::core::process_start_time(GetCurrentProcess(), self_start);

    const KnownStarts known_starts(list_starts); /* before the snapshot: a process in both is then the same one */
    std::vector<Entry> first;
    if (!list(first)) {
        return WK_ERR_SYSTEM;
    }
    known_starts.add_exited(first);
    std::unordered_map<DWORD, std::vector<std::size_t>> children_of;
    for (std::size_t i = 0; i < first.size(); ++i) {
        children_of[first[i].parent_pid].push_back(i);
        if (first[i].pid == target_pid) {
            opened.root_shell = first[i].shell;
        }
    }

    UnopenedStarts first_starts;
    std::vector<Node>& nodes = opened.nodes;
    std::vector<std::uint64_t> starts;
    std::unordered_set<DWORD> found; /* held */
    std::unordered_set<DWORD> gone;  /* exited: apart, since a running process may have the PID by now */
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
        const auto mark_parent =
            [&] { /* a child left out of the list */
                  (parent_index == kNoParent ? opened.root_has_children : nodes[parent_index].has_children) = true;
                  (parent_index == kNoParent ? opened.root_untracked : nodes[parent_index].untracked) = true;
            };

        /* A process that exited, for what it started. `known`: when it started, from the list of starts. */
        const auto add_gone = [&](const Entry& entry, std::uint64_t known) {
            if (known >= parent_start && gone.count(entry.pid) == 0) {
                nodes.push_back(Node{nullptr, entry.pid, entry.parent_pid, parent_index, false, true});
                gone.insert(entry.pid);
                starts.push_back(known);
            }
        };

        const auto children = children_of.find(parent_pid);
        if (children == children_of.end()) {
            continue;
        }
        for (const std::size_t index : children->second) {
            const Entry entry = first[index];
            if (entry.pid == self) {
                /* Left out, but still a child; one started before the parent had an older process's PID. */
                if (!self_start_known || self_start >= parent_start) {
                    mark_parent();
                }
                continue;
            }
            if (entry.pid == parent_pid || entry.pid == 0 || entry.pid == target_pid || entry.console_host ||
                (!entry.exited && found.count(entry.pid) != 0)) {
                continue; /* found: parent PIDs that loop, which reused PIDs can make */
            }
            const std::uint64_t known = known_starts.started(entry.pid, parent_pid);
            HANDLE handle = entry.exited ? nullptr : OpenProcess(kDescendantAccess, FALSE, entry.pid);
            if (handle == nullptr) {
                if (!entry.exited && GetLastError() != ERROR_INVALID_PARAMETER) {
                    if (!first_starts.before_parent(entry.pid, parent_start)) {
                        unopened.push_back(entry.pid); /* it exists, but this process can't open it */
                        mark_parent();
                    }
                } else if (children_of.count(entry.pid) != 0) { /* exited: what it started */
                    if (known == 0) {
                        unopened.push_back(entry.pid); /* nothing shows whose it was, so what it started isn't known */
                    } else {
                        add_gone(entry, known);
                    }
                }
                continue;
            }
            std::uint64_t started = 0;
            if (!wk::core::process_start_time(handle, started) || started < parent_start) {
                CloseHandle(handle); /* a child of an older process that had the parent's PID */
                continue;
            }
            if (parent_index != kNoParent && nodes[parent_index].handle == nullptr && known != started) {
                CloseHandle(handle); /* its parent has exited, so that PID may have been another one's since */
                unopened.push_back(entry.pid);
                continue;
            }
            try {
                nodes.push_back(Node{handle, entry.pid, entry.parent_pid, parent_index, true, known == started, true,
                                     false, entry.shell, false});
            } catch (...) {
                CloseHandle(handle);
                throw;
            }
            found.insert(entry.pid);
            starts.push_back(started);
            if (known != 0 && known != started && children_of.count(entry.pid) != 0) {
                add_gone(entry, known); /* an earlier child of this parent had the PID */
            }
        }
    }

    /* A PID that two processes had is looked under twice: count each child once, and none that was opened after all. */
    std::unordered_set<DWORD> counted;
    std::erase_if(unopened, [&](DWORD pid) {
        return found.count(pid) != 0 || !counted.insert(pid).second;
    });

    if (nodes.empty()) {
        return WK_OK;
    }
    std::vector<Entry> second;
    if (!list(second)) {
        return WK_ERR_SYSTEM;
    }
    std::unordered_map<DWORD, std::size_t> in_second;
    for (std::size_t i = 0; i < second.size(); ++i) {
        in_second.emplace(second[i].pid, i);
    }
    for (Node& node : nodes) {
        const auto entry = in_second.find(node.pid);
        const bool same_parent = entry != in_second.end() && second[entry->second].parent_pid == node.parent_pid &&
                                 !second[entry->second].console_host;
        /* Parents come before their children, so a dropped parent is already marked. */
        const bool under = node.parent == kNoParent || nodes[node.parent].descendant;
        const bool under_unsure = node.parent != kNoParent && nodes[node.parent].unsure;
        /* Held, so gone from the list only by its exit; and with no handle, it had exited before. */
        const bool exited = node.handle == nullptr || entry == in_second.end();
        node.kept = node.handle != nullptr && same_parent && under;
        node.descendant = node.kept || (exited && node.known && under);
        node.unsure = !node.descendant && (under_unsure || (exited && under));
        if (under_unsure && same_parent) {
            unopened.push_back(node.pid); /* running, and maybe a descendant */
        }
        if (node.kept) {
            node.shell = second[entry->second].shell; /* taken after the open: the process held, not an earlier PID */
            (node.parent == kNoParent ? opened.root_has_children : nodes[node.parent].has_children) = true;
        }
    }
    /* A child started between the snapshots isn't signaled, but its parent has children all the same: a cmd.exe
       that just started one must still be skipped, or it asks "Terminate batch job?". */
    std::unordered_map<DWORD, std::size_t> kept_at;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].kept) {
            kept_at.emplace(nodes[i].pid, i);
        }
    }
    /* A child only if it started after the parent: a process can outlive its parent, whose PID is then reused. */
    UnopenedStarts second_starts;
    const auto started_after = [&second_starts](DWORD pid, std::uint64_t parent_start) {
        HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (handle == nullptr) {
            /* Exited: no child. Not known when it started: assume one. */
            return GetLastError() != ERROR_INVALID_PARAMETER && !second_starts.before_parent(pid, parent_start);
        }
        std::uint64_t started = 0;
        const bool known = wk::core::process_start_time(handle, started);
        CloseHandle(handle);
        return !known || started >= parent_start;
    };
    for (const Entry& entry : second) {
        if (entry.console_host || entry.pid == 0 || entry.pid == self || found.count(entry.pid) != 0) {
            continue;
        }
        if (entry.parent_pid == target_pid) {
            if (!opened.root_untracked && started_after(entry.pid, target_start)) {
                opened.root_has_children = opened.root_untracked = true;
            }
        } else if (const auto parent = kept_at.find(entry.parent_pid); parent != kept_at.end()) {
            Node& node = nodes[parent->second];
            if (!node.untracked && started_after(entry.pid, starts[parent->second])) {
                node.has_children = node.untracked = true;
            }
        }
    }
    return WK_OK;
}

wk_status open_descendants(HANDLE target, void** handles, std::uint32_t capacity, std::uint32_t* count,
                           std::uint32_t* unopened) {
    wk::core::Tree tree;
    const wk_status status = wk::core::walk_tree(target, tree);
    if (unopened != nullptr) {
        *unopened = static_cast<std::uint32_t>(tree.unopened.size());
    }
    if (status != WK_OK) {
        return status;
    }
    const auto found = static_cast<std::uint32_t>(tree.handles.size());
    *count = found;
    if (capacity == 0) {
        return WK_OK; /* only the count was asked for */
    }
    if (found > capacity) {
        return WK_ERR_BUFFER_TOO_SMALL; /* `count` says how many are needed; nothing is handed out */
    }
    for (std::uint32_t i = 0; i < found; ++i) {
        handles[i] = tree.handles[i];
        tree.handles[i] = nullptr; /* the caller's now */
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

#if defined(_WIN32)

bool wk::core::list_processes(std::vector<Entry>& out) {
    return Snapshot().read(out);
}

bool wk::core::has_running_child(void* process, ListProcesses list_all) {
    const DWORD pid = GetProcessId(static_cast<HANDLE>(process));
    std::uint64_t start = 0;
    std::vector<Entry> list;
    try {
        if (!list_all(list)) {
            return true;
        }
    } catch (...) { /* out of memory: called after a send, so say "running" rather than lose the results */
        return true;
    }
    if (pid == 0 || !wk::core::process_start_time(process, start)) {
        return true;
    }
    UnopenedStarts starts;
    for (const Entry& entry : list) {
        if (entry.parent_pid != pid || entry.pid == 0 || entry.console_host) {
            continue;
        }
        HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.pid);
        if (handle == nullptr) {
            if (GetLastError() != ERROR_INVALID_PARAMETER && !starts.before_parent(entry.pid, start)) {
                return true; /* there, but can't be looked at */
            }
            continue; /* exited since the snapshot, or older */
        }
        std::uint64_t started = 0;
        const bool known = wk::core::process_start_time(handle, started);
        const bool exited = WaitForSingleObject(handle, 0) == WAIT_OBJECT_0; /* a failed wait counts as running */
        CloseHandle(handle);
        if (!exited && (!known || started >= start)) { /* older: a child of an earlier process with this PID */
            return true;
        }
    }
    return false;
}

std::uint32_t wk::core::open_new_children(const std::vector<void*>& parents, const std::vector<void*>& known,
                                          void* root, std::vector<void*>& found, std::size_t room,
                                          std::vector<std::uint32_t>& unopened, ListProcesses list_all) {
    std::vector<Entry> list;
    if (!list_all(list)) {
        const DWORD error = GetLastError();
        return error != 0 ? error : ERROR_GEN_FAILURE;
    }
    std::unordered_map<DWORD, HANDLE> parent_of; /* held, so no other process has these PIDs */
    for (void* parent : parents) {
        parent_of.emplace(GetProcessId(parent), parent);
    }
    std::unordered_set<DWORD> skip{0, GetCurrentProcessId(), GetProcessId(root)};
    for (void* process : known) {
        skip.insert(GetProcessId(process));
    }
    unopened.reserve(unopened.size() + list.size()); /* no push_back below throws */
    std::vector<wchar_t> path(kLongestPath);
    const auto refused = [&](DWORD pid) {
        if (std::find(unopened.begin(), unopened.end(), pid) == unopened.end()) {
            unopened.push_back(pid);
        }
    };
    UnopenedStarts starts;
    for (const Entry& entry : list) {
        const auto parent = parent_of.find(entry.parent_pid);
        if (parent == parent_of.end() || entry.console_host || skip.count(entry.pid) != 0) {
            continue;
        }
        if (found.size() == room) {
            break;
        }
        HANDLE handle = OpenProcess(kDescendantAccess, FALSE, entry.pid);
        if (handle == nullptr) {
            const DWORD error = GetLastError();
            std::uint64_t parent_start = 0; /* if it can't be read: nothing is known to have started before it */
            (void)process_start_time(parent->second, parent_start);
            if (error != ERROR_INVALID_PARAMETER && !starts.before_parent(entry.pid, parent_start)) {
                refused(entry.pid);
            }
            continue; /* ERROR_INVALID_PARAMETER: it has exited since the snapshot */
        }
        /*
         * Asked of the handle, so no second snapshot is needed: the process held, not an earlier one with its PID,
         * must name that parent, have started in the parent's lifetime, and be no console host.
         */
        const std::uint32_t named = parent_pid(handle);
        const bool parent_over = target_exited(parent->second); /* before its exit time is read */
        std::uint64_t started = 0;
        std::uint64_t parent_started = 0;
        std::uint64_t parent_exited = 0;
        const bool readable = named != 0 && process_start_time(handle, started) &&
                              process_start_time(parent->second, parent_started, &parent_exited);
        if (readable && named == entry.parent_pid && started >= parent_started &&
            (!parent_over || started <= parent_exited) && !runs_console_host(handle, path)) {
            found.push_back(handle);
            continue;
        }
        if (!readable && !target_exited(handle)) {
            refused(entry.pid);
        }
        CloseHandle(handle);
    }
    return 0;
}

wk_status wk::core::walk_tree(void* target, Tree& tree, ListProcesses list, ListStarts list_starts) {
    OpenedNodes opened;
    const wk_status status = find_descendants(static_cast<HANDLE>(target), opened, tree.unopened, list, list_starts);
    if (status != WK_OK) {
        tree.unopened.clear(); /* no listing: no count of what it left out either */
        return status;
    }
    /* Room first, so no push_back below throws once a handle has left `opened`. */
    tree.handles.reserve(opened.nodes.size());
    tree.shell_with_children.reserve(opened.nodes.size());
    tree.untracked_children.reserve(opened.nodes.size());
    tree.parent.reserve(opened.nodes.size());
    std::vector<std::size_t> index_of(opened.nodes.size(), Tree::kExited); /* node -> handle index */
    /* Found breadth first, so backwards is deepest first. */
    for (auto node = opened.nodes.rbegin(); node != opened.nodes.rend(); ++node) {
        if (node->kept) {
            index_of[static_cast<std::size_t>(opened.nodes.rend() - node) - 1] = tree.handles.size();
            tree.handles.push_back(node->handle);
            node->handle = nullptr;
            tree.shell_with_children.push_back(node->shell && node->has_children);
            tree.untracked_children.push_back(node->untracked);
        }
    }
    /* A kept node's parent is kept too, or has exited (kExited). */
    for (const Node& node : opened.nodes) {
        if (node.kept) {
            tree.parent.push_back(node.parent == kNoParent ? Tree::kTarget : index_of[node.parent]);
        }
    }
    /* That was in found order; handles are in reverse found order. */
    std::reverse(tree.parent.begin(), tree.parent.end());
    tree.root_shell_with_children = opened.root_shell && opened.root_has_children;
    tree.root_untracked_children = opened.root_untracked;
    return WK_OK;
}

#endif

extern "C" {

wk_status WK_CALL wk_open_descendants(uint32_t pid, void** handles, uint32_t capacity, uint32_t* count,
                                      uint32_t* unopened) {
    clear_outputs(count, unopened);
    if (!wk::core::valid_pid(pid) || !arguments_ok(handles, capacity, count)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
#if defined(_WIN32)
    /* Held for the whole call, so the PID can't be given to another process while its children are found. */
    const HANDLE target = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (target == nullptr) {
        return wk::core::open_error_status(GetLastError());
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
    if (!arguments_ok(handles, capacity, count) || !wk::core::valid_handle(process)) {
        return WK_ERR_INVALID_ARGUMENT;
    }
#if defined(_WIN32)
    if (GetProcessId(static_cast<HANDLE>(process)) == 4) {
        return WK_ERR_INVALID_ARGUMENT; /* System, refused as its PID is */
    }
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
