package io.github.elydotdev.windowskill;

import java.util.Collections;
import java.util.List;

/** A tree's outcome. */
public final class KillTreeResult {
    private final List<KillTreeEntry> processes;
    private final int unopened;
    private final boolean ok;

    KillTreeResult(List<KillTreeEntry> processes, int unopened, boolean ok) {
        this.processes = Collections.unmodifiableList(processes);
        this.unopened = unopened;
        this.ok = ok;
    }

    /** Deepest process first, then the process itself, then children that a forced end found later. */
    public List<KillTreeEntry> processes() {
        return processes;
    }

    /** Descendants found but not openable by this process (an elevated one, say): not signaled. */
    public int unopened() {
        return unopened;
    }

    /**
     * Every process got the signal (or was skipped, or had exited before its turn), none was left unopened, and with a
     * wait, all exited. The library's rule.
     */
    public boolean ok() {
        return ok;
    }

    @Override
    public String toString() {
        return "KillTreeResult{processes=" + processes + ", unopened=" + unopened + ", ok=" + ok + "}";
    }
}
