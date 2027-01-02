//go:build windows

package windowskill

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// Kill sends sig to process pid, then (with Options.Wait or Options.ForceAfter) waits for it. The error is
// an *Error when the signal wasn't sent or, with Status System, may have been (see Error); a process still
// running after the wait is Exited false, with no error. Cancelling ctx ends the wait at once, and nothing is
// forced after that; a ctx already done sends nothing and returns its error, unless the arguments are wrong, which is
// an *Error with InvalidArgument either way. The cancel reaches the library from
// another goroutine (context.AfterFunc), so one made at the very moment ForceAfter runs out may come too late to
// stop the force.
func Kill(ctx context.Context, pid uint32, sig Signal, opts *Options) (KillResult, error) {
	o, w, ok := opts.raw(sig)
	if !ok {
		return KillResult{}, &Error{Status: InvalidArgument, PID: pid}
	}
	if err := load(); err != nil {
		return KillResult{}, err
	}
	r := &processResult{structSize: uint32(unsafe.Sizeof(processResult{}))}
	err := withCancel(ctx, func(cancel uintptr) uintptr {
		status, _, _ := procSendWait.Call(uintptr(pid), uintptr(sig), uintptr(unsafe.Pointer(o)), uintptr(unsafe.Pointer(w)), cancel,
			uintptr(unsafe.Pointer(r)))
		return status
	})
	if err != nil {
		return KillResult{}, err
	}
	r.pid = pid
	return r.result()
}

// Exists tells whether process pid exists, as POSIX kill(pid, 0) does; nothing is sent. It is true also for
// a process this account may not open (another user's, or an elevated one). The error is an *Error for a
// PID with either of its two low bits set, or an open that failed otherwise. It takes no context: it only
// opens the process. The answer can be out of date at once: the process may exit.
func Exists(pid uint32) (bool, error) {
	if err := load(); err != nil {
		return false, err
	}
	r := &result{structSize: uint32(unsafe.Sizeof(result{}))}
	procProcessExists.Call(uintptr(pid), uintptr(unsafe.Pointer(r)))
	switch Status(r.status) {
	case 0, Permission:
		return true, nil
	case NoSuchProcess:
		return false, nil
	}
	return false, &Error{Status: status(r.status), PID: pid, Reason: Reason(r.reason), Win32Error: r.win32Error}
}

// Explain tells what Kill(ctx, pid, sig, opts) would do, and why; nothing is sent, no helper started and no process
// ended. The process is opened and read. The error is the *Error the send is known to give, with the checks in the
// Explanation all the same; or not an *Error when the library can't be loaded. Options Kill would refuse are an *Error
// with InvalidArgument here too, Wait, ForceAfter and the tree options included (since 4.0.0-beta.24); otherwise Wait,
// ForceAfter and Trace don't apply, as nothing is sent. It takes no context: it only opens the process. Added in
// 4.0.0-beta.22.
func Explain(pid uint32, sig Signal, opts *Options) (Explanation, error) {
	o, w, ok := opts.raw(sig)
	if !ok {
		return Explanation{}, &Error{Status: InvalidArgument, PID: pid}
	}
	if err := load(); err != nil {
		return Explanation{}, err
	}
	// Refused as Kill would refuse them (the library's wk_check_options), the wait and tree options included.
	if rc, _, _ := procCheckOptions.Call(uintptr(sig), uintptr(unsafe.Pointer(o)), uintptr(unsafe.Pointer(w)),
		forSend, 0); int32(rc) != statusOK {
		return Explanation{}, &Error{Status: status(int32(rc)), PID: pid}
	}
	e := &explanation{structSize: uint32(unsafe.Sizeof(explanation{}))}
	procExplain.Call(uintptr(pid), uintptr(sig), uintptr(unsafe.Pointer(o)), uintptr(unsafe.Pointer(e)))
	return e.explained(pid)
}

