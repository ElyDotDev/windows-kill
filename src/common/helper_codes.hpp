#ifndef WK_COMMON_HELPER_CODES_HPP
#define WK_COMMON_HELPER_CODES_HPP

#include <cstdint>

/*
 * Shared by the library and wk-helper. Keep the values in sync with nothing else: these are the
 * only definitions.
 */
namespace wk::common {

/* Win32 error codes the library reports. */
constexpr std::uint32_t kWinErrorAccessDenied = 5; /* ERROR_ACCESS_DENIED */
constexpr std::uint32_t kWinErrorTimeout = 1460;   /* ERROR_TIMEOUT */

/*
 * Helper exit codes.
 *
 * Every code the helper exits with is one of its own: exact values, or a marked range whose low
 * half holds a Win32 error and is never 0. The library decodes only these, and anything else (0, 1,
 * a bare Win32 error, a crash code) as Unknown, so the chain stops. That covers a helper ended from
 * outside (taskkill /F and Task Manager exit with 1, a closed job, the library's own timeout): it
 * may already have sent the signal, and sending again could deliver it twice.
 *
 * Why the helper's codes can't come from anything else: it runs only its own code and Windows, and
 * nothing in it raises an exception whose code starts with 0xFFF. Crashes end it with 0xC... codes,
 * and an unhandled C++ exception with 0xE06D7363.
 *
 * Two things never change, in any version: kHelperProtocolMismatch (0xFFFF0004), and the protocol
 * version as the first argument. They are how an old helper and a new library tell each other apart.
 *
 *   0xFFFB0000          sent (kHelperSent)
 *   0xFFFB0001          sent, but another process joined the console meanwhile (target-only console
 *                       mode) and may have received it too (kHelperSentOthersJoined)
 *   0xFFFC0000 | err    an error before anything was sent (helper_error_code)
 *   0xFFFD0000 | err    a close was sent, but the process could not be ended (helper_end_failure_code)
 *   0xFFFE0000 | err    AttachConsole failed; nothing sent (helper_attach_failure_code)
 *   0xFFFF0001          the caller shares the target's console; nothing sent
 *   0xFFFF0004          protocol version mismatch; nothing sent (fixed forever)
 *   0xFFFF0005          others share the target's console (target-only mode); nothing sent
 *   0xFFFF0006          CtrlRoutine is elsewhere in the target; nothing sent
 * Other 0xFFFB.... and 0xFFFF.... values are not the helper's, and decode as Unknown.
 */
constexpr std::uint32_t kHelperSent = 0xFFFB0000u;
constexpr std::uint32_t kHelperSentOthersJoined = 0xFFFB0001u;

constexpr std::uint32_t kHelperErrorBase = 0xFFFC0000u;
constexpr std::uint32_t kHelperEndFailedBase = 0xFFFD0000u;
constexpr std::uint32_t kHelperAttachFailedBase = 0xFFFE0000u;

/* ERROR_GEN_FAILURE: written for an error whose low 16 bits are 0, so a marked code never holds 0. */
constexpr std::uint32_t kWinErrorGenFailure = 31;

/*
 * The low half of a marked code: the Win32 error, or kWinErrorGenFailure when its low 16 bits are 0
 * (an HRESULT-style value such as 0x80070000, or 0 itself). The bits above 16 are lost either way;
 * Win32 errors fit in 16 bits.
 */
constexpr std::uint32_t marked_low_half(std::uint32_t win32_error) {
    const std::uint32_t low = win32_error & 0xFFFFu;
    return low != 0 ? low : kWinErrorGenFailure;
}

constexpr std::uint32_t helper_error_code(std::uint32_t win32_error) {
    return kHelperErrorBase | marked_low_half(win32_error);
}
constexpr std::uint32_t helper_end_failure_code(std::uint32_t win32_error) {
    return kHelperEndFailedBase | marked_low_half(win32_error);
}
constexpr std::uint32_t helper_attach_failure_code(std::uint32_t win32_error) {
    return kHelperAttachFailedBase | marked_low_half(win32_error);
}

/* True if `code` is in the range `base` with a non-zero low half (the helper never writes 0 there). */
constexpr bool in_marked_range(std::uint32_t code, std::uint32_t base) {
    return (code & 0xFFFF0000u) == base && (code & 0xFFFFu) != 0;
}

/* Helper exit code: the caller shares the target's console, so the event would reach the caller too. */
constexpr std::uint32_t kHelperSharedConsole = 0xFFFF0001u;

/* 0xFFFF0002 was kHelperNoCloseWindow (the close mode, removed before 4.0). Not reused. */

/*
 * Exit code run_helper reports when it cannot tell what the helper did: the helper timed out and
 * was ended, or its exit code could not be read. It may already have sent the signal, so the
 * caller must not try another method.
 */
constexpr std::uint32_t kHelperOutcomeUnknown = 0xFFFF0003u;

/*
 * The library/helper protocol version: the first argument of every helper run. A helper refuses a
 * version other than its own with kHelperProtocolMismatch before doing anything, so a stale helper
 * left next to a newer library fails visibly instead of misreading the arguments. Bump it whenever
 * the arguments or exit codes change meaning.
 */
constexpr unsigned kHelperProtocol =
    4; /* 2: kHelperRoutineMismatch. 3: every exit code marked. 4: kHelperEventShutdown */

/*
 * The first argument that runs windows-kill.exe as its own native helper: the helper's arguments
 * follow it, protocol version first. Not a documented option of the command-line tool.
 */
constexpr char kHelperModeArgumentNarrow[] = "--wk-helper";
constexpr wchar_t kHelperModeArgument[] = L"--wk-helper";

/* Helper exit code: the helper doesn't speak the library's protocol version. Nothing was sent. */
constexpr std::uint32_t kHelperProtocolMismatch = 0xFFFF0004u;

/*
 * Helper exit code (console mode): processes other than the target share its console, so the event
 * would reach them too. Nothing was sent. The console-wide mode allows it.
 */
constexpr std::uint32_t kHelperOthersOnConsole = 0xFFFF0005u;

/*
 * Helper exit code (kernel32 mode): the target doesn't have the helper's CtrlRoutine code at the
 * same address (it loads kernelbase.dll elsewhere), so no thread was started. Nothing was sent.
 */
constexpr std::uint32_t kHelperRoutineMismatch = 0xFFFF0006u;

/* How long the helper stays attached after generating a Ctrl event, so the event is delivered first. */
constexpr unsigned kEventDeliveryMs = 50;

/* How long the library waits for a helper process before ending it and reporting a timeout. */
constexpr unsigned kHelperTimeoutMs = 10000;

/* STATUS_CONTROL_C_EXIT: the exit code Windows gives a process ended by a console control event. */
constexpr std::uint32_t kStatusControlCExit = 0xC000013Au;

/*
 * The <ctrl_event> argument of wk-helper. These are the helper's own codes, not the Windows
 * CTRL_*_EVENT values, so callers map signals to them explicitly. 0 is Ctrl+C, 1 is Ctrl+Break
 * (every mode). kernel32 mode also takes 2, the close event, and 3, the close event followed by a
 * wait for the handler for the milliseconds given as a fifth argument, then ending the process
 * (wk_options.close_end_ms). And 4, the shutdown event (protocol 4).
 */
constexpr unsigned kHelperEventCtrlC = 0;
constexpr unsigned kHelperEventBreak = 1;
constexpr unsigned kHelperEventClose = 2;

constexpr unsigned kHelperEventCloseAndEnd = 3;
constexpr unsigned kHelperEventShutdown = 4;

} // namespace wk::common

#endif
