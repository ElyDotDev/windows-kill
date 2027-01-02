package io.github.elydotdev.windowskill;

import java.time.Duration;
import java.util.Collections;
import java.util.EnumSet;
import java.util.Set;

/**
 * How to send, and what to do after. Immutable: each method returns a changed copy.
 * {@code KillOptions.defaults()} sends with the default methods and doesn't wait.
 *
 * <pre>{@code
 * KillOptions.defaults().waitFor(Duration.ofSeconds(10)).forceAfter(Duration.ofSeconds(5))
 * }</pre>
 */
public final class KillOptions {
    private static final KillOptions DEFAULTS =
            new KillOptions(null, null, false, null, null, false, false, false, false, false, false, false, false);

    private final Duration wait;
    private final Duration forceAfter;
    private final boolean allowConsoleWide;
    private final Duration closeEndsProcess;
    private final Set<Method> methods;
    private final boolean trace;
    private final boolean descendantsOnly;
    private final boolean allowEndSession;
    private final boolean breakIfCtrlCIgnored;
    private final boolean endBatchPrompt;
    private final boolean ctrlCExitCode;
    private final boolean allowThreadQuit;
    private final boolean allowCritical;

    private KillOptions(
            Duration wait,
            Duration forceAfter,
            boolean allowConsoleWide,
            Duration closeEndsProcess,
            Set<Method> methods,
            boolean trace,
            boolean descendantsOnly,
            boolean allowEndSession,
            boolean breakIfCtrlCIgnored,
            boolean endBatchPrompt,
            boolean ctrlCExitCode,
            boolean allowThreadQuit,
            boolean allowCritical) {
        this.wait = wait;
        this.forceAfter = forceAfter;
        this.allowConsoleWide = allowConsoleWide;
        this.closeEndsProcess = closeEndsProcess;
        this.methods = methods;
        this.trace = trace;
        this.descendantsOnly = descendantsOnly;
        this.allowEndSession = allowEndSession;
        this.breakIfCtrlCIgnored = breakIfCtrlCIgnored;
        this.endBatchPrompt = endBatchPrompt;
        this.ctrlCExitCode = ctrlCExitCode;
        this.allowThreadQuit = allowThreadQuit;
        this.allowCritical = allowCritical;
    }

    /** No wait, the default methods. */
    public static KillOptions defaults() {
        return DEFAULTS;
    }

    /**
     * Wait up to this long (at most 4294967294 ms, about 49 days) for the process to exit; {@link KillResult#exited()}
     * tells whether it did. Waits are on a handle held from before the signal, so a process given the same PID meanwhile
     * is never mistaken for it.
     */
    public KillOptions waitFor(Duration wait) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /**
     * If the process is still running this long after the signal, try to end it (TerminateProcess) through the
     * handle held since before the signal, then wait at least a second more for it to exit. {@link
     * KillResult#forced()} tells whether ending it was accepted. Only once the signal was delivered. The wait
     * defaults to this plus 5 s and can't be less. Trees: counted from the last send; a skipped cmd.exe is never
     * forced. Not with {@link Signal#KILL}.
     */
    public KillOptions forceAfter(Duration forceAfter) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /**
     * When the target can only be reached through its console, signal every process on that console, as Ctrl+C typed
     * in it would. This process is never signaled. Not for trees.
     */
    public KillOptions allowConsoleWide(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                on,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #allowConsoleWide(boolean) allowConsoleWide(true)}. */
    public KillOptions allowConsoleWide() {
        return allowConsoleWide(true);
    }

    /**
     * {@link Signal#TERM} to an app with no visible window (a tray app): ask it to close the way an installer does,
     * with the end-session messages to its hidden windows. Without it, such an app gives {@link
     * KillReason#FLAG_REQUIRED}.
     */
    public KillOptions allowEndSession(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                on,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #allowEndSession(boolean) allowEndSession(true)}. */
    public KillOptions allowEndSession() {
        return allowEndSession(true);
    }

    /**
     * {@link Signal#TERM} to a GUI program with no top-level window, only a message loop: post WM_QUIT to its threads, so the
     * loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it, such a program gives
     * {@link KillReason#NO_WINDOW}. Added in 4.0.0-beta.15.
     */
    public KillOptions allowThreadQuit(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                on,
                allowCritical);
    }

    /** {@link #allowThreadQuit(boolean) allowThreadQuit(true)}. */
    public KillOptions allowThreadQuit() {
        return allowThreadQuit(true);
    }

    /**
     * Signal a critical system process too (csrss, wininit, services: its end crashes Windows). Without it, any signal to
     * one, or to one whose criticality can't be read, is refused with {@link KillStatus#PROTECTED_MATCH}, and so is a
     * whole tree or search with one in it: nothing is sent. Added in 4.0.0-beta.27.
     */
    public KillOptions allowCritical(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                on);
    }

    /** {@link #allowCritical(boolean) allowCritical(true)}. */
    public KillOptions allowCritical() {
        return allowCritical(true);
    }

