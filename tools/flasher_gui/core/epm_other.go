//go:build !windows

package core

import "fmt"

// FindEPMDevicePaths returns nil on non-Windows platforms where USB Host devices
// are discovered and injected by the platform host (e.g. Android UsbManager).
func FindEPMDevicePaths() []string {
	return nil
}

func defaultOpenEPMTransport() (EPMTransport, error) {
	return nil, fmt.Errorf("未检测到 ePass 设备管理器 (WebUSB/OTG) 设备，请通过 USB 连接并授予权限")
}
