package io.github.elydotdev.windowskill;

/** What a traced attempt came to ({@link TraceEvent#outcome()}). Added in 4.0.0-beta.22. */
public enum TraceOutcome {
    /** The signal was sent, or this attempt ended the process. */
    DELIVERED,
    /** The method doesn't apply here, or lacks what it needs; nothing was sent. */
    NOT_ATTEMPTED,
    /** It was tried and failed: nothing was sent, or it didn't end the process. */
    FAILED,
    /** Asked for, but the target may still refuse (as {@link KillResult#requested()}). */
    REQUESTED,
    /** A helper's outcome is unknown: the signal may have been sent. */
    UNKNOWN;

    static TraceOutcome of(int outcome) {
        return outcome >= 0 && outcome < values().length ? values()[outcome] : UNKNOWN;
    }
}
