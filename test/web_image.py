"""Check an actual browser download with OpenGP5, then walk its packed map on Linux."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from build_web import gp5tool, web_assets

ROOT = Path(__file__).resolve().parents[1]


def synthetic_patch(program, root, frames):
    """Same integer PCM and loop point as test/rom-fixture.mjs."""
    loop = 0 if program == 128 else frames - 32
    header = struct.pack("<HHBBH", frames, loop, root, 0, 1024)
    return header + bytes((program + root + i * 8) & 255 for i in range(frames))


def main():
    image, wad = map(Path, sys.argv[1:3])
    sections = dict(gp5tool.inspect(image.read_bytes())[0])
    app = sections[0x62]
    start = web_assets.ASSET_BASE - web_assets.APP_START
    label, expected = web_assets.pack_assets(wad.read_bytes(), render_patch=synthetic_patch)
    assert app[start:] == expected, "Browser and native conversion differ"
    assert (
        app[: len((ROOT / "build/web-source/engine.dat").read_bytes())]
        == (ROOT / "build/web-source/engine.dat").read_bytes()
    )
    assert sections[0x63] == (ROOT / "build/web-source/dsp.dat").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        for directory in ("build", "nds32", "test"):
            (base / directory).mkdir()
        for source in (ROOT / "nds32").glob("*"):
            if not source.is_file():
                continue
            (base / "nds32" / source.name).write_bytes(source.read_bytes())
        (base / "build/level.inc").write_text(web_assets.c_headers()[0])
        (base / "test/route.c").write_bytes((ROOT / "test/route.c").read_bytes())
        (base / "assets").write_bytes(app)
        # The simulated controller reads the same absolute flash addresses as the NDS32.
        (base / "test/main.c").write_text("""
#define _GNU_SOURCE
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#define main route_main
#include "route.c"
#undef main
int main(int argc, char **argv) {
    int fd = open("assets", O_RDONLY);
    assert(fd >= 0);
    void *p = mmap((void *)BASE, lseek(fd,0,SEEK_END), PROT_READ,
                   MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0);
    assert(p == (void *)BASE);
    close(fd);
    return walk_map(atoi(argv[1]));
}
""")
        subprocess.run(
            [
                "cc",
                "-O1",
                "-fno-builtin",
                f"-DBASE={web_assets.APP_START}",
                f"-I{ROOT}/opengp5/platform/nds32",
                f"-I{ROOT}/opengp5/platform/dsp",
                "test/main.c",
                "-o",
                "route",
            ],
            cwd=base,
            check=True,
        )
        count = len(label) if "--walk-all" in sys.argv[3:] else 1
        for index in range(count):
            print("Walking", label[index], flush=True)
            subprocess.run(["./route", str(index)], cwd=base, check=True)
    print(label, "validated browser image:", image.stat().st_size, "bytes")


if __name__ == "__main__":
    main()
