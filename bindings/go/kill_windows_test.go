package windowskill

import (
	"bufio"
	"bytes"
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
	"unsafe"
)

// Real processes: ping in a console of its own. It exits on Ctrl+C; on Ctrl+Break it prints its statistics
// and goes on, which makes it a process that ignores the signal.

const createNewConsole = 0x10

// system32 is the full path of a Windows program, so PATH can't put another in its place.
func system32(name string) string {
	return filepath.Join(os.Getenv("SystemRoot"), "System32", name)
}

func ping(t *testing.T) *exec.Cmd {
	t.Helper()
	return start(t, "ping.exe", "-n", "30", "127.0.0.1")
}

// start starts ping, or a cmd.exe that runs it, in a console of its own, and returns once ping printed its first
// reply: it sets its Ctrl handler after its header, the first line that isn't empty, and before that reply. Without
// the handler, Ctrl+Break ends it.
func start(t *testing.T, name string, args ...string) *exec.Cmd {
	t.Helper()
	cmd := exec.Command(system32(name), args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: createNewConsole}
	out, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		KillTreeProcess(context.Background(), cmd.Process, SigKill, nil) // and what it started
		cmd.Process.Kill()
		cmd.Wait()
	})
	replied := make(chan bool, 1)
	go func() {
		texts := 0
		for lines := bufio.NewScanner(out); texts < 2 && lines.Scan(); {
			if len(lines.Bytes()) > 0 {
				texts++
			}
		}
		replied <- texts == 2
	}()
	select {
	case ok := <-replied:
		if !ok {
			t.Fatalf("%s ended before ping printed a reply", name)
		}
	case <-time.After(30 * time.Second):
		t.Fatal("ping printed no reply within 30 s")
	}
	return cmd
}

func running(t *testing.T, pid int) bool {
	t.Helper()
	h, err := syscall.OpenProcess(syscall.SYNCHRONIZE, false, uint32(pid))
	if err != nil {
		return false
	}
	defer syscall.CloseHandle(h)
	r, _ := syscall.WaitForSingleObject(h, 0)
	return r == syscall.WAIT_TIMEOUT
}

func TestTheLibraryIsThisVersion(t *testing.T) {
	v, err := LibraryVersion()
	if err != nil || v != Version {
		t.Fatalf("%q %v", v, err)
	}
}

