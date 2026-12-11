package io.github.elydotdev.windowskill;

/** What to send. */
public enum Signal {
    /** Ctrl+Break (CTRL_BREAK_EVENT). */
    BREAK(1),
    /** Ctrl+C (CTRL_C_EVENT). */
    INT(2),
    /** The console close event, as when the target's console window is closed; to the target only. */
    CLOSE(3),
    /** Ends the process at once (TerminateProcess), with no cleanup. Its children keep running. */
    KILL(9),
    /**
     * Asks the program to close: WM_CLOSE to its windows, or the close event for a console program without one. It
     * may refuse: the outcome is then {@link KillOutcome#requested()}.
     */
    TERM(15);

    final int value;

    Signal(int value) {
        this.value = value;
    }
}
