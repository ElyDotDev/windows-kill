package windowskill

import "embed"

// The library and helpers for this architecture, put in bin/386 by the release workflow.
//
//go:embed all:bin/386
var embedded embed.FS

const embeddedDir = "bin/386"
