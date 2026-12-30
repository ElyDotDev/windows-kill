package io.github.elydotdev.windowskill;

import com.sun.jna.Pointer;

/**
 * A process {@link ProcessKiller#find} found, held: until it is closed, its PID can't go to another process, so {@link
 * ProcessKiller#kill(MatchedProcess, Signal, KillOptions)} and {@link ProcessKiller#killTree(MatchedProcess, Signal,
 * KillOptions)} reach the process that was found. A call under way keeps the process held until it ends, even if {@link
 * #close} comes meanwhile (since 4.0.0-beta.25). Close it when done. Added in 4.0.0-beta.24.
 */
public final class MatchedProcess implements AutoCloseable {
    private final long pid;
    private Pointer handle;

    MatchedProcess(long pid, Pointer handle) {
        this.pid = pid;
        this.handle = handle;
    }

    /** The process. */
    public long pid() {
        return pid;
    }

    /**
     * A copy with a handle of its own, for one send to hold and close: a close() of this one meanwhile leaves the
     * process held. Throws once closed.
     */
    synchronized MatchedProcess copy() {
        if (handle == null) {
            throw new IllegalStateException("windows-kill: this MatchedProcess is closed");
        }
        return new MatchedProcess(pid, WkNative.duplicateHandle(handle, pid));
    }

    /** Its handle, for the one that holds this copy. */
    synchronized Pointer handle() {
        return handle;
    }

    /** Closes the handle; its PID may go to another process from then on. */
    @Override
    public synchronized void close() {
        if (handle != null) {
            WkNative.lib().wk_close_handles(new Pointer[] {handle}, 1);
            handle = null;
        }
    }

    @Override
    public String toString() {
        return "MatchedProcess{pid=" + pid + "}";
    }
}
