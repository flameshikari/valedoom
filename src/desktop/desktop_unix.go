//go:build !headless && (darwin || linux)

package main

import (
	"context"
	"log"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/crgimenes/glaze"
)

func desktopSupported() bool { return true }

// Only timestamped LCD captures bypass the native save dialog.
func screenshotPath(name string) string {
	if _, err := time.Parse("valedoom-2006-01-02T15-04-05.000Z.png", name); err != nil {
		return ""
	}
	home, err := os.UserHomeDir()
	if err != nil {
		return ""
	}
	dir := filepath.Join(home, "Downloads")
	if err := os.MkdirAll(dir, 0755); err != nil {
		return ""
	}
	target := filepath.Join(dir, name)
	if _, err := os.Lstat(target); !os.IsNotExist(err) {
		return ""
	}
	return target
}

func openWebview(ctx context.Context, address string) error {
	var window glaze.WebView
	var err error
	window, err = glaze.NewWithOptions(glaze.Options{
		HideUntilLoaded:   true,
		SandboxWebContent: true,
		OnDownload: func(name string) string {
			if target := screenshotPath(name); target != "" {
				return target
			}
			target, err := window.SaveFile(glaze.FileDialogOptions{Filename: filepath.Base(name)})
			if err != nil {
				log.Print(err)
				return ""
			}
			return target
		},
		OnMediaCapture: func(origin string, camera, microphone bool) bool {
			return microphone && !camera && origin == strings.TrimSuffix(address, "/")
		},
		OnNewWindow: func(raw string) {
			if err := openBrowserURL(raw); err != nil {
				log.Print(err)
			}
		},
	})
	if err != nil {
		return err
	}
	defer window.Destroy()
	window.SetTitle("VALEDOOM")
	window.SetSize(1100, 800, glaze.HintNone)
	if err := window.Bind("openDesktopLink", openBrowserURL); err != nil {
		return err
	}
	window.Init(desktopScript)
	window.Navigate(address)
	stop := context.AfterFunc(ctx, func() { window.Dispatch(window.Terminate) })
	defer stop()
	window.Run()
	return nil
}
