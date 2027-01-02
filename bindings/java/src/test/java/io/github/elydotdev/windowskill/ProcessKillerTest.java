package io.github.elydotdev.windowskill;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTimeoutPreemptively;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.sun.jna.Memory;
import com.sun.jna.Native;
import com.sun.jna.ptr.PointerByReference;
import java.io.BufferedReader;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.ObjectInputStream;
import java.io.ObjectOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.EnumSet;
import java.util.List;
import java.util.concurrent.CancellationException;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledOnOs;
import org.junit.jupiter.api.condition.OS;

class ProcessKillerTest {
    private Process target;

    /**
     * ping, sharing this console: the default method starts the Ctrl handler in the target alone, so this process
     * isn't signaled. It ends on Ctrl+C; on Ctrl+Break it prints its statistics and goes on, so it is a process that
     * ignores the signal. Returned once it printed its first reply: it sets its Ctrl handler after its header, the
     * first line that isn't empty, and before that reply.
     */
    private long startTarget() throws IOException {
        return startTarget("4000"); // ping's own default
    }

    /** With this reply timeout, which changes nothing here: a number of its own is a text to find the process by. */
    private long startTarget(String timeout) throws IOException {
        target = new ProcessBuilder("ping", "-n", "60", "-w", timeout, "127.0.0.1")
                .redirectErrorStream(true)
                .start();
        BufferedReader out = new BufferedReader(new InputStreamReader(target.getInputStream(), StandardCharsets.UTF_8));
        assertTimeoutPreemptively(
                Duration.ofSeconds(30),
                () -> {
                    for (int texts = 0; texts < 2; ) {
                        String line = out.readLine();
                        assertNotNull(line, "ping ended before it printed a reply");
                        if (!line.isEmpty()) {
                            texts++;
                        }
                    }
                },
                "ping printed no reply");
        return ProcessKiller.pidOf(target);
    }

    /** The package's bits for the Ctrl+C note and the end-session flag are the header's, and reach the structs. */
    @Test
    void ctrlCNoteAndEndSessionFlagMatchTheHeader() throws IOException {
        String header =
                new String(Files.readAllBytes(Paths.get("../../include/windows_kill.h")), StandardCharsets.UTF_8);
        assertEquals(headerValue(header, "WK_NOTE_CTRL_C_IGNORED"), WkNative.NOTE_CTRL_C_IGNORED);
        assertEquals(headerValue(header, "WK_NOTE_GUI_PROGRAM"), WkNative.NOTE_GUI_PROGRAM);
        assertEquals(headerValue(header, "WK_METHOD_SERVICE_CONTROL"), Method.SERVICE.bit);
        assertEquals(headerValue(header, "WK_FLAG_ALLOW_END_SESSION"), WkNative.FLAG_ALLOW_END_SESSION);
        assertTrue((KillOptions.defaults().allowEndSession().raw(Signal.TERM).flags & WkNative.FLAG_ALLOW_END_SESSION)
                != 0);
        assertEquals(0, KillOptions.defaults().raw(Signal.TERM).flags & WkNative.FLAG_ALLOW_END_SESSION);
        assertEquals(headerValue(header, "WK_FLAG_ALLOW_THREAD_QUIT"), WkNative.FLAG_ALLOW_THREAD_QUIT);
        assertEquals(
                WkNative.FLAG_ALLOW_THREAD_QUIT,
                KillOptions.defaults().allowThreadQuit().raw(Signal.TERM).flags);
        assertEquals(headerValue(header, "WK_FLAG_ALLOW_CRITICAL"), WkNative.FLAG_ALLOW_CRITICAL);
        assertEquals(headerValue(header, "WK_MATCH_ALLOW_CRITICAL"), WkNative.MATCH_ALLOW_CRITICAL);
        WkNative.ProcessResult r = new WkNative.ProcessResult();
        r.notes = WkNative.NOTE_CTRL_C_IGNORED;
        KillResult o = new KillResult(r);
        assertTrue(o.ctrlCIgnored());
        assertFalse(o.processNotEnded());
        assertFalse(o.othersMayHaveReceived());
        assertFalse(o.sentBreak());
        assertEquals(headerValue(header, "WK_NOTE_SENT_BREAK"), WkNative.NOTE_SENT_BREAK);
        assertEquals(headerValue(header, "WK_FLAG_BREAK_IF_CTRL_C_IGNORED"), WkNative.FLAG_BREAK_IF_CTRL_C_IGNORED);
        assertTrue((KillOptions.defaults().breakIfCtrlCIgnored().raw(Signal.INT).flags
                        & WkNative.FLAG_BREAK_IF_CTRL_C_IGNORED)
                != 0);
        assertEquals(headerValue(header, "WK_FLAG_CTRL_C_EXIT_CODE"), WkNative.FLAG_CTRL_C_EXIT_CODE);
        assertTrue(
                (KillOptions.defaults().ctrlCExitCode().raw(Signal.KILL).flags & WkNative.FLAG_CTRL_C_EXIT_CODE) != 0);
        r.notes = WkNative.NOTE_CTRL_C_IGNORED | WkNative.NOTE_SENT_BREAK;
        assertTrue(new KillResult(r).sentBreak());
    }

    /**
     * An error keeps what the library knows (a helper whose outcome is unknown, a service's process ended before the
     * read of its status failed), serialized too.
     */
    @Test
    void anErrorKeepsTheRestOfTheResult() throws Exception {
        WkNative.ProcessResult r = new WkNative.ProcessResult();
        r.pid = 8;
        r.status = 6;
        r.methodUsed = Method.HELPER.bit;
        r.win32Error = 1460;
        r.notes = WkNative.NOTE_CTRL_C_IGNORED;
        r.exited = -1;
        r.forced = 1;
        WindowsKillException thrown = failure(r);
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        new ObjectOutputStream(bytes).writeObject(thrown);
        WindowsKillException read = (WindowsKillException)
                new ObjectInputStream(new ByteArrayInputStream(bytes.toByteArray())).readObject();
        for (WindowsKillException e : new WindowsKillException[] {thrown, read}) {
            assertEquals(KillStatus.SYSTEM, e.status());
            assertEquals(1460, e.win32Error());
            assertEquals(8, e.result().pid());
            assertEquals(Method.HELPER, e.result().method());
            assertNull(e.result().exited());
            assertTrue(e.result().forced());
            assertTrue(e.result().ctrlCIgnored());
            assertFalse(e.result().requested());
        }
    }

