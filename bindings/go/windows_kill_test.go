package windowskill

import (
	"testing"
	"time"
)

func TestOptionsReachTheLibraryAsItsStructs(t *testing.T) {
	o, w, ok := (*Options)(nil).raw(SigInt)
	if !ok || o.methods != methodDefault || o.flags != 0 || w.waitMs != noWait || w.forceAfterMs != noWait {
		t.Fatalf("nil options: %+v %+v %v", o, w, ok)
	}
	o, w, ok = (&Options{Wait: 2 * time.Second, ForceAfter: time.Second, Methods: []Method{MethodHelper},
		Trace: true, DescendantsOnly: true}).raw(SigKill)
	if !ok || o.methods != uint32(MethodHelper) || o.flags != flagDebugTrace|flagAllowTerminate ||
		w.waitMs != 2000 || w.forceAfterMs != 1000 || w.treeFlags != treeDescendantsOnly {
		t.Fatalf("options: %+v %+v %v", o, w, ok)
	}
	if o, _, _ := (&Options{CloseEndsProcess: time.Microsecond}).raw(SigClose); o.closeEndMs != 1 {
		t.Fatalf("a close within less than 1 ms is 1 ms, not 0 (off): %d", o.closeEndMs)
	}
	for _, bad := range []Options{{Wait: -time.Second}, {ForceAfter: 50 * 24 * time.Hour}, {CloseEndsProcess: 61 * time.Minute}} {
		if _, _, ok := bad.raw(SigInt); ok {
			t.Errorf("%+v was accepted", bad)
		}
	}
}

func TestATreeIsOKOnlyIfEveryProcessGotIt(t *testing.T) {
	exited := Outcome{Waited: true, Exited: true}
	gone := &Error{Status: NoSuchProcess}
	if tree := (Tree{Processes: []TreeProcess{{Outcome: exited}, {Err: gone}}}); !tree.OK() {
		t.Error("a process that exited before its turn")
	}
	if tree := (Tree{Processes: []TreeProcess{{Outcome: Outcome{Waited: true}}}}); tree.OK() {
		t.Error("still running after the wait")
	}
	if tree := (Tree{Unopened: 1}); tree.OK() {
		t.Error("an unopened descendant")
	}
}
