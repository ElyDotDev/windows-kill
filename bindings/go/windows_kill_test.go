package windowskill

import (
	"context"
	"encoding/json"
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"strconv"
	"strings"
	"testing"
	"time"
	"unsafe"
)

// The library's side of SetTrace is Windows'; what it calls is tested here with lines made up as the library makes
// them.
func TestATraceLineReachesTheFunctionAndAPanicIsDropped(t *testing.T) {
	text := []byte("[windows-kill] method=helper-attach attempt=2\x00")
	line := traceEvent{uint32(unsafe.Sizeof(traceEvent{})), 4120, int32(SigInt), uint32(MethodHelper), 2, 5, 0x01, &text[0]}
	var got []TraceEvent
	fn := func(e TraceEvent) { got = append(got, e) }
	traceFn.Store(&fn)
	defer traceFn.Store(nil)
	deliver(&line)
	panics := func(TraceEvent) { panic("dropped") }
	traceFn.Store(&panics)
	deliver(&line)
	traceFn.Store(nil)
	deliver(&line)
	want := TraceEvent{PID: 4120, Signal: SigInt, Method: MethodHelper, Outcome: TraceFailed, Win32Error: 5,
		OthersMayHaveReceived: true, Text: "[windows-kill] method=helper-attach attempt=2"}
	if len(got) != 1 || got[0] != want {
		t.Fatalf("%+v", got)
	}
}

func TestOptionsReachTheLibraryAsItsStructs(t *testing.T) {
	o, w, ok := (*Options)(nil).raw(SigInt)
	if !ok || o.methods != methodDefault || o.flags != 0 || w.waitMs != noWait || w.forceAfterMs != noWait {
		t.Fatalf("nil options: %+v %+v %v", o, w, ok)
	}
	o, w, ok = (&Options{Wait: 2 * time.Second, ForceAfter: time.Second, Methods: []Method{MethodHelper},
		Trace: true, DescendantsOnly: true, EndBatchPrompt: true}).raw(SigKill)
	if !ok || o.methods != uint32(MethodHelper) || o.flags != flagDebugTrace|flagAllowTerminate ||
		w.waitMs != 2000 || w.forceAfterMs != 1000 || w.treeFlags != treeDescendantsOnly|treeEndBatchPrompt {
		t.Fatalf("options: %+v %+v %v", o, w, ok)
	}
	if o, _, _ := (&Options{CloseEndsProcess: time.Microsecond}).raw(SigClose); o.closeEndMs != 1 {
		t.Fatalf("a close within less than 1 ms is 1 ms, not 0 (off): %d", o.closeEndMs)
	}
	if o, _, ok := (&Options{CloseEndsProcess: 0}).raw(SigInt); !ok || o.closeEndMs != 0 {
		t.Fatalf("a zero CloseEndsProcess is not set: %d, %v", o.closeEndMs, ok)
	}
	if _, w, ok := (&Options{Wait: Immediately, ForceAfter: Immediately}).raw(SigInt); !ok || w.waitMs != 0 || w.forceAfterMs != 0 {
		t.Fatalf("Immediately is 0 ms: %+v %v", w, ok)
	}
	if _, w, ok := (&Options{Wait: time.Second}).raw(SigInt); !ok || w.forceAfterMs != noWait {
		t.Fatalf("a zero ForceAfter is not set: %+v %v", w, ok)
	}
	for _, bad := range []Options{{Wait: -time.Second}, {ForceAfter: 50 * 24 * time.Hour}, {CloseEndsProcess: 61 * time.Minute}} {
		if _, _, ok := bad.raw(SigInt); ok {
			t.Errorf("%+v was accepted", bad)
		}
	}
}

