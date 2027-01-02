// Package windowskill sends Ctrl+C, Ctrl+Break, a console close or a window close to a Windows process, or
// to a whole process tree, then waits for it to exit, and ends it if it hasn't.
//
//	// Ctrl+C; if it's still running 5 s later, end it.
//	outcome, err := windowskill.Kill(ctx, pid, windowskill.SigInt, &windowskill.Options{ForceAfter: 5 * time.Second})
//
// The work is done by the windows-kill library, windows_kill.dll, which the package loads without cgo: from
// next to the program if one is there, or else the copy built into the package, written to
// %LOCALAPPDATA%\windows-kill on first use together with the helper programs it starts. Off Windows every
// call returns an error.
package windowskill

import (
	"context"
	"fmt"
	"os"
	"sync/atomic"
	"time"
	"unicode/utf16"
	"unsafe"
)

// Version is the library version this package loads: a windows_kill.dll of another version is refused.
const Version = "4.0.0-beta.27"

// Signal is what to send.
type Signal int32

const (
	// SigBreak is Ctrl+Break (CTRL_BREAK_EVENT).
	SigBreak Signal = 21
	// SigInt is Ctrl+C (CTRL_C_EVENT).
	SigInt Signal = 2
	// SigClose is the console close event, as when the target's console window is closed; to the target only.
	SigClose Signal = 0x101
	// SigShutdown is the shutdown event (CTRL_SHUTDOWN_EVENT), as when Windows shuts down or a Windows
	// container stops; to the target only. A Go program sees it as syscall.SIGTERM with signal.Notify; .NET
	// apps on the Generic Host stop gracefully on it. Without a handler, it ends the program. Added in
	// 4.0.0-beta.14.
	SigShutdown Signal = 0x102
	// SigKill ends the process at once (TerminateProcess), with no cleanup. Its children keep running.
	SigKill Signal = 9
	// SigTerm asks the program to close: WM_CLOSE to its windows, or the close event for a console program
	// without one. It may refuse: the outcome is then Requested.
	SigTerm Signal = 15
)

// Method is a way of delivering a signal. The default list is right for nearly everyone.
type Method uint32

const (
	// MethodHelper: a helper process attaches to the target's console and sends the event there.
	MethodHelper Method = 0x01
	// MethodKernel32: the target's own Ctrl handler routine, started in it as a thread.
	MethodKernel32 Method = 0x02
	// MethodWindow: WM_CLOSE to the target's windows (SigTerm).
	MethodWindow Method = 0x10
	// MethodTerminate: TerminateProcess (SigKill).
	MethodTerminate Method = 0x20
	// MethodService: the stop asked of the Service Control Manager. Only for results: StopService's has it once the
	// stop was asked for, an *Error's Result too. In Options.Methods the library refuses it, with InvalidArgument.
	// Added in 4.0.0-beta.22.
	MethodService Method = 0x40
)

// Immediately is a Wait or ForceAfter of 0, which a zero field can't say, since zero there means not set. Other
// negative times are an *Error with InvalidArgument. Added in 4.0.0-beta.23.
const Immediately time.Duration = -1