    /**
     * {@link Signal#INT} only: if the process ignores Ctrl+C, send {@link Signal#BREAK} instead, in the same call;
     * {@link KillResult#sentBreak()} says so. A process without a Ctrl+Break handler is ended at once, with no
     * cleanup, which is why it's opt-in.
     */
    public KillOptions breakIfCtrlCIgnored(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                on,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #breakIfCtrlCIgnored(boolean) breakIfCtrlCIgnored(true)}. */
    public KillOptions breakIfCtrlCIgnored() {
        return breakIfCtrlCIgnored(true);
    }

    /**
     * {@link Signal#CLOSE} only: wait up to this long (at most an hour) for the close handler to return, then end
     * the process if it's still running, as Windows does on a real console close. A positive time under 1 ms is 1 ms;
     * with zero, the call throws {@link IllegalArgumentException}. With another signal, or for a tree, it throws a
     * {@link WindowsKillException} with {@link KillStatus#INVALID_ARGUMENT}, and nothing is sent.
     */
    public KillOptions closeEndsProcess(Duration handlerTime) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                handlerTime,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** The delivery methods to try, in the library's order, instead of the default list. */
    public KillOptions methods(Set<Method> methods) {
        Set<Method> copy = Collections.unmodifiableSet(methods.isEmpty() ? Method.none() : EnumSet.copyOf(methods));
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                copy,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** Write each delivery attempt to stderr, or give it to the function set with {@link ProcessKiller#setTrace}. */
    public KillOptions trace(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                on,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #trace(boolean) trace(true)}. */
    public KillOptions trace() {
        return trace(true);
    }

    /**
     * Trees only: signal the descendants, not the process itself. With none, the tree fails with {@link
     * KillStatus#NO_SUCH_PROCESS}, as for a missing process.
     */
    public KillOptions descendantsOnly(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                on,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #descendantsOnly(boolean) descendantsOnly(true)}. */
    public KillOptions descendantsOnly() {
        return descendantsOnly(true);
    }

    /**
     * Trees only. A skipped cmd.exe asks "Terminate batch job (Y/N)?" when a child of it ends by Ctrl+C, and waits.
     * This ends it then (watched for within the wait, or for 5 s without one). Not for an interactive cmd.exe, which
     * it would close. Added in 4.0.0-beta.14.
     */
    public KillOptions endBatchPrompt(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                on,
                ctrlCExitCode,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #endBatchPrompt(boolean) endBatchPrompt(true)}. */
    public KillOptions endBatchPrompt() {
        return endBatchPrompt(true);
    }

    /**
     * {@link Signal#KILL} and {@link #forceAfter} end the process with exit code 0xC000013A (STATUS_CONTROL_C_EXIT, as
     * Ctrl+C does) instead of 1, so its parent sees it as interrupted. Added in 4.0.0-beta.14.
     */
    public KillOptions ctrlCExitCode(boolean on) {
        return new KillOptions(
                wait,
                forceAfter,
                allowConsoleWide,
                closeEndsProcess,
                methods,
                trace,
                descendantsOnly,
                allowEndSession,
                breakIfCtrlCIgnored,
                endBatchPrompt,
                on,
                allowThreadQuit,
                allowCritical);
    }

    /** {@link #ctrlCExitCode(boolean) ctrlCExitCode(true)}. */
    public KillOptions ctrlCExitCode() {
        return ctrlCExitCode(true);
    }

    WkNative.Options raw(Signal signal) {
        WkNative.Options o = new WkNative.Options();
        o.methods = methods == null ? WkNative.METHOD_DEFAULT : Method.bits(methods);
        o.flags = (trace ? WkNative.FLAG_DEBUG_TRACE : 0)
                | (allowConsoleWide ? WkNative.FLAG_ALLOW_CONSOLE_WIDE : 0)
                | (allowEndSession ? WkNative.FLAG_ALLOW_END_SESSION : 0)
                | (breakIfCtrlCIgnored ? WkNative.FLAG_BREAK_IF_CTRL_C_IGNORED : 0)
                | (ctrlCExitCode ? WkNative.FLAG_CTRL_C_EXIT_CODE : 0)
                | (allowThreadQuit ? WkNative.FLAG_ALLOW_THREAD_QUIT : 0)
                | (allowCritical ? WkNative.FLAG_ALLOW_CRITICAL : 0)
                | (signal == Signal.KILL ? WkNative.FLAG_ALLOW_TERMINATE : 0); // naming KILL is the opt-in
        if (closeEndsProcess != null) {
            if (closeEndsProcess.isZero()) { // to the library, 0 is "don't end it"
                throw new IllegalArgumentException(
                        "windows-kill: closeEndsProcess must be above 0, up to " + WkNative.CLOSE_END_MS_MAX + " ms");
            }
            o.closeEndMs = (int) ms(closeEndsProcess, WkNative.CLOSE_END_MS_MAX, "closeEndsProcess");
        }
        return o;
    }

    WkNative.WaitOptions rawWait() {
        WkNative.WaitOptions w = new WkNative.WaitOptions();
        w.waitMs = wait == null ? WkNative.NO_WAIT : (int) ms(wait, WkNative.MAX_WAIT_MS, "wait");
        w.forceAfterMs =
                forceAfter == null ? WkNative.NO_WAIT : (int) ms(forceAfter, WkNative.MAX_WAIT_MS, "forceAfter");
        w.treeFlags = (descendantsOnly ? WkNative.TREE_DESCENDANTS_ONLY : 0)
                | (endBatchPrompt ? WkNative.TREE_END_BATCH_PROMPT : 0);
        return w;
    }

    /** Whole milliseconds, rounded up, so a positive time is never 0. */
    static long ms(Duration d, long max, String name) {
        if (d.isNegative() || d.compareTo(Duration.ofMillis(max)) > 0) {
            throw new IllegalArgumentException("windows-kill: " + name + " must be 0 to " + max + " ms: " + d);
        }
        long ms = d.toMillis();
        return d.compareTo(Duration.ofMillis(ms)) > 0 ? ms + 1 : ms;
    }
}
