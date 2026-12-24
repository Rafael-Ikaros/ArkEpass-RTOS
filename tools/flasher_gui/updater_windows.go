//go:build windows

package main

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

// reloadFirmwareVariants rescans local offline + cached firmware directories and optionally selects targetVariant.
func (a *AppState) reloadFirmwareVariants(preferVariant string) {
	base := exeDir()
	cacheDir := ""
	if a.updater != nil {
		cacheDir = a.updater.CacheRoot()
	}
	variants := LoadLocalFirmwareVariants(base, cacheDir)

	a.mu.Lock()
	a.variants = variants
	curActive := a.activeVariant
	wasCustom := a.customBundle
	a.mu.Unlock()

	if len(variants) == 0 {
		return
	}
	if preferVariant != "" && a.selectFirmwareVariant(preferVariant) {
		return
	}
	if !wasCustom && curActive != "" && a.selectFirmwareVariant(curActive) {
		return
	}
	if !wasCustom {
		if !a.selectFirmwareVariant("standard") {
			a.selectFirmwareVariant(variants[0].ID)
		}
	}
}

// activateCachedFirmware loads a specific (version, variant) from the local firmware cache.
func (a *AppState) activateCachedFirmware(version, variantID string) error {
	if a.updater == nil {
		return fmt.Errorf("更新服务未初始化")
	}
	dir := CachedFirmwareDir(a.updater.CacheRoot(), version, variantID)
	v := loadDiskVariant(variantID, variantDisplayLabel(variantID), variantDisplayDesc(variantID), []string{dir}, "cache")
	if v == nil {
		return fmt.Errorf("缓存目录中未找到有效固件 (%s / %s)", version, variantID)
	}
	if v.Version == "" {
		v.Version = version
	}

	a.mu.Lock()
	replaced := false
	for i := range a.variants {
		if a.variants[i].ID == v.ID {
			a.variants[i] = v
			replaced = true
			break
		}
	}
	if !replaced {
		a.variants = append(a.variants, v)
	}
	a.mu.Unlock()

	a.selectFirmwareVariant(v.ID)
	a.appendLog(fmt.Sprintf("[固件缓存] 已切换至缓存固件: %s (%s)", v.Label, version))
	return nil
}