// KillHandle is Kill for a process you hold a handle to: while the handle is open, its PID can't go to
// another process. The handle needs PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, even without a wait, and
// PROCESS_TERMINATE to force. It is not closed.
// syscall.InvalidHandle, which syscall.GetCurrentProcess returns too, is an *Error with InvalidArgument, and nothing is
// sent; pass this process's PID to Kill instead.
func KillHandle(ctx context.Context, process syscall.Handle, sig Signal, opts *Options) (KillResult, error) {
	o, w, ok := opts.raw(sig)
	if !ok {
		return KillResult{}, &Error{Status: InvalidArgument}
	}
	if err := load(); err != nil {
		return KillResult{}, err
	}
	r := &processResult{structSize: uint32(unsafe.Sizeof(processResult{}))}
	err := withCancel(ctx, func(cancel uintptr) uintptr {
		status, _, _ := procSendWaitHandle.Call(uintptr(process), uintptr(sig), uintptr(unsafe.Pointer(o)), uintptr(unsafe.Pointer(w)),
			cancel, uintptr(unsafe.Pointer(r)))
		return status
	})
	if err != nil {
		return KillResult{}, err
	}
	return r.result()
}

// StopService stops a Windows service through the Service Control Manager, as sc stop does. name is its
// service name, as sc query shows. Options.Wait waits for it to stop (KillResult.Exited); a service that shares
// its process (svchost) stops without the process exiting. Options.ForceAfter ends its process if it hasn't
// stopped by then, only for a service with a process of its own, and after a stop it didn't answer only if it
// reports that it is stopping. Of the other options only CtrlCExitCode and
// Trace apply. KillResult.PID is the service's process. The *Error's Status is NoSuchProcess for a service that
// doesn't exist or isn't running. Usually needs administrator rights. Added in 4.0.0-beta.15.
func StopService(ctx context.Context, name string, opts *Options) (KillResult, error) {
	o, w, ok := opts.raw(SigTerm)
	if !ok {
		return KillResult{}, &Error{Status: InvalidArgument}
	}
	wide, err := syscall.UTF16PtrFromString(name)
	if err != nil || name == "" {
		return KillResult{}, &Error{Status: InvalidArgument}
	}
	if err := load(); err != nil {
		return KillResult{}, err
	}
	r := &processResult{structSize: uint32(unsafe.Sizeof(processResult{}))}
	err = withCancel(ctx, func(cancel uintptr) uintptr {
		status, _, _ := procStopService.Call(uintptr(unsafe.Pointer(wide)), uintptr(unsafe.Pointer(o)), uintptr(unsafe.Pointer(w)), cancel,
			uintptr(unsafe.Pointer(r)))
		return status
	})
	if err != nil {
		return KillResult{}, err
	}
	return r.result()
}

// KillTree sends sig to process pid and all its descendants, the way the command line's --tree does: deepest
// first, each one alone, through handles held from before the first send. For SigInt and SigBreak a cmd.exe
// with children is skipped (see KillTreeEntry.Skipped). The error is an *Error only when the tree couldn't be
// listed, with nothing sent; each process's own result is in KillTreeResult.Processes.
func KillTree(ctx context.Context, pid uint32, sig Signal, opts *Options) (KillTreeResult, error) {
	return killTree(ctx, 0, pid, sig, opts)
}

// KillTreeHandle is KillTree for a process you hold a handle to: while the handle is open, its PID can't go to another
// process, so the tree is its own, also once it has exited: the children it left running are signaled, and its own
// entry has NoSuchProcess. The handle needs PROCESS_QUERY_LIMITED_INFORMATION and SYNCHRONIZE, and PROCESS_TERMINATE to
// force. It is not closed. One without that access, or to this process, is an *Error with InvalidArgument, and nothing
// is sent. Added in 4.0.0-beta.22.
func KillTreeHandle(ctx context.Context, process syscall.Handle, sig Signal, opts *Options) (KillTreeResult, error) {
	return killTree(ctx, process, 0, sig, opts)
}

