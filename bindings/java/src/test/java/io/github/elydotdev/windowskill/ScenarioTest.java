package io.github.elydotdev.windowskill;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.time.Duration;
import java.util.ArrayList;
import java.util.EnumSet;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.junit.jupiter.api.DynamicTest;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.TestFactory;

/**
 * The shared scenarios (tests/vectors/scenarios.json), each a real send through this package's API. They run where
 * WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
 * they're skipped, or fail with WK_SCENARIOS_REQUIRED. Each runs the target of its own architecture: a caller of
 * another one takes other paths.
 */
class ScenarioTest {
    private static final Pattern PAIR = Pattern.compile("\"(\\w+)\": (\"[^\"]*\"|[^,}]+)");

    /** Each scenario's line as key to raw value (strings without their quotes): the file keeps each one on a line. */
    static List<Map<String, String>> scenarios(String json) {
        List<Map<String, String>> all = new ArrayList<>();
        for (String line : json.split("\n")) {
            if (!line.trim().startsWith("{\"name\"")) {
                continue;
            }
            Map<String, String> s = new HashMap<>();
            Matcher m = PAIR.matcher(line);
            while (m.find()) {
                s.put(m.group(1), m.group(2).replace("\"", "").trim());
            }
            all.add(s);
        }
        return all;
    }

    @Test
    void readsEachScenarioLine() {
        Map<String, String> s = scenarios("  {\"name\": \"a\", \"wait_ms\": 10, \"methods\": \"helper,kernel32\", "
                        + "\"exited\": null},\n")
                .get(0);
        assertEquals("a", s.get("name"));
        assertEquals("10", s.get("wait_ms"));
        assertEquals("helper,kernel32", s.get("methods"));
        assertEquals("null", s.get("exited"));
    }

    /** The target's PID; with {@code envName}, the target has that variable too (and its console's host). */
    private static long start(String target, String mode, String envName, String envValue)
            throws IOException, InterruptedException {
        ProcessBuilder builder = new ProcessBuilder(target, mode);
        if (envName != null) {
            builder.environment().put(envName, envValue);
        }
        Process p = builder.start();
        String line;
        try (BufferedReader out =
                new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
            line = out.readLine();
        }
        assertEquals(0, p.waitFor());
        return Long.parseLong(line.trim());
    }

    private static String kebab(String constant) {
        return constant.toLowerCase(Locale.ROOT).replace('_', '-');
    }

    // No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
    @TestFactory
    List<DynamicTest> everySharedScenario() throws IOException {
        String targets = System.getenv().getOrDefault("WK_SCENARIO_TARGETS", "");
        boolean required =
                !System.getenv().getOrDefault("WK_SCENARIOS_REQUIRED", "").isEmpty();
        assumeTrue(required || !targets.isEmpty(), "WK_SCENARIO_TARGETS is not set");
        assertFalse(targets.isEmpty(), "WK_SCENARIO_TARGETS is not set");
        String arch = System.getProperty("os.arch");
        arch = arch.equals("amd64") ? "x64" : arch.equals("aarch64") ? "arm64" : "x86";
        String target = Paths.get(targets, arch, "wk_scenario_target.exe").toString();
        String json =
                new String(Files.readAllBytes(Paths.get("../../tests/vectors/scenarios.json")), StandardCharsets.UTF_8);
        List<DynamicTest> tests = new ArrayList<>();
        for (Map<String, String> s : scenarios(json)) {
            tests.add(DynamicTest.dynamicTest(s.get("name"), () -> run(target, s)));
        }
        assertTrue(tests.size() >= 10, tests.size() + " scenarios read");
        return tests;
    }

