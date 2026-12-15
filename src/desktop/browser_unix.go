//go:build !windows

package main

import (
	"log"
	"os/exec"
	"runtime"
)

func openSystemBrowser(raw string) error {
	command := "xdg-open"
	if runtime.GOOS == "darwin" {
		command = "open"
	}
	process := exec.Command(command, raw)
	if err := process.Start(); err != nil {
		return err
	}
	go func() {
		if err := process.Wait(); err != nil {
			log.Printf("Browser launcher: %v", err)
		}
	}()
	return nil
}
func attachParentConsole() {}
