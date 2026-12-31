#ifndef WK_CORE_DESCENDANTS_HPP
#define WK_CORE_DESCENDANTS_HPP

#include <cstdint>
#include <vector>

#include "process_util.hpp"
#include "windows_kill.h"

namespace wk::core {

/*
 * A process's descendants, found as wk_open_descendants finds them (see descendants.cpp), with what
 * wk_send_tree needs to know about each, from the same walk. The handles are the Tree's: closed with it
 * unless taken (set to nullptr).
 */
struct Tree {
    std::vector<void*> handles; /* deepest first */
    /* Per handle: a cmd.exe with children, which asks "Terminate batch job (Y/N)?" on Ctrl+C or Ctrl+Break. */
    std::vector<bool> shell_with_children;
    bool root_shell_with_children = false; /* the same for the target itself */
    /* Per handle: it has a child not in `handles` (one it couldn't open, or one started during the walk). */
    std::vector<bool> untracked_children;
    bool root_untracked_children = false;
    /* Per handle: the index in `handles` of its parent, kTarget for the target's own children, or kExited when its
       parent exited during the walk. */
    std::vector<std::size_t> parent;
    static constexpr std::size_t kTarget = static_cast<std::size_t>(-1);
    static constexpr std::size_t kExited = static_cast<std::size_t>(-2);
    /* The PIDs of descendants it couldn't open, or couldn't tell from another process, or tell what they started. */
    std::vector<std::uint32_t> unopened;

    Tree() = default;
    ~Tree();
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;
    Tree(Tree&&) = delete;
    Tree& operator=(Tree&&) = delete;
};

/* A process in a snapshot. */
struct Entry {
    std::uint32_t pid;
    std::uint32_t parent_pid;
    bool console_host;
    bool shell;
    bool exited = false; /* the walk's own: in the list of starts, and gone from the snapshot after it */
};

/* Fills `out` with every process; false if they couldn't be listed. The functions below take one, so that a unit test
   can give a parent PID that Windows has reused, which it can't bring about. */
using ListProcesses = bool (*)(std::vector<Entry>& out);
bool list_processes(std::vector<Entry>& out);

/* list_process_starts, or a unit test's own, as for ListProcesses. */
using ListStarts = bool (*)(std::vector<ProcessStart>& out);

/* Fills `tree` for `target` (a process handle with PROCESS_QUERY_LIMITED_INFORMATION). Windows only. */
wk_status walk_tree(void* target, Tree& tree, ListProcesses list = list_processes,
                    ListStarts list_starts = list_process_starts);

/* Whether `process` has a running child now (one started after it), from a fresh snapshot; true when that
   can't be told. Windows only. */
bool has_running_child(void* process, ListProcesses list = list_processes);

/*
 * One look for children that `parents` (held handles) started since they were listed: each running one that isn't in
 * `known` (held handles), the process `root` or this process is opened, checked and added to `found`, up to `room`
 * handles in all, which the caller has reserved and closes. One that can't be opened, or not told from another
 * process, has its PID added to `unopened`, once. Returns 0, or the Win32 error that kept it from looking. Throws
 * std::bad_alloc, with nothing added. Windows only.
 */
std::uint32_t open_new_children(const std::vector<void*>& parents, const std::vector<void*>& known, void* root,
                                std::vector<void*>& found, std::size_t room, std::vector<std::uint32_t>& unopened,
                                ListProcesses list = list_processes);

/*
 * wk_tree_result.ok for a finished call: t as filled (status, count, unopened, entry_size), and its entries (NULL when
 * there are none). Defined in wait.cpp.
 */
std::uint32_t tree_ok(const wk_tree_result& t, const wk_process_result* entries);

} // namespace wk::core

#endif
