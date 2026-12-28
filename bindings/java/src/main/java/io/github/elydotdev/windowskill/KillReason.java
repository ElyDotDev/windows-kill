package io.github.elydotdev.windowskill;

/** Why no method could deliver the signal. */
public enum KillReason {
    /**
     * No reason given, or one this version doesn't know: {@link WindowsKillException#reasonCode()} and {@link
     * MethodCheck#reasonCode()} keep its number.
     */
    NONE,
    /** The signal or target isn't handled by any enabled method. */
    NOT_SUPPORTED,
    /** An opt-in is missing ({@link KillOptions#allowConsoleWide()}). */
    FLAG_REQUIRED,
    /** A helper program is missing next to the library, or can't start. */
    HELPER_MISSING,
    /** This process shares the target's console. */
    SHARED_CONSOLE,
    /** The target has no top-level window to close. */
    NO_WINDOW,
    /** A helper next to the library is from another version. */
    HELPER_MISMATCH,
    /** Other processes share the target's console ({@link KillOptions#allowConsoleWide()}). */
    OTHERS_ON_CONSOLE,
    /** The Ctrl handler routine is not at the same address in the target. */
    ROUTINE_MISMATCH,
    /**
     * {@link Signal#TERM} found no window, and the target runs in another session (sent from a service, SSH or a
     * scheduled task in session 0), whose windows can't be reached from this one. Added in 4.0.0-beta.23; before,
     * {@link #NO_WINDOW}.
     */
    OTHER_SESSION;

    static KillReason of(int reason) {
        return reason > 0 && reason < values().length ? values()[reason] : NONE;
    }
}
