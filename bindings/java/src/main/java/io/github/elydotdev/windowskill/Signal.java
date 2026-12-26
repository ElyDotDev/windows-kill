package io.github.elydotdev.windowskill;

/** What to send. */
public enum Signal {
    /** Ctrl+Break (CTRL_BREAK_EVENT). */
    BREAK(21),
    /** Ctrl+C (CTRL_C_EVENT). */
    INT(2),
    /** The console close event, as when the target's console window is closed; to the target only. */
    CLOSE(0x101),
    /**
     * The shutdown event (CTRL_SHUTDOWN_EVENT), as when Windows shuts down or a Windows container stops; to the target
     * only. A JVM runs its shutdown hooks; .NET apps on the Generic Host stop gracefully. A program without a handler
     * for it is ended. Added in 4.0.0-beta.14.
     */
    SHUTDOWN(0x102),
    /** Ends the process at once (TerminateProcess), with no cleanup. Its children keep running. */
    KILL(9),
    /**
     * Asks the program to close: WM_CLOSE to its windows, or the close event for a console program without one. It
     * may refuse: the outcome is then {@link KillResult#requested()}.
     */
    TERM(15);

    final int value;

    Signal(int value) {
        this.value = value;
    }

    /** The signal of the library's number, or null for none (a service stop's trace line). */
    static Signal of(int value) {
        for (Signal s : values()) {
            if (s.value == value) {
                return s;
            }
        }
        return null;
    }
}