func TestCtrlCAndTheWait(t *testing.T) {
	cmd := ping(t)
	out, err := Kill(context.Background(), uint32(cmd.Process.Pid), SigInt, &Options{Wait: 10 * time.Second})
	if err != nil || !out.Waited || !out.Exited || out.Forced {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestSetHelperTimeoutTakesUpToAnHour(t *testing.T) {
	for _, bad := range []time.Duration{-time.Millisecond, time.Hour + time.Millisecond} {
		var e *Error
		if err := SetHelperTimeout(bad); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("%v: %v", bad, err)
		}
	}
	for _, good := range []time.Duration{time.Hour, time.Nanosecond, 0} {
		if err := SetHelperTimeout(good); err != nil {
			t.Fatalf("%v: %v", good, err)
		}
	}
}

func TestTheTraceGoesToSetTracesFunctionDuringTheCall(t *testing.T) {
	cmd := ping(t)
	pid := uint32(cmd.Process.Pid)
	var lines []TraceEvent // no lock: the function runs on this goroutine, before Kill returns
	if err := SetTrace(func(e TraceEvent) {
		if e.PID == pid {
			lines = append(lines, e)
		}
	}); err != nil {
		t.Fatal(err)
	}
	out, err := Kill(context.Background(), pid, SigInt, &Options{Trace: true, Wait: 10 * time.Second})
	if err := SetTrace(nil); err != nil {
		t.Fatal(err)
	}
	if err != nil || !out.Exited {
		t.Fatalf("%+v %v", out, err)
	}
	var delivered []TraceEvent
	for _, e := range lines {
		if e.Outcome == TraceDelivered {
			delivered = append(delivered, e)
		}
	}
	if len(delivered) != 1 || delivered[0].Method != out.Method || delivered[0].Signal != SigInt ||
		!strings.HasPrefix(delivered[0].Text, "[windows-kill] method=") {
		t.Fatalf("%+v", lines)
	}
}

func TestShutdownThroughKernel32(t *testing.T) {
	cmd := ping(t) // it handles Ctrl+C and Ctrl+Break only: the shutdown event ends it
	out, err := Kill(context.Background(), uint32(cmd.Process.Pid), SigShutdown, &Options{Wait: 10 * time.Second})
	if err != nil || out.Method != MethodKernel32 || !out.Exited {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestForceAfterEndsOneThatIgnoresIt(t *testing.T) {
	cmd := ping(t)
	began := time.Now()
	out, err := Kill(context.Background(), uint32(cmd.Process.Pid), SigBreak, &Options{ForceAfter: 300 * time.Millisecond})
	if err != nil || !out.Forced || !out.Exited || time.Since(began) > 5*time.Second {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestCtrlCExitCodeWhenForced(t *testing.T) {
	cmd := ping(t)
	opts := &Options{ForceAfter: 300 * time.Millisecond, CtrlCExitCode: true}
	out, err := Kill(context.Background(), uint32(cmd.Process.Pid), SigBreak, opts)
	if err != nil || !out.Forced || !out.Exited {
		t.Fatalf("%+v %v", out, err)
	}
	cmd.Wait()
	if code := uint32(cmd.ProcessState.ExitCode()); code != 0xC000013A {
		t.Fatalf("exit code %#x", code)
	}
}

func TestThroughAHandle(t *testing.T) {
	cmd := ping(t)
	h, err := syscall.OpenProcess(syscall.SYNCHRONIZE|syscall.PROCESS_TERMINATE|0x1000, false, uint32(cmd.Process.Pid))
	if err != nil {
		t.Fatal(err)
	}
	defer syscall.CloseHandle(h)
	out, err := KillHandle(context.Background(), h, SigBreak, &Options{Wait: 5 * time.Second, ForceAfter: 300 * time.Millisecond})
	if err != nil || out.PID != uint32(cmd.Process.Pid) || !out.Forced || !out.Exited {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestCancellingTheContextEndsTheWaitAndNothingIsForced(t *testing.T) {
	cmd := ping(t)
	ctx, cancel := context.WithTimeout(context.Background(), 300*time.Millisecond)
	defer cancel()
	began := time.Now()
	out, err := Kill(ctx, uint32(cmd.Process.Pid), SigBreak, &Options{Wait: 10 * time.Second, ForceAfter: time.Second})
	if err != nil || out.Forced || out.Exited || time.Since(began) > 900*time.Millisecond {
		t.Fatalf("%+v %v after %v", out, err, time.Since(began))
	}
	time.Sleep(1500 * time.Millisecond) // past ForceAfter
	if !running(t, cmd.Process.Pid) {
		t.Fatal("forced after the cancel")
	}
	if _, err := Kill(ctx, uint32(cmd.Process.Pid), SigInt, nil); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("a done context sent anyway: %v", err)
	}
	// Done once the call has begun: the library sends nothing, and its status is the context's error.
	late, cancelLate := context.WithCancel(context.Background())
	err = withCancel(late, func(cancel uintptr) uintptr {
		cancelLate()
		procCancelSet.Call(cancel) // now, not when AfterFunc's goroutine gets to it
		r := &processResult{structSize: uint32(unsafe.Sizeof(processResult{}))}
		status, _, _ := procSendWait.Call(uintptr(cmd.Process.Pid), uintptr(SigInt), 0, 0, cancel, uintptr(unsafe.Pointer(r)))
		return status
	})
	if !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled before the send: %v", err)
	}
}

// Done already, the library still checks the arguments first, and then sends nothing: no process has this PID.
func TestWrongArgumentsComeBeforeADoneContext(t *testing.T) {
	const missing = 0x7FFFFFF0
	done, cancel := context.WithCancel(context.Background())
	cancel()
	calls := map[string]func(pid uint32, sig Signal, opts *Options) error{
		"Kill": func(pid uint32, sig Signal, opts *Options) error { _, err := Kill(done, pid, sig, opts); return err },
		"KillTree": func(pid uint32, sig Signal, opts *Options) error {
			_, err := KillTree(done, pid, sig, opts)
			return err
		},
	}
	for name, call := range calls {
		if err := call(missing, SigInt, &Options{Wait: time.Second}); !errors.Is(err, context.Canceled) {
			t.Errorf("%s: right arguments: %v", name, err)
		}
		for what, err := range map[string]error{
			"a PID Windows never gives out": call(missing+1, SigInt, nil),
			"an unknown signal":             call(missing, 99, nil),
			"no methods":                    call(missing, SigInt, &Options{Methods: []Method{}}),
			"a wait below ForceAfter":       call(missing, SigInt, &Options{Wait: time.Second, ForceAfter: 2 * time.Second}),
		} {
			if e := (*Error)(nil); !errors.As(err, &e) || e.Status != InvalidArgument {
				t.Errorf("%s: %s: %v", name, what, err)
			}
		}
	}
	if _, err := StopService(done, "wk-no-such-service", nil); !errors.Is(err, context.Canceled) {
		t.Errorf("StopService: right arguments: %v", err)
	}
	_, err := StopService(done, "wk-no-such-service", &Options{Methods: []Method{MethodHelper}})
	if e := (*Error)(nil); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Errorf("StopService: methods: %v", err)
	}
}

func TestATreeSkipsItsCmdAndEndsWithItsChild(t *testing.T) {
	cmd := start(t, "cmd.exe", "/d", "/c", system32("ping.exe"), "-n", "30", "127.0.0.1")
	tree, err := KillTreeProcess(context.Background(), cmd.Process, SigInt, &Options{Wait: 10 * time.Second})
	if err != nil || len(tree.Processes) != 2 || !tree.OK() {
		t.Fatalf("%+v %v", tree, err)
	}
	if p := tree.Processes[1]; p.PID != uint32(cmd.Process.Pid) || !p.Skipped || tree.Processes[0].Skipped {
		t.Fatalf("%+v", tree)
	}
}

// exitedCmd starts a cmd.exe that starts a ping and exits, and returns a handle to it. It isn't waited for with
// cmd.Wait, which would close cmd.Process's own.
func exitedCmd(t *testing.T) (*exec.Cmd, syscall.Handle) {
	t.Helper()
	cmd := exec.Command(system32("cmd.exe"), "/d", "/c", "start", "/b", system32("ping.exe"), "-n", "30", "127.0.0.1")
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	h, err := syscall.OpenProcess(syscall.SYNCHRONIZE|0x1000, false, uint32(cmd.Process.Pid))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		syscall.CloseHandle(h)
		cmd.Wait()
	})
	if r, _ := syscall.WaitForSingleObject(h, 10000); r != syscall.WAIT_OBJECT_0 {
		t.Fatal("cmd.exe didn't exit")
	}
	return cmd, h
}

// The children an exited process left running are reached through its handle.
func TestATreeWhoseRootHasExited(t *testing.T) {
	opts := &Options{Wait: 5 * time.Second}
	check := func(tree KillTreeResult, err error, pid int) {
		t.Helper()
		if err != nil || len(tree.Processes) != 2 || !tree.OK() || !tree.Processes[0].Result.Exited {
			t.Fatalf("%+v %v", tree, err)
		}
		var e *Error
		if p := tree.Processes[1]; p.PID != uint32(pid) || !errors.As(p.Err, &e) || e.Status != NoSuchProcess {
			t.Fatalf("%+v", tree)
		}
	}
	cmd, h := exitedCmd(t)
	tree, err := KillTreeHandle(context.Background(), h, SigKill, opts)
	check(tree, err, cmd.Process.Pid)
	cmd, _ = exitedCmd(t)
	tree, err = KillTreeProcess(context.Background(), cmd.Process, SigKill, opts)
	check(tree, err, cmd.Process.Pid)
}

// The handle of an os.FindProcess can't end the process: the library opens one that can.
func TestATreeOfAFoundProcessIsForced(t *testing.T) {
	cmd := ping(t)
	p, err := os.FindProcess(cmd.Process.Pid)
	if err != nil {
		t.Fatal(err)
	}
	defer p.Release()
	tree, err := KillTreeProcess(context.Background(), p, SigKill, &Options{Wait: 10 * time.Second})
	if err != nil || !tree.OK() || len(tree.Processes) != 1 || !tree.Processes[0].Result.Exited {
		t.Fatalf("%+v %v", tree, err)
	}
}

// What this process started, through its own os.Process.
func TestATreeOfThisProcess(t *testing.T) {
	cmd := ping(t)
	self, err := os.FindProcess(os.Getpid())
	if err != nil {
		t.Fatal(err)
	}
	defer self.Release()
	// The window method doesn't send Ctrl+C: this only lists. Nothing is signaled unless the ping is alone.
	tree, err := KillTreeProcess(context.Background(), self, SigInt, &Options{Methods: []Method{MethodWindow}, DescendantsOnly: true})
	if err != nil || len(tree.Processes) != 1 || tree.Processes[0].PID != uint32(cmd.Process.Pid) {
		t.Fatalf("%+v %v", tree, err)
	}
	tree, err = KillTreeProcess(context.Background(), self, SigInt, &Options{Wait: 10 * time.Second, DescendantsOnly: true})
	if err != nil || !tree.OK() || len(tree.Processes) != 1 || !tree.Processes[0].Result.Exited {
		t.Fatalf("%+v %v", tree, err)
	}
}

func TestSigkillEndsIt(t *testing.T) {
	cmd := ping(t)
	out, err := Kill(context.Background(), uint32(cmd.Process.Pid), SigKill, &Options{Wait: 5 * time.Second})
	if err != nil || !out.Exited {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestExplainSaysWhatASendWouldDoAndSendsNothing(t *testing.T) {
	cmd := ping(t)
	pid := uint32(cmd.Process.Pid)
	e, err := Explain(pid, SigInt, nil)
	// Unsure through a helper: a 64-bit ping from a 32-bit test.
	if err != nil || e.Result.Method != MethodKernel32 || (e.Kernel32.Check != CheckPassed && e.Kernel32.Check != CheckUnsure) ||
		e.Terminate.Check != CheckNotTried || e.Subsystem != 3 || e.Machine == 0 || e.OthersChecked ||
		(e.CtrlCKnown && e.IgnoresCtrlC) {
		t.Fatalf("%+v %v", e, err)
	}
	if e, err := Explain(pid, SigKill, nil); err != nil || e.Result.Method != MethodTerminate || e.Terminate.Check != CheckPassed {
		t.Fatalf("%+v %v", e, err)
	}
	var wrong *Error
	if e, err := Explain(0x7FFFFFF0, SigInt, nil); !errors.As(err, &wrong) || wrong.Status != NoSuchProcess ||
		e.Kernel32.Check != CheckNotTried {
		t.Fatalf("%+v %v", e, err)
	}
	if _, err := Explain(pid, SigClose, &Options{CloseEndsProcess: 61 * time.Minute}); !errors.As(err, &wrong) ||
		wrong.Status != InvalidArgument {
		t.Fatalf("%v", err)
	}
	time.Sleep(500 * time.Millisecond)
	if alive, err := Exists(pid); !alive || err != nil {
		t.Fatalf("nothing was sent, yet ping is gone: %v", err)
	}
}

func TestTheCarriedHelperRuns(t *testing.T) {
	cmd := ping(t)
	out, err := Kill(context.Background(), uint32(cmd.Process.Pid), SigInt, &Options{Methods: []Method{MethodHelper}, Wait: 10 * time.Second})
	if err != nil || out.Method != MethodHelper || !out.Exited {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestExists(t *testing.T) {
	for _, c := range []struct {
		pid  uint32
		want bool
	}{{uint32(os.Getpid()), true}, {4, true}, {0x7FFFFFF0, false}} { // 4: System, which this may not open
		if got, err := Exists(c.pid); got != c.want || err != nil {
			t.Fatalf("Exists(%d) = %v, %v", c.pid, got, err)
		}
	}
	var e *Error
	if _, err := Exists(1233); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("%v", err)
	}
}

func TestKillTreeProcessRefusesAWaitedProcess(t *testing.T) {
	cmd := exec.Command(system32("cmd.exe"), "/d", "/c", "exit 0")
	if err := cmd.Run(); err != nil {
		t.Fatal(err)
	}
	var e *Error
	if _, err := KillTreeProcess(context.Background(), cmd.Process, SigInt, nil); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("%v", err)
	}
}

func TestErrors(t *testing.T) {
	var e *Error
	if _, err := KillTree(context.Background(), 0x7FFFFFF0, SigInt, nil); !errors.As(err, &e) || e.Status != NoSuchProcess {
		t.Fatalf("%v", err)
	}
	_, err := Kill(context.Background(), 0x7FFFFFF0, SigInt, &Options{Wait: 100 * time.Millisecond})
	if !errors.As(err, &e) || e.Status != NoSuchProcess || !strings.Contains(err.Error(), "pid 2147483632") {
		t.Fatalf("%v", err)
	}
	_, err = Kill(context.Background(), 0x7FFFFFF0, SigKill, &Options{ForceAfter: time.Second})
	if !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("SigKill with ForceAfter: %v", err)
	}
	_, err = StopService(context.Background(), "wk-no-such-service-here", nil)
	if !errors.As(err, &e) || e.Status != NoSuchProcess || e.Win32Error != 1060 || e.Result.Method != 0 {
		t.Fatalf("a missing service: %v", err)
	}
	service := &Options{Methods: []Method{MethodService}} // only for results
	if _, err = StopService(context.Background(), "wk-no-such-service-here", service); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("MethodService for a service stop: %v", err)
	}
	if _, err = Kill(context.Background(), 0x7FFFFFF0, SigInt, service); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("MethodService for a signal: %v", err)
	}
	if _, err = StopService(context.Background(), "", nil); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("an empty name: %v", err)
	}
}

