// Generate VALEDOOM's Windows resources on the build host, for either target CPU.
package main

import (
	"fmt"
	"image/png"
	"os"
	"regexp"
	"strconv"

	"github.com/tc-hib/winres"
	"github.com/tc-hib/winres/version"
)

const product = "VALEDOOM"

func resources(iconPath, release, arch string) (*winres.ResourceSet, error) {
	parts := regexp.MustCompile(`^([0-9]+)\.([0-9]+)\.([0-9]+)(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$`).FindStringSubmatch(release)
	if parts == nil {
		return nil, fmt.Errorf("invalid release version: %q", release)
	}
	var numbers [4]uint16
	for i, part := range parts[1:] {
		value, err := strconv.ParseUint(part, 10, 16)
		if err != nil {
			return nil, fmt.Errorf("invalid Windows version: %w", err)
		}
		numbers[i] = uint16(value)
	}

	f, err := os.Open(iconPath)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	img, err := png.Decode(f)
	if err != nil {
		return nil, fmt.Errorf("read %s: %w", iconPath, err)
	}
	icon, err := winres.NewIconFromResizedImage(img, nil)
	if err != nil {
		return nil, err
	}
	rs := &winres.ResourceSet{}
	if err := rs.SetIcon(winres.ID(1), icon); err != nil {
		return nil, err
	}
	vi := version.Info{FileVersion: numbers, ProductVersion: numbers, Type: version.App}
	for key, value := range map[string]string{
		version.ProductName:      product,
		version.FileDescription:  product,
		version.CompanyName:      "flameshikari",
		version.InternalName:     product,
		version.OriginalFilename: "valedoom-windows-" + arch + ".exe",
		version.FileVersion:      release,
		version.ProductVersion:   release,
		version.Comments:         "https://github.com/flameshikari/valedoom",
	} {
		if err := vi.Set(version.LangDefault, key, value); err != nil {
			return nil, err
		}
	}
	rs.SetVersionInfo(vi)
	rs.SetManifest(winres.AppManifest{
		Description:    product,
		Identity:       winres.AssemblyIdentity{Name: "flameshikari.valedoom", Version: numbers},
		Compatibility:  winres.Win10AndAbove,
		ExecutionLevel: winres.AsInvoker,
		LongPathAware:  true,
	})
	return rs, nil
}

func generate(iconPath, release, arch, output string) error {
	if arch != "amd64" && arch != "arm64" {
		return fmt.Errorf("unsupported architecture: %s", arch)
	}
	rs, err := resources(iconPath, release, arch)
	if err != nil {
		return err
	}
	file, err := os.Create(output)
	if err != nil {
		return err
	}
	if err := rs.WriteObject(file, winres.Arch(arch)); err != nil {
		file.Close()
		return err
	}
	return file.Close()
}

func main() {
	if len(os.Args) != 5 {
		fmt.Fprintln(os.Stderr, "usage: go run ./tools/winres ICON VERSION ARCH OUTPUT")
		os.Exit(2)
	}
	if err := generate(os.Args[1], os.Args[2], os.Args[3], os.Args[4]); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
