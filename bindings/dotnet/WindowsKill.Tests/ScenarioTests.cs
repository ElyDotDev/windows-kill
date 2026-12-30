using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.RegularExpressions;
using WindowsKill;
using Xunit;

// The tests start and signal real processes: one at a time, not this class beside ProcessKillerTests.
[assembly: CollectionBehavior(DisableTestParallelization = true)]

namespace WindowsKill.Tests;

// The shared scenarios (tests/vectors/scenarios.json), each a real send through this package's API. They run where
// WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere they're
// skipped, or fail with WK_SCENARIOS_REQUIRED (CI; the adapter's xUnit.FailSkips hides a skip, and passes). Each runs the target of its own architecture: a caller of another one takes other paths.
public class ScenarioTests
{
    static readonly string? Targets = Environment.GetEnvironmentVariable("WK_SCENARIO_TARGETS");

    static readonly string? Target = Targets == null
        ? null
        : Path.Combine(Targets, System.Runtime.InteropServices.RuntimeInformation.ProcessArchitecture.ToString().ToLowerInvariant(),
            "wk_scenario_target.exe");

    sealed class ScenarioTheoryAttribute : TheoryAttribute
    {
        public ScenarioTheoryAttribute() => Skip =
            Target == null && Environment.GetEnvironmentVariable("WK_SCENARIOS_REQUIRED") == null ? "WK_SCENARIO_TARGETS is not set" : null;
    }

    static JsonElement[] Load()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null && !File.Exists(Path.Combine(dir.FullName, "tests", "vectors", "scenarios.json")))
        {
            dir = dir.Parent;
        }
        Assert.NotNull(dir);
        using var json = JsonDocument.Parse(File.ReadAllText(Path.Combine(dir!.FullName, "tests", "vectors", "scenarios.json")));
        return json.RootElement.GetProperty("scenarios").EnumerateArray().Select(s => s.Clone()).ToArray();
    }

    public static IEnumerable<object[]> Names() => Load().Select(s => new object[] { s.GetProperty("name").GetString()! });

    static string Kebab(string name) => Regex.Replace(name, "(?<=[a-z0-9])([A-Z])", "-$1").ToLowerInvariant();

    // The target's PID; with a variable, the target has it too (and its console's host).
    static int Start(string mode, (string Name, string Value)? variable = null)
    {
        var info = new ProcessStartInfo(Target!, mode) { RedirectStandardOutput = true, UseShellExecute = false };
        if (variable is { } v)
            info.Environment[v.Name] = v.Value;
        using var p = Process.Start(info)!;
        string output = p.StandardOutput.ReadToEnd();
        p.WaitForExit();
        Assert.Equal(0, p.ExitCode);
        return int.Parse(output.Trim());
    }

    // No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
    [ScenarioTheory]
    [MemberData(nameof(Names))]
    public void Scenario(string name)
    {
        Assert.True(Target != null, "WK_SCENARIO_TARGETS is not set");
        var s = Load().Single(x => x.GetProperty("name").GetString() == name);
        string Text(string key) => s.GetProperty(key).ToString();
        bool Has(string key) => s.TryGetProperty(key, out _);
        // A match scenario's variable, made up per run: only its target has it, never this process.
        var variable = ($"WK_SCENARIO_{Environment.ProcessId}_{Guid.NewGuid():N}", Guid.NewGuid().ToString("N"));
        int pid = Start(Text("target"), Text("call") == "match" ? variable : null);
        var actual = new Dictionary<string, string>();
        if (Text("call") == "exists")
        {
            actual["exists"] = ProcessKiller.Exists(pid).ToString().ToLowerInvariant();
        }
        else
        {
            var signal = Text("signal") switch
            {
                "SIGINT" => Signal.Int,
                "SIGBREAK" => Signal.Break,
                "SIGCLOSE" => Signal.Close,
                "SIGTERM" => Signal.Term,
                "SIGKILL" => Signal.Kill,
                var other => throw new ArgumentException(other),
            };
            var options = new KillOptions
            {
                Wait = Has("wait_ms") ? TimeSpan.FromMilliseconds(s.GetProperty("wait_ms").GetInt32()) : null,
                ForceAfter = Has("force_after_ms") ? TimeSpan.FromMilliseconds(s.GetProperty("force_after_ms").GetInt32()) : null,
                Methods = Has("methods")
                    ? Text("methods").Split(',').Aggregate(Methods.None, (all, m) => all | Enum.Parse<Methods>(m, ignoreCase: true))
                    : null,
                BreakIfCtrlCIgnored = Has("break_if_ctrl_c_ignored") && s.GetProperty("break_if_ctrl_c_ignored").GetBoolean(),
                DescendantsOnly = Has("descendants_only") && s.GetProperty("descendants_only").GetBoolean(),
            };
            if (Text("call") == "match")
            {
                var match = new ProcessMatch { EnvName = variable.Item1, EnvValue = variable.Item2, All = true };
                try
                {
                    var found = ProcessKiller.KillMatching(match, signal, options);
                    actual["ok"] = found.Ok.ToString().ToLowerInvariant();
                    actual["status"] = "ok";
                    actual["count"] = found.Processes.Count.ToString();
                    Assert.All(found.Processes, p => Assert.True(p.ProcessId == pid && p.Result?.Exited == true,
                        $"{p} (the target is {pid}, not its console's host)"));
                }
                catch (WindowsKillException e)
                {
                    actual["ok"] = "false";
                    actual["status"] = Kebab(e.Status.ToString());
                }
                // A 32-bit process on 64-bit Windows can't read 64-bit environments.
                if (Has("wow64") && Environment.Is64BitOperatingSystem && !Environment.Is64BitProcess)
                {
                    Assert.Equal(Text("wow64"), actual["status"]);
                    return;
                }
            }
            else if (Text("call") == "tree")
            {
                var tree = ProcessKiller.KillTree(pid, signal, options);
                actual["ok"] = tree.Ok.ToString().ToLowerInvariant();
                actual["count"] = tree.Processes.Count.ToString();
                Assert.All(tree.Processes, p => Assert.True(p.Result?.Exited == true, $"{p}"));
            }
            else
            {
                try
                {
                    var r = ProcessKiller.Kill(pid, signal, options);
                    actual["ok"] = "true";
                    actual["status"] = r.Requested ? "requested" : "ok";
                    actual["method"] = r.Method == Methods.None ? "" : Kebab(r.Method.ToString());
                    actual["exited"] = r.Exited?.ToString().ToLowerInvariant() ?? "";
                    actual["forced"] = r.Forced.ToString().ToLowerInvariant();
                    actual["ctrl_c_ignored"] = r.CtrlCIgnored.ToString().ToLowerInvariant();
                    actual["sent_break"] = r.SentBreak.ToString().ToLowerInvariant();
                }
                catch (WindowsKillException e)
                {
                    actual["ok"] = "false";
                    actual["status"] = Kebab(e.Status.ToString());
                }
            }
        }
        foreach (var key in new[] { "ok", "status", "method", "exited", "forced", "ctrl_c_ignored", "sent_break", "count", "exists" })
        {
            if (Has(key))
            {
                // JsonElement.ToString() gives True/False for booleans and "" for null.
                string want = s.GetProperty(key).ValueKind switch
                {
                    JsonValueKind.True => "true",
                    JsonValueKind.False => "false",
                    _ => Text(key),
                };
                Assert.True(actual.TryGetValue(key, out var got) && got == want, $"{name}: {key} {got}, not {want}");
            }
        }
    }
}