// killTreeProcess is KillTreeProcess for a p that isn't nil: through its handle with Go 1.26 or later, which gives it
// out, and otherwise by its PID, which the handle p holds keeps from any other process. This process itself always goes by
// its PID, which is its own while it runs: the library refuses a handle to it, as that may be a failed call's
// InvalidHandle, but p leaves no doubt.
func killTreeProcess(ctx context.Context, p *os.Process, sig Signal, opts *Options) (tree KillTreeResult, err error) {
	if holder, ok := any(p).(interface{ WithHandle(func(uintptr)) error }); ok && p.Pid != os.Getpid() {
		if holder.WithHandle(func(h uintptr) { tree, err = killTree(ctx, syscall.Handle(h), uint32(p.Pid), sig, opts) }) != nil {
			return KillTreeResult{}, &Error{Status: InvalidArgument, PID: uint32(p.Pid)} // waited for, or released
		}
		return tree, err
	}
	// Signal 0 sends nothing; it tells whether p's handle is closed: ErrProcessDone once waited for, EINVAL once
	// released (Wait releases it too, since Go 1.23).
	if err := p.Signal(syscall.Signal(0)); errors.Is(err, os.ErrProcessDone) || errors.Is(err, syscall.EINVAL) {
		return KillTreeResult{}, &Error{Status: InvalidArgument, PID: uint32(p.Pid)}
	}
	tree, err = killTree(ctx, 0, uint32(p.Pid), sig, opts)
	runtime.KeepAlive(p) // its finalizer would close the handle that holds the PID
	return tree, err
}

// killTree sends to the tree of process, or, when that is 0, of pid, which is also the PID an *Error names.
func killTree(ctx context.Context, process syscall.Handle, pid uint32, sig Signal, opts *Options) (KillTreeResult, error) {
	o, w, ok := opts.raw(sig)
	if !ok {
		return KillTreeResult{}, &Error{Status: InvalidArgument, PID: pid}
	}
	if err := load(); err != nil {
		return KillTreeResult{}, err
	}
	var entries *processResult
	t := &treeResult{structSize: uint32(unsafe.Sizeof(treeResult{})), entrySize: uint32(unsafe.Sizeof(processResult{}))}
	send, root := procSendTree, uintptr(pid)
	if process != 0 {
		send, root = procSendTreeHandle, uintptr(process)
	}
	err := withCancel(ctx, func(cancel uintptr) uintptr {
		status, _, _ := send.Call(root, uintptr(sig), uintptr(unsafe.Pointer(o)), uintptr(unsafe.Pointer(w)), cancel,
			uintptr(unsafe.Pointer(&entries)), uintptr(unsafe.Pointer(t)))
		return status
	})
	if err != nil {
		return KillTreeResult{}, err
	}
	return treeFrom(entries, t, pid)
}

// treeFrom is the library's array (freed here) and result as a KillTreeResult, or an *Error naming pid.
func treeFrom(entries *processResult, t *treeResult, pid uint32) (KillTreeResult, error) {
	var list []processResult
	if entries != nil {
		list = append(list, unsafe.Slice(entries, t.count)...)
		procFreeResults.Call(uintptr(unsafe.Pointer(entries)))
	}
	if t.status != statusOK {
		return KillTreeResult{}, &Error{Status: status(t.status), PID: pid, Win32Error: t.win32Error}
	}
	tree := KillTreeResult{Unopened: t.unopened, ok: t.ok != 0}
	for i := range list {
		tree.Processes = append(tree.Processes, list[i].treeProcess())
	}
	return tree, nil
}

// MatchedProcess is a process Find found, held: while Handle is open, its PID can't go to another process. Pass Handle
// to KillHandle or KillTreeHandle. Added in 4.0.0-beta.24.
type MatchedProcess struct {
	PID    uint32
	Handle syscall.Handle
}

// Matches is what Find found. Close it when done. Added in 4.0.0-beta.24.
type Matches struct {
	Processes []MatchedProcess
	// Unopened is how many processes match by name or port but can't be opened by this process (an elevated one).
	Unopened uint32
}

// Close closes every handle.
func (m *Matches) Close() {
	for _, p := range m.Processes {
		syscall.CloseHandle(p.Handle)
	}
	m.Processes = nil
}

