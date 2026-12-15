package main

import (
	"debug/pe"
	"path/filepath"
	"strings"
	"testing"

	"github.com/tc-hib/winres"
	"github.com/tc-hib/winres/version"
)

func TestWindowsResources(t *testing.T) {
	icon := filepath.Join("..", "..", "..", "web", "public", "assets", "images", "favicon.png")
	rs, err := resources(icon, "1.3.0-beta.1", "amd64")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := rs.GetIcon(winres.ID(1)); err != nil {
		t.Fatal(err)
	}
	vi, err := version.FromBytes(rs.Get(winres.RT_VERSION, winres.ID(1), version.LangDefault))
	if err != nil {
		t.Fatal(err)
	}
	table := *vi.Table()[version.LangDefault]
	if vi.FileVersion != [4]uint16{1, 3, 0, 0} || vi.ProductVersion != vi.FileVersion ||
		table[version.ProductName] != "VALEDOOM" || table[version.FileVersion] != "1.3.0-beta.1" ||
		table[version.OriginalFilename] != "valedoom-windows-amd64.exe" {
		t.Fatalf("unexpected version resource: %+v", vi)
	}
	manifest := rs.Get(winres.RT_MANIFEST, winres.ID(1), winres.LCIDDefault)
	if !strings.Contains(string(manifest), `level="asInvoker"`) {
		t.Fatal("expected a manifest without privilege elevation")
	}
	for arch, want := range map[string]uint16{"amd64": pe.IMAGE_FILE_MACHINE_AMD64, "arm64": pe.IMAGE_FILE_MACHINE_ARM64} {
		out := filepath.Join(t.TempDir(), "resource.syso")
		if err := generate(icon, "1.3.0", arch, out); err != nil {
			t.Fatal(err)
		}
		file, err := pe.Open(out)
		if err != nil {
			t.Fatal(err)
		}
		if file.Machine != want || file.Section(".rsrc") == nil {
			t.Errorf("missing or incorrect resource section for %s", arch)
		}
		file.Close()
	}
}
