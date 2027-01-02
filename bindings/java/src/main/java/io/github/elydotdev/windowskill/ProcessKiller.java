package io.github.elydotdev.windowskill;

import com.sun.jna.Native;
import com.sun.jna.Pointer;
import com.sun.jna.WString;
import com.sun.jna.ptr.IntByReference;
import com.sun.jna.ptr.PointerByReference;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.function.Consumer;
import java.util.function.Function;

/**
 * Sends signals to Windows processes through windows_kill.dll, which this package carries for x64, x86 and ARM64.
 *
 * <pre>{@code
 * KillResult o = ProcessKiller.kill(pid, Signal.INT, KillOptions.defaults().waitFor(Duration.ofSeconds(10)));
 * }</pre>
 */
public final class ProcessKiller {
    /** This package's version, which the library it loads must have: "4.0.0-beta.27". */
    public static final String VERSION = "4.0.0-beta.27";

    private ProcessKiller() {}

    /** The loaded library's version, as written in its header: "4.0.0-beta.27". */
    public static String libraryVersion() {
        return WkNative.lib().wk_version_string();
    }

    /**
     * Sends {@code signal} to process {@code pid}, then (with {@link KillOptions#waitFor} or {@link
     * KillOptions#forceAfter}) waits for it. A process still running after the wait is no error: {@link
     * KillResult#exited()} is false. For a {@code Process} you started, see {@link #kill(Process, Signal, KillOptions)}.
     *
     * @throws WindowsKillException the signal wasn't sent; or, with status {@code SYSTEM}, a helper ran but its
     *     outcome is unknown, and the signal may have been sent
     * @throws IllegalArgumentException a time is negative or too long, or {@code closeEndsProcess} is zero
     * @throws UnsupportedOperationException not on Windows
     */
    public static KillResult kill(long pid, Signal signal, KillOptions options) {
        return killCall(pid, signal, options).apply(null);
    }

    /** {@link #kill(long, Signal, KillOptions)} with the default options: no wait. */
    public static KillResult kill(long pid, Signal signal) {
        return kill(pid, signal, KillOptions.defaults());
    }

    /**
     * Whether process {@code pid} exists, as POSIX kill(pid, 0) tells; nothing is sent. True also for a process this
     * account may not open (another user's, or an elevated one). The answer can be out of date at once: the process
     * may exit.
     *
     * @throws WindowsKillException a PID with either of its two low bits set, or the open failed otherwise
     * @throws IllegalArgumentException {@code pid} is not a process ID (0, negative, or over 32 bits)
     * @throws UnsupportedOperationException not on Windows
     */
    public static boolean exists(long pid) {
        int id = pid32(pid);
        WkNative.Result r = new WkNative.Result();
        int status = WkNative.lib().wk_process_exists(id, r);
        KillStatus known = KillStatus.of(status);
        if (status == WkNative.STATUS_OK || known == KillStatus.PERMISSION) {
            return true;
        }
        if (known == KillStatus.NO_SUCH_PROCESS) {
            return false;
        }
        throw new WindowsKillException(status, pid, r.reason, r.win32Error, null);
    }

    /**
     * What {@link #kill(long, Signal, KillOptions)} would do with the same arguments, and why; nothing is sent, no helper
     * started and no process ended. The process is opened and read. A send that would fail is the answer ({@link
     * KillExplanation#error()}), not an exception of this call. Options kill would refuse are refused there too
     * ({@code INVALID_ARGUMENT}), the wait, {@code forceAfter} and the tree options included (since 4.0.0-beta.24);
     * otherwise those and {@code trace} don't apply, as nothing is sent. Added in 4.0.0-beta.22.
     *
     * @throws IllegalArgumentException {@code pid} is not a process ID (0, negative, or over 32 bits), a time is negative
     *     or too long, or {@code closeEndsProcess} is zero
     * @throws UnsupportedOperationException not on Windows
     */
    public static KillExplanation explain(long pid, Signal signal, KillOptions options) {
        int id = pid32(pid);
        WkNative.Options o = options.raw(signal);
        WkNative.WaitOptions w = options.rawWait();
        WkNative.Explanation e = new WkNative.Explanation();
        // Refused as kill would refuse them (the library's wk_check_options), the wait and tree options included.
        int status = WkNative.lib().wk_check_options(signal.value, o, w, WkNative.FOR_SEND, null);
        if (status == WkNative.STATUS_OK) {
            WkNative.lib().wk_explain(id, signal.value, o, e);
        } else {
            e.status = status; // nothing looked at: the rest stays unknown
        }
        return explained(e, id);
    }

