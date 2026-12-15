//go:build !headless

package main

import "runtime"

// AppKit requires the process's main OS thread, before main can migrate.
func init() { runtime.LockOSThread() }
