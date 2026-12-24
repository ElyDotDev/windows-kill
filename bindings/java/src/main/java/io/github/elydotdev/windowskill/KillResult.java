package io.github.elydotdev.windowskill;

import java.io.Serializable;

/** What happened to a process the signal reached. */
public final class KillResult implements Serializable { // as a field of WindowsKillException
    private static final long serialVersionUID = 1L;

    private final long pid;
    private final Method method;
    private final boolean requested;
    private final Boolean exited;
    private final boolean forced;
    private final boolean othersMayHaveReceived;
    private final boolean processNotEnded;
    private final boolean ctrlCIgnored;
    private final boolean sentBreak;
    private final boolean guiProgram;

    KillResult(WkNative.ProcessResult r) {
        pid = r.pid & 0xFFFFFFFFL;
        method = Method.of(r.methodUsed);
        requested = r.status == WkNative.STATUS_REQUESTED;
        exited = exited(r);
        forced = r.forced != 0;
        othersMayHaveReceived = (r.notes & WkNative.NOTE_OTHERS_MAY_HAVE_RECEIVED) != 0;
        processNotEnded = (r.notes & WkNative.NOTE_PROCESS_NOT_ENDED) != 0;
        ctrlCIgnored = (r.notes & WkNative.NOTE_CTRL_C_IGNORED) != 0;
        sentBreak = (r.notes & WkNative.NOTE_SENT_BREAK) != 0;
        guiProgram = (r.notes & WkNative.NOTE_GUI_PROGRAM) != 0;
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

    /**
     * {@link Signal#INT} sent, but the process ignores Ctrl+C (started in a new process group, or it turned Ctrl+C
     * off), so nothing happens: {@link Signal#BREAK} reaches it. False when that couldn't be read.
     */
    public boolean ctrlCIgnored() {
        return ctrlCIgnored;
    }

    /** {@link KillOptions#breakIfCtrlCIgnored()}: the process ignores Ctrl+C, so {@link Signal#BREAK} was sent instead. */
    public boolean sentBreak() {
        return sentBreak;
    }

    /**
     * A console signal went to a GUI program: its own Ctrl handler ran if it set one up; if not, Windows ended it at
     * once (exit code 0xC000013A), with no chance to save. {@link Signal#TERM} asks it to close. Added in
     * 4.0.0-beta.16.
     */
    public boolean guiProgram() {
        return guiProgram;
    }

    @Override
    public String toString() {
        return "KillResult{pid=" + pid + ", method=" + method + ", requested=" + requested + ", exited=" + exited
                + ", forced=" + forced + ", othersMayHaveReceived=" + othersMayHaveReceived + ", processNotEnded="
                + processNotEnded + ", ctrlCIgnored=" + ctrlCIgnored + ", sentBreak=" + sentBreak + ", guiProgram="
                + guiProgram + "}";
    }
}
