//go:build !windows

package main

import (
	"bufio"
	"net"
	"os"
	"path/filepath"
)

func exeDir() string {
	exe, err := os.Executable()
	if err != nil {
		return "."
	}
	return filepath.Dir(exe)
}

func tryServeBambu6000Bridge(devConn net.Conn, br *bufio.Reader, target string, stopCh chan struct{}, onLog func(string)) bool {
	return false
}