    /** {@link #explain(long, Signal, KillOptions)} with the default options. */
    public static KillExplanation explain(long pid, Signal signal) {
        return explain(pid, signal, KillOptions.defaults());
    }

    static KillExplanation explained(WkNative.Explanation e, int pid) {
        WkNative.ProcessResult r = new WkNative.ProcessResult();
        r.pid = pid;
        r.status = e.status;
        r.methodUsed = e.method;
        r.win32Error = e.win32Error;
        r.reason = e.reason;
        r.notes = e.notes;
        r.exited = -1;
        try {
            return new KillExplanation(e, outcome(r), null);
        } catch (WindowsKillException failed) {
            return new KillExplanation(e, null, failed);
        }
    }

    /**
     * Sends {@code signal} to process {@code pid} and all its descendants, the way the command line's --tree does:
     * deepest first, each one alone, through handles held from before the first send. For {@link Signal#INT} and
     * {@link Signal#BREAK} a cmd.exe with children is skipped (see {@link KillTreeEntry#skipped()}).
     *
     * @throws WindowsKillException the tree couldn't be listed; nothing was sent
     */
    public static KillTreeResult killTree(long pid, Signal signal, KillOptions options) {
        return killTreeCall(pid, null, signal, options).apply(null);
    }

    /** {@link #killTree(long, Signal, KillOptions)} with the default options: no wait. */
    public static KillTreeResult killTree(long pid, Signal signal) {
        return killTree(pid, signal, KillOptions.defaults());
    }

    /**
     * Stops a Windows service through the Service Control Manager, as {@code sc stop} does. {@code name} is its
     * service name, as {@code sc query} shows. {@link KillOptions#waitFor} waits for it to stop ({@link
     * KillResult#exited()}); a service that shares its process (svchost) stops without the process exiting. {@link
     * KillOptions#forceAfter} ends its process if it hasn't stopped by then, only for a service with a process of its
     * own, and after a stop it didn't answer only if it reports that it is stopping. Of the other options only {@code ctrlCExitCode} and {@code trace} apply. {@link KillResult#pid()} is the
     * service's process. Usually needs administrator rights. Added in 4.0.0-beta.15.
     *
     * @throws WindowsKillException the stop wasn't sent; status {@code NO_SUCH_PROCESS} for a service that doesn't
     *     exist or isn't running. Or, with status {@code SYSTEM}, it may have been, and the service's status then
     *     couldn't be read
     * @throws IllegalArgumentException an empty name, or a time negative or too long
     * @throws UnsupportedOperationException not on Windows
     */
    public static KillResult stopService(String name, KillOptions options) {
        return stopServiceCall(name, options).apply(null);
    }

    /** {@link #stopService(String, KillOptions)} with the default options: no wait. */
    public static KillResult stopService(String name) {
        return stopService(name, KillOptions.defaults());
    }

    /**
     * {@link #stopService(String, KillOptions)} on a thread of its own; cancelling ends the wait, as killAsync. Wrong
     * arguments throw at once, as there.
     *
     * @throws IllegalArgumentException an empty name, or a time negative or too long
     * @throws UnsupportedOperationException not on Windows
     */
    public static CompletableFuture<KillResult> stopServiceAsync(String name, KillOptions options) {
        return Cancelable.run(stopServiceCall(name, options));
    }

