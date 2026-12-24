// Go probe. Usage: probe-go default|notify
package main

import (
	"os"
	"os/signal"
	"syscall"
	"time"
)

func main() {
	path := os.Getenv("PROBE_LOG")
	log := func(text string) {
		f, err := os.OpenFile(path, os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o644)
		if err != nil {
			panic(err)
		}
		defer f.Close()
		f.WriteString(text + "\n")
	}
	if os.Args[1] == "notify" {
		c := make(chan os.Signal, 1)
		signal.Notify(c, os.Interrupt, syscall.SIGTERM)
		go func() {
			log("Notify " + (<-c).String())
			os.Exit(0)
		}()
	}
	if err := os.WriteFile(path+".ready", nil, 0o644); err != nil {
		panic(err)
	}
	time.Sleep(15 * time.Second)
	log("slept to the end")
}
