package main

import (
	"context"
	_ "embed"
	"errors"
	"fmt"
	"log"
	"net"
	"net/http"
	"net/url"
	"os"
	"runtime"
	"strings"
	"time"
)

func defaultDesktop() bool {
	if !desktopSupported() {
		return false
	}
	return runtime.GOOS != "linux" || os.Getenv("DISPLAY") != "" || os.Getenv("WAYLAND_DISPLAY") != ""
}

func listenerURL(listener net.Listener) string {
	address := listener.Addr().(*net.TCPAddr)
	host := address.IP.String()
	if address.IP.IsUnspecified() {
		host = "127.0.0.1"
		if address.IP.To4() == nil {
			host = "::1"
		}
	}
	return "http://" + net.JoinHostPort(host, fmt.Sprint(address.Port)) + "/"
}

func validBrowserURL(raw string) error {
	parsed, err := url.Parse(raw)
	if err != nil || (parsed.Scheme != "http" && parsed.Scheme != "https") || parsed.Hostname() == "" || parsed.User != nil || strings.ContainsAny(raw, "\r\n\x00") {
		return fmt.Errorf("invalid browser URL: %q", raw)
	}
	return nil
}

func openBrowserURL(raw string) error {
	if err := validBrowserURL(raw); err != nil {
		return err
	}
	return openSystemBrowser(raw)
}

//go:embed public/desktop.js
var desktopScript string

type desktopLauncher func(context.Context, string) error

// The UI loop stays on the caller's OS thread; HTTP runs independently.
func runApplication(parent context.Context, server *http.Server, listener net.Listener, desktop bool, view desktopLauncher, browser func(string) error) error {
	ctx, cancel := context.WithCancel(parent)
	defer cancel()
	defer listener.Close()
	shutdown := func() {
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		if err := server.Shutdown(ctx); err != nil {
			_ = server.Close()
		}
	}
	defer shutdown()
	stop := context.AfterFunc(ctx, shutdown)
	defer stop()
	served := make(chan error, 1)
	go func() { served <- server.Serve(listener); cancel() }()
	if desktop {
		address := listenerURL(listener)
		if err := view(ctx, address); err == nil {
			if ctx.Err() != nil {
				err := <-served
				if errors.Is(err, http.ErrServerClosed) {
					return nil
				}
				return err
			}
			return nil
		} else if ctx.Err() == nil {
			log.Printf("WebView unavailable: %v; opening %s in the system browser", err, address)
			if err := browser(address); err != nil {
				log.Printf("Could not open browser: %v; open %s manually", err, address)
			}
		}
	}
	err := <-served
	if errors.Is(err, http.ErrServerClosed) {
		return nil
	}
	return err
}
