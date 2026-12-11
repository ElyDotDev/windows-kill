package io.github.elydotdev.windowskill;

import java.util.Collections;
import java.util.List;

/** A tree's outcome. */
public final class TreeOutcome {
    private final List<TreeProcess> processes;
    private final int unopened;

    TreeOutcome(List<TreeProcess> processes, int unopened) {
        this.processes = Collections.unmodifiableList(processes);
        this.unopened = unopened;
    }

    /** Deepest process first, the process itself last. */
    public List<TreeProcess> processes() {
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
        for (TreeProcess p : processes) {
            if (p.error() != null && p.error().status() == KillStatus.NO_SUCH_PROCESS) {
                continue; // exited before its turn
            }
            if (p.error() != null || Boolean.FALSE.equals(p.outcome().exited())) {
                return false;
            }
        }
        return true;
    }

    @Override
    public String toString() {
        return "TreeOutcome{processes=" + processes + ", unopened=" + unopened + "}";
    }
}