    /** The exception for a failed result, with a stand-in for the library, which names the status: it loads only on Windows. */
    private static WindowsKillException failure(WkNative.ProcessResult r) throws Exception {
        java.lang.reflect.Field lib = WkNative.class.getDeclaredField("lib");
        lib.setAccessible(true);
        Object loaded = lib.get(null);
        lib.set(
                null,
                java.lang.reflect.Proxy.newProxyInstance(
                        WkNative.Wk.class.getClassLoader(),
                        new Class<?>[] {WkNative.Wk.class},
                        (proxy, method, args) -> method.getName()));
        try {
            return assertThrows(WindowsKillException.class, () -> ProcessKiller.outcome(r));
        } finally {
            lib.set(null, loaded);
        }
    }

    /** A service stop that failed names its method once the stop was asked for, and none before that. */
    @Test
    void aFailedServiceStopTellsWhetherItWasAskedFor() throws Exception {
        WkNative.ProcessResult r = new WkNative.ProcessResult();
        r.status = 6;
        r.methodUsed = 0x40;
        assertEquals(Method.SERVICE, failure(r).result().method());
        r.methodUsed = 0;
        assertNull(failure(r).result().method());
    }

    @Test
    void booleanOptionsTurnOnAndOff() {
        KillOptions on = KillOptions.defaults()
                .allowConsoleWide(true)
                .allowEndSession(true)
                .allowThreadQuit(true)
                .allowCritical(true)
                .breakIfCtrlCIgnored(true)
                .trace(true)
                .ctrlCExitCode(true);
        int flags = on.raw(Signal.INT).flags;
        int all = WkNative.FLAG_ALLOW_CONSOLE_WIDE
                | WkNative.FLAG_ALLOW_END_SESSION
                | WkNative.FLAG_ALLOW_THREAD_QUIT
                | WkNative.FLAG_ALLOW_CRITICAL
                | WkNative.FLAG_BREAK_IF_CTRL_C_IGNORED
                | WkNative.FLAG_DEBUG_TRACE
                | WkNative.FLAG_CTRL_C_EXIT_CODE;
        assertEquals(all, flags & all);
        KillOptions off = on.allowConsoleWide(false)
                .allowEndSession(false)
                .allowThreadQuit(false)
                .allowCritical(false)
                .breakIfCtrlCIgnored(false)
                .trace(false)
                .ctrlCExitCode(false);
        assertEquals(0, off.raw(Signal.INT).flags & all);
        assertEquals(
                flags,
                KillOptions.defaults()
                        .allowConsoleWide()
                        .allowEndSession()
                        .allowThreadQuit()
                        .allowCritical()
                        .breakIfCtrlCIgnored()
                        .trace()
                        .ctrlCExitCode()
                        .raw(Signal.INT)
                        .flags);
    }

    /**
     * Every status and reason in tests/vectors/result-names.json, shared by every package's tests, maps to the
     * constant of that name (NO_SUCH_PROCESS for no-such-process).
     */
    @Test
    void namesEveryStatusAndReasonAsTheVectorsDo() throws IOException {
        String json = new String(
                Files.readAllBytes(Paths.get("../../tests/vectors/result-names.json")), StandardCharsets.UTF_8);
        int checked = 0;
        for (String part : new String[] {"statuses", "reasons"}) {
            int start = json.indexOf("\"" + part + "\": {");
            assertTrue(start >= 0, part);
            Matcher m = Pattern.compile("\"(\\d+)\": \"([a-z-]+)\"")
                    .matcher(json.substring(start, json.indexOf('}', start)));
            while (m.find()) {
                int value = Integer.parseInt(m.group(1));
                String name = m.group(2).toUpperCase(java.util.Locale.ROOT).replace('-', '_');
                if (part.equals("reasons")) {
                    assertEquals(name, KillReason.of(value).name(), "reason " + value);
                } else if (value != 0 && value != 7) { // ok and requested are no error
                    assertEquals(name, KillStatus.of(value).name(), "status " + value);
                }
                checked++;
            }
        }
        assertEquals(KillReason.values().length - 1 + 11, checked); // every reason but NONE, and the 11 statuses
        assertEquals(9, KillStatus.values().length); // the statuses but ok and requested
    }

    @Test
    void anUnknownStatusIsSystem() {
        assertEquals(KillStatus.SYSTEM, KillStatus.of(99)); // one a later library could add
    }

    @Test
    @EnabledOnOs(OS.WINDOWS) // the message comes from the library
    void anExceptionKeepsTheNumberOfAnUnknownReason() {
        WindowsKillException e = new WindowsKillException(99, 1236, 20, 0, null);
        assertEquals(KillStatus.SYSTEM, e.status());
        assertEquals(KillReason.NONE, e.reason());
        assertEquals(20, e.reasonCode());
    }

    private static int headerValue(String header, String name) {
        Matcher m = Pattern.compile("#define " + name + " 0x([0-9A-Fa-f]+)u").matcher(header);
        assertTrue(m.find(), name);
        return Integer.parseInt(m.group(1), 16);
    }

    @AfterEach
    void stopTarget() {
        if (target != null) {
            target.destroyForcibly();
        }
    }

    @Test
    void theVersionIsTheHeaders() throws IOException {
        String header =
                new String(Files.readAllBytes(Paths.get("../../include/windows_kill.h")), StandardCharsets.UTF_8);
        StringBuilder version = new StringBuilder();
        for (String part : new String[] {"MAJOR", "MINOR", "PATCH"}) {
            Matcher m =
                    Pattern.compile("#define WK_VERSION_" + part + " +(\\d+)").matcher(header);
            assertTrue(m.find(), part);
            version.append(version.length() == 0 ? "" : ".").append(m.group(1));
        }
        Matcher label =
                Pattern.compile("#define WK_VERSION_PRERELEASE +\"([^\"]*)\"").matcher(header);
        assertTrue(label.find());
        if (!label.group(1).isEmpty()) {
            version.append('-').append(label.group(1));
        }
        assertEquals(version.toString(), ProcessKiller.VERSION);
    }