type match struct {
	structSize, flags, port                               uint32
	name, path, directory, commandLine, envName, envValue *uint16
}

var procGetProcessID = syscall.NewLazyDLL("kernel32.dll").NewProc("GetProcessId")

// rawMatch is m as the library's struct, which points into strings it allocates; all is WK_MATCH_ALL.
func rawMatch(m *Match, all bool) (*match, error) {
	if m == nil {
		return nil, &Error{Status: InvalidArgument}
	}
	raw := &match{structSize: uint32(unsafe.Sizeof(match{})), port: uint32(m.Port)}
	if all {
		raw.flags |= 2 // WK_MATCH_ALL
	}
	if m.AllowUnknownAncestors {
		raw.flags |= 1 // WK_MATCH_ALLOW_UNKNOWN_ANCESTORS
	}
	if m.AllowCritical {
		raw.flags |= 4 // WK_MATCH_ALLOW_CRITICAL
	}
	for _, f := range []struct {
		text string
		to   **uint16
	}{
		{m.Name, &raw.name}, {m.Path, &raw.path}, {m.Directory, &raw.directory}, {m.CommandLine, &raw.commandLine},
		{m.EnvName, &raw.envName}, {m.EnvValue, &raw.envValue},
	} {
		if f.text == "" {
			continue // NULL: any
		}
		p, err := syscall.UTF16PtrFromString(f.text)
		if err != nil {
			return nil, &Error{Status: InvalidArgument} // a NUL in it: C would stop there
		}
		*f.to = p
	}
	return raw, nil
}

// Find returns the processes that match m, held (see MatchedProcess): every one, whatever Match.All says. No match is
// no error, and no processes. The error is an *Error with ProtectedMatch or AncestorsUnknown when the library refuses
// the search, with nothing found; InvalidArgument for a Match with nothing set or a text with a NUL in it. Added in
// 4.0.0-beta.24.
func Find(m *Match) (*Matches, error) {
	raw, err := rawMatch(m, true)
	if err != nil {
		return nil, err
	}
	if err := load(); err != nil {
		return nil, err
	}
	handles := make([]syscall.Handle, 16)
	var count, unopened uint32
	var rc uintptr
	for attempt := 0; ; attempt++ {
		rc, _, _ = procOpenMatching.Call(uintptr(unsafe.Pointer(raw)), uintptr(unsafe.Pointer(&handles[0])),
			uintptr(len(handles)), uintptr(unsafe.Pointer(&count)), uintptr(unsafe.Pointer(&unopened)))
		if int32(rc) != statusBufferTooSmall || attempt == 4 {
			break
		}
		handles = make([]syscall.Handle, count+16) // the list may grow meanwhile
	}
	runtime.KeepAlive(raw)
	if int32(rc) != statusOK {
		return nil, &Error{Status: status(int32(rc))}
	}
	found := &Matches{Unopened: unopened}
	for _, h := range handles[:count] {
		pid, _, _ := procGetProcessID.Call(uintptr(h))
		found.Processes = append(found.Processes, MatchedProcess{PID: uint32(pid), Handle: h})
	}
	return found, nil
}

// KillMatching sends sig to the processes that match m, each through the handle the search holds, as KillHandle does
// (the library's wk_send_matching; a wait and a force have one deadline for them all): one entry each in the result.
// The error is an *Error, with nothing sent, for several matches without Match.All (SeveralMatches, as the command
// line's --all), for no match (NoSuchProcess, or Permission if some matched but couldn't be opened), and as Find's.
// Each process's own result is in KillTreeResult.Processes. Added in 4.0.0-beta.24.
func KillMatching(ctx context.Context, m *Match, sig Signal, opts *Options) (KillTreeResult, error) {
	o, w, ok := opts.raw(sig)
	if !ok {
		return KillTreeResult{}, &Error{Status: InvalidArgument}
	}
	raw, err := rawMatch(m, m != nil && m.All)
	if err != nil {
		return KillTreeResult{}, err
	}
	if err := load(); err != nil {
		return KillTreeResult{}, err
	}
	var entries *processResult
	t := &treeResult{structSize: uint32(unsafe.Sizeof(treeResult{})), entrySize: uint32(unsafe.Sizeof(processResult{}))}
	err = withCancel(ctx, func(cancel uintptr) uintptr {
		status, _, _ := procSendMatching.Call(uintptr(unsafe.Pointer(raw)), uintptr(sig), uintptr(unsafe.Pointer(o)),
			uintptr(unsafe.Pointer(w)), cancel, uintptr(unsafe.Pointer(&entries)), uintptr(unsafe.Pointer(t)))
		return status
	})
	runtime.KeepAlive(raw)
	if err != nil {
		return KillTreeResult{}, err
	}
	return treeFrom(entries, t, 0)
}

