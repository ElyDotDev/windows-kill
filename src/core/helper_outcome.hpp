/*
 * Maps one wk-helper run (launch result and exit code) to an attempt outcome. Every method that
 * runs the helper uses this one decoder, so "was anything sent?" is decided in one place.
 * Portable: the helper only runs on Windows, but the mapping is plain logic, so Linux unit tests
 * check it directly.
 */
#ifndef WK_CORE_HELPER_OUTCOME_HPP
#define WK_CORE_HELPER_OUTCOME_HPP

#include <cstdint>

#include "dispatch.hpp"
#include "process_util.hpp"

namespace wk::core {

/*
 * The decoding order (codes in helper_codes.hpp):
 *   1. not launched: helper missing (NotAttempted) or a launch error (Failed); nothing was sent;
 *   2. kHelperOutcomeUnknown (timed out, or no exit code): Unknown;
 *   3. the helper's exact codes: sent, sent with others joined, shared console, others on console,
 *      protocol mismatch, routine mismatch;
 *   4. the marked ranges: error before sending (Failed), attach failed (Failed, not attached),
 *      close sent but the process not ended (Delivered, WK_NOTE_PROCESS_NOT_ENDED);
 *   5. a loader failure before wmain (STATUS_DLL_NOT_FOUND and the like): NotAttempted,
 *      WK_REASON_HELPER_MISSING;
 *   6. anything else, 0, 1 and bare Win32 errors included (a crash, STATUS_CONTROL_C_EXIT, ended
 *      from outside): it may have sent, so the outcome is Unknown and the chain stops. win32_error
 *      carries the exit code.
 */
Outcome helper_run_outcome(const HelperResult& run);

/*
 * For an explanation, which starts no helper: Delivered if the helper's file is there, otherwise what a send reports
 * for one that can't be started. A send doesn't look first: the start itself tells.
 */
Outcome helper_present(HelperProgram program);

} // namespace wk::core

#endif
