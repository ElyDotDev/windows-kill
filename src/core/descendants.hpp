#ifndef WK_CORE_DESCENDANTS_HPP
#define WK_CORE_DESCENDANTS_HPP

#include <cstdint>
#include <vector>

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
    /* Per handle: the index in `handles` of its parent, or kTarget for the target's own children. */
    std::vector<std::size_t> parent;
    static constexpr std::size_t kTarget = static_cast<std::size_t>(-1);
    std::uint32_t unopened = 0;

    Tree() = default;
    ~Tree();
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;
    Tree(Tree&&) = delete;
    Tree& operator=(Tree&&) = delete;
};

/* Fills `tree` for `target` (a process handle with PROCESS_QUERY_LIMITED_INFORMATION). Windows only. */
wk_status walk_tree(void* target, Tree& tree);

/* Whether `process` has a running child now (one started after it), from a fresh snapshot; true when that
   can't be told. Windows only. */
bool has_running_child(void* process);

} // namespace wk::core

#endif
