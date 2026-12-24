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
    SYSTEM;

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
            default:
                return SYSTEM; // new statuses are only errors
        }
    }
}