// Options says how to send, and what to do after. A nil *Options sends with the default methods and
// doesn't wait.
type Options struct {
	// Wait is how long to wait for the process to exit; KillResult.Exited tells whether it did. Waits are on a
	// handle held from before the signal, so a process given the same PID meanwhile is never mistaken for it.
	// Zero means not set: no wait, unless ForceAfter is set. Immediately waits 0: it only checks whether the process
	// has exited.
	Wait time.Duration

	// ForceAfter: if the process is still running this long after the signal, try to end it
	// (TerminateProcess) through the handle held since before the signal, then (if that worked) wait at
	// least 1 s more for it to exit. Forced tells whether ending it was accepted; Exited whether it then
	// exited. Only once
	// the signal was delivered. The wait defaults to this + 5 s and can't be less. Trees: counted from the end
	// of the last send attempt; a skipped cmd.exe is never forced. Not with SigKill. Zero means not set: never
	// forced. Immediately forces right after the signal.
	ForceAfter time.Duration

	// AllowConsoleWide: when the target can only be reached through its console, signal every process on
	// that console, as Ctrl+C typed in it would. This process is never signaled. Not for trees.
	AllowConsoleWide bool

	// AllowEndSession: SigTerm to an app with no visible window (a tray app) asks it to close the way an
	// installer does, with the end-session messages to its hidden windows. Without it, such an app gives
	// ReasonFlagRequired.
	AllowEndSession bool

	// AllowThreadQuit: SigTerm to a GUI program with no top-level window, only a message loop, posts WM_QUIT to its
	// threads, so the loop may end and it exit (wait to know). Never sent to a program with a top-level window (message-only windows don't count); a console program gets its close event instead. Without it,
	// such a program gives ReasonNoWindow. Added in 4.0.0-beta.15.
	AllowThreadQuit bool

	// AllowCritical signals a critical system process too (csrss, wininit, services: its end crashes Windows). Without
	// it, any signal to one, or to one whose criticality can't be read, is refused with ProtectedMatch, and so is a
	// whole tree or search with one in it: nothing is sent. Added in 4.0.0-beta.27.
	AllowCritical bool

	// BreakIfCtrlCIgnored (SigInt only): if the process ignores Ctrl+C, send SigBreak instead, in the same
	// call; Result.SentBreak says so. A process without a Ctrl+Break handler is ended at once, with no
	// cleanup, which is why it's opt-in.
	BreakIfCtrlCIgnored bool

	// CtrlCExitCode: SigKill and ForceAfter end the process with exit code 0xC000013A (STATUS_CONTROL_C_EXIT,
	// as Ctrl+C does) instead of 1, so its parent sees it as interrupted. Added in 4.0.0-beta.14.
	CtrlCExitCode bool

	// CloseEndsProcess (SigClose only): wait up to this long (at most an hour) for the close handler to
	// return, then end the process if it's still running, as Windows does on a real console close. Zero is not
	// set: the process isn't ended. A positive time under 1 ms is 1 ms. With another signal, or for a tree, a
	// time is an *Error with InvalidArgument, and nothing is sent.
	CloseEndsProcess time.Duration

	// Methods are the delivery methods to try, in the library's order; nil for the default.
	Methods []Method

	// Trace writes each delivery attempt to stderr, or gives it to the function set with SetTrace.
	Trace bool

	// DescendantsOnly (trees only): signal the descendants, not the process itself. With none, the tree
	// fails with NoSuchProcess, as for a missing process.
	DescendantsOnly bool

	// EndBatchPrompt (trees only): a skipped cmd.exe asks "Terminate batch job (Y/N)?" when a child of it
	// ends by Ctrl+C, and waits. true ends it then (watched for within the wait, or for 5 s without one). Not
	// for an interactive cmd.exe, which it would close. Added in 4.0.0-beta.14.
	EndBatchPrompt bool
}

// KillResult is what happened to a process the signal reached.
type KillResult struct {
	PID uint32

	// Method is how it was delivered; 0 for a skipped process of a tree.
	Method Method

	// Requested: the request was posted (SigTerm), but the program may still refuse it.
	Requested bool

	// Waited: there was a wait, and Exited tells whether the process exited within it.
	Waited bool
	Exited bool

	// Forced: with ForceAfter, it was still running then, and ending it was accepted; Exited tells whether it did.
	Forced bool

	// OthersMayHaveReceived: another process joined the target's console during the send and may have
	// received the signal too.
	OthersMayHaveReceived bool

	// ProcessNotEnded: SigClose with CloseEndsProcess, and it was still running after its handler and
	// couldn't be ended.
	ProcessNotEnded bool

	// CtrlCIgnored: SigInt sent, but the process ignores Ctrl+C (started in a new process group, or it
	// turned Ctrl+C off), so nothing happens: SigBreak reaches it. False when that couldn't be read.
	CtrlCIgnored bool

	// SentBreak: BreakIfCtrlCIgnored, and the process ignores Ctrl+C, so SigBreak was sent instead.
	SentBreak bool

	// GUIProgram: a console signal went to a GUI program. Its own Ctrl handler ran if it set one up; if not,
	// Windows ended it at once (exit code 0xC000013A), with no chance to save. SigTerm asks it to close.
	// Added in 4.0.0-beta.16.
	GUIProgram bool
}

// Status is why a call failed.
type Status int32

