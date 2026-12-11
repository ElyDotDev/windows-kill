package io.github.elydotdev.windowskill;

/** What happened to a process the signal reached. */
public final class KillOutcome {
    private final long pid;
    private final Method method;
    private final boolean requested;
    private final Boolean exited;
    private final boolean forced;
    private final boolean othersMayHaveReceived;
    private final boolean processNotEnded;

    KillOutcome(WkNative.ProcessResult r) {
        pid = r.pid & 0xFFFFFFFFL;
        method = Method.of(r.methodUsed);
        requested = r.status == WkNative.STATUS_REQUESTED;
        exited = exited(r);
        forced = r.forced != 0;
        othersMayHaveReceived = (r.notes & WkNative.NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0;
        processNotEnded = (r.notes & WkNative.NOTE_PROCESS_NOT_ENDED) != 0;
    }

    static Boolean exited(WkNative.ProcessResult r) {
        return r.exited < 0 ? null : r.exited == 1;
    }

    /** The process. */
    public long pid() {
        return pid;
    }

    /** How it was delivered; null for a skipped process of a tree. */
    public Method method() {
        return method;
    }

    /** The request was posted ({@link Signal#TERM}), but the program may still refuse it. */
    public boolean requested() {
        return requested;
    }

    /** With a wait: whether it exited within it. Null without a wait. */
    public Boolean exited() {
        return exited;
    }

    /** It was still running at {@link KillOptions#forceAfter}, and ending it was accepted; {@link #exited()} tells whether it did. */
    public boolean forced() {
        return forced;
    }

    /** Another process joined the target's console during the send and may have received the signal too. */
    public boolean othersMayHaveReceived() {
        return othersMayHaveReceived;
    }

    /** {@link Signal#CLOSE} with {@link KillOptions#closeEndsProcess}: still running after its handler, and couldn't be ended. */
    public boolean processNotEnded() {
        return processNotEnded;
    }

    @Override
    public String toString() {
        return "KillOutcome{pid=" + pid + ", method=" + method + ", requested=" + requested + ", exited=" + exited
                + ", forced=" + forced + ", othersMayHaveReceived=" + othersMayHaveReceived + ", processNotEnded="
                + processNotEnded + "}";
    }
}