// LibraryVersion loads the library and returns its version, as written in its header: "4.0.0-beta.27".
func LibraryVersion() (string, error) {
	if err := load(); err != nil {
		return "", err
	}
	r, _, _ := procVersionString.Call()
	return cString(r), nil
}

// withCancel runs send, which returns the call's status, with a wk_cancel that is set when ctx is done. It
// returns ctx's error if that came before anything was sent. With a ctx done already, send runs all the same: the
// library checks the arguments before the cancel, and sends nothing.
func withCancel(ctx context.Context, send func(cancel uintptr) uintptr) error {
	if ctx == nil || ctx.Done() == nil {
		send(0)
		return nil
	}
	cancel, _, e := procCancelCreate.Call()
	if cancel == 0 {
		return fmt.Errorf("windows-kill: wk_cancel_create: %w", e)
	}
	if ctx.Err() != nil {
		procCancelSet.Call(cancel) // before send, not when AfterFunc's goroutine gets to it
	}
	set := make(chan struct{})
	stop := context.AfterFunc(ctx, func() {
		procCancelSet.Call(cancel)
		close(set)
	})
	status := send(cancel)
	if !stop() {
		<-set // being set right now: it is freed after
	}
	procCancelFree.Call(cancel)
	if int32(status) == statusCancelled {
		return ctx.Err()
	}
	return nil
}

var (
	loadOnce sync.Once
	loadErr  error

	procSendWait       *syscall.Proc
	procSendWaitHandle *syscall.Proc
	procSendTree       *syscall.Proc
	procSendTreeHandle *syscall.Proc
	procStopService    *syscall.Proc
	procFreeResults    *syscall.Proc
	procOpenMatching   *syscall.Proc
	procSendMatching   *syscall.Proc
	procProcessExists  *syscall.Proc
	procExplain        *syscall.Proc
	procCancelCreate   *syscall.Proc
	procCancelSet      *syscall.Proc
	procCancelFree     *syscall.Proc
	procVersionString  *syscall.Proc
	procStatusString   *syscall.Proc
	procReasonString   *syscall.Proc
	procSetTrace       *syscall.Proc
	procHelperTimeout  *syscall.Proc
	procCheckOptions   *syscall.Proc // added in 4.0.0-beta.24

	traceMu       sync.Mutex
	traceCallback uintptr // onTrace for the library, made once: Go never frees a callback
)

func load() error {
	loadOnce.Do(func() { loadErr = loadLibrary() })
	return loadErr
}

// loadLibrary loads the windows_kill.dll next to the program, or else the one built into the package,
// written to a cache folder with its helpers.
func loadLibrary() error {
	if exe, err := os.Executable(); err == nil {
		next := filepath.Join(filepath.Dir(exe), "windows_kill.dll")
		if _, err := os.Stat(next); err == nil {
			return open(next)
		}
	}
	dir, err := cacheDir()
	if err != nil {
		return err
	}
	return open(filepath.Join(dir, "windows_kill.dll"))
}

// cacheDir unpacks the embedded files to the cache folder, unless elevated: the cache is in the user's own profile,
// where their other programs could swap the DLL for one that would then run with this process's rights.
func cacheDir() (string, error) {
	if elevated() {
		return "", errors.New("windows-kill: this process runs elevated or with uiAccess, so it won't load " +
			"windows_kill.dll from the user's cache folder; put the DLL and its helpers next to the program")
	}
	return unpack()
}

