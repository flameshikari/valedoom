"""Check both complete retail campaigns locally without copying WADs or ROMs.

Run python3 test/campaign_size.py /path/to/iwads
"""

from contextlib import redirect_stdout
import io
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import web_assets as assets
from sample_bank import DRUM, TABLE_SIZE


def check(path, expected):
    wad = path.read_bytes()
    limit = assets.STORAGE_START - assets.APP_START
    for mode in ("FM", "GeneralUser GS", "SC-55mkII"):
        programs = set()
        samples = 0

        def patch(program, root, frames):
            # The renderer always writes exactly one signed byte per PCM frame.
            nonlocal samples
            programs.add(program)
            samples += frames + 8
            return struct.pack("<HHBBH", frames, 0, root, 0, 0) + bytes(frames)

        with redirect_stdout(io.StringIO()):
            names, payload = assets.pack_assets(
                wad, render_patch=None if mode == "FM" else patch,
                generaluser=mode == "GeneralUser GS",
            )
        used = assets.ASSET_BASE - assets.APP_START + len(payload)
        bank = 0
        if programs:
            bank = TABLE_SIZE + samples + sum(512 if p == DRUM else 64 for p in programs)
        print(f"{path.name} {mode:14} {len(names):2} maps  APP {used:,}  bank {bank:,}  free {limit-used:,}", flush=True)
        if names != expected or used > limit:
            raise ValueError(f"{path.name} {mode} did not fit the complete campaign")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = Path(sys.argv[1])
    check(root / "DOOM.WAD", [f"E{e}M{m}" for e in range(1, 5) for m in range(1, 10)])
    check(root / "DOOM2.WAD", [f"MAP{m:02}" for m in range(1, 33)])
