package io.github.elydotdev.windowskill;

/** One process of a tree. */
public final class TreeProcess {
    private final long pid;
    private final boolean skipped;
    private final KillOutcome outcome;
    private final WindowsKillException error;

    TreeProcess(long pid, boolean skipped, KillOutcome outcome, WindowsKillException error) {
        this.pid = pid;
        this.skipped = skipped;
        this.outcome = outcome;
        this.error = error;
    }

    /** The process. */
    public long pid() {
        return pid;
    }

    /**
     * A cmd.exe with children, not sent Ctrl+C or Ctrl+Break: given one, it would stop at "Terminate batch job
     * (Y/N)?" and wait. It goes on when its children exit. Waited for, never forced at forceAfter; but if a child of
     * it ends by Ctrl+C it asks all the same, and is then ended ({@link KillOutcome#forced()}; see {@link
     * KillOptions#leaveBatchPrompt()}). Only {@link KillOutcome#exited()} and forced are meaningful.
     */
    public boolean skipped() {
        return skipped;
    }

    /** The signal's outcome; null when it wasn't sent (see {@link #error()}). */
    public KillOutcome outcome() {
        return outcome;
    }

    /** Why the signal wasn't sent to it; null when it was. */
    public WindowsKillException error() {
        return error;
    }

    @Override
    public String toString() {
        return "TreeProcess{pid=" + pid + ", skipped=" + skipped + ", outcome=" + outcome + ", error=" + error + "}";
    }
}
