package io.github.elydotdev.windowskill;

/** One method's check in a {@link KillExplanation}. Added in 4.0.0-beta.22. */
public final class MethodCheck {
    private final KillCheck check;
    private final KillReason reason;
    private final int win32Error;

    MethodCheck(WkNative.MethodCheck c) {
        check = KillCheck.of(c.check);
        reason = KillReason.of(c.reason);
        win32Error = c.win32Error;
    }

    /** What the check found. */
    public KillCheck check() {
        return check;
    }

    /** {@link KillCheck#REFUSED}: why, unless {@link #win32Error()} says it. */
    public KillReason reason() {
        return reason;
    }

    /** {@link KillCheck#REFUSED}: the Windows error, such as 5 (access denied); 0 if none. */
    public int win32Error() {
        return win32Error;
    }

    @Override
    public String toString() {
        return "MethodCheck{check=" + check + ", reason=" + reason + ", win32Error=" + win32Error + "}";
    }
}