const (
	InvalidArgument   Status = 1 // a bad PID, signal or option: nothing was sent
	NoSuchProcess     Status = 2
	Permission        Status = 3
	NotAttached       Status = 4 // the target has no console the console methods can reach
	MethodUnavailable Status = 5 // every enabled method failed before delivering; Error.Reason says why
	System            Status = 6 // an unexpected Windows error (Error.Win32Error), or a status this version doesn't know; the signal may have been sent (see Error)
	// ProtectedMatch: a search (Find) matched this process, one that started it, or PID 0 or 4; or a search, a send or a
	// tree has a critical system process in it (see Options.AllowCritical; since 4.0.0-beta.27). Nothing was found or
	// sent. Added in 4.0.0-beta.24.
	ProtectedMatch Status = 10
	// AncestorsUnknown: a search can't tell who started this process (Git Bash), so a match could be one of them;
	// nothing was found or sent (see Match.AllowUnknownAncestors). Added in 4.0.0-beta.24.
	AncestorsUnknown Status = 11
	// SeveralMatches: KillMatching found several processes and Match.All isn't set; nothing was sent. Added in
	// 4.0.0-beta.24.
	SeveralMatches Status = 12
)

// Match is what Find and KillMatching look for: processes by what they run or do instead of by PID. Every field that
// is set (not empty, not 0) must match, and at least one must be set. Case is ignored, with no wildcards. Never found:
// this process, the processes that started it, PID 0 and PID 4, and critical system processes without AllowCritical.
// Added in 4.0.0-beta.24.
type Match struct {
	Name        string // the program's file name, exactly: "node.exe"
	Path        string // the program's full path, exactly
	Directory   string // a folder the program is in, at any depth: C:\App finds C:\App\bin\b.exe, not C:\App2\c.exe
	CommandLine string // text the command line contains; this process and the ones that started it are skipped
	Port        uint16 // listens on this TCP port, IPv4 or IPv6; clients connected to it don't count
	// EnvName: a variable in its environment, its name compared as Windows does (case ignored; no = in it). Children
	// inherit it, so a program started with MY_JOB=123 is found with what it started. This process and the ones that
	// started it are skipped. A process whose environment can't be read doesn't match. Needs a 64-bit build on 64-bit
	// Windows: from a 32-bit one the error is System. Added in 4.0.0-beta.24.
	EnvName string
	// EnvValue, with EnvName: only where the variable has exactly this value (case counts).
	EnvValue string

	// All: KillMatching signals every process that matches; without it, several are refused (SeveralMatches), as the
	// command line's --all.
	All bool
	// AllowUnknownAncestors searches even when who started this process can't be told (Git Bash; see
	// AncestorsUnknown).
	AllowUnknownAncestors bool
	// AllowCritical: Find may find critical system processes (see ProtectedMatch); a send to one still needs
	// Options.AllowCritical, which is enough for KillMatching. Added in 4.0.0-beta.27.
	AllowCritical bool
}

// status is s as a Status: one this version doesn't know is System, since new statuses are only errors.
func status(s int32) Status {
	switch Status(s) {
	case InvalidArgument, NoSuchProcess, Permission, NotAttached, MethodUnavailable, System, ProtectedMatch,
		AncestorsUnknown, SeveralMatches:
		return Status(s)
	}
	return System
}

// Reason is why no method could deliver the signal. One this version doesn't know keeps the library's number.
type Reason int32

const (
	ReasonNone            Reason = 0
	ReasonNotSupported    Reason = 1
	ReasonFlagRequired    Reason = 2 // an opt-in is missing (Options.AllowConsoleWide)
	ReasonHelperMissing   Reason = 3 // a helper program is missing or can't start
	ReasonSharedConsole   Reason = 4
	ReasonNoWindow        Reason = 5
	ReasonHelperMismatch  Reason = 6
	ReasonOthersOnConsole Reason = 7 // other processes share the target's console (see AllowConsoleWide)
	ReasonRoutineMismatch Reason = 8
	ReasonOtherSession    Reason = 9 // SigTerm found no window, and the target is in another session (added in 4.0.0-beta.23)
)

