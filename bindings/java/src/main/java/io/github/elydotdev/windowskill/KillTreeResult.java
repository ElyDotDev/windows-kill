package io.github.elydotdev.windowskill;

import java.util.Collections;
import java.util.List;

/** A tree's outcome. */
public final class KillTreeResult {
    private final List<KillTreeEntry> processes;
    private final int unopened;

    KillTreeResult(List<KillTreeEntry> processes, int unopened) {
        this.processes = Collections.unmodifiableList(processes);
        this.unopened = unopened;
    }

    /** Deepest process first, then the process itself, then children that a forced end found later. */
    public List<KillTreeEntry> processes() {
        return processes;
    }

    /** Descendants found but not openable by this process (an elevated one, say): not signaled. */
    public int unopened() {
        return unopened;
    }

    /** Every process got the signal (or was skipped), none was left unopened, and with a wait, all exited. */
    public boolean ok() {
        if (unopened != 0) {
            return false;
        }
        for (KillTreeEntry p : processes) {
            if (p.error() != null && p.error().status() == KillStatus.NO_SUCH_PROCESS) {
                continue; // exited before its turn
            }
            if (p.error() != null || Boolean.FALSE.equals(p.result().exited())) {
                return false;
            }
        }
        return true;
    }

    @Override
    public String toString() {
        return "KillTreeResult{processes=" + processes + ", unopened=" + unopened + "}";
    }
}
