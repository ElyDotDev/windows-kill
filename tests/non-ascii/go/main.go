// Sends Ctrl+C to the PID given, by the helper alone, and waits up to 5 s for it to exit. Usage: probe-go <pid>
// Exits with 0 only if the helper delivered it and the process exited.
package main

import (
	"context"
	"fmt"
	"os"
	"strconv"
	"time"

	wk "github.com/ElyDotDev/windows-kill/bindings/go/v4"
)

func main() {
	pid, err := strconv.ParseUint(os.Args[1], 10, 32)
	if err != nil {
		panic(err)
	}
	r, err := wk.Kill(context.Background(), uint32(pid), wk.SigInt,
		&wk.Options{Methods: []wk.Method{wk.MethodHelper}, Wait: 5 * time.Second})
	fmt.Printf("method=%d exited=%v err=%v\n", r.Method, r.Exited, err)
	if err != nil || r.Method != wk.MethodHelper || !r.Exited {
		os.Exit(1)
	}
}
