#ifndef WK_CORE_MATCHING_HPP
#define WK_CORE_MATCHING_HPP

#include <cstdint>
#include <vector>

#include "windows_kill.h"

#if defined(_WIN32)
#  include "../common/unique_handle.hpp"
#endif

namespace wk::core {

/* This process and its ancestors, as wk_open_matching finds them (see matching.cpp). */
struct Ancestry {
    std::vector<std::uint32_t> pids; /* this process, its parent, that one's parent, ... */
    bool unknown = false;            /* the walk ended at a parent that has exited, above an MSYS2 or Cygwin program */
};

/* Fills `out`. Off Windows, only this process's own PID. Throws std::bad_alloc. */
void read_ancestry(Ancestry& out);

/* wk_open_matching's argument rules for `match`, copied into `out` at this library's size; false: invalid. */
bool valid_match(const wk_match* match, wk_match& out);

#if defined(_WIN32)
/*
 * The search for a valid_match `match`: `found` gets the matches' handles, in the order found, and `unopened` the count
 * wk_open_matching gives. More than one without WK_MATCH_ALL is WK_ERR_SEVERAL_MATCHES, with `found` still filled;
 * any other error leaves both empty. `error`: for WK_ERR_PROTECTED_MATCH, why Windows couldn't say whether a match is
 * critical, else 0. Throws std::bad_alloc.
 */
wk_status find_matching(const wk_match& match, std::vector<wk::common::UniqueHandle>& found, std::uint32_t& unopened,
                        std::uint32_t& error);
#endif

} // namespace wk::core

#endif
