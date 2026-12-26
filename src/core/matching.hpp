#ifndef WK_CORE_MATCHING_HPP
#define WK_CORE_MATCHING_HPP

#include <cstdint>
#include <vector>

#include "windows_kill.h"

namespace wk::core {

/* This process and its ancestors, as wk_open_matching finds them (see matching.cpp). */
struct Ancestry {
    std::vector<std::uint32_t> pids; /* this process, its parent, that one's parent, ... */
    bool unknown = false;            /* the walk ended at a parent that has exited, above an MSYS2 or Cygwin program */
};

/* Fills `out`. Off Windows, only this process's own PID. Throws std::bad_alloc. */
void read_ancestry(Ancestry& out);

/*
 * The refusals of wk_open_matching for PIDs given some other way (the command line's `-`, PIDs from stdin):
 * WK_ERR_ANCESTORS_UNKNOWN unless `flags` has WK_MATCH_ALLOW_UNKNOWN_ANCESTORS, WK_ERR_PROTECTED_MATCH if one of them
 * is this process, an ancestor of it, 0 or 4, otherwise WK_OK. No handle is needed for this: an ancestor started
 * before this process and still runs, so its PID can't name another process meanwhile. Throws std::bad_alloc.
 */
wk_status check_not_protected(const std::vector<std::uint32_t>& pids, std::uint32_t flags);

} // namespace wk::core

#endif
