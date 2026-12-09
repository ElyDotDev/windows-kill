package windowskill

import "embed"

// The library and helpers for this architecture, put in bin/arm64 by the release workflow.
//
//go:embed all:bin/arm64
var embedded embed.FS

const embeddedDir = "bin/arm64"
