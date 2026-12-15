// VALEDOOM portable. The server serves only the immutable, embedded build.
// No upload endpoints, filesystem access or USB access from the Go process.
package main

import (
	"context"
	"embed"
	"errors"
	"flag"
	"fmt"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"
)

//go:embed public notices/NOTICE.txt
var assets embed.FS
var version = "dev"

func siteHandler(site fs.FS) http.Handler {
	files := http.FileServerFS(site)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method != "GET" && r.Method != "HEAD" {
			w.Header().Set("Allow", "GET, HEAD")
			http.Error(w, "Read-only site", http.StatusMethodNotAllowed)
			return
		}
		w.Header().Set("Cache-Control", "no-cache")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		switch r.URL.Path {
		case "/desktop-notices.txt":
			data, _ := assets.ReadFile("notices/NOTICE.txt")
			w.Header().Set("Content-Type", "text/plain; charset=utf-8")
			w.Write(data)
			return
		}
		files.ServeHTTP(w, r)
	})
}

func run() error {
	var host string
	var gui, headless, browser, printVersion bool
	flag.StringVar(&host, "host", "127.0.0.1", "interface to serve")
	flag.StringVar(&host, "H", "127.0.0.1", "alias for --host")
	flag.BoolVar(&gui, "gui", false, "open the desktop window")
	flag.BoolVar(&browser, "browser", false, "open the system browser")
	flag.BoolVar(&headless, "headless", false, "serve the site without a window")
	flag.BoolVar(&printVersion, "version", false, "print version and exit")
	flag.BoolVar(&printVersion, "v", false, "alias for --version")
	flag.Parse()
	if printVersion {
		fmt.Println("VALEDOOM", version)
		return nil
	}
	if flag.NArg() != 0 || gui && (headless || browser) || headless && browser {
		return errors.New("choose one of --gui, --browser or --headless")
	}
	desktop := !headless && (gui || browser || defaultDesktop())
	site, err := fs.Sub(assets, "public")
	if err != nil {
		return err
	}
	if _, err = fs.Stat(site, "index.html"); err != nil {
		return errors.New("site not embedded, run ./src/build.sh portable")
	}
	ln, err := net.Listen("tcp", net.JoinHostPort(host, "10666"))
	if err != nil {
		return err
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	fmt.Printf("VALEDOOM %s  %s\n", version, listenerURL(ln))
	server := &http.Server{Handler: siteHandler(site), ReadHeaderTimeout: 5 * time.Second, IdleTimeout: 60 * time.Second}
	if browser {
		if err := openBrowserURL(listenerURL(ln)); err != nil {
			log.Print(err)
		}
	}
	return runApplication(ctx, server, ln, desktop && !browser, openWebview, openBrowserURL)
}
func main() {
	attachParentConsole()
	if err := run(); err != nil {
		log.Fatal(err)
	}
}