func TestAnExplanationIsTheLibrarys(t *testing.T) {
	if size := unsafe.Sizeof(explanation{}); size != 88 { // WK_EXPLANATION_SIZE_4_0
		t.Fatalf("wk_explanation is %d bytes", size)
	}
	e := explanation{status: statusRequested, method: uint32(MethodKernel32), notes: noteCtrlCIgnored | noteSentBreak | noteGUIProgram,
		machine: 0x8664, subsystem: 3, ignoresCtrlC: 1, othersOnConsole: -1,
		kernel32: methodCheck{check: 2}, helper: methodCheck{check: 3, reason: 4}, window: methodCheck{check: 3, win32Error: 5}}
	out, err := e.explained(1236)
	want := Explanation{
		Result:  KillResult{PID: 1236, Method: MethodKernel32, Requested: true, CtrlCIgnored: true, SentBreak: true, GUIProgram: true},
		Machine: 0x8664, Subsystem: 3, CtrlCKnown: true, IgnoresCtrlC: true,
		Kernel32: MethodCheck{Check: CheckUnsure}, Helper: MethodCheck{Check: CheckRefused, Reason: ReasonSharedConsole},
		Window: MethodCheck{Check: CheckRefused, Win32Error: 5},
	}
	if err != nil || !reflect.DeepEqual(out, want) {
		t.Fatalf("%+v %v", out, err)
	}
	failing := explanation{status: int32(MethodUnavailable), reason: int32(ReasonFlagRequired), ignoresCtrlC: -1, othersOnConsole: -1,
		terminate: methodCheck{check: 3, reason: 2}}
	out, err = failing.explained(1236)
	var wrong *Error
	if !errors.As(err, &wrong) || wrong.Status != MethodUnavailable || wrong.Reason != ReasonFlagRequired || wrong.PID != 1236 ||
		out.CtrlCKnown || out.Terminate.Check != CheckRefused || out.Result != (KillResult{}) {
		t.Fatalf("%+v %v", out, err)
	}
}

func TestAnUnknownStatusIsSystem(t *testing.T) {
	for raw, want := range map[int32]Status{1: InvalidArgument, 6: System, 7: System, 8: System, -1: System} {
		if got := status(raw); got != want {
			t.Errorf("status(%d) = %d; want %d", raw, got, want)
		}
	}
	unknown := processResult{pid: 1236, status: 99, exited: -1} // one a later library could add
	_, err := unknown.result()
	var e *Error
	if !errors.As(err, &e) || e.Status != System || e.PID != 1236 {
		t.Fatalf("%v", err)
	}
}

func TestTimesRoundUpToWholeMilliseconds(t *testing.T) {
	for _, c := range []struct {
		d    time.Duration
		want uint32
		ok   bool
	}{
		{1500 * time.Microsecond, 2, true},
		{500 * time.Microsecond, 1, true},
		{2 * time.Millisecond, 2, true},
		{10001 * time.Microsecond, 0, false},
	} {
		if got, ok := ms(c.d, 10); got != c.want || ok != c.ok {
			t.Errorf("ms(%v) = %d, %v; want %d, %v", c.d, got, ok, c.want, c.ok)
		}
	}
}

func TestATreeIsOKOnlyIfEveryProcessGotIt(t *testing.T) {
	exited := KillResult{Waited: true, Exited: true}
	gone := &Error{Status: NoSuchProcess}
	if tree := (KillTreeResult{Processes: []KillTreeEntry{{Result: exited}, {Err: gone}}}); !tree.OK() {
		t.Error("a process that exited before its turn")
	}
	if tree := (KillTreeResult{Processes: []KillTreeEntry{{Result: KillResult{Waited: true}}}}); tree.OK() {
		t.Error("still running after the wait")
	}
	if tree := (KillTreeResult{Unopened: 1}); tree.OK() {
		t.Error("an unopened descendant")
	}
}

