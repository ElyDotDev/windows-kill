package io.github.elydotdev.windowskill;

/**
 * One line of the debug trace ({@link KillOptions#trace}), as the function given to {@link
 * ProcessKiller#setTrace} gets it: an attempt with one method, a forced end, a cmd.exe ended at its question, or a
 * service stop. The C header's {@code wk_trace_event} says what each field holds for each. Added in 4.0.0-beta.22.
 */
public final class TraceEvent {
    private final long pid;
    private final Signal signal;
    private final Method method;
    private final TraceOutcome outcome;
    private final int win32Error;
    private final boolean othersMayHaveReceived;
    private final boolean processNotEnded;
    private final String text;

    TraceEvent(WkNative.TraceEvent e) {
        pid = e.pid & 0xFFFFFFFFL;
        signal = Signal.of(e.signal);
        method = Method.of(e.method);
        outcome = TraceOutcome.of(e.outcome);
        win32Error = e.win32Error;
        othersMayHaveReceived = (e.notes & WkNative.NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0;
        processNotEnded = (e.notes & WkNative.NOTE_PROCESS_NOT_ENDED) != 0;
        text = e.text == null ? "" : e.text.getString(0, "UTF-8");
    }

    /** The process this attempt was for: in a tree, that entry's; for a service, its process, or 0 if it has none. */
    public long pid() {
        return pid;
    }

    /** What this attempt was to send; null for a service stop, which sends none. */
    public Signal signal() {
        return signal;
    }

    /** The method: {@link Method#TERMINATE} for a forced end, {@link Method#SERVICE} for a service stop. */
    public Method method() {
        return method;
    }

    /** What the attempt came to. */
    public TraceOutcome outcome() {
        return outcome;
    }

    /** The attempt's own Windows error, 0 if none is known. */
    public int win32Error() {
        return win32Error;
    }

    /** As {@link KillResult#othersMayHaveReceived()}, for this attempt alone. */
    public boolean othersMayHaveReceived() {
        return othersMayHaveReceived;
    }

    /** As {@link KillResult#processNotEnded()}, for this attempt alone. */
    public boolean processNotEnded() {
        return processNotEnded;
    }

    /** The line stderr would get, without its end. For people to read: its words can change in any release. */
    public String text() {
        return text;
    }

    @Override
    public String toString() {
        return text;
    }
}
