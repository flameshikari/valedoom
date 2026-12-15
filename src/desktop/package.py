"""Export the static site as a ZIP and the desktop apps as standalone executables."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile

ROOT = Path(__file__).resolve().parents[2]
DESKTOP = ROOT / "src/desktop"
SITE = ROOT / "build/web"
OUTPUT = ROOT / "build/portable"
ICON = ROOT / "src/web/public/assets/images/favicon.png"
TARGETS = [f"{system}/{arch}" for system in ("windows", "linux") for arch in ("amd64", "arm64")]


def checksum(path):
    with path.open("rb") as file:
        digest = hashlib.file_digest(file, "sha256").hexdigest()
    return f"{digest}  {path.name}\n"


def verify_site():
    assets = SITE / "assets"
    for file in assets.iterdir():
        digest = hashlib.sha256(file.read_bytes()).hexdigest()
        if file.stem != digest[:8]:
            raise ValueError(f"Incorrect asset digest: {file}")
    scripts = list(assets.glob("*.js"))
    if len(scripts) != 1 or list(assets.glob("*.css")):
        raise ValueError("Expected one workbench bundle")
    manifest, = (data for file in assets.glob("*.json")
                 if "engine.dat" in (data := json.loads(file.read_text())))
    for name in ("engine.dat", "dsp.dat"):
        if hashlib.sha256((assets / (manifest[name][:8] + ".dat")).read_bytes()).hexdigest() != manifest[name]:
            raise ValueError(f"{name} does not match the site manifest")
    for item in SITE.rglob("*"):
        if item.is_symlink() or item.suffix.lower() in {".wad", ".skin", ".rom", ".bin", ".sf2", ".sf3", ".wav"}:
            raise ValueError(f"Unexpected file in static site: {item}")


def package(targets):
    verify_site()
    version = json.loads((ROOT / "firmware.json").read_text())["version"]
    OUTPUT.mkdir(parents=True, exist_ok=True)
    subprocess.run(["go", "test", "./..."], cwd=DESKTOP, check=True)
    with tempfile.TemporaryDirectory(dir=OUTPUT) as tmp:
        stage = Path(tmp)
        src = stage / "desktop"
        src.mkdir()
        for pattern in ("*.go", "go.mod", "go.sum"):
            for file in DESKTOP.glob(pattern):
                shutil.copy(file, src)
        shutil.copytree(DESKTOP / "notices", src / "notices")
        shutil.copytree(SITE, src / "public")
        shutil.copy(DESKTOP / "public/desktop.js", src / "public")
        web = stage / "valedoom-web.zip"
        with ZipFile(web, "w", ZIP_DEFLATED) as out:
            for file in sorted(SITE.rglob("*")):
                if file.is_file():
                    out.write(file, file.relative_to(SITE))
        checksums = checksum(web)
        for target in targets:
            system, arch = target.split("/")
            binary = stage / f"valedoom-{system}-{arch}"
            flags = f"-s -w -X main.version={version}"
            if system == "windows":
                binary = binary.with_suffix(".exe")
                flags += " -H=windowsgui"
                subprocess.run(["go", "run", "./tools/winres", ICON, version, arch,
                                src / f"rsrc_windows_{arch}.syso"], cwd=DESKTOP, check=True)
            print(f"Building {binary.name} {version}", flush=True)
            subprocess.run(["go", "build", "-mod=readonly", "-trimpath", "-buildvcs=false",
                            "-ldflags", flags, "-o", binary, "."], cwd=src, check=True,
                           env=dict(os.environ, GOOS=system, GOARCH=arch, CGO_ENABLED="0"))
            checksums += checksum(binary)
        (stage / "SHA256SUMS").write_text(checksums)
        for file in stage.iterdir():
            if file.is_file():
                file.replace(OUTPUT / file.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("targets", nargs="*", metavar="OS/ARCH")
    args = parser.parse_args()
    if any(t not in TARGETS for t in args.targets):
        parser.error("Choose from " + ", ".join(TARGETS))
    package(list(dict.fromkeys(args.targets)) or TARGETS)
