package main

import "arkepass-flasher/core"

// Build-time metadata injected via:
//   -ldflags "-X main.AppVersion=v1.2.1 -X main.AppCommit=abcdef1 -X main.AppBuildDate=2026-12-25"
var (
	AppVersion   = ""
	AppCommit    = ""
	AppBuildDate = ""
)

func main() {
	core.SetBuildInfo(AppVersion, AppCommit, AppBuildDate)
	core.RunDesktop()
}