// elevated tells whether this process runs elevated or with uiAccess (or that can't be told: then as if it did, the
// safe side).
func elevated() bool {
	token, err := syscall.OpenCurrentProcessToken()
	if err != nil {
		return true
	}
	defer token.Close()
	return countsAsElevated(func(class uint32) (uint32, error) { return tokenFlag(token, class) })
}

// tokenFlag reads a DWORD of the token's, such as TokenElevation.
func tokenFlag(token syscall.Token, class uint32) (uint32, error) {
	var value, size uint32
	err := syscall.GetTokenInformation(token, class, (*byte)(unsafe.Pointer(&value)), 4, &size)
	return value, err
}

func open(path string) error {
	dll, err := syscall.LoadDLL(path)
	if err != nil {
		return fmt.Errorf("windows-kill: load %s: %w", path, err)
	}
	procs := map[string]**syscall.Proc{
		"wk_send_wait":          &procSendWait,
		"wk_send_wait_handle":   &procSendWaitHandle,
		"wk_send_tree":          &procSendTree,
		"wk_send_tree_handle":   &procSendTreeHandle,
		"wk_stop_service":       &procStopService,
		"wk_free_results":       &procFreeResults,
		"wk_open_matching":      &procOpenMatching,
		"wk_send_matching":      &procSendMatching,
		"wk_process_exists":     &procProcessExists,
		"wk_explain":            &procExplain,
		"wk_check_options":      &procCheckOptions,
		"wk_cancel_create":      &procCancelCreate,
		"wk_cancel_set":         &procCancelSet,
		"wk_cancel_free":        &procCancelFree,
		"wk_version_string":     &procVersionString,
		"wk_status_string":      &procStatusString,
		"wk_reason_string":      &procReasonString,
		"wk_set_trace":          &procSetTrace,
		"wk_set_helper_timeout": &procHelperTimeout,
	}
	for name, proc := range procs {
		if *proc, err = dll.FindProc(name); err != nil {
			return fmt.Errorf("windows-kill: %s has no %s: it is not version %s", path, name, Version)
		}
	}
	r, _, _ := procVersionString.Call()
	if v := cString(r); v != Version {
		return fmt.Errorf("windows-kill: %s is version %s; this package needs %s", path, v, Version)
	}
	return nil
}

// unpack writes the embedded library and helpers to %LOCALAPPDATA%\windows-kill\go-<version>-<arch>-<hash>,
// each checked byte for byte and replaced if it differs. The hash keeps builds with other files apart, so a
// DLL in use by another program is never replaced.
func unpack() (string, error) {
	entries, err := embedded.ReadDir(embeddedDir)
	if err != nil {
		return "", err
	}
	files := map[string][]byte{}
	sum := sha256.New()
	for _, e := range entries {
		if e.Name() == ".keep" {
			continue
		}
		data, err := embedded.ReadFile(embeddedDir + "/" + e.Name())
		if err != nil {
			return "", err
		}
		files[e.Name()] = data
		sum.Write([]byte(e.Name()))
		sum.Write(data)
	}
	if files["windows_kill.dll"] == nil {
		return "", errors.New("windows-kill: this build carries no windows_kill.dll, and none is next to the program " +
			"(see the package's README)")
	}
	// Never the temp folder: other users may write there, and swap the DLL before it is loaded.
	base := os.Getenv("LOCALAPPDATA")
	if base == "" {
		return "", errors.New("windows-kill: LOCALAPPDATA is not set, so there is no private folder to write " +
			"windows_kill.dll to; put it next to the program instead")
	}
	if !isAbsoluteFolder(base) {
		return "", errors.New("windows-kill: LOCALAPPDATA is not an absolute path (or starts with \\\\?\\ or \\\\.\\), so " +
			"there is no private folder to write windows_kill.dll to; put it next to the program instead: " + base)
	}
	name := fmt.Sprintf("go-%s-%s-%s", Version, runtime.GOARCH, hex.EncodeToString(sum.Sum(nil))[:12])
	dir := filepath.Join(base, "windows-kill", name)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", fmt.Errorf("windows-kill: %w", err)
	}
	for name, data := range files {
		path := filepath.Join(dir, name)
		if old, err := os.ReadFile(path); err == nil && bytes.Equal(old, data) {
			continue
		}
		// Written beside it, then moved over it: a reader never sees half a file.
		partial := fmt.Sprintf("%s.%d.partial", path, os.Getpid())
		if err := os.WriteFile(partial, data, 0o755); err != nil {
			return "", fmt.Errorf("windows-kill: %w", err)
		}
		if err := os.Rename(partial, path); err != nil {
			os.Remove(partial)
			// Another process may have written it first and loaded it: Windows won't replace a DLL in use.
			if now, rerr := os.ReadFile(path); rerr != nil || !bytes.Equal(now, data) {
				return "", fmt.Errorf("windows-kill: %w", err)
			}
		}
	}
	return dir, nil
}

