package io.github.elydotdev.windowskill;

/** One process of a tree. */
public final class KillTreeEntry {
    private final long pid;
    private final boolean skipped;
    private final KillResult result;
    private final WindowsKillException error;

    KillTreeEntry(long pid, boolean skipped, KillResult result, WindowsKillException error) {
        this.pid = pid;
        this.skipped = skipped;
        this.result = result;
        this.error = error;
    }

    /** The process. */
    public long pid() {
        return pid;
    }

    /**
     * A cmd.exe with children, not sent Ctrl+C or Ctrl+Break: given one, it would stop at "Terminate batch job
     * (Y/N)?" and wait. It goes on when its children exit. Waited for, never forced at forceAfter; but if a child of
     * it ends by Ctrl+C it asks all the same, and with {@link KillOptions#endBatchPrompt()} is then ended ({@link
     * KillResult#forced()}). Only {@link KillResult#exited()} and forced are meaningful.
     */
    public boolean skipped() {
        return skipped;
    }

    /** The signal's outcome; null when there is an {@link #error()}, which has its own. */
    public KillResult result() {
        return result;
    }

    /** Why the signal wasn't sent to it, or may not have been; null when it was. */
    public WindowsKillException error() {
        return error;
    }

    @Override
    public String toString() {
        return "KillTreeEntry{pid=" + pid + ", skipped=" + skipped + ", result=" + result + ", error=" + error + "}";
    }
}
