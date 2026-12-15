package main

import (
	"fmt"
	"unsafe"

	"golang.org/x/sys/windows"
)

func openSystemBrowser(raw string) error {
	operation, _ := windows.UTF16PtrFromString("open")
	target, err := windows.UTF16PtrFromString(raw)
	if err != nil {
		return err
	}
	result, _, callErr := windows.NewLazySystemDLL("shell32.dll").NewProc("ShellExecuteW").Call(0, uintptr(unsafe.Pointer(operation)), uintptr(unsafe.Pointer(target)), 0, 0, 1)
	if result <= 32 {
		return fmt.Errorf("could not open browser (%d): %v", result, callErr)
	}
	return nil
}