// Error is a signal that wasn't sent, or a tree that couldn't be listed. With Status System the signal may have
// been sent all the same: Result.Method is then the method whose outcome is unknown (its helper timed out, say),
// and sending again could signal the process twice. With Result.Method 0, nothing was sent.
type Error struct {
	Status Status
	PID    uint32
	Reason Reason

	// Win32Error is the Windows error behind it, 0 if none.
	Win32Error uint32

	// Result is what else is known about the process: for a stopped service whose status then couldn't be read,
	// Forced tells whether its process was ended; CtrlCIgnored is set for a SigInt that failed too. Zero for a tree
	// that couldn't be listed, for Exists, and for a call refused before it reached the library. Added in
	// 4.0.0-beta.21.
	Result KillResult
}

func (e *Error) Error() string {
	s := "windows-kill: " + statusText(e.Status)
	if e.PID != 0 {
		s += fmt.Sprintf(" (pid %d)", e.PID)
	}
	if e.Reason != ReasonNone {
		s += ": " + reasonText(e.Reason)
	}
	if e.Win32Error != 0 {
		s += fmt.Sprintf(" (Windows error %d)", e.Win32Error)
	}
	return s
}

// KillTreeEntry is one process of a tree.
type KillTreeEntry struct {
	PID uint32

	// Skipped: a cmd.exe with children, not sent Ctrl+C or Ctrl+Break: given one, it would stop at
	// "Terminate batch job (Y/N)?" and wait. It goes on when its children exit. Waited for, never forced at
	// ForceAfter; but if a child of it ends by Ctrl+C it asks all the same, and with Options.EndBatchPrompt is
	// then ended (Result.Forced). Only Result.Waited, Exited and Forced are meaningful.
	Skipped bool

	Result KillResult

	// Err is why the signal wasn't sent to it, or may not have been: an *Error, with a Result of its own (this
	// entry's is then zero).
	Err error
}

// KillTreeResult is a tree's outcome, deepest process first, then the process itself, then children that a
// forced end found later.
type KillTreeResult struct {
	Processes []KillTreeEntry

	// Unopened is how many descendants were found but not openable by this process (an elevated one, say):
	// not signaled.
	Unopened uint32

	ok bool // the library's wk_tree_result.ok
}

// OK tells whether every process got the signal (or was skipped, or had exited before its turn), none was left
// unopened, and with a wait, all exited. The library's rule.
func (t *KillTreeResult) OK() bool {
	return t.ok
}

// Check is what Explain says of one method.
type Check uint32

const (
	CheckNotTried Check = 0 // not enabled for this send, or the process couldn't be opened
	CheckPassed   Check = 1 // nothing seen would stop it
	CheckUnsure   Check = 2 // the same, but only the attempt tells whether it works
	CheckRefused  Check = 3 // it would not send: Reason or Win32Error says why
)

// MethodCheck is one method's check in an Explanation.
type MethodCheck struct {
	Check Check

	// Reason (CheckRefused): why, unless Win32Error says it.
	Reason Reason

	// Win32Error (CheckRefused): the Windows error, such as 5 (access denied); 0 if none.
	Win32Error uint32
}

// Explanation is what Kill would do with the same arguments, as the library's wk_explain tells; nothing was sent. No
// promise: the process can change before a send. Added in 4.0.0-beta.22.
type Explanation struct {
	// Result is what the send would give, when it would succeed: the method that would go first, and Requested,
	// CtrlCIgnored, SentBreak and GUIProgram as it would set them. That means only that nothing seen would stop it:
	// look at that method's check, which is CheckUnsure when only the attempt can tell.
	Result KillResult

	// Machine is what the process runs: IMAGE_FILE_MACHINE_AMD64 (0x8664), _I386 (0x14C), _ARM64 (0xAA64), ...; 0:
	// unknown.
	Machine uint32

	// Subsystem: 2 a GUI program, 3 a console program, 0 unknown.
	Subsystem uint32

	// CtrlCKnown: IgnoresCtrlC tells whether the process ignores Ctrl+C, whatever the signal.
	CtrlCKnown   bool
	IgnoresCtrlC bool

	// OthersChecked: OthersOnConsole tells whether other processes share its console. Never so in this version.
	OthersChecked   bool
	OthersOnConsole bool

	// The methods' checks, in the order they would be tried.
	Kernel32  MethodCheck
	Helper    MethodCheck
	Window    MethodCheck
	Terminate MethodCheck
}