    /**
     * {@link #kill(long, Signal, KillOptions)} on a thread of its own. Cancelling the future ends the wait at once,
     * and nothing is forced after it; cancelled before the worker began, nothing is sent (a cancel just as it begins
     * may still be followed by the send). So a cancelled future doesn't say which: nothing was sent, or the signal
     * was and its outcome is dropped. A signal already sent can't be taken
     * back: that includes {@link KillOptions#closeEndsProcess}'s end after the close handler.
     *
     * <p>Wrong arguments throw at once, as from {@link #kill(long, Signal, KillOptions)} (since 4.0.0-beta.22). A {@link
     * WindowsKillException} completes the future instead, also one with {@link KillStatus#INVALID_ARGUMENT}, for what
     * the library refuses.
     *
     * @throws IllegalArgumentException {@code pid} is not a process ID (0, negative, or over 32 bits), a time is negative
     *     or too long, or {@code closeEndsProcess} is zero
     * @throws UnsupportedOperationException not on Windows
     */
    public static CompletableFuture<KillResult> killAsync(long pid, Signal signal, KillOptions options) {
        return Cancelable.run(killCall(pid, signal, options));
    }

    /**
     * {@link #killTree(long, Signal, KillOptions)} on a thread of its own; cancelling ends the wait, as killAsync. Wrong
     * arguments throw at once, as there.
     *
     * @throws IllegalArgumentException as from {@link #killAsync(long, Signal, KillOptions)}
     * @throws UnsupportedOperationException not on Windows
     */
    public static CompletableFuture<KillTreeResult> killTreeAsync(long pid, Signal signal, KillOptions options) {
        return Cancelable.run(killTreeCall(pid, null, signal, options));
    }

    /**
     * {@link #kill(long, Signal, KillOptions)} for a {@code Process} this JVM started, on Java 8 too (which has no
     * {@code Process.pid()}). While the {@code Process} is reachable, Java keeps its handle open, so Windows can't
     * give its PID to another process: this call keeps it reachable until it returns.
     *
     * @throws IllegalArgumentException not a process the JVM started (its PID can't be read)
     */
    public static KillResult kill(Process process, Signal signal, KillOptions options) {
        return keeping(process, killCall(pidOf(process), signal, options)).apply(null);
    }

    /** {@link #kill(Process, Signal, KillOptions)} with the default options: no wait. */
    public static KillResult kill(Process process, Signal signal) {
        return kill(process, signal, KillOptions.defaults());
    }

    /**
     * {@link #killTree(long, Signal, KillOptions)} for a {@code Process}, as {@link #kill(Process, Signal, KillOptions)}:
     * also once it has exited, when the children it left running are signaled and its own entry is {@code
     * NO_SUCH_PROCESS}. On Java 8 the send goes through the handle Java keeps, since 4.0.0-beta.22; later versions don't
     * give it out, so there it goes by the PID, which that handle keeps from any other process.
     */
    public static KillTreeResult killTree(Process process, Signal signal, KillOptions options) {
        return keeping(process, killTreeCall(pidOf(process), handleOf(process), signal, options))
                .apply(null);
    }

    /** {@link #killTree(Process, Signal, KillOptions)} with the default options: no wait. */
    public static KillTreeResult killTree(Process process, Signal signal) {
        return killTree(process, signal, KillOptions.defaults());
    }

    /**
     * The processes that match {@code match}, held (see {@link MatchedProcess}): close each when done. No match is an
     * empty list. Processes this account can't open are left out. Added in 4.0.0-beta.24.
     *
     * @throws WindowsKillException {@code PROTECTED_MATCH} or {@code ANCESTORS_UNKNOWN} when the search is refused,
     *     with nothing found; {@code INVALID_ARGUMENT} for nothing set, an empty text or a port above 65535
     * @throws IllegalArgumentException a text with a NUL in it
     * @throws UnsupportedOperationException not on Windows
     */
    public static List<MatchedProcess> find(ProcessMatch match) {
        return search(match).processes;
    }

    /**
     * {@link #kill(long, Signal, KillOptions)} through the handle {@link #find} holds. Added in 4.0.0-beta.24.
     *
     * @throws IllegalStateException {@code process} is closed
     * @throws WindowsKillException also, with status {@code SYSTEM} and nothing sent, if Windows can't copy the handle
     */
    public static KillResult kill(MatchedProcess process, Signal signal, KillOptions options) {
        int sig = signal.value;
        WkNative.Options o = options.raw(signal);
        WkNative.WaitOptions w = options.rawWait();
        WkNative.ProcessResult r = new WkNative.ProcessResult();
        try (MatchedProcess held = process.copy()) {
            WkNative.lib().wk_send_wait_handle(held.handle(), sig, o, w, null, r);
        }
        return outcome(r);
    }

