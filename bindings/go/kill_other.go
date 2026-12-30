//go:build !windows

package windowskill

import (
	"context"
	"errors"
	"fmt"
	"os"
	"time"
)

var errNotWindows = errors.New("windows-kill: only on Windows")

// Kill sends sig to process pid; off Windows it returns an error.
func Kill(ctx context.Context, pid uint32, sig Signal, opts *Options) (KillResult, error) {
	return KillResult{}, errNotWindows
}

// Exists tells whether process pid exists; off Windows it returns an error.
func Exists(pid uint32) (bool, error) {
	return false, errNotWindows
}

// Explain tells what Kill would do; off Windows it returns an error.
func Explain(pid uint32, sig Signal, opts *Options) (Explanation, error) {
	return Explanation{}, errNotWindows
}

// KillTree sends sig to process pid and all its descendants; off Windows it returns an error.
func KillTree(ctx context.Context, pid uint32, sig Signal, opts *Options) (KillTreeResult, error) {
	return KillTreeResult{}, errNotWindows
}

func killTreeProcess(ctx context.Context, p *os.Process, sig Signal, opts *Options) (KillTreeResult, error) {
	return KillTreeResult{}, errNotWindows
}

// KillMatching sends sig to the processes that match m; off Windows it returns an error.
func KillMatching(ctx context.Context, m *Match, sig Signal, opts *Options) (KillTreeResult, error) {
	return KillTreeResult{}, errNotWindows
}

// StopService stops a Windows service; off Windows it returns an error.
func StopService(ctx context.Context, name string, opts *Options) (KillResult, error) {
	return KillResult{}, errNotWindows
}

// SetTrace gives the debug trace's lines to fn; off Windows it returns an error.
func SetTrace(fn func(TraceEvent)) error {
	return errNotWindows
}

// SetHelperTimeout sets how long a send waits for a helper program; off Windows it returns an error.
func SetHelperTimeout(d time.Duration) error {
	return errNotWindows
}

// LibraryVersion returns the library's version; off Windows it returns an error.
func LibraryVersion() (string, error) {
	return "", errNotWindows
}

func statusText(s Status) string { return fmt.Sprintf("status %d", s) }

func reasonText(r Reason) string { return fmt.Sprintf("reason %d", r) }