// The package's bits for the Ctrl+C note and the end-session flag are the header's, and reach the structs.
func TestCtrlCNoteAndEndSessionFlagMatchTheHeader(t *testing.T) {
	header, err := os.ReadFile(filepath.Join("..", "..", "include", "windows_kill.h"))
	if errors.Is(err, fs.ErrNotExist) {
		t.Skip("the C header is in the repository, not in the downloaded module")
	}
	if err != nil {
		t.Fatal(err)
	}
	value := func(name string) uint32 {
		m := regexp.MustCompile(`#define ` + name + ` 0x([0-9A-Fa-f]+)u`).FindSubmatch(header)
		if m == nil {
			t.Fatalf("%s not in the header", name)
		}
		v, err := strconv.ParseUint(string(m[1]), 16, 32)
		if err != nil {
			t.Fatal(err)
		}
		return uint32(v)
	}
	if noteCtrlCIgnored != value("WK_NOTE_CTRL_C_IGNORED") || flagAllowEndSession != value("WK_FLAG_ALLOW_END_SESSION") {
		t.Fatalf("note %#x, flag %#x: not the header's", noteCtrlCIgnored, flagAllowEndSession)
	}
	o, _, ok := (&Options{AllowEndSession: true}).raw(SigTerm)
	if !ok || o.flags&value("WK_FLAG_ALLOW_END_SESSION") == 0 {
		t.Fatalf("AllowEndSession: flags %#x", o.flags)
	}
	if q, _, ok := (&Options{AllowThreadQuit: true}).raw(SigTerm); !ok || flagAllowThreadQuit != value("WK_FLAG_ALLOW_THREAD_QUIT") ||
		q.flags != flagAllowThreadQuit {
		t.Fatalf("AllowThreadQuit: flags %#x", q.flags)
	}
	r := processResult{status: statusOK, notes: value("WK_NOTE_CTRL_C_IGNORED")}
	out, err := r.result()
	if err != nil || !out.CtrlCIgnored || out.ProcessNotEnded || out.OthersMayHaveReceived {
		t.Fatalf("note: %+v %v", out, err)
	}
	if noteGUIProgram != value("WK_NOTE_GUI_PROGRAM") {
		t.Fatalf("note %#x: not the header's", noteGUIProgram)
	}
	if noteSentBreak != value("WK_NOTE_SENT_BREAK") || flagBreakIfIgnored != value("WK_FLAG_BREAK_IF_CTRL_C_IGNORED") {
		t.Fatalf("note %#x, flag %#x: not the header's", noteSentBreak, flagBreakIfIgnored)
	}
	o, _, ok = (&Options{BreakIfCtrlCIgnored: true}).raw(SigInt)
	if !ok || o.flags&value("WK_FLAG_BREAK_IF_CTRL_C_IGNORED") == 0 {
		t.Fatalf("BreakIfCtrlCIgnored: flags %#x", o.flags)
	}
	o, _, ok = (&Options{CtrlCExitCode: true}).raw(SigKill)
	if !ok || flagCtrlCExitCode != value("WK_FLAG_CTRL_C_EXIT_CODE") || o.flags&flagCtrlCExitCode == 0 {
		t.Fatalf("CtrlCExitCode: flags %#x", o.flags)
	}
	r = processResult{status: statusOK, notes: value("WK_NOTE_CTRL_C_IGNORED") | value("WK_NOTE_SENT_BREAK")}
	if out, err = r.result(); err != nil || !out.SentBreak || !out.CtrlCIgnored {
		t.Fatalf("sent break: %+v %v", out, err)
	}
}

// An error keeps what the library knows: a helper whose outcome is unknown, a service's process ended before the
// read of its status failed.
func TestAnErrorKeepsTheRestOfTheResult(t *testing.T) {
	r := processResult{pid: 8, status: int32(System), methodUsed: uint32(MethodHelper), win32Error: 1460,
		notes: noteCtrlCIgnored, exited: -1, forced: 1}
	out, err := r.result()
	var e *Error
	if !errors.As(err, &e) || out != (KillResult{}) || e.Status != System || e.PID != 8 || e.Win32Error != 1460 {
		t.Fatalf("%+v %+v", out, err)
	}
	if want := (KillResult{PID: 8, Method: MethodHelper, Forced: true, CtrlCIgnored: true}); e.Result != want {
		t.Fatalf("%+v, not %+v", e.Result, want)
	}
}

// A service stop that failed names its method once the stop was asked for, and none before that.
func TestAFailedServiceStopTellsWhetherItWasAskedFor(t *testing.T) {
	for used, method := range map[uint32]Method{0x40: MethodService, 0: 0} {
		_, err := (&processResult{status: int32(System), methodUsed: used, exited: -1}).result()
		var e *Error
		if !errors.As(err, &e) || e.Status != System || e.Result.Method != method {
			t.Fatalf("%#x: %+v", used, err)
		}
	}
}

