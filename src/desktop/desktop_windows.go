//go:build !headless

package main

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"runtime"

	webview2 "github.com/jchv/go-webview2"
	"github.com/jchv/go-webview2/webviewloader"
)

func desktopSupported() bool { return true }
func openWebview(ctx context.Context, address string) error {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if version, err := webviewloader.GetInstalledVersion(); err != nil || version == "" {
		return errors.New("Microsoft Edge WebView2 Runtime is not installed")
	}
	cache, err := os.UserCacheDir()
	if err != nil {
		return err
	}
	window := webview2.NewWithOptions(webview2.WebViewOptions{
		AutoFocus:     true,
		DataPath:      filepath.Join(cache, "VALEDOOM", "WebView2"),
		WindowOptions: webview2.WindowOptions{Title: "VALEDOOM", Width: 1100, Height: 800, IconId: 1, Center: true},
	})
	if window == nil {
		return errors.New("could not create WebView2 window")
	}
	defer window.Destroy()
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