    /**
     * {@link #killTree(long, Signal, KillOptions)} through the handle {@link #find} holds. Added in 4.0.0-beta.24.
     *
     * @throws IllegalStateException {@code process} is closed
     * @throws WindowsKillException also, with status {@code SYSTEM} and nothing sent, if Windows can't copy the handle
     */
    public static KillTreeResult killTree(MatchedProcess process, Signal signal, KillOptions options) {
        try (MatchedProcess held = process.copy()) {
            return killTreeCall(held.pid(), held.handle(), signal, options).apply(null);
        }
    }

    /**
     * Sends {@code signal} to the processes that match {@code match}, each through the handle the search holds, as
     * {@link #kill(MatchedProcess, Signal, KillOptions)} does (the library's wk_send_matching; a wait and a force have
     * one deadline for them all): one entry each in the result, as for a tree. Added in 4.0.0-beta.24.
     *
     * @throws WindowsKillException nothing was sent: several matches without {@link ProcessMatch#all} ({@code
     *     SEVERAL_MATCHES}, as the command line's --all); no match ({@code NO_SUCH_PROCESS}, or {@code PERMISSION} if
     *     some matched but couldn't be opened); or the search was refused, as for {@link #find}
     */
    public static KillTreeResult killMatching(ProcessMatch match, Signal signal, KillOptions options) {
        WkNative.Options o = options.raw(signal); // wrong options first, before the search
        WkNative.WaitOptions w = options.rawWait();
        WkNative.Match m = rawMatch(match, match != null && match.all);
        WkNative.Wk lib = WkNative.lib();
        WkNative.TreeResult t = new WkNative.TreeResult();
        PointerByReference entries = new PointerByReference();
        lib.wk_send_matching(m, signal.value, o, w, null, entries, t);
        return treeFrom(lib, entries, t, 0);
    }

    /** {@link #killMatching(ProcessMatch, Signal, KillOptions)} with the default options: no wait. */
    public static KillTreeResult killMatching(ProcessMatch match, Signal signal) {
        return killMatching(match, signal, KillOptions.defaults());
    }

    private static final class Found {
        final List<MatchedProcess> processes = new ArrayList<>();
        int unopened;
    }

    /** {@code match} as the library's struct; {@code all}: WK_MATCH_ALL. */
    private static WkNative.Match rawMatch(ProcessMatch match, boolean all) {
        if (match == null) {
            throw new NullPointerException("match");
        }
        WkNative.Match m = new WkNative.Match();
        m.flags = (all ? WkNative.MATCH_ALL : 0)
                | (match.allowUnknownAncestors ? WkNative.MATCH_ALLOW_UNKNOWN_ANCESTORS : 0)
                | (match.allowCritical ? WkNative.MATCH_ALLOW_CRITICAL : 0);
        m.port = match.port;
        m.name = searchText("name", match.name);
        m.path = searchText("path", match.path);
        m.directory = searchText("directory", match.directory);
        m.commandLine = searchText("commandLine", match.commandLine);
        m.envName = searchText("envName", match.envName);
        m.envValue = searchText("envValue", match.envValue);
        return m;
    }

    private static WString searchText(String field, String text) {
        if (text != null && text.indexOf('\0') >= 0) { // C would read only up to it, and match more
            throw new IllegalArgumentException("windows-kill: the " + field + " to search for must not contain NUL");
        }
        return text == null ? null : new WString(text);
    }

    private static Found search(ProcessMatch match) {
        WkNative.Match m = rawMatch(match, true);
        WkNative.Wk lib = WkNative.lib();
        Pointer[] handles = new Pointer[16];
        IntByReference count = new IntByReference();
        IntByReference unopened = new IntByReference();
        int status;
        for (int attempt = 0; ; attempt++) {
            status = lib.wk_open_matching(m, handles, handles.length, count, unopened);
            if (status != WkNative.STATUS_BUFFER_TOO_SMALL || attempt == 4) {
                break;
            }
            handles = new Pointer[count.getValue() + 16]; // the list may grow meanwhile
        }
        if (status != WkNative.STATUS_OK) {
            throw new WindowsKillException(status, 0, 0, 0, null);
        }
        WkNative.ProcessIds kernel32 = Native.load("kernel32", WkNative.ProcessIds.class);
        Found found = new Found();
        found.unopened = unopened.getValue();
        for (int i = 0; i < count.getValue(); i++) {
            found.processes.add(new MatchedProcess(kernel32.GetProcessId(handles[i]) & 0xFFFFFFFFL, handles[i]));
        }
        return found;
    }

