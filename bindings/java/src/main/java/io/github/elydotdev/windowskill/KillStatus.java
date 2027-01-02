package io.github.elydotdev.windowskill;

/** Why a call failed. */
public enum KillStatus {
    /** A bad PID, signal or option: nothing was sent. */
    INVALID_ARGUMENT,
    /** No such process. */
    NO_SUCH_PROCESS,
    /** Access denied. */
    PERMISSION,
    /** The target has no console the console methods can reach. */
    NOT_ATTACHED,
    /** Every enabled method failed before delivering; {@link WindowsKillException#reason()} says why. */
    METHOD_UNAVAILABLE,
    /**
     * An unexpected Windows error ({@link WindowsKillException#win32Error()}), or a status this version doesn't know.
     * The signal may have been sent: see {@link WindowsKillException}.
     */
    SYSTEM,
    /**
     * A search ({@link ProcessKiller#find}) matched this process, one that started it, or PID 0 or 4; or a search, a send
     * or a tree has a critical system process in it (see {@link KillOptions#allowCritical()}; since 4.0.0-beta.27).
     * Nothing was found or sent. Added in 4.0.0-beta.24.
     */
    PROTECTED_MATCH,
    /**
     * A search can't tell who started this process (Git Bash), so a match could be one of them; nothing was found or
     * sent (see {@link ProcessMatch#allowUnknownAncestors}). Added in 4.0.0-beta.24.
     */
    ANCESTORS_UNKNOWN,
    /**
     * {@link ProcessKiller#killMatching} found several processes and {@link ProcessMatch#all} isn't set; nothing was
     * sent. Added in 4.0.0-beta.24.
     */
    SEVERAL_MATCHES;

    static KillStatus of(int status) {
        switch (status) {
            case 1:
                return INVALID_ARGUMENT;
            case 2:
                return NO_SUCH_PROCESS;
            case 3:
                return PERMISSION;
            case 4:
                return NOT_ATTACHED;
            case 5:
                return METHOD_UNAVAILABLE;
            case 10:
                return PROTECTED_MATCH;
            case 11:
                return ANCESTORS_UNKNOWN;
            case 12:
                return SEVERAL_MATCHES;
            default:
                return SYSTEM; // new statuses are only errors
        }
    }
}
