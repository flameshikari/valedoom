//go:build !windows

package main

import (
	"log"
	"os/exec"
)

func openSystemBrowser(raw string) error {
	process := exec.Command("xdg-open", raw)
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
