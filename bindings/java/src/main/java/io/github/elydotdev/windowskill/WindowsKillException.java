package io.github.elydotdev.windowskill;

/**
 * A signal that wasn't sent, or a tree that couldn't be listed. With status {@code SYSTEM} the signal may have been sent
 * all the same: the {@link #result()}'s {@link KillResult#method()} is then the method whose outcome is unknown (its
 * helper timed out, say), and sending again could signal the process twice. With a null method, nothing was sent.
 */
public final class WindowsKillException extends RuntimeException {
    private static final long serialVersionUID = 1L;

    private final KillStatus status;
    private final long pid;
    private final KillReason reason;
    private final int reasonCode;
    private final int win32Error;
    private final KillResult result;

    WindowsKillException(int status, long pid, int reason, int win32Error, KillResult result) {
        super(describe(status, pid, reason, win32Error));
        this.status = KillStatus.of(status);
        this.pid = pid;
        this.reason = KillReason.of(reason);
        this.reasonCode = reason;
        this.win32Error = win32Error;
        this.result = result;
    }

    private static String describe(int status, long pid, int reason, int win32Error) {
        if (status == KillStatus.SEVERAL_MATCHES_VALUE) {
            return "windows-kill: several processes match; nothing was sent (ProcessMatch.all signals all of them)";
        }
        WkNative.Wk lib = WkNative.lib();
        StringBuilder text = new StringBuilder("windows-kill: ").append(lib.wk_status_string(status));
        if (pid != 0) {
            text.append(" (pid ").append(pid).append(')');
        }
        if (reason != 0) {
            text.append(": ").append(lib.wk_reason_string(reason));
        }
        if (win32Error != 0) {
            text.append(" (Windows error ").append(win32Error & 0xFFFFFFFFL).append(')');
        }
        return text.toString();
    }

    /** Why it failed. */
    public KillStatus status() {
        return status;
    }

    /** The process, 0 if none. */
    public long pid() {
        return pid;
    }

    /** Why no method could deliver it. */
    public KillReason reason() {
        return reason;
    }

    /**
     * The library's number for {@link #reason()}, also for a reason this version doesn't know, which {@link #reason()}
     * gives as {@link KillReason#NONE}. Added in 4.0.0-beta.23.
     */
    public int reasonCode() {
        return reasonCode;
    }

    /** The Windows error behind it, 0 if none. */
    public int win32Error() {
        return win32Error;
    }

    /**
     * What else is known about the process: for a stopped service whose status then couldn't be read, {@link
     * KillResult#forced()} tells whether its process was ended; {@link KillResult#ctrlCIgnored()} is set for a {@link
     * Signal#INT} that failed too. Null for a tree that couldn't be listed, and for {@code exists}. Added in
     * 4.0.0-beta.21.
     */
    public KillResult result() {
        return result;
    }
}