    private static void run(String target, Map<String, String> s) throws IOException, InterruptedException {
        // A match scenario's variable, made up per run: only its target has it, never this process.
        boolean match = s.get("call").equals("match");
        String envName = "WK_SCENARIO_" + System.nanoTime();
        String envValue = java.util.UUID.randomUUID().toString();
        long pid = start(target, s.get("target"), match ? envName : null, envValue);
        Map<String, String> actual = new HashMap<>();
        if (s.get("call").equals("exists")) {
            actual.put("exists", String.valueOf(ProcessKiller.exists(pid)));
        } else {
            Signal signal = Signal.valueOf(s.get("signal").substring(3)); // SIGINT -> INT
            KillOptions options = KillOptions.defaults()
                    .breakIfCtrlCIgnored("true".equals(s.get("break_if_ctrl_c_ignored")))
                    .descendantsOnly("true".equals(s.get("descendants_only")));
            if (s.containsKey("wait_ms")) {
                options = options.waitFor(Duration.ofMillis(Long.parseLong(s.get("wait_ms"))));
            }
            if (s.containsKey("force_after_ms")) {
                options = options.forceAfter(Duration.ofMillis(Long.parseLong(s.get("force_after_ms"))));
            }
            if (s.containsKey("methods")) {
                EnumSet<Method> methods = EnumSet.noneOf(Method.class);
                for (String m : s.get("methods").split(",")) {
                    methods.add(Method.valueOf(m.toUpperCase(Locale.ROOT)));
                }
                options = options.methods(methods);
            }
            if (match) {
                try {
                    KillTreeResult found = ProcessKiller.killMatching(
                            ProcessMatch.create()
                                    .envName(envName)
                                    .envValue(envValue)
                                    .all(true),
                            signal,
                            options);
                    actual.put("ok", String.valueOf(found.ok()));
                    actual.put("status", "ok");
                    actual.put("count", String.valueOf(found.processes().size()));
                    for (KillTreeEntry p : found.processes()) {
                        assertTrue(
                                p.pid() == pid
                                        && p.result() != null
                                        && Boolean.TRUE.equals(p.result().exited()),
                                p + " (the target is " + pid + ", not its console's host)");
                    }
                } catch (WindowsKillException e) {
                    actual.put("ok", "false");
                    actual.put("status", kebab(e.status().name()));
                }
                // A 32-bit JVM on 64-bit Windows can't read 64-bit environments.
                if (s.containsKey("wow64") && System.getenv("PROCESSOR_ARCHITEW6432") != null) {
                    assertEquals(s.get("wow64"), actual.get("status"), s.get("name"));
                    return;
                }
            } else if (s.get("call").equals("tree")) {
                KillTreeResult tree = ProcessKiller.killTree(pid, signal, options);
                actual.put("ok", String.valueOf(tree.ok()));
                actual.put("count", String.valueOf(tree.processes().size()));
                for (KillTreeEntry p : tree.processes()) {
                    assertTrue(
                            p.result() != null && Boolean.TRUE.equals(p.result().exited()), p.toString());
                }
            } else {
                try {
                    KillResult r = ProcessKiller.kill(pid, signal, options);
                    actual.put("ok", "true");
                    actual.put("status", r.requested() ? "requested" : "ok");
                    actual.put(
                            "method",
                            r.method() == null ? "null" : kebab(r.method().name()));
                    actual.put("exited", String.valueOf(r.exited()));
                    actual.put("forced", String.valueOf(r.forced()));
                    actual.put("ctrl_c_ignored", String.valueOf(r.ctrlCIgnored()));
                    actual.put("sent_break", String.valueOf(r.sentBreak()));
                } catch (WindowsKillException e) {
                    actual.put("ok", "false");
                    actual.put("status", kebab(e.status().name()));
                }
            }
        }
        for (String key : new String[] {
            "ok", "status", "method", "exited", "forced", "ctrl_c_ignored", "sent_break", "count", "exists"
        }) {
            if (s.containsKey(key)) {
                assertEquals(s.get(key), actual.get(key), s.get("name") + ": " + key + " " + actual);
            }
        }
    }
}