// TraceOutcome is what a traced attempt came to.
type TraceOutcome int32

const (
	// TraceDelivered: the signal was sent, or this attempt ended the process.
	TraceDelivered TraceOutcome = 0
	// TraceNotAttempted: the method doesn't apply here, or lacks what it needs; nothing was sent.
	TraceNotAttempted TraceOutcome = 1
	// TraceFailed: it was tried and failed: nothing was sent, or it didn't end the process.
	TraceFailed TraceOutcome = 2
	// TraceRequested: asked for, but the target may still refuse (as KillResult.Requested).
	TraceRequested TraceOutcome = 3
	// TraceUnknown: a helper's outcome is unknown: the signal may have been sent.
	TraceUnknown TraceOutcome = 4
)

// TraceEvent is one line of the debug trace (Options.Trace), as the function set with SetTrace gets it: an attempt
// with one method, a forced end, a cmd.exe ended at its question, or a service stop. The C header's wk_trace_event
// says what each field holds for each. Added in 4.0.0-beta.22.
type TraceEvent struct {
	// PID is the process this attempt was for: in a tree, that entry's; for a service, its process, or 0 if it has
	// none.
	PID uint32
	// Signal is what this attempt was to send; 0 for a service stop, which sends none.
	Signal Signal
	// Method: MethodTerminate for a forced end, MethodService for a service stop.
	Method  Method
	Outcome TraceOutcome
	// Win32Error is the attempt's own Windows error, 0 if none is known.
	Win32Error uint32
	// OthersMayHaveReceived and ProcessNotEnded are as in KillResult, for this attempt alone.
	OthersMayHaveReceived bool
	ProcessNotEnded       bool
	// Text is the line stderr would get, without its end. For people to read: its words can change in any release.
	Text string
}

// traceFn is the function set with SetTrace, or nil.
var traceFn atomic.Pointer[func(TraceEvent)]

// deliver gives a line of the library's to the function set with SetTrace. No panic leaves it: its caller is the
// library, in the middle of a send.
func deliver(e *traceEvent) {
	fn := traceFn.Load()
	if fn == nil {
		return // taken away since this line began
	}
	defer func() { _ = recover() }() // dropped, as SetTrace says
	(*fn)(TraceEvent{
		PID:                   e.pid,
		Signal:                Signal(e.signal),
		Method:                Method(e.method),
		Outcome:               TraceOutcome(e.outcome),
		Win32Error:            e.win32Error,
		OthersMayHaveReceived: e.notes&noteOthersMayHave != 0,
		ProcessNotEnded:       e.notes&noteProcessNotEnded != 0,
		Text:                  goString(e.text),
	})
}

// goString copies a C string.
func goString(p *byte) string {
	if p == nil {
		return ""
	}
	n := 0
	for *(*byte)(unsafe.Add(unsafe.Pointer(p), n)) != 0 {
		n++
	}
	return string(unsafe.Slice(p, n))
}

// The C API's structs (include/windows_kill.h).

type traceEvent struct {
	structSize uint32
	pid        uint32
	signal     int32
	method     uint32
	outcome    int32
	win32Error uint32
	notes      uint32
	text       *byte
}

type options struct {
	structSize uint32
	methods    uint32
	flags      uint32
	closeEndMs uint32
}

type waitOptions struct {
	structSize   uint32
	waitMs       uint32
	forceAfterMs uint32
	treeFlags    uint32
}

type result struct {
	structSize uint32
	status     int32
	methodUsed uint32
	win32Error uint32
	reason     int32
	notes      uint32
}

type processResult struct {
	structSize uint32
	pid        uint32
	status     int32
	methodUsed uint32
	win32Error uint32
	reason     int32
	notes      uint32
	exited     int32
	forced     uint32
	skipped    uint32
}

type methodCheck struct {
	check      uint32
	reason     int32
	win32Error uint32
}

type explanation struct {
	structSize      uint32
	status          int32
	method          uint32
	win32Error      uint32
	reason          int32
	notes           uint32
	machine         uint32
	subsystem       uint32
	ignoresCtrlC    int32
	othersOnConsole int32
	kernel32        methodCheck
	helper          methodCheck
	window          methodCheck
	terminate       methodCheck
}

