"""Build a standalone GP-5 image from a local classic Doom or Doom II IWAD."""

import argparse
import fcntl
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile

from wad_assets import compile_level

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"


def freedoom_source(phase):
    archive = BUILD / "wads/freedoom.zip"
    archive.parent.mkdir(parents=True, exist_ok=True)
    if not archive.exists():
        subprocess.run(
            [
                "curl",
                "-fLsS",
                "--retry",
                "3",
                "-o",
                str(archive),
                "https://github.com/freedoom/freedoom/releases/download/v0.13.0/freedoom-0.13.0.zip",
            ],
            check=True,
        )
    if (
        hashlib.sha256(archive.read_bytes()).hexdigest()
        != "3f9b264f3e3ce503b4fb7f6bdcb1f419d93c7b546f4df3e874dd878db9688f59"
    ):
        raise ValueError(f"Invalid Freedoom archive, remove {archive} and retry")
    with zipfile.ZipFile(archive) as z:
        return z.read(f"freedoom-0.13.0/freedoom{phase}.wad")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("build", "test", "prepare"))
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--wad", type=Path, help="Local base IWAD (or set DOOM_WAD)")
    source.add_argument(
        "--freedoom",
        nargs="?",
        const=1,
        type=int,
        choices=(1, 2),
        help="Use verified Freedoom (default phase: 1)",
    )
    parser.add_argument("--start-map", help="First map to pack, for example MAP08")
    args = parser.parse_args()
    path = args.wad or os.environ.get("DOOM_WAD")
    if not args.freedoom and not path:
        parser.error("Supply --wad PATH, set DOOM_WAD, or choose --freedoom")
    BUILD.mkdir(exist_ok=True)
    # The platform uses a shared object directory. Hold the lock through linking
    # so simultaneous builds cannot combine assets from two different IWADs.
    with (BUILD / ".build.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        raw = (
            freedoom_source(args.freedoom) if args.freedoom else Path(path).read_bytes()
        )
        print(
            "Using",
            f"Freedoom 0.13.0 Phase {args.freedoom}" if args.freedoom else path,
            flush=True,
        )
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            stage = Path(tmp)
            if args.operation == "build":
                from build_web import build_engine, gp5tool
                from web_assets import APP_START, ASSET_BASE, pack_assets
                platform = ROOT / os.environ.get("OPENGP5", "opengp5")
                names, payload = pack_assets(raw, args.start_map)
                _, sections = build_engine(ROOT, platform, stage)
                app = sections[0x62]
                sections[0x62] = app.ljust(ASSET_BASE - APP_START, b"\xff") + payload
                image = stage / "campaign.bin"
                image.write_bytes(gp5tool.make_image(sections))
                gp5tool.inspect(image.read_bytes())
                dest = BUILD / "GP-5_valedoom.bin"
                image.replace(dest)
                print(f"{len(names)} maps ({names[0]}–{names[-1]}), {dest.stat().st_size} bytes: {dest}")
                return
            with (
                (stage / "level.inc").open("w") as out,
                (stage / "audio.inc").open("w") as audio,
            ):
                try:
                    compile_level(raw, out, audio, args.start_map.upper().encode() if args.start_map else None)
                except (KeyError, StopIteration, IndexError, struct.error) as error:
                    raise ValueError(
                        f"Incomplete or unsupported classic IWAD ({error})"
                    ) from error
            sys.stdout.flush()
            for file in ("audio.inc", "level.inc"):
                (stage / file).replace(BUILD / file)
            if args.operation == "test":
                subprocess.run([ROOT / "src/build.sh", "check-native"], cwd=ROOT, check=True)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