// Every status and reason in tests/vectors/result-names.json, shared by every package's tests, has the constant of
// that name and value (NoSuchProcess for no-such-process, ReasonOthersOnConsole for others-on-console).
func TestNamesEveryStatusAndReasonAsTheVectorsDo(t *testing.T) {
	data, err := os.ReadFile(filepath.Join("..", "..", "tests", "vectors", "result-names.json"))
	if errors.Is(err, fs.ErrNotExist) {
		t.Skip("the vectors are in the repository, not in the downloaded module")
	}
	if err != nil {
		t.Fatal(err)
	}
	var vectors struct{ Statuses, Reasons map[string]string }
	if err := json.Unmarshal(data, &vectors); err != nil {
		t.Fatal(err)
	}
	source, err := os.ReadFile("windows_kill.go")
	if err != nil {
		t.Fatal(err)
	}
	kebab := func(name string) string {
		// An acronym (GUIWindow, say) ends at the capital that starts the next word.
		name = regexp.MustCompile(`([A-Z]+)([A-Z][a-z])`).ReplaceAllString(name, "${1}_$2")
		name = regexp.MustCompile(`([a-z])([A-Z])`).ReplaceAllString(name, "${1}_$2")
		return strings.ToLower(strings.ReplaceAll(name, "_", "-"))
	}
	consts := func(pattern string) map[string]string {
		found := map[string]string{}
		for _, m := range regexp.MustCompile(pattern).FindAllStringSubmatch(string(source), -1) {
			found[m[2]] = kebab(m[1])
		}
		return found
	}
	statuses := consts(`(?m)^\t(\w+)\s+Status = (\d+)`)
	for value, name := range vectors.Statuses {
		if value == "0" || value == "7" {
			continue // ok and requested are no error
		}
		if statuses[value] != name {
			t.Errorf("status %s: %q, not %q", value, statuses[value], name)
		}
	}
	if len(statuses) != len(vectors.Statuses)-2 {
		t.Errorf("%d Status constants for %d error statuses", len(statuses), len(vectors.Statuses)-2)
	}
	reasons := consts(`(?m)^\tReason(\w+)\s+Reason = (\d+)`)
	delete(reasons, "0") // ReasonNone
	for value, name := range vectors.Reasons {
		if reasons[value] != name {
			t.Errorf("reason %s: %q, not %q", value, reasons[value], name)
		}
	}
	if len(reasons) != len(vectors.Reasons) {
		t.Errorf("%d Reason constants for %d reasons", len(reasons), len(vectors.Reasons))
	}
}

func TestKillTreeProcessRefusesNil(t *testing.T) {
	var e *Error
	if _, err := KillTreeProcess(context.Background(), nil, SigInt, nil); !errors.As(err, &e) || e.Status != InvalidArgument {
		t.Fatalf("nil process: %v", err)
	}
}

// The copy of the library's rule for a helper folder, against tests/vectors/helper-dirs.json, which the library is
// checked against too (by its own tests and the Rust crate's).
func TestOnlyAnAbsoluteFolderIsUnpackedTo(t *testing.T) {
	data, err := os.ReadFile(filepath.Join("..", "..", "tests", "vectors", "helper-dirs.json"))
	if errors.Is(err, fs.ErrNotExist) {
		t.Skip("the vectors are in the repository, not in the downloaded module")
	}
	if err != nil {
		t.Fatal(err)
	}
	var vectors struct {
		Accepted, Refused []string
		Lengths           []struct {
			Fill     string
			Count    int
			Accepted bool
		}
	}
	if err := json.Unmarshal(data, &vectors); err != nil {
		t.Fatal(err)
	}
	cases := map[string]bool{}
	for _, path := range vectors.Accepted {
		cases[path] = true
	}
	for _, path := range vectors.Refused {
		cases[path] = false
	}
	for _, l := range vectors.Lengths {
		cases[`C:\`+strings.Repeat(l.Fill, l.Count)] = l.Accepted
	}
	if len(cases) < 30 {
		t.Fatalf("%d cases", len(cases))
	}
	for path, want := range cases {
		if isAbsoluteFolder(path) != want {
			t.Errorf("%.40q: want %v", path, want)
		}
	}
}

// An elevated token, one with uiAccess, and one with a flag that can't be read.
func TestUIAccessCountsAsElevated(t *testing.T) {
	const elevation, uiAccess = 20, 26 // TOKEN_INFORMATION_CLASS
	for _, c := range []struct {
		set, unreadable uint32
		want            bool
	}{{0, 0, false}, {elevation, 0, true}, {uiAccess, 0, true}, {0, elevation, true}, {0, uiAccess, true}} {
		got := countsAsElevated(func(class uint32) (uint32, error) {
			switch class {
			case c.unreadable:
				return 0, errors.New("unreadable")
			case c.set:
				return 1, nil
			}
			return 0, nil
		})
		if got != c.want {
			t.Errorf("%+v: %v", c, got)
		}
	}
}
