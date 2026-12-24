#include "helper_outcome.hpp"

#include "../common/helper_codes.hpp"

namespace wk::core {

using namespace wk::common;

namespace {

/* NTSTATUS codes the loader ends a process with before its entry point runs. */
constexpr std::uint32_t kStatusDllNotFound = 0xC0000135u;
constexpr std::uint32_t kStatusEntryPointNotFound = 0xC0000139u;
constexpr std::uint32_t kStatusInvalidImageFormat = 0xC000007Bu;
constexpr std::uint32_t kStatusDllInitFailed = 0xC0000142u;

} // namespace

Outcome helper_run_outcome(const HelperResult& run) {
    if (!run.launched) {
        /*
         * Not found (2), a bad helper folder (3), a damaged file (193), blocked by AppLocker or Software Restriction
         * (1260) or by WDAC (4551), denied (5): the helper can't start, and nothing reached the target. The error stays
         * in win32_error, but is never read as the target's (an ACCESS_DENIED here isn't WK_ERR_PERMISSION).
         */
        return {Attempt::NotAttempted, run.launch_error, WK_REASON_HELPER_MISSING};
    }

    /*
     * Only the helper's own codes are decoded (see helper_codes.hpp): exact values, or a marked range
     * with a non-zero low half. Anything else, including 0, 1 and a bare Win32 error, means the
     * helper didn't finish on its own (ended from outside, crashed) and may already have sent the
     * signal, so it is Unknown and the chain stops.
     */
    const std::uint32_t code = run.exit_code;
    if (code == kHelperOutcomeUnknown) {
        /* Timed out, or the exit code could not be read; launch_error says which. */
        return {Attempt::Unknown, run.launch_error};
    }
    if (code == kHelperSent) {
        return {Attempt::Delivered, 0};
    }
    if (code == kHelperSentOthersJoined) {
        Outcome sent{Attempt::Delivered, 0};
        sent.notes = WK_NOTE_OTHERS_MAY_HAVE_RECEIVED;
        return sent;
    }
    if (code == kHelperSharedConsole) {
        /* Sending would also signal the caller. Nothing was sent. */
        return {Attempt::NotAttempted, 0, WK_REASON_SHARED_CONSOLE};
    }
    if (code == kHelperOthersOnConsole) {
        return {Attempt::NotAttempted, 0, WK_REASON_OTHERS_ON_CONSOLE};
    }
    if (code == kHelperProtocolMismatch) {
        return {Attempt::NotAttempted, 0, WK_REASON_HELPER_MISMATCH};
    }
    if (code == kHelperRoutineMismatch) {
        return {Attempt::NotAttempted, 0, WK_REASON_ROUTINE_MISMATCH};
    }
    if (in_marked_range(code, kHelperErrorBase)) {
        /* An error before anything was sent: the next method may run. */
        return {Attempt::Failed, code & 0xFFFFu};
    }
    if (in_marked_range(code, kHelperAttachFailedBase)) {
        Outcome failed{Attempt::Failed, code & 0xFFFFu};
        failed.not_attached = true;
        return failed;
    }
    if (in_marked_range(code, kHelperEndFailedBase)) {
        /* Delivered; only ending the process afterwards failed. Not a failure, or it would be sent twice. */
        Outcome sent{Attempt::Delivered, code & 0xFFFFu};
        sent.notes = WK_NOTE_PROCESS_NOT_ENDED;
        return sent;
    }
    switch (code) {
        /* The loader ended the helper before wmain ran (a missing runtime DLL, say): nothing was sent. */
        case kStatusDllNotFound:
        case kStatusEntryPointNotFound:
        case kStatusInvalidImageFormat:
        case kStatusDllInitFailed:
            return {Attempt::NotAttempted, code, WK_REASON_HELPER_MISSING};
        default:
            break;
    }
    /* Not one of the helper's codes: it was ended or crashed, possibly after sending. */
    return {Attempt::Unknown, code};
}

Outcome helper_present(HelperProgram program) {
    const std::uint32_t error = missing_helper_error(program);
    return error == 0 ? Outcome{Attempt::Delivered, 0} : helper_run_outcome(HelperResult{false, error, 0});
}

} // namespace wk::core
