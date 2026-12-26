package io.github.elydotdev.windowskill;

/** What {@link ProcessKiller#explain(long, Signal, KillOptions)} says of one method. Added in 4.0.0-beta.22. */
public enum KillCheck {
    /** Not enabled for this send, or the process couldn't be opened. */
    NOT_TRIED,
    /** Nothing seen would stop it. */
    PASSED,
    /** The same, but only the attempt tells whether it works. */
    UNSURE,
    /** It would not send: {@link MethodCheck#reason()} or {@link MethodCheck#win32Error()} says why. */
    REFUSED;

    static KillCheck of(int check) {
        return check >= 0 && check < REFUSED.ordinal() ? values()[check] : REFUSED;
    }
}