    /**
     * {@link #killAsync(long, Signal, KillOptions)} for a {@code Process}, as {@link #kill(Process, Signal, KillOptions)}.
     *
     * @throws IllegalArgumentException as from {@link #killAsync(long, Signal, KillOptions)}, or not a process the JVM
     *     started (its PID can't be read)
     */
    public static CompletableFuture<KillResult> killAsync(Process process, Signal signal, KillOptions options) {
        return Cancelable.run(keeping(process, killCall(pidOf(process), signal, options)));
    }

    /**
     * {@link #killTreeAsync(long, Signal, KillOptions)} for a {@code Process}.
     *
     * @throws IllegalArgumentException as from {@link #killAsync(Process, Signal, KillOptions)}
     */
    public static CompletableFuture<KillTreeResult> killTreeAsync(Process process, Signal signal, KillOptions options) {
        return Cancelable.run(keeping(process, killTreeCall(pidOf(process), handleOf(process), signal, options)));
    }

    private static volatile Consumer<TraceEvent> trace;

    /** What the library calls. Kept for good: a send already under way may still call it after setTrace(null). */
    static final WkNative.TraceFn ON_TRACE = new WkNative.TraceFn() {
        @Override
        public void invoke(Pointer event, Pointer context) {
            Consumer<TraceEvent> callback = trace;
            if (callback == null) {
                return; // taken away since this line began
            }
            try {
                callback.accept(new TraceEvent(new WkNative.TraceEvent(event)));
            } catch (Throwable dropped) { // nothing may leave it: the library is in the middle of a send
            }
        }
    };

    /**
     * Gives the debug trace's lines ({@link KillOptions#trace}) to {@code callback} instead of stderr, for a program
     * that has no stderr to look at, such as a GUI program or a service; null goes back to stderr. There is one for the
     * whole process (the whole JVM): it replaces the one before. Added in 4.0.0-beta.22.
     *
     * <p>It runs on the thread that sends, before the call returns: the caller's, or for the async forms, the thread
     * they run on. When several threads send, it runs on several at once. An exception from it is dropped: that line is
     * lost, and the send goes on. It must not call this class (a traced send in it would call it again), and should
     * return quickly: the send waits for it, so the next process of a tree gets its signal later. A send already
     * running may still call the one before for a moment after this returns.
     *
     * @throws UnsupportedOperationException not on Windows
     */
    public static void setTrace(Consumer<TraceEvent> callback) {
        WkNative.Wk lib = WkNative.lib();
        synchronized (ProcessKiller.class) { // both together, or two calls at once could leave them apart
            trace = callback;
            lib.wk_set_trace(callback != null ? ON_TRACE : null, null);
        }
    }

    /**
     * Sets how long a send waits for a helper program to start and send the event, instead of 10 seconds: for a machine
     * whose security software holds up new programs. Null goes back to 10 seconds. A helper that takes longer is ended,
     * and the send fails with {@link KillStatus#SYSTEM} (win32Error 1460); no other method is tried, as the signal may
     * have gone out. There is one for the whole process (the whole JVM), for the sends that start after this returns.
     * Added in 4.0.0-beta.24.
     *
     * @param timeout above 0, at most an hour; a positive time is rounded up to whole milliseconds
     * @throws IllegalArgumentException zero, negative or over an hour; nothing changes then
     * @throws UnsupportedOperationException not on Windows
     */
    public static void setHelperTimeout(Duration timeout) {
        int ms = 0;
        if (timeout != null) {
            if (timeout.isZero()) {
                throw new IllegalArgumentException(
                        "windows-kill: helperTimeout must be above 0, up to " + WkNative.CLOSE_END_MS_MAX + " ms");
            }
            ms = (int) KillOptions.ms(timeout, WkNative.CLOSE_END_MS_MAX, "helperTimeout");
        }
        WkNative.lib().wk_set_helper_timeout(ms);
    }