    @Test
    void badTimesAndPidsAreRefusedBeforeAnythingLoads() {
        assertThrows(
                IllegalArgumentException.class,
                () -> ProcessKiller.kill(
                        1234, Signal.INT, KillOptions.defaults().waitFor(Duration.ofMillis(-1))));
        assertThrows(
                IllegalArgumentException.class,
                () -> ProcessKiller.kill(
                        1234, Signal.INT, KillOptions.defaults().waitFor(Duration.ofMillis(0xFFFFFFFFL))));
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.kill(0, Signal.INT));
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.kill(1L << 32, Signal.INT));
    }

    /** C would read a search text only up to a NUL, and match more than asked. */
    @Test
    void searchTextWithANulIsRefusedBeforeAnythingLoads() {
        for (ProcessMatch match : Arrays.asList(
                ProcessMatch.create().name("a.exe\0b"),
                ProcessMatch.create().path("C:\\a.exe\0b"),
                ProcessMatch.create().directory("C:\\App\0b"),
                ProcessMatch.create().commandLine("a\0b"),
                ProcessMatch.create().envName("A\0B"),
                ProcessMatch.create().envName("A").envValue("1" + '\0' + "2"))) {
            assertThrows(IllegalArgumentException.class, () -> ProcessKiller.find(match));
            assertThrows(IllegalArgumentException.class, () -> ProcessKiller.killMatching(match, Signal.KILL));
        }
    }

    /** Each setter returns a new search with that one field changed and every other one kept. */
    @Test
    void processMatchSettersKeepTheOtherFields() {
        ProcessMatch empty = ProcessMatch.create();
        ProcessMatch m = empty.name("a.exe")
                .path("C:\\App\\a.exe")
                .directory("C:\\App")
                .commandLine("x y")
                .envName("WK_JOB")
                .envValue("1")
                .port(8080)
                .all(true)
                .allowUnknownAncestors(true)
                .allowCritical(true);
        assertEquals(
                Arrays.asList("a.exe", "C:\\App\\a.exe", "C:\\App", "x y", "WK_JOB", "1"),
                Arrays.asList(m.name, m.path, m.directory, m.commandLine, m.envName, m.envValue));
        assertEquals(
                Arrays.asList(8080, true, true, true),
                Arrays.asList(m.port, m.all, m.allowUnknownAncestors, m.allowCritical));
        assertNull(empty.envName, "a setter leaves the search it was called on as it was");
        ProcessMatch other = m.envName("WK_OTHER").port(0).all(false);
        assertEquals(
                Arrays.asList("a.exe", "WK_OTHER", "1", 0, false, true, true),
                Arrays.asList(
                        other.name,
                        other.envName,
                        other.envValue,
                        other.port,
                        other.all,
                        other.allowUnknownAncestors,
                        other.allowCritical));
    }

    /** From the call itself, not in the future: a caller who never looks at that would miss the mistake. */
    @Test
    void asyncCallsThrowWrongArgumentsAtOnce() {
        long missing = 0x7FFFFFF0L; // no process has it, should a check fail to stop the call
        KillOptions fine = KillOptions.defaults();
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.killAsync(0, Signal.INT, fine));
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.killTreeAsync(1L << 32, Signal.INT, fine));
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.stopServiceAsync("", fine));
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.stopServiceAsync(null, fine));
        assertThrows(NullPointerException.class, () -> ProcessKiller.killAsync((Process) null, Signal.INT, fine));
        assertThrows(NullPointerException.class, () -> ProcessKiller.killTreeAsync((Process) null, Signal.INT, fine));
        assertThrows(NullPointerException.class, () -> ProcessKiller.killAsync(missing, null, fine));
        assertThrows(NullPointerException.class, () -> ProcessKiller.killTreeAsync(missing, null, fine));
        assertThrows(NullPointerException.class, () -> ProcessKiller.killAsync(missing, Signal.INT, null));
        assertThrows(NullPointerException.class, () -> ProcessKiller.stopServiceAsync("wk-x", null));
        for (KillOptions wrong : new KillOptions[] {
            fine.waitFor(Duration.ofMillis(-1)),
            fine.forceAfter(Duration.ofMillis(0xFFFFFFFFL)),
            fine.closeEndsProcess(Duration.ZERO)
        }) {
            assertThrows(IllegalArgumentException.class, () -> ProcessKiller.killAsync(missing, Signal.CLOSE, wrong));
            assertThrows(
                    IllegalArgumentException.class, () -> ProcessKiller.killTreeAsync(missing, Signal.CLOSE, wrong));
            assertThrows(IllegalArgumentException.class, () -> ProcessKiller.stopServiceAsync("wk-x", wrong));
        }
    }

    /** What the library answers stays in the future, its own rules for the arguments too. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void asyncCallsKeepTheLibrarysAnswerInTheFuture() throws Exception {
        long missing = 0x7FFFFFF0L;
        KillOptions fine = KillOptions.defaults();
        KillOptions refused = fine.methods(EnumSet.noneOf(Method.class));
        assertEquals(KillStatus.NO_SUCH_PROCESS, failure(ProcessKiller.killAsync(missing, Signal.INT, fine)));
        assertEquals(KillStatus.NO_SUCH_PROCESS, failure(ProcessKiller.killTreeAsync(missing, Signal.INT, fine)));
        assertEquals(KillStatus.NO_SUCH_PROCESS, failure(ProcessKiller.stopServiceAsync("wk-no-such-service", fine)));
        assertEquals(KillStatus.INVALID_ARGUMENT, failure(ProcessKiller.killAsync(missing, Signal.INT, refused)));
        startTarget();
        assertThrows(
                IllegalArgumentException.class,
                () -> ProcessKiller.killAsync(target, Signal.INT, fine.waitFor(Duration.ofMillis(-1))));
        assertThrows(
                IllegalArgumentException.class,
                () -> ProcessKiller.killTreeAsync(target, Signal.INT, fine.waitFor(Duration.ofMillis(-1))));
        KillTreeResult t = ProcessKiller.killTreeAsync(target, Signal.INT, fine.waitFor(Duration.ofSeconds(10)))
                .get();
        assertTrue(t.ok(), t.toString());
        startTarget();
        KillResult o = ProcessKiller.killAsync(target, Signal.INT, fine.waitFor(Duration.ofSeconds(10)))
                .get();
        assertEquals(Boolean.TRUE, o.exited(), o.toString());
    }

    private static KillStatus failure(CompletableFuture<?> future) {
        ExecutionException e = assertThrows(ExecutionException.class, future::get);
        return ((WindowsKillException) e.getCause()).status();
    }

    /**
     * setTrace's function gets each line, through the callback the library calls, and an exception from it goes no
     * further. A stand-in for the library, which loads only on Windows, records what setTrace gives it.
     */
    @Test
    void setTraceGivesEachLineToTheFunctionAndDropsAnException() throws Exception {
        java.lang.reflect.Field lib = WkNative.class.getDeclaredField("lib");
        lib.setAccessible(true);
        Object loaded = lib.get(null);
        List<Object> given = new ArrayList<>();
        lib.set(
                null,
                java.lang.reflect.Proxy.newProxyInstance(
                        WkNative.Wk.class.getClassLoader(),
                        new Class<?>[] {WkNative.Wk.class},
                        (proxy, method, args) -> {
                            given.add(args[0]);
                            return null;
                        }));
        try {
            Memory text = new Memory(64);
            text.setString(0, "[windows-kill] method=helper-attach attempt=2", "UTF-8");
            WkNative.TraceEvent line = new WkNative.TraceEvent();
            line.structSize = line.size();
            line.pid = 4120;
            line.signal = Signal.INT.value;
            line.method = Method.HELPER.bit;
            line.outcome = 2;
            line.win32Error = 5;
            line.notes = WkNative.NOTE_OTHERS_MAY_HAVE_RECEIVED;
            line.text = text;
            line.write();
            List<TraceEvent> got = new ArrayList<>();
            ProcessKiller.setTrace(got::add);
            ProcessKiller.ON_TRACE.invoke(line.getPointer(), null);
            line.signal = 0;
            line.method = Method.SERVICE.bit;
            line.outcome = 3;
            line.write();
            ProcessKiller.ON_TRACE.invoke(line.getPointer(), null);
            ProcessKiller.setTrace(x -> {
                throw new IllegalStateException("dropped");
            });
            ProcessKiller.ON_TRACE.invoke(line.getPointer(), null);
            ProcessKiller.setTrace(null);
            ProcessKiller.ON_TRACE.invoke(line.getPointer(), null);
            assertEquals(Arrays.asList(ProcessKiller.ON_TRACE, ProcessKiller.ON_TRACE, null), given);
            assertEquals(2, got.size());
            TraceEvent e = got.get(0);
            assertEquals(4120, e.pid());
            assertEquals(Signal.INT, e.signal());
            assertEquals(Method.HELPER, e.method());
            assertEquals(TraceOutcome.FAILED, e.outcome());
            assertEquals(5, e.win32Error());
            assertTrue(e.othersMayHaveReceived());
            assertFalse(e.processNotEnded());
            assertEquals("[windows-kill] method=helper-attach attempt=2", e.text());
            assertNull(got.get(1).signal());
            assertEquals(Method.SERVICE, got.get(1).method());
            assertEquals(TraceOutcome.REQUESTED, got.get(1).outcome());
        } finally {
            lib.set(null, loaded);
        }
    }

    /** With setTrace's function, the trace's lines reach it on the thread that sends, before the call returns. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void theTraceGoesToSetTracesFunctionOnTheSendingThread() throws Exception {
        long pid = startTarget();
        List<TraceEvent> lines = new ArrayList<>(); // no lock: the function runs on this thread
        List<Thread> threads = new ArrayList<>();
        ProcessKiller.setTrace(e -> {
            if (e.pid() == pid) {
                lines.add(e);
                threads.add(Thread.currentThread());
            }
        });
        KillResult o;
        try {
            o = ProcessKiller.kill(
                    pid, Signal.INT, KillOptions.defaults().trace().waitFor(Duration.ofSeconds(10)));
        } finally {
            ProcessKiller.setTrace(null);
        }
        assertEquals(Boolean.TRUE, o.exited(), o.toString());
        List<TraceEvent> delivered = new ArrayList<>();
        for (TraceEvent e : lines) {
            if (e.outcome() == TraceOutcome.DELIVERED) {
                delivered.add(e);
            }
        }
        assertEquals(1, delivered.size(), lines.toString());
        assertEquals(o.method(), delivered.get(0).method());
        assertEquals(Signal.INT, delivered.get(0).signal());
        assertTrue(delivered.get(0).text().startsWith("[windows-kill] method="), lines.toString());
        for (Thread t : threads) {
            assertEquals(Thread.currentThread(), t);
        }
    }

    @Test
    void setHelperTimeoutRefusesZeroNegativeAndOverAnHour() {
        for (Duration bad : new Duration[] {Duration.ZERO, Duration.ofMillis(-1), Duration.ofMillis(3_600_001)}) {
            IllegalArgumentException e =
                    assertThrows(IllegalArgumentException.class, () -> ProcessKiller.setHelperTimeout(bad));
            assertTrue(e.getMessage().contains("helperTimeout"), e.getMessage());
        }
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void setHelperTimeoutTakesUpToAnHourAndNullForTheDefault() {
        ProcessKiller.setHelperTimeout(Duration.ofHours(1));
        ProcessKiller.setHelperTimeout(Duration.ofNanos(1));
        ProcessKiller.setHelperTimeout(null);
    }

    @Test
    void closeEndsProcessRefusesZeroAndRoundsUp() {
        KillOptions zero = KillOptions.defaults().closeEndsProcess(Duration.ZERO);
        IllegalArgumentException e =
                assertThrows(IllegalArgumentException.class, () -> ProcessKiller.kill(4, Signal.CLOSE, zero));
        assertTrue(e.getMessage().contains("closeEndsProcess must be above 0"), e.getMessage());
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.killTree(4, Signal.CLOSE, zero));
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.stopService("wk-x", zero));
        KillOptions nano = KillOptions.defaults().closeEndsProcess(Duration.ofNanos(1));
        assertEquals(1, nano.raw(Signal.CLOSE).closeEndMs);
        assertEquals(0, KillOptions.defaults().raw(Signal.CLOSE).closeEndMs);
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void closeEndsProcessNeedsSignalClose() {
        KillOptions options = KillOptions.defaults().closeEndsProcess(Duration.ofSeconds(1));
        for (Signal signal : Signal.values()) {
            WindowsKillException e =
                    assertThrows(WindowsKillException.class, () -> ProcessKiller.kill(0x7FFFFFF0L, signal, options));
            assertEquals(signal == Signal.CLOSE ? KillStatus.NO_SUCH_PROCESS : KillStatus.INVALID_ARGUMENT, e.status());
        }
    }

    @Test
    void timesBecomeWholeMillisecondsRoundedUp() {
        KillOptions o = KillOptions.defaults().waitFor(Duration.ofNanos(1)).forceAfter(Duration.ofMillis(2));
        assertEquals(1, o.rawWait().waitMs);
        assertEquals(2, o.rawWait().forceAfterMs);
        assertEquals(WkNative.NO_WAIT, KillOptions.defaults().rawWait().waitMs);
        Duration longest = Duration.ofMillis(0xFFFFFFFEL); // WK_MAX_WAIT: the most the library takes
        KillOptions most = KillOptions.defaults().waitFor(longest).forceAfter(longest);
        assertEquals(0xFFFFFFFE, most.rawWait().waitMs);
        assertEquals(0xFFFFFFFE, most.rawWait().forceAfterMs);
        assertThrows(
                IllegalArgumentException.class,
                () -> KillOptions.defaults().waitFor(longest.plusNanos(1)).rawWait());
        assertEquals(WkNative.FLAG_ALLOW_TERMINATE, KillOptions.defaults().raw(Signal.KILL).flags);
        assertEquals(
                0x02,
                KillOptions.defaults().methods(EnumSet.of(Method.KERNEL32)).raw(Signal.INT).methods);
    }

    @Test
    void treeFlagsCombine() {
        assertEquals(0, KillOptions.defaults().rawWait().treeFlags);
        assertEquals(
                WkNative.TREE_DESCENDANTS_ONLY | WkNative.TREE_END_BATCH_PROMPT,
                KillOptions.defaults()
                        .descendantsOnly()
                        .endBatchPrompt()
                        .waitFor(Duration.ofSeconds(1))
                        .rawWait()
                        .treeFlags);
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void theLibraryIsThisVersion() {
        assertEquals(ProcessKiller.VERSION, ProcessKiller.libraryVersion());
    }

    /** Only an unelevated process uses the cache in the user's profile; CI runs elevated, so there it's refused. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void onlyAnUnelevatedProcessUsesTheCache() {
        if (WkNative.Elevation.elevated()) {
            assertThrows(IllegalStateException.class, WkNative::cacheFolder);
        } else {
            assertEquals(WkNative.unpack(), WkNative.cacheFolder());
        }
    }

    /** The cache folder the package uses when not elevated (CI runs elevated, so the tests load from -Dwindowskill.dir). */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void unpackWritesTheCarriedFiles() throws IOException {
        java.nio.file.Path dir = WkNative.unpack();
        assertTrue(
                dir.getFileName()
                        .toString()
                        .startsWith("java-" + ProcessKiller.VERSION + "-" + WkNative.architecture() + "-"),
                dir.toString());
        String staged = System.getProperty(WkNative.DIR_PROPERTY);
        List<String> names =
                new ArrayList<>(Arrays.asList("windows_kill.dll", "wk-helper-" + WkNative.architecture() + ".exe"));
        if (WkNative.architecture().equals("x64")) {
            names.add("wk-helper-x86.exe"); // for 32-bit targets
        }
        for (String name : names) {
            java.nio.file.Path file = dir.resolve(name);
            assertTrue(Files.isRegularFile(file), file.toString());
            if (staged != null) {
                assertTrue(
                        java.util.Arrays.equals(Files.readAllBytes(Paths.get(staged, name)), Files.readAllBytes(file)),
                        name);
            }
        }
        assertEquals(dir, WkNative.unpack(), "the same folder again, nothing rewritten");
    }

    /** A helper in the folder that isn't this build's (an older version's, or one put there) is replaced before use. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void unpackReplacesAChangedHelper() throws IOException {
        java.nio.file.Path helper = WkNative.unpack().resolve("wk-helper-" + WkNative.architecture() + ".exe");
        byte[] carried = Files.readAllBytes(helper);
        Files.write(helper, "an older helper".getBytes(StandardCharsets.US_ASCII));
        WkNative.unpack();
        assertTrue(java.util.Arrays.equals(carried, Files.readAllBytes(helper)), "replaced");
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void ctrlCAndTheWait() throws IOException {
        long pid = startTarget();
        KillResult o =
                ProcessKiller.kill(pid, Signal.INT, KillOptions.defaults().waitFor(Duration.ofSeconds(10)));
        assertEquals(pid, o.pid());
        assertEquals(Boolean.TRUE, o.exited(), o.toString());
        assertFalse(o.forced());
        assertNotNull(o.method());
    }

    /** ping handles Ctrl+C and Ctrl+Break only: the shutdown event ends it. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void shutdownThroughKernel32() throws IOException {
        long pid = startTarget();
        KillResult o =
                ProcessKiller.kill(pid, Signal.SHUTDOWN, KillOptions.defaults().waitFor(Duration.ofSeconds(10)));
        assertEquals(Method.KERNEL32, o.method(), o.toString());
        assertEquals(Boolean.TRUE, o.exited(), o.toString());
    }

    /** The Process overload: its PID on Java 8 too, where Process has no pid(). */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void killTakesAProcess() throws IOException {
        long pid = startTarget();
        KillResult o =
                ProcessKiller.kill(target, Signal.INT, KillOptions.defaults().waitFor(Duration.ofSeconds(10)));
        assertEquals(pid, o.pid());
        assertEquals(Boolean.TRUE, o.exited(), o.toString());
        assertThrows(NullPointerException.class, () -> ProcessKiller.kill((Process) null, Signal.INT));
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void forceAfterEndsOneThatIgnoresIt() throws IOException {
        long pid = startTarget();
        KillResult o =
                ProcessKiller.kill(pid, Signal.BREAK, KillOptions.defaults().forceAfter(Duration.ofMillis(300)));
        assertTrue(o.forced(), o.toString());
        assertEquals(Boolean.TRUE, o.exited());
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void ctrlCExitCodeWhenForced() throws IOException, InterruptedException {
        long pid = startTarget();
        KillOptions options =
                KillOptions.defaults().forceAfter(Duration.ofMillis(300)).ctrlCExitCode();
        KillResult o = ProcessKiller.kill(pid, Signal.BREAK, options);
        assertTrue(o.forced(), o.toString());
        assertEquals(0xC000013A, target.waitFor());
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void killEndsItWithNoFlag() throws IOException {
        long pid = startTarget();
        KillResult o =
                ProcessKiller.kill(pid, Signal.KILL, KillOptions.defaults().waitFor(Duration.ofSeconds(5)));
        assertEquals(Boolean.TRUE, o.exited());
        assertEquals(Method.TERMINATE, o.method());
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void aMissingProcessThrows() {
        WindowsKillException e =
                assertThrows(WindowsKillException.class, () -> ProcessKiller.kill(0x7FFFFFF0L, Signal.INT));
        assertEquals(KillStatus.NO_SUCH_PROCESS, e.status());
        assertTrue(e.getMessage().startsWith("windows-kill: "), e.getMessage());
    }

    /** wk_explanation is the header's 4.0 layout, and a successful explanation maps as the library filled it. */
    @Test
    void anExplanationIsTheLibrarys() {
        WkNative.Explanation e = new WkNative.Explanation();
        assertEquals(88, e.size()); // WK_EXPLANATION_SIZE_4_0
        assertEquals(28, new WkNative.TreeResult().size()); // with ok, 4.0.0-beta.24
        e.status = WkNative.STATUS_REQUESTED;
        e.method = Method.KERNEL32.bit;
        e.notes = WkNative.NOTE_CTRL_C_IGNORED | WkNative.NOTE_SENT_BREAK | WkNative.NOTE_GUI_PROGRAM;
        e.machine = 0x8664;
        e.subsystem = 3;
        e.ignoresCtrlC = 1;
        e.kernel32.check = 2;
        e.helper.check = 3;
        e.helper.reason = 4;
        e.window.check = 3;
        e.window.win32Error = 5;
        KillExplanation x = ProcessKiller.explained(e, 1236);
        assertNull(x.error());
        KillResult r = x.result();
        assertEquals(1236, r.pid());
        assertEquals(Method.KERNEL32, r.method());
        assertTrue(r.requested() && r.ctrlCIgnored() && r.sentBreak() && r.guiProgram());
        assertNull(r.exited());
        assertEquals(0x8664, x.machine());
        assertEquals(3, x.subsystem());
        assertEquals(Boolean.TRUE, x.ignoresCtrlC());
        assertNull(x.othersOnConsole());
        assertEquals(KillCheck.UNSURE, x.kernel32().check());
        assertEquals(KillCheck.REFUSED, x.helper().check());
        assertEquals(KillReason.SHARED_CONSOLE, x.helper().reason());
        assertEquals(5, x.window().win32Error());
        assertEquals(KillCheck.NOT_TRIED, x.terminate().check());
        e.terminate.check = 3;
        e.terminate.reason = 20; // one this version doesn't know keeps its number
        MethodCheck unknown = ProcessKiller.explained(e, 1236).terminate();
        assertEquals(KillReason.NONE, unknown.reason());
        assertEquals(20, unknown.reasonCode());
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void explainSaysWhatASendWouldDoAndSendsNothing() throws Exception {
        long pid = startTarget();
        KillExplanation e = ProcessKiller.explain(pid, Signal.INT);
        assertNull(e.error(), e.toString());
        assertEquals(pid, e.result().pid());
        assertEquals(Method.KERNEL32, e.result().method());
        // Unsure through a helper: a 64-bit ping from a 32-bit JVM.
        assertTrue(
                EnumSet.of(KillCheck.PASSED, KillCheck.UNSURE)
                        .contains(e.kernel32().check()),
                e.toString());
        assertEquals(KillCheck.NOT_TRIED, e.terminate().check());
        assertEquals(3, e.subsystem());
        assertNull(e.othersOnConsole());
        assertTrue(e.machine() != 0);
        KillExplanation killing = ProcessKiller.explain(pid, Signal.KILL);
        assertEquals(Method.TERMINATE, killing.result().method());
        assertEquals(KillCheck.PASSED, killing.terminate().check());
        KillExplanation gone = ProcessKiller.explain(0x7FFFFFF0L, Signal.INT);
        assertEquals(KillStatus.NO_SUCH_PROCESS, gone.error().status());
        assertEquals(KillCheck.NOT_TRIED, gone.kernel32().check());
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.explain(0, Signal.INT));
        // What kill refuses, explain refuses (wk_check_options); a wait kill takes is no error.
        Duration second = Duration.ofSeconds(1);
        KillOptions none = KillOptions.defaults();
        assertEquals(
                KillStatus.INVALID_ARGUMENT,
                ProcessKiller.explain(pid, Signal.KILL, none.forceAfter(second))
                        .error()
                        .status());
        KillExplanation shortWait =
                ProcessKiller.explain(pid, Signal.INT, none.waitFor(second).forceAfter(second.multipliedBy(2)));
        assertEquals(KillStatus.INVALID_ARGUMENT, shortWait.error().status());
        assertEquals(KillCheck.NOT_TRIED, shortWait.kernel32().check());
        assertEquals(
                KillStatus.INVALID_ARGUMENT,
                ProcessKiller.explain(pid, Signal.INT, none.descendantsOnly())
                        .error()
                        .status());
        assertNull(ProcessKiller.explain(
                        pid, Signal.INT, none.waitFor(second.multipliedBy(2)).forceAfter(second))
                .error());
        Thread.sleep(500);
        assertTrue(target.isAlive(), "nothing was sent");
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void existsTellsWhetherAProcessExists() throws IOException {
        assertTrue(ProcessKiller.exists(startTarget()));
        assertTrue(ProcessKiller.exists(4), "System exists, though this process may not open it");
        assertFalse(ProcessKiller.exists(0x7FFFFFF0L));
        WindowsKillException e = assertThrows(WindowsKillException.class, () -> ProcessKiller.exists(1233));
        assertEquals(KillStatus.INVALID_ARGUMENT, e.status());
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.exists(0));
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void aMissingServiceThrows() {
        WindowsKillException e =
                assertThrows(WindowsKillException.class, () -> ProcessKiller.stopService("wk-no-such-service-here"));
        assertEquals(KillStatus.NO_SUCH_PROCESS, e.status());
        assertEquals(1060, e.win32Error());
        assertNull(e.result().method(), "nothing was asked");
        assertThrows(IllegalArgumentException.class, () -> ProcessKiller.stopService(""));
        KillOptions service = KillOptions.defaults().methods(EnumSet.of(Method.SERVICE)); // only for results
        for (org.junit.jupiter.api.function.Executable call : new org.junit.jupiter.api.function.Executable[] {
            () -> ProcessKiller.stopService("wk-no-such-service-here", service),
            () -> ProcessKiller.kill(0x7FFFFFF0L, Signal.INT, service)
        }) {
            assertEquals(
                    KillStatus.INVALID_ARGUMENT,
                    assertThrows(WindowsKillException.class, call).status());
        }
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void aTreeAndDescendantsOnly() throws IOException {
        long pid = startTarget();
        WindowsKillException none = assertThrows(
                WindowsKillException.class,
                () -> ProcessKiller.killTree(
                        pid, Signal.INT, KillOptions.defaults().descendantsOnly()));
        assertEquals(KillStatus.NO_SUCH_PROCESS, none.status());
        KillTreeResult t =
                ProcessKiller.killTree(pid, Signal.INT, KillOptions.defaults().waitFor(Duration.ofSeconds(10)));
        assertTrue(t.ok(), t.toString());
        assertEquals(1, t.processes().size());
        assertEquals(pid, t.processes().get(0).pid());
    }

    /** What an exited process left running is reached: through its handle on Java 8, by its PID on later versions. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void aTreeWhoseRootHasExited() throws Exception {
        Process cmd = new ProcessBuilder("cmd", "/d", "/c", "start", "/b", "ping", "-n", "30", "127.0.0.1")
                .redirectErrorStream(true)
                .redirectOutput(new java.io.File("NUL"))
                .start();
        cmd.waitFor();
        boolean java8 = System.getProperty("java.version").startsWith("1.8");
        assertEquals(java8, ProcessKiller.handleOf(cmd) != null);
        KillTreeResult t =
                ProcessKiller.killTree(cmd, Signal.KILL, KillOptions.defaults().waitFor(Duration.ofSeconds(5)));
        assertEquals(2, t.processes().size(), t.toString());
        assertEquals(Boolean.TRUE, t.processes().get(0).result().exited());
        assertEquals(ProcessKiller.pidOf(cmd), t.processes().get(1).pid());
        assertEquals(KillStatus.NO_SUCH_PROCESS, t.processes().get(1).error().status());
        assertTrue(t.ok(), t.toString());
    }

    /** Searches look only for a token these processes' command lines hold, never for a common program. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void findAndKillMatchingReachOnlyTheProcessesStartedHere() throws Exception {
        String token = "wk-match-" + java.util.UUID.randomUUID();
        List<Process> started = new ArrayList<>();
        try {
            for (int i = 0; i < 2; i++) {
                started.add(new ProcessBuilder("cmd", "/d", "/c", "ping -n 30 127.0.0.1 >nul & rem " + token)
                        .redirectErrorStream(true)
                        .redirectOutput(new java.io.File("NUL"))
                        .start());
            }
            List<Long> ids = new ArrayList<>();
            for (Process p : started) {
                ids.add(ProcessKiller.pidOf(p));
            }
            ids.sort(null);
            ProcessMatch match = ProcessMatch.create().commandLine(token);
            List<Long> found = new ArrayList<>();
            for (MatchedProcess p : ProcessKiller.find(match)) {
                found.add(p.pid());
                p.close();
            }
            found.sort(null);
            assertEquals(ids, found);

            WindowsKillException refused =
                    assertThrows(WindowsKillException.class, () -> ProcessKiller.killMatching(match, Signal.KILL));
            assertEquals(KillStatus.SEVERAL_MATCHES, refused.status());
            for (long id : ids) {
                assertTrue(ProcessKiller.exists(id), "nothing was sent");
            }

            KillTreeResult t = ProcessKiller.killMatching(
                    match.all(true), Signal.KILL, KillOptions.defaults().waitFor(Duration.ofSeconds(10)));
            assertTrue(t.ok(), t.toString());
            List<Long> signaled = new ArrayList<>();
            for (KillTreeEntry e : t.processes()) {
                signaled.add(e.pid());
            }
            signaled.sort(null);
            assertEquals(ids, signaled);
            assertTrue(ProcessKiller.find(match).isEmpty());
            assertTrue(ProcessKiller.find(match.allowCritical(true)).isEmpty()); // a flag the library knows
            WindowsKillException none =
                    assertThrows(WindowsKillException.class, () -> ProcessKiller.killMatching(match, Signal.KILL));
            assertEquals(KillStatus.NO_SUCH_PROCESS, none.status());
        } finally {
            for (Process p : started) {
                try {
                    ProcessKiller.killTree(p, Signal.KILL); // and its ping
                } catch (WindowsKillException e) {
                    p.destroyForcibly(); // gone already
                }
            }
        }
    }

    /** The one process startTarget started with this timeout. */
    private static MatchedProcess findTarget(long pid, String timeout) {
        List<MatchedProcess> found = ProcessKiller.find(ProcessMatch.create().commandLine("-w " + timeout));
        assertEquals(1, found.size(), found.toString());
        assertEquals(pid, found.get(0).pid());
        return found.get(0);
    }

    private static String uniqueTimeout() {
        return String.valueOf(java.util.concurrent.ThreadLocalRandom.current().nextInt(1_000_000_000, 2_000_000_000));
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void killAndKillTreeSendThroughAMatchedProcess() throws Exception {
        KillOptions wait = KillOptions.defaults().waitFor(Duration.ofSeconds(10));
        for (boolean tree : new boolean[] {false, true}) {
            String timeout = uniqueTimeout();
            long pid = startTarget(timeout);
            MatchedProcess closed = findTarget(pid, timeout);
            closed.close();
            assertThrows(IllegalStateException.class, () -> ProcessKiller.kill(closed, Signal.KILL, wait));
            assertThrows(IllegalStateException.class, () -> ProcessKiller.killTree(closed, Signal.KILL, wait));
            assertTrue(target.isAlive(), "nothing was sent");

            try (MatchedProcess held = findTarget(pid, timeout)) {
                if (tree) {
                    KillTreeResult t = ProcessKiller.killTree(held, Signal.KILL, wait);
                    assertTrue(t.ok(), t.toString());
                    assertEquals(1, t.processes().size());
                    assertEquals(pid, t.processes().get(0).pid());
                } else {
                    KillResult r = ProcessKiller.kill(held, Signal.KILL, wait);
                    assertEquals(pid, r.pid());
                    assertEquals(Boolean.TRUE, r.exited());
                }
                // It has exited, but the match still holds it: nothing goes to another process.
                WindowsKillException gone =
                        assertThrows(WindowsKillException.class, () -> ProcessKiller.kill(held, Signal.KILL, wait));
                assertEquals(KillStatus.NO_SUCH_PROCESS, gone.status());
                KillTreeResult again = ProcessKiller.killTree(held, Signal.KILL, wait);
                assertEquals(1, again.processes().size());
                assertEquals(pid, again.processes().get(0).pid());
                assertEquals(
                        KillStatus.NO_SUCH_PROCESS,
                        again.processes().get(0).error().status());
            }
        }
    }

    /**
     * A close() during a send, here from the trace's function, so after the signal and before the wait: the call holds
     * its own handle, so the wait and the forced end still reach the process.
     */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void aMatchedProcessClosedDuringASendStaysHeldForIt() throws Exception {
        KillOptions options = KillOptions.defaults().trace().forceAfter(Duration.ofMillis(300));
        for (boolean tree : new boolean[] {false, true}) {
            String timeout = uniqueTimeout();
            long pid = startTarget(timeout);
            MatchedProcess held = findTarget(pid, timeout);
            List<TraceEvent> lines = new ArrayList<>(); // no lock: the function runs on this thread
            ProcessKiller.setTrace(e -> {
                if (e.pid() == pid) {
                    lines.add(e);
                    held.close();
                }
            });
            KillResult r;
            try {
                if (tree) {
                    KillTreeResult t = ProcessKiller.killTree(held, Signal.BREAK, options);
                    assertTrue(t.ok(), t.toString());
                    assertEquals(1, t.processes().size());
                    r = t.processes().get(0).result();
                } else {
                    r = ProcessKiller.kill(held, Signal.BREAK, options);
                }
            } finally {
                ProcessKiller.setTrace(null);
                held.close();
            }
            assertFalse(lines.isEmpty(), "closed during the send");
            assertEquals(pid, r.pid());
            assertTrue(r.forced(), r.toString());
            assertEquals(Boolean.TRUE, r.exited());
            assertThrows(IllegalStateException.class, () -> ProcessKiller.kill(held, Signal.KILL, options));
        }
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void cancellingTheFutureEndsTheWaitAndNothingIsForced() throws Exception {
        long pid = startTarget();
        CompletableFuture<KillResult> f = ProcessKiller.killAsync(
                pid,
                Signal.BREAK,
                KillOptions.defaults().waitFor(Duration.ofSeconds(30)).forceAfter(Duration.ofSeconds(5)));
        Thread.sleep(300);
        assertTrue(
                f.cancel(true),
                () -> "finished before the cancel: "
                        + f.handle((o, e) -> String.valueOf(o != null ? o : e)).join());
        assertThrows(CancellationException.class, f::join);
        // Past forceAfter: a cancel that never reached the library would have it ended by now.
        assertFalse(target.waitFor(8, TimeUnit.SECONDS), "forced after the cancel");
    }

    /**
     * The copy of the library's rule for a helper folder, against tests/vectors/helper-dirs.json, which the library is
     * checked against too (by its own tests and the Rust crate's). One string per line, with \\ the only escape.
     */
    @Test
    void onlyAnAbsoluteFolderIsUnpackedTo() throws IOException {
        String json = new String(
                Files.readAllBytes(Paths.get("../../tests/vectors/helper-dirs.json")), StandardCharsets.UTF_8);
        int checked = 0;
        for (String part : new String[] {"accepted", "refused"}) {
            int start = json.indexOf("\"" + part + "\": [");
            assertTrue(start >= 0, part);
            Matcher m =
                    Pattern.compile("(?m)^\\s*\"(.*)\",?$").matcher(json.substring(start, json.indexOf(']', start)));
            while (m.find()) {
                String path = m.group(1).replace("\\\\", "\\");
                assertEquals(part.equals("accepted"), WkNative.isAbsoluteFolder(path), part + ": " + path);
                checked++;
            }
        }
        Matcher m = Pattern.compile("\\{\"fill\": \"(.+?)\", \"count\": (\\d+), \"accepted\": (true|false)\\}")
                .matcher(json);
        while (m.find()) {
            String fill = m.group(1);
            StringBuilder path = new StringBuilder("C:\\");
            for (int i = Integer.parseInt(m.group(2)); i > 0; i--) {
                path.append(fill);
            }
            assertEquals(Boolean.parseBoolean(m.group(3)), WkNative.isAbsoluteFolder(path.toString()), m.group());
            checked++;
        }
        assertTrue(checked >= 30, checked + " cases");
    }

    /** An elevated token, one with uiAccess, and one with a flag that can't be read (null). */
    @Test
    void uiAccessCountsAsElevated() {
        final int elevation = 20; // TOKEN_INFORMATION_CLASS
        final int uiAccess = 26;
        assertFalse(WkNative.Elevation.countsAsElevated(c -> 0));
        assertTrue(WkNative.Elevation.countsAsElevated(c -> c == elevation ? 1 : 0));
        assertTrue(WkNative.Elevation.countsAsElevated(c -> c == uiAccess ? 1 : 0));
        assertTrue(WkNative.Elevation.countsAsElevated(c -> c == elevation ? null : Integer.valueOf(0)));
        assertTrue(WkNative.Elevation.countsAsElevated(c -> c == uiAccess ? null : Integer.valueOf(0)));
    }

    /** A relative LOCALAPPDATA would put the DLL under the current folder: refused, with nothing written. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void unpackRefusesARelativeFolder() throws IOException {
        java.nio.file.Path relative = Files.createTempDirectory(Paths.get("target"), "wk-relative");
        java.nio.file.Path device = Files.createTempDirectory("wk-device");
        for (String base : new String[] {relative.toString(), "\\\\?\\" + device}) {
            IllegalStateException e = assertThrows(IllegalStateException.class, () -> WkNative.unpack(base));
            assertTrue(e.getMessage().contains("LOCALAPPDATA is not an absolute path"), e.getMessage());
        }
        Files.delete(relative); // fails if anything was written there
        Files.delete(device);
    }

    /** The folder in -Dwindowskill.dir follows the same rule: a relative one would be under the current folder. */
    @Test
    void aRelativeLibraryFolderIsRefused() {
        IllegalStateException e =
                assertThrows(IllegalStateException.class, () -> WkNative.libraryFolder("wk-relative"));
        assertTrue(e.getMessage().contains("windowskill.dir is not an absolute path"), e.getMessage());
        assertEquals(Paths.get("C:\\helpers"), WkNative.libraryFolder("C:\\helpers"));
    }

    /** The uiAccess flag can be read, and this program doesn't have it; an unreadable token counts as elevated. */
    @Test
    @EnabledOnOs(OS.WINDOWS)
    void theUiAccessFlagIsRead() {
        final int uiAccess = 26; // TokenUIAccess
        WkNative.Elevation.Kernel32 kernel32 = Native.load("kernel32", WkNative.Elevation.Kernel32.class);
        WkNative.Elevation.Advapi32 advapi32 = Native.load("advapi32", WkNative.Elevation.Advapi32.class);
        PointerByReference token = new PointerByReference();
        assertTrue(advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), WkNative.Elevation.TOKEN_QUERY, token));
        try {
            assertEquals(Integer.valueOf(0), WkNative.Elevation.tokenFlag(advapi32, token.getValue(), uiAccess));
        } finally {
            kernel32.CloseHandle(token.getValue());
        }
        assertTrue(WkNative.Elevation.countsAsElevated(c -> WkNative.Elevation.tokenFlag(advapi32, null, c)));
    }
}