// Only an unelevated process uses the cache in the user's profile; CI runs elevated, so there it's refused.
func TestOnlyAnUnelevatedProcessUsesTheCache(t *testing.T) {
	dir, err := cacheDir()
	if elevated() {
		if err == nil || !strings.Contains(err.Error(), "runs elevated") {
			t.Fatalf("elevated: %q %v", dir, err)
		}
		return
	}
	if want, wantErr := unpack(); dir != want || (err == nil) != (wantErr == nil) {
		t.Fatalf("not elevated: %q %v, unpack gives %q %v", dir, err, want, wantErr)
	}
}

// The cache itself, elevated or not (an elevated process doesn't use it).
func TestUnpackWritesTheEmbeddedFiles(t *testing.T) {
	dir, err := unpack()
	if err != nil {
		t.Fatal(err)
	}
	// What each architecture carries, as the Python wheels and the NuGet package do.
	names := map[string][]string{
		"amd64": {"windows_kill.dll", "wk-helper-x64.exe", "wk-helper-x86.exe"},
		"386":   {"windows_kill.dll", "wk-helper-x86.exe"},
		"arm64": {"windows_kill.dll", "wk-helper-arm64.exe"},
	}[runtime.GOARCH]
	if len(names) == 0 {
		t.Fatalf("no list of files for %s", runtime.GOARCH)
	}
	for _, name := range names {
		want, err := embedded.ReadFile(embeddedDir + "/" + name)
		if err != nil {
			t.Fatalf("not carried: %v", err)
		}
		got, err := os.ReadFile(filepath.Join(dir, name))
		if err != nil || !bytes.Equal(got, want) {
			t.Fatalf("%s: %v", name, err)
		}
	}
	if again, err := unpack(); err != nil || again != dir {
		t.Fatalf("a second unpack: %q %v", again, err)
	}
}