func (c methodCheck) public() MethodCheck {
	return MethodCheck{Check: Check(min(c.check, uint32(CheckRefused))), Reason: Reason(c.reason), Win32Error: c.win32Error}
}

// explained is e as an Explanation, and the *Error the send would give, if any.
func (e *explanation) explained(pid uint32) (Explanation, error) {
	r := processResult{pid: pid, status: e.status, methodUsed: e.method, win32Error: e.win32Error, reason: e.reason,
		notes: e.notes, exited: -1}
	out := Explanation{
		Machine: e.machine, Subsystem: e.subsystem,
		CtrlCKnown: e.ignoresCtrlC >= 0, IgnoresCtrlC: e.ignoresCtrlC > 0,
		OthersChecked: e.othersOnConsole >= 0, OthersOnConsole: e.othersOnConsole > 0,
		Kernel32: e.kernel32.public(), Helper: e.helper.public(), Window: e.window.public(), Terminate: e.terminate.public(),
	}
	var err error
	out.Result, err = r.result()
	return out, err
}

type treeResult struct {
	structSize uint32
	status     int32
	win32Error uint32
	count      uint32
	unopened   uint32
	entrySize  uint32
	ok         uint32 // 4.0.0-beta.24
}

const (
	statusOK             = 0
	statusRequested      = 7
	statusCancelled      = 9
	statusBufferTooSmall = 8

	methodDefault        = 0x80000000
	flagDebugTrace       = 0x01
	flagAllowTerminate   = 0x08
	flagAllowConsoleWide = 0x10
	flagAllowEndSession  = 0x20
	flagBreakIfIgnored   = 0x40
	flagCtrlCExitCode    = 0x80
	flagAllowThreadQuit  = 0x100
	flagAllowCritical    = 0x200
	noteOthersMayHave    = 0x01
	noteProcessNotEnded  = 0x02
	noteCtrlCIgnored     = 0x04
	noteSentBreak        = 0x08
	noteGUIProgram       = 0x10
	noWait               = 0xFFFFFFFF
	maxWait              = 0xFFFFFFFE
	treeDescendantsOnly  = 0x01
	treeEndBatchPrompt   = 0x02
	closeEndMsMax        = 3600000
	forSend              = 0 // wk_check_options' call, added in 4.0.0-beta.24
)

// ms is d in whole milliseconds, rounded up as the other packages do, so a positive time is never 0.
func ms(d time.Duration, limit uint32) (uint32, bool) {
	v := d.Milliseconds()
	if d%time.Millisecond > 0 {
		v++
	}
	if d < 0 || v > int64(limit) {
		return 0, false
	}
	return uint32(v), true
}

// waitMs is a Wait or ForceAfter in milliseconds: zero is not set, Immediately is 0.
func waitMs(d time.Duration) (uint32, bool) {
	switch d {
	case 0:
		return noWait, true
	case Immediately:
		return 0, true
	}
	return ms(d, maxWait)
}

func (o *Options) raw(sig Signal) (*options, *waitOptions, bool) {
	if o == nil {
		o = &Options{}
	}
	opts := &options{structSize: 16, methods: methodDefault}
	if o.Methods != nil {
		opts.methods = 0
		for _, m := range o.Methods {
			opts.methods |= uint32(m)
		}
	}
	if o.Trace {
		opts.flags |= flagDebugTrace
	}
	if o.AllowConsoleWide {
		opts.flags |= flagAllowConsoleWide
	}
	if o.AllowEndSession {
		opts.flags |= flagAllowEndSession
	}
	if o.AllowThreadQuit {
		opts.flags |= flagAllowThreadQuit
	}
	if o.AllowCritical {
		opts.flags |= flagAllowCritical
	}
	if o.BreakIfCtrlCIgnored {
		opts.flags |= flagBreakIfIgnored
	}
	if o.CtrlCExitCode {
		opts.flags |= flagCtrlCExitCode
	}
	if sig == SigKill {
		opts.flags |= flagAllowTerminate // naming SigKill is the opt-in the flag stands for
	}
	wait := &waitOptions{structSize: 16}
	ok := true
	if o.CloseEndsProcess != 0 {
		opts.closeEndMs, ok = ms(o.CloseEndsProcess, closeEndMsMax)
		opts.closeEndMs = max(opts.closeEndMs, 1)
	}
	if ok {
		wait.waitMs, ok = waitMs(o.Wait)
	}
	if ok {
		wait.forceAfterMs, ok = waitMs(o.ForceAfter)
	}
	if o.DescendantsOnly {
		wait.treeFlags |= treeDescendantsOnly
	}
	if o.EndBatchPrompt {
		wait.treeFlags |= treeEndBatchPrompt
	}
	return opts, wait, ok
}

