package windowskill

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"testing"
	"time"
)

// The shared scenarios (tests/vectors/scenarios.json), each a real send through this module's API. They run where
// WK_SCENARIO_TARGETS names the folder of wk_scenario_target.exe per architecture (CI's Windows jobs); elsewhere
// they're skipped, or fail with WK_SCENARIOS_REQUIRED. Each runs the target of its own architecture: a caller of
// another one takes other paths.
func TestSharedScenarios(t *testing.T) {
	targets := os.Getenv("WK_SCENARIO_TARGETS")
	if targets == "" {
		if os.Getenv("WK_SCENARIOS_REQUIRED") != "" {
			t.Fatal("WK_SCENARIO_TARGETS is not set")
		}
		t.Skip("WK_SCENARIO_TARGETS is not set")
	}
	arch := map[string]string{"386": "x86", "arm64": "arm64"}[runtime.GOARCH]
	if arch == "" {
		arch = "x64"
	}
	target := filepath.Join(targets, arch, "wk_scenario_target.exe")
	data, err := os.ReadFile(filepath.Join("..", "..", "tests", "vectors", "scenarios.json"))
	if err != nil {
		t.Fatal(err)
	}
	var vectors struct{ Scenarios []map[string]any }
	if err := json.Unmarshal(data, &vectors); err != nil {
		t.Fatal(err)
	}
	signals := map[string]Signal{"SIGINT": SigInt, "SIGBREAK": SigBreak, "SIGCLOSE": SigClose, "SIGTERM": SigTerm, "SIGKILL": SigKill}
	methods := map[string]Method{"helper": MethodHelper, "kernel32": MethodKernel32, "window": MethodWindow, "terminate": MethodTerminate}
	statuses := map[Status]string{
		InvalidArgument: "invalid-argument", NoSuchProcess: "no-such-process", Permission: "permission",
		NotAttached: "not-attached", MethodUnavailable: "method-unavailable", System: "system",
	}
	_, wow64 := os.LookupEnv("PROCESSOR_ARCHITEW6432") // a 32-bit build on 64-bit Windows
	// No clean-up: a target left running ends by itself within 60 s, and a PID may be another process's by then.
	for _, s := range vectors.Scenarios {
		t.Run(s["name"].(string), func(t *testing.T) {
			// A match scenario's variable, made up per run: only its target has it, never this process.
			envName := fmt.Sprintf("WK_SCENARIO_%d_%d", os.Getpid(), time.Now().UnixNano())
			envValue := strconv.FormatInt(time.Now().UnixNano(), 36)
			start := exec.Command(target, s["target"].(string))
			if s["call"] == "match" {
				start.Env = append(os.Environ(), envName+"="+envValue)
			}
			out, err := start.Output()
			if err != nil {
				t.Fatal(err)
			}
			pid, err := strconv.ParseUint(strings.TrimSpace(string(out)), 10, 32)
			if err != nil {
				t.Fatal(err)
			}
			actual := map[string]any{}
			ms := func(key string) time.Duration { return time.Duration(s[key].(float64)) * time.Millisecond }
			if s["call"] == "exists" {
				actual["exists"], err = Exists(uint32(pid))
				if err != nil {
					t.Fatal(err)
				}
			} else {
				opts := &Options{BreakIfCtrlCIgnored: s["break_if_ctrl_c_ignored"] == true, DescendantsOnly: s["descendants_only"] == true}
				if _, ok := s["wait_ms"]; ok {
					opts.Wait = ms("wait_ms")
				}
				if _, ok := s["force_after_ms"]; ok {
					opts.ForceAfter = ms("force_after_ms")
				}
				if list, ok := s["methods"].(string); ok {
					for _, m := range strings.Split(list, ",") {
						opts.Methods = append(opts.Methods, methods[m])
					}
				}
				sig := signals[s["signal"].(string)]
				if s["call"] == "match" {
					found, err := KillMatching(context.Background(), &Match{EnvName: envName, EnvValue: envValue, All: true}, sig, opts)
					status := "ok"
					if err != nil {
						var e *Error
						if !errors.As(err, &e) {
							t.Fatal(err)
						}
						status = statuses[e.Status]
					}
					if want, ok := s["wow64"]; ok && wow64 {
						if status != want {
							t.Errorf("status %s, not %v", status, want)
						}
						return
					}
					actual["ok"], actual["status"], actual["count"] = found.OK(), status, float64(len(found.Processes))
					for _, p := range found.Processes {
						if uint64(p.PID) != pid || p.Err != nil || !p.Result.Waited || !p.Result.Exited {
							t.Errorf("process %d (the target is %d): %+v", p.PID, pid, p)
						}
					}
				} else if s["call"] == "tree" {
					tree, err := KillTree(context.Background(), uint32(pid), sig, opts)
					if err != nil {
						t.Fatal(err)
					}
					actual["ok"], actual["count"] = tree.OK(), float64(len(tree.Processes))
					for _, p := range tree.Processes {
						if p.Err != nil || !p.Result.Waited || !p.Result.Exited {
							t.Errorf("process %d: %+v", p.PID, p)
						}
					}
				} else if r, err := Kill(context.Background(), uint32(pid), sig, opts); err != nil {
					var e *Error
					if !errors.As(err, &e) {
						t.Fatal(err)
					}
					actual["ok"], actual["status"] = false, statuses[e.Status]
				} else {
					actual["ok"], actual["status"] = true, map[bool]string{false: "ok", true: "requested"}[r.Requested]
					for name, m := range methods {
						if r.Method == m {
							actual["method"] = name
						}
					}
					actual["exited"] = any(nil)
					if r.Waited {
						actual["exited"] = r.Exited
					}
					actual["forced"], actual["ctrl_c_ignored"], actual["sent_break"] = r.Forced, r.CtrlCIgnored, r.SentBreak
				}
			}
			for _, key := range []string{"ok", "status", "method", "exited", "forced", "ctrl_c_ignored", "sent_break", "count", "exists"} {
				if want, ok := s[key]; ok && fmt.Sprint(actual[key]) != fmt.Sprint(want) {
					t.Errorf("%s: %v, not %v (%v)", key, actual[key], want, actual)
				}
			}
		})
	}
}
