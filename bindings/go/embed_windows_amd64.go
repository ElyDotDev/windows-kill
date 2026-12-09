package windowskill

import "embed"

// The library and helpers for this architecture, put in bin/amd64 by the release workflow.
//
//go:embed all:bin/amd64
var embedded embed.FS

const embeddedDir = "bin/amd64"