func (r *processResult) result() (KillResult, error) {
	out := KillResult{
		PID:                   r.pid,
		Method:                Method(r.methodUsed),
		Requested:             r.status == statusRequested,
		Waited:                r.exited >= 0,
		Exited:                r.exited == 1,
		Forced:                r.forced != 0,
		OthersMayHaveReceived: r.notes&noteOthersMayHave != 0,
		ProcessNotEnded:       r.notes&noteProcessNotEnded != 0,
		CtrlCIgnored:          r.notes&noteCtrlCIgnored != 0,
		SentBreak:             r.notes&noteSentBreak != 0,
		GUIProgram:            r.notes&noteGUIProgram != 0,
	}
	if r.status != statusOK && r.status != statusRequested {
		return KillResult{}, &Error{Status: status(r.status), PID: r.pid, Reason: Reason(r.reason), Win32Error: r.win32Error, Result: out}
	}
	return out, nil
}

func (r *processResult) treeProcess() KillTreeEntry {
	p := KillTreeEntry{PID: r.pid, Skipped: r.skipped != 0}
	if p.Skipped {
		p.Result = KillResult{PID: r.pid, Waited: r.exited >= 0, Exited: r.exited == 1, Forced: r.forced != 0}
	} else {
		p.Result, p.Err = r.result()
	}
	return p
}

// KillTreeProcess is KillTree for a process you started: p's handle is kept open for the whole call, so its
// PID can't go to another process meanwhile, also once it has exited: the children it left running are then signaled. A
// nil p, or one that no longer holds its handle (waited for, or released), is an *Error with InvalidArgument. Don't call
// Wait or Release on p from another goroutine until it returns; with Go before 1.23, a released p that wasn't waited for
// isn't detected. Added in 4.0.0-beta.16.
func KillTreeProcess(ctx context.Context, p *os.Process, sig Signal, opts *Options) (KillTreeResult, error) {
	if p == nil || p.Pid <= 0 {
		return KillTreeResult{}, &Error{Status: InvalidArgument}
	}
	return killTreeProcess(ctx, p, sig, opts)
}

// countsAsElevated tells whether a token has more rights than the user's ordinary programs: it is elevated, or has the
// uiAccess flag, which lets a program control elevated windows. A flag that can't be read counts as set.
func countsAsElevated(tokenFlag func(class uint32) (uint32, error)) bool {
	const tokenElevation, tokenUIAccess = 20, 26
	for _, class := range []uint32{tokenElevation, tokenUIAccess} {
		if value, err := tokenFlag(class); err != nil || value != 0 {
			return true
		}
	}
	return false
}

// isAbsoluteFolder tells whether path is C:\... or \\server\share..., with either slash, and not a \\?\ or \\.\ path.
// A copy of the library's rule for a helper folder (wk_check_helper_dir), as the folder is checked before the library
// is loaded; tests/vectors/helper-dirs.json holds the two to the same cases.
func isAbsoluteFolder(path string) bool {
	separator := func(c byte) bool { return c == '\\' || c == '/' }
	drive := len(path) >= 3 && path[0]|0x20 >= 'a' && path[0]|0x20 <= 'z' && path[1] == ':' && separator(path[2])
	unc := len(path) >= 5 && separator(path[0]) && separator(path[1]) && !separator(path[2])
	if unc {
		i := 2
		for i < len(path) && !separator(path[i]) {
			i++
		}
		device := i == 3 && (path[2] == '?' || path[2] == '.')
		unc = !device && i+1 < len(path) && !separator(path[i+1])
	}
	return (drive || unc) && len(utf16.Encode([]rune(path))) < 32767
}