func cString(p uintptr) string {
	return goString(*(**byte)(unsafe.Pointer(&p))) // a C string the library owns, never freed
}

// SetTrace gives the debug trace's lines (Options.Trace) to fn instead of stderr, for a program that has no stderr to
// look at, such as a GUI program or a service; nil goes back to stderr. There is one for the whole process: it
// replaces the one before. The error is the library's, when it can't be loaded. Added in 4.0.0-beta.22.
//
// fn runs during the call that sends, on its goroutine (the library calls back on the thread that goroutine is
// making the call from), and on several at once when several goroutines send. A panic in it is recovered and
// dropped: that line is lost, and the send goes on. It must not call this package (a traced send in it would call it
// again), and should return quickly: the send waits for it, so the next process of a tree gets its signal later. A
// send already running may still call the one before for a moment after SetTrace returns.
func SetTrace(fn func(TraceEvent)) error {
	if err := load(); err != nil {
		return err
	}
	traceMu.Lock() // both together, or two calls at once could leave them apart
	defer traceMu.Unlock()
	if fn == nil {
		traceFn.Store(nil)
		procSetTrace.Call(0, 0)
		return nil
	}
	if traceCallback == 0 {
		traceCallback = syscall.NewCallbackCDecl(onTrace)
	}
	traceFn.Store(&fn)
	procSetTrace.Call(traceCallback, 0)
	return nil
}

// SetHelperTimeout sets how long a send waits for a helper program to start and send the event, instead of 10
// seconds: for a machine whose security software holds up new programs. Zero goes back to 10 seconds. At most an hour;
// a positive time is rounded up to whole milliseconds. A negative or longer d is an *Error with InvalidArgument, and
// nothing changes. A helper that takes longer is ended, and the send fails with System (Win32Error 1460); no other
// method is tried, as the signal may have gone out. There is one for the whole process, for the sends that start
// after it returns. The error is also the library's, when it can't be loaded. Added in 4.0.0-beta.24.
func SetHelperTimeout(d time.Duration) error {
	v, ok := ms(d, closeEndMsMax)
	if !ok {
		return &Error{Status: InvalidArgument}
	}
	if err := load(); err != nil {
		return err
	}
	if r, _, _ := procHelperTimeout.Call(uintptr(v)); int32(r) != 0 {
		return &Error{Status: status(int32(r))}
	}
	return nil
}

// onTrace is what the library calls: wk_trace_fn, __cdecl.
func onTrace(event, _ uintptr) uintptr {
	deliver(*(**traceEvent)(unsafe.Pointer(&event)))
	return 0
}

func statusText(s Status) string {
	if load() != nil {
		return fmt.Sprintf("status %d", s)
	}
	r, _, _ := procStatusString.Call(uintptr(s))
	return cString(r)
}

func reasonText(r Reason) string {
	if load() != nil {
		return fmt.Sprintf("reason %d", r)
	}
	p, _, _ := procReasonString.Call(uintptr(r))
	return cString(p)
}
