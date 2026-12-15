//go:build headless || (!windows && !darwin && !linux)

package main

import (
	"context"
	"errors"
)

func desktopSupported() bool { return false }
func openWebview(context.Context, string) error {
	return errors.New("this build has no desktop WebView")
}