    /** Written so the JIT can't drop a reference before this point (Java 8 has no Reference.reachabilityFence). */
    private static volatile Object reachable;

    private static void keepAlive(Object o) {
        reachable = o;
        reachable = null;
    }

    /** {@code send}, with {@code process} kept reachable, and so its handle open, until it returns. */
    private static <T> Function<Pointer, T> keeping(Process process, Function<Pointer, T> send) {
        return cancel -> {
            try {
                return send.apply(cancel);
            } finally {
                keepAlive(process);
            }
        };
    }

    /** A Process's PID: pid() on Java 9+; on Java 8, the Windows handle Java keeps in it, through GetProcessId. */
    static long pidOf(Process process) {
        if (process == null) {
            throw new NullPointerException("process");
        }
        try {
            return (Long) Process.class.getMethod("pid").invoke(process);
        } catch (NoSuchMethodException e) {
            return WkNative.processId(process); // Java 8
        } catch (java.lang.reflect.InvocationTargetException e) {
            // A Process of another kind: pid() is unsupported.
            throw new IllegalArgumentException("windows-kill: this Process has no PID", e.getCause());
        } catch (IllegalAccessException e) {
            throw new IllegalArgumentException("windows-kill: this Process has no PID", e);
        }
    }

    /** A Process's handle on Java 8; null on Java 9+, which keeps it to itself. */
    static Pointer handleOf(Process process) {
        try {
            Process.class.getMethod("pid");
            return null;
        } catch (NoSuchMethodException e) {
            return WkNative.processHandle(process);
        }
    }

    private static int pid32(long pid) {
        if (pid <= 0 || pid > 0xFFFFFFFFL) {
            throw new IllegalArgumentException("windows-kill: not a process ID: " + pid);
        }
        return (int) pid;
    }

    // Each of these three checks its arguments now and returns the send, which takes a wk_cancel or null: the async
    // forms run it on their thread, so wrong arguments throw from the call in both.

    private static Function<Pointer, KillResult> killCall(long pid, Signal signal, KillOptions options) {
        int id = pid32(pid);
        int sig = signal.value;
        WkNative.Options o = options.raw(signal);
        WkNative.WaitOptions w = options.rawWait();
        return cancel -> {
            WkNative.Wk lib = WkNative.lib();
            WkNative.ProcessResult r = new WkNative.ProcessResult();
            lib.wk_send_wait(id, sig, o, w, cancel, r);
            r.pid = id;
            return outcome(r);
        };
    }

    private static Function<Pointer, KillResult> stopServiceCall(String name, KillOptions options) {
        if (name == null || name.isEmpty() || name.indexOf('\0') >= 0) {
            throw new IllegalArgumentException("the service name must be non-empty, with no NUL");
        }
        WkNative.Options o = options.raw(Signal.TERM);
        WkNative.WaitOptions w = options.rawWait();
        return cancel -> {
            WkNative.ProcessResult r = new WkNative.ProcessResult();
            WkNative.lib().wk_stop_service(new WString(name), o, w, cancel, r);
            return outcome(r);
        };
    }

    /** The tree of {@code process}, a handle, or, when that is null, of {@code pid}, which exceptions name. */
    private static Function<Pointer, KillTreeResult> killTreeCall(
            long pid, Pointer process, Signal signal, KillOptions options) {
        int id = pid32(pid);
        int sig = signal.value;
        WkNative.Options o = options.raw(signal);
        WkNative.WaitOptions w = options.rawWait();
        return cancel -> sendTree(id, process, sig, o, w, cancel);
    }

    private static KillTreeResult sendTree(
            int id, Pointer process, int sig, WkNative.Options o, WkNative.WaitOptions w, Pointer cancel) {
        WkNative.Wk lib = WkNative.lib();
        WkNative.TreeResult t = new WkNative.TreeResult();
        PointerByReference entries = new PointerByReference();
        if (process == null) {
            lib.wk_send_tree(id, sig, o, w, cancel, entries, t);
        } else {
            lib.wk_send_tree_handle(process, sig, o, w, cancel, entries, t);
        }
        return treeFrom(lib, entries, t, id);
    }