// A file in the folder that isn't this build's (an older version's helper, or one put there) is replaced on the
// next unpack. Not the DLL: this test process has it loaded, and Windows won't let it change.
func TestUnpackReplacesAChangedFile(t *testing.T) {
	dir, err := unpack()
	if err != nil {
		t.Fatal(err)
	}
	entries, _ := embedded.ReadDir(embeddedDir)
	for _, e := range entries {
		name := e.Name()
		if name == ".keep" || name == "windows_kill.dll" {
			continue
		}
		path := filepath.Join(dir, name)
		if err := os.WriteFile(path, []byte("an older helper"), 0o755); err != nil {
			t.Fatal(err)
		}
		if _, err := unpack(); err != nil {
			t.Fatal(err)
		}
		want, _ := embedded.ReadFile(embeddedDir + "/" + name)
		if got, _ := os.ReadFile(path); !bytes.Equal(got, want) {
			t.Fatalf("%s was not replaced", name)
		}
		return
	}
	t.Skip("this build carries no helper")
}

// Options out of range, and a name or PID the library refuses, are an InvalidArgument *Error with nothing sent.
func TestBadArgumentsSendNothing(t *testing.T) {
	ctx := context.Background()
	bad := []*Options{
		{Wait: -time.Millisecond},
		{ForceAfter: -time.Millisecond},
		{CloseEndsProcess: 3600001 * time.Millisecond},
		{Wait: 50 * 24 * time.Hour},
	}
	for _, o := range bad {
		var e *Error
		if _, err := Kill(ctx, 0x7FFFFFF0, SigInt, o); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("Kill %+v: %v", o, err)
		}
		if _, err := KillHandle(ctx, syscall.Handle(0), SigInt, o); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("KillHandle %+v: %v", o, err)
		}
		if _, err := KillTree(ctx, 0x7FFFFFF0, SigInt, o); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("KillTree %+v: %v", o, err)
		}
		if _, err := StopService(ctx, "wk-x", o); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("StopService %+v: %v", o, err)
		}
	}
	var e *Error
	// CloseEndsProcess is for SigClose; zero is not set, with any signal.
	for _, sig := range []Signal{SigInt, SigBreak, SigShutdown, SigTerm, SigKill} {
		if _, err := Kill(ctx, 0x7FFFFFF0, sig, &Options{CloseEndsProcess: time.Second}); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("Kill %v with CloseEndsProcess: %v", sig, err)
		}
		if _, err := Kill(ctx, 0x7FFFFFF0, sig, &Options{CloseEndsProcess: 0}); !errors.As(err, &e) || e.Status != NoSuchProcess {
			t.Fatalf("Kill %v with CloseEndsProcess 0: %v", sig, err)
		}
	}
	if _, err := Kill(ctx, 0x7FFFFFF0, SigClose, &Options{CloseEndsProcess: time.Second}); !errors.As(err, &e) || e.Status != NoSuchProcess {
		t.Fatalf("Kill SigClose with CloseEndsProcess: %v", err)
	}
	if _, err := StopService(ctx, "wk\x00x", nil); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("a name with a NUL: %v", err)
	}
	if _, err := Exists(0x7FFFFFF1); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("Exists with a low bit set: %v", err)
	}
	if _, err := KillHandle(ctx, syscall.Handle(0), SigInt, nil); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("KillHandle without a handle: %v", err)
	}
	for _, h := range []syscall.Handle{0, syscall.InvalidHandle} { // InvalidHandle is also this process's own
		if _, err := KillTreeHandle(ctx, h, SigInt, nil); !errors.As(err, &e) || e.Status != InvalidArgument {
			t.Fatalf("KillTreeHandle(%v): %v", h, err)
		}
	}
}

