package main

import (
	"context"
	"errors"
	"fmt"
	"io/fs"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"sync/atomic"
	"testing"
	"testing/fstest"
	"time"
)

var nativeDesktopErr error
var nativeDesktopRan bool

// TestMain keeps AppKit's GUI probe on the process's main OS thread.
func TestMain(m *testing.M) {
	if os.Getenv("VALEDOOM_TEST_WEBVIEW") == "1" {
		nativeDesktopRan = true
		nativeDesktopErr = nativeDesktopScenario()
	}
	os.Exit(m.Run())
}

func nativeDesktopScenario() error {
	if !desktopSupported() {
		return errors.New("desktop support is disabled")
	}
	var ready atomic.Bool
	content, err := fs.Sub(assets, "public")
	if err != nil {
		return err
	}
	index, err := fs.ReadFile(content, "index.html")
	if err != nil {
		return err
	}
	assets := http.FileServer(http.FS(content))
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/ready" {
			ready.Store(true)
			cancel()
			return
		}
		if r.URL.Path != "/" {
			assets.ServeHTTP(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, string(index), `<script>
            addEventListener("load", async () => {
                while (!document.documentElement.classList.contains("ready"))
                    await new Promise(resolve => setTimeout(resolve, 50));
                if (document.querySelector("#screen")?.getContext("2d") &&
                    document.querySelector("#help a[href='/desktop-notices.txt']")) fetch("/ready");
            });
        </script>`)
	}))
	defer server.Close()
	if err := openWebview(ctx, server.URL); err != nil {
		return err
	}
	if !ready.Load() {
		return errors.New("WebView did not execute JavaScript or Canvas before closing")
	}
	return nil
}

func TestNativeDesktop(t *testing.T) {
	if !nativeDesktopRan {
		t.Skip("set VALEDOOM_TEST_WEBVIEW=1 to exercise the native WebView")
	}
	if nativeDesktopErr != nil {
		t.Fatal(nativeDesktopErr)
	}
}

func TestBrowserURL(t *testing.T) {
	for _, raw := range []string{"https://github.com/flameshikari/valedoom", "http://127.0.0.1:8000/engine.json", "http://[::1]:8080/"} {
		if err := validBrowserURL(raw); err != nil {
			t.Fatal(err)
		}
	}
	for _, raw := range []string{"file:///etc/passwd", "javascript:alert(1)", "--help", "https://", "https://user:password@example.com", "https://example.com\n--argument"} {
		if validBrowserURL(raw) == nil {
			t.Fatalf("accepted %q", raw)
		}
	}
}

func TestDesktopServerLifecycle(t *testing.T) {
	for _, fallback := range []bool{false, true} {
		t.Run(fmt.Sprint(fallback), func(t *testing.T) {
			listener, err := net.Listen("tcp", "127.0.0.1:0")
			if err != nil {
				t.Fatal(err)
			}
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			server := &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { fmt.Fprint(w, "ready") })}
			browserCalled := false
			checkHTTP := func(address string) {
				response, err := http.Get(address)
				if err != nil {
					t.Fatal(err)
				}
				response.Body.Close()
				if response.StatusCode != 200 {
					t.Fatal(response.Status)
				}
			}
			view := func(_ context.Context, address string) error {
				checkHTTP(address)
				if fallback {
					return errors.New("engine missing")
				}
				return nil
			}
			browser := func(address string) error { browserCalled = true; checkHTTP(address); cancel(); return nil }
			if err := runApplication(ctx, server, listener, true, view, browser); err != nil {
				t.Fatal(err)
			}
			if browserCalled != fallback {
				t.Fatal("incorrect browser fallback")
			}
			connection, err := net.DialTimeout("tcp", listener.Addr().String(), 100*time.Millisecond)
			if err == nil {
				connection.Close()
				t.Fatal("HTTP listener survived closing the desktop window")
			}
		})
	}
}

func TestHeadlessServerCancellation(t *testing.T) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	server := &http.Server{}
	never := func(string) error { t.Error("headless server attempted to open a browser"); return nil }
	if err := runApplication(ctx, server, listener, false, func(context.Context, string) error { t.Error("headless server attempted a WebView"); return nil }, never); err != nil {
		t.Fatal(err)
	}
}

func TestDesktopReportsServerFailure(t *testing.T) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	listener.Close()
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	view := func(ctx context.Context, _ string) error { <-ctx.Done(); return nil }
	if err := runApplication(ctx, &http.Server{}, listener, true, view, func(string) error { return nil }); err == nil {
		t.Fatal("desktop mode hid an HTTP listener failure")
	}
}
func TestLocalSite(t *testing.T) {
	site := fstest.MapFS{"index.html": {Data: []byte("VALEDOOM")}, "preview.wasm": {Data: []byte("wasm")}}
	handler := siteHandler(site)
	for _, tc := range []struct {
		method, path string
		code         int
	}{{"GET", "/", 200}, {"GET", "/desktop-notices.txt", 200}, {"HEAD", "/preview.wasm", 200}, {"GET", "/../firmware.json", 404}, {"POST", "/", 405}} {
		w := httptest.NewRecorder()
		handler.ServeHTTP(w, httptest.NewRequest(tc.method, tc.path, nil))
		if w.Code != tc.code {
			t.Fatalf("%s %s: %d", tc.method, tc.path, w.Code)
		}
		if tc.path == "/preview.wasm" && w.Header().Get("Content-Type") != "application/wasm" {
			t.Fatal("missing WASM type")
		}
	}
}