    /** The library's array (freed here) and result as a KillTreeResult; {@code id} is the PID an exception names. */
    private static KillTreeResult treeFrom(WkNative.Wk lib, PointerByReference entries, WkNative.TreeResult t, int id) {
        List<WkNative.ProcessResult> list = new ArrayList<>();
        Pointer array = entries.getValue();
        if (array != null) {
            try {
                for (int i = 0; i < t.count; i++) {
                    list.add(new WkNative.ProcessResult(array.share((long) i * t.entrySize)));
                }
            } finally {
                lib.wk_free_results(array);
            }
        }
        if (t.status != WkNative.STATUS_OK) {
            throw new WindowsKillException(t.status, id & 0xFFFFFFFFL, 0, t.win32Error, null);
        }
        List<KillTreeEntry> processes = new ArrayList<>();
        for (WkNative.ProcessResult r : list) {
            long p = r.pid & 0xFFFFFFFFL;
            if (r.skipped != 0) {
                processes.add(new KillTreeEntry(p, true, new KillResult(r), null));
                continue;
            }
            try {
                processes.add(new KillTreeEntry(p, false, outcome(r), null));
            } catch (WindowsKillException e) {
                processes.add(new KillTreeEntry(p, false, null, e));
            }
        }
        return new KillTreeResult(processes, t.unopened, t.ok != 0);
    }

    static KillResult outcome(WkNative.ProcessResult r) {
        if (r.status != WkNative.STATUS_OK && r.status != WkNative.STATUS_REQUESTED) {
            throw new WindowsKillException(r.status, r.pid & 0xFFFFFFFFL, r.reason, r.win32Error, new KillResult(r));
        }
        return new KillResult(r);
    }

    /**
     * A future whose cancel sets a wk_cancel that the worker thread passes to the library. The worker frees it after
     * the call, under the lock cancel takes, so a cancel never reaches a freed one.
     */
    private static final class Cancelable<T> extends CompletableFuture<T> {
        private final Object lock = new Object();
        private Pointer cancel;
        private boolean cancelled;
        private boolean finishing; // the worker is completing the future: a cancel now comes too late

        static <T> CompletableFuture<T> run(Function<Pointer, T> send) {
            Cancelable<T> future = new Cancelable<>();
            Pointer cancel = WkNative.lib().wk_cancel_create();
            if (cancel == null) {
                throw new IllegalStateException("windows-kill: can't create a cancel (out of memory?)");
            }
            future.cancel = cancel;
            try {
                Thread worker = new Thread(
                        () -> {
                            try {
                                boolean go;
                                synchronized (future.lock) {
                                    go = !future.cancelled;
                                }
                                if (go) { // cancelled before it began: nothing is sent
                                    T result = send.apply(cancel);
                                    if (future.claimCompletion()) {
                                        future.complete(result);
                                    }
                                }
                            } catch (Throwable t) {
                                if (future.claimCompletion()) {
                                    future.completeExceptionally(t);
                                }
                            } finally {
                                synchronized (future.lock) {
                                    WkNative.lib().wk_cancel_free(cancel);
                                    future.cancel = null;
                                }
                            }
                        },
                        "windows-kill");
                worker.setDaemon(false);
                worker.start();
            } catch (Throwable t) { // no thread (out of memory, a SecurityException): nothing sent; freed here
                WkNative.lib().wk_cancel_free(cancel);
                future.cancel = null;
                throw t;
            }
            return future;
        }

        /** The worker may complete the future only if no cancel has begun; after that, a cancel comes too late. */
        boolean claimCompletion() {
            synchronized (lock) {
                if (cancelled) {
                    return false;
                }
                finishing = true;
                return true;
            }
        }

        @Override
        public boolean cancel(boolean mayInterruptIfRunning) {
            synchronized (lock) {
                if (finishing) {
                    return false; // completed, or completing, first
                }
                cancelled = true;
                // The native wait ends now, before super.cancel runs any completion callback: one that blocks can't
                // hold the wait open until forceAfter. The worker then leaves the future to this cancel.
                if (cancel != null) {
                    WkNative.lib().wk_cancel_set(cancel);
                }
            }
            return super.cancel(mayInterruptIfRunning);
        }
    }
}