// An *Error names its reason in the library's words.
func TestErrorTextNamesTheReason(t *testing.T) {
	text := (&Error{Status: MethodUnavailable, Reason: ReasonNoWindow}).Error()
	if !strings.Contains(text, ": ") || strings.Contains(text, "reason 5") {
		t.Fatalf("%q", text)
	}
}

// A relative LOCALAPPDATA would put the DLL under the current folder: refused, with nothing written.
func TestUnpackRefusesARelativeFolder(t *testing.T) {
	relative, err := os.MkdirTemp(".", "wk-relative")
	if err != nil {
		t.Fatal(err)
	}
	defer os.RemoveAll(relative)
	for _, base := range []string{relative, `\\?\` + t.TempDir()} {
		t.Setenv("LOCALAPPDATA", base)
		dir, err := unpack()
		if err == nil || !strings.Contains(err.Error(), "LOCALAPPDATA is not an absolute path") {
			t.Errorf("%s: %q %v", base, dir, err)
		}
		if _, err := os.Stat(filepath.Join(base, "windows-kill")); !errors.Is(err, os.ErrNotExist) {
			t.Errorf("%s was written to: %v", base, err)
		}
	}
}

// The uiAccess flag can be read, and this program doesn't have it; a token that can't be read counts as elevated.
func TestTheUIAccessFlagIsRead(t *testing.T) {
	const uiAccess = 26 // TokenUIAccess
	token, err := syscall.OpenCurrentProcessToken()
	if err != nil {
		t.Fatal(err)
	}
	defer token.Close()
	if value, err := tokenFlag(token, uiAccess); err != nil || value != 0 {
		t.Errorf("uiAccess: %d %v", value, err)
	}
	if !countsAsElevated(func(class uint32) (uint32, error) { return tokenFlag(0, class) }) {
		t.Error("no token, and not elevated")
	}
}

// withToken starts cmd.exe running ping, with token in its command line, in no console window.
func withToken(t *testing.T, token string) *exec.Cmd {
	t.Helper()
	cmd := exec.Command(system32("cmd.exe"), "/d", "/c", "ping -n 30 127.0.0.1 >nul & rem "+token)
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: 0x08000000} // CREATE_NO_WINDOW
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		KillTreeProcess(context.Background(), cmd.Process, SigKill, nil) // and its ping
		cmd.Process.Kill()
		cmd.Wait()
	})
	return cmd
}

func TestMatchFlags(t *testing.T) {
	m := &Match{Name: "a.exe", AllowUnknownAncestors: true}
	if raw, err := rawMatch(m, false); err != nil || raw.flags != 1 {
		t.Fatalf("WK_MATCH_ALLOW_UNKNOWN_ANCESTORS: %+v, %v", raw, err)
	}
	m = &Match{Name: "a.exe", AllowCritical: true}
	if raw, err := rawMatch(m, true); err != nil || raw.flags != 2|4 {
		t.Fatalf("WK_MATCH_ALL | WK_MATCH_ALLOW_CRITICAL: %+v, %v", raw, err)
	}
}

// Searches look only for a token these processes' command lines hold, never for a common program.
func TestFindAndKillMatchingReachOnlyTheProcessesStartedHere(t *testing.T) {
	token := "wk-match-" + strconv.Itoa(os.Getpid()) + "-" + strconv.FormatInt(time.Now().UnixNano(), 10)
	started := []uint32{uint32(withToken(t, token).Process.Pid), uint32(withToken(t, token).Process.Pid)}
	slices.Sort(started)
	m := &Match{CommandLine: token}
	pids := func(found *Matches) []uint32 {
		var list []uint32
		for _, p := range found.Processes {
			list = append(list, p.PID)
		}
		slices.Sort(list)
		return list
	}
	found, err := Find(m)
	if err != nil {
		t.Fatal(err)
	}
	if got := pids(found); !slices.Equal(got, started) {
		t.Fatalf("found %v, started %v", got, started)
	}
	found.Close()

	var e *Error
	if _, err := KillMatching(context.Background(), m, SigKill, nil); !errors.As(err, &e) || e.Status != SeveralMatches {
		t.Fatalf("several matches without All: %v", err)
	}
	for _, pid := range started {
		if alive, _ := Exists(pid); !alive {
			t.Fatalf("%d was signaled", pid)
		}
	}

	all := &Match{CommandLine: token, All: true}
	tree, err := KillMatching(context.Background(), all, SigKill, &Options{Wait: 10 * time.Second})
	if err != nil || !tree.OK() || len(tree.Processes) != 2 {
		t.Fatalf("%+v, %v", tree, err)
	}
	if found, err := Find(m); err != nil || len(found.Processes) != 0 {
		t.Fatalf("still found: %+v, %v", found, err)
	}
	if _, err := KillMatching(context.Background(), all, SigKill, nil); !errors.As(err, &e) || e.Status != NoSuchProcess {
		t.Fatalf("no match: %v", err)
	}
}
