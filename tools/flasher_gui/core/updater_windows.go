//go:build windows

package core

import (
	"fmt"
	"os"
	"os/exec"
	"syscall"
	"time"
)

// relaunchAfterSelfUpdate starts the newly replaced executable and exits the current instance.
func (a *AppState) relaunchAfterSelfUpdate(exePath, newVer string) {
	go func() {
		// Give the WebUI ~800ms to render the "restarting" status before closing.
		time.Sleep(800 * time.Millisecond)
		cmd := exec.Command(exePath, os.Args[1:]...)
		cmd.SysProcAttr = &syscall.SysProcAttr{
			CreationFlags: 0x00000008, // DETACHED_PROCESS
		}
		if err := cmd.Start(); err != nil {
			a.appendLog(fmt.Sprintf("[软件更新] 自动拉起新版本失败: %v，请手动重新打开 %s", err, exePath))
			return
		}
		if a.onQuit != nil {
			a.onQuit()
		}
		time.Sleep(500 * time.Millisecond)
		os.Exit(0)
	}()
}
