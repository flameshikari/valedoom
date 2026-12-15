"""Linux only. Run python3 test/campaign_routes.py /path/to/iwads [--thorough].

Check every map's checkpoint and normal/secret progression. Look for an exit
with bounded searches and replay each candidate through the game tick with
IDDQD and direct heading control. An unresolved search is not proof of a
blocked exit. Use --require-all to fail on those as well as on regressions.
"""

import argparse
from contextlib import redirect_stdout
import ctypes
import io
import os
from pathlib import Path
import tempfile
import traceback

import asset_codecs

assets = asset_codecs.assets
RUN, CROSS, KEYS, FULL, DIAGONAL, SHOOT = (1 << n for n in range(6))
# Ticks per step, search flags and first direction. Narrow walkways and
# fast drops need different step lengths. Try the cheaper grids first.
PROFILES = (
    (4, RUN | CROSS, 0), (6, RUN | CROSS | SHOOT, 0), (16, RUN, 0),
    (6, CROSS, 0), (3, RUN | CROSS | KEYS, 0), (8, RUN | CROSS, 0),
    (6, 0, 0), (8, CROSS | KEYS, 1), (4, RUN | CROSS | FULL, 0),
    (3, RUN | DIAGONAL | CROSS, 1), (6, FULL, 2), (2, RUN | CROSS, 3),
    (4, RUN | DIAGONAL | CROSS, 2), (6, RUN | CROSS, 0),
    (6, RUN | FULL | CROSS | DIAGONAL | SHOOT, 2),
    (10, RUN | CROSS | KEYS, 2), (5, RUN | CROSS | KEYS, 2),
)


def destinations(name, names):
    if name.startswith("E"):
        episode, mission = int(name[1]), int(name[3])
        entrance = (3, 5, 6, 2)[episode - 1]
        secret = f"E{episode}M9" if mission == entrance else None
        if mission == 9:
            normal = f"E{episode}M{entrance + 1}"
        elif mission == 8:
            normal = f"E{episode + 1}M1" if episode < 4 else None
        else:
            normal = f"E{episode}M{mission + 1}"
    else:
        n = int(name[3:])
        secret = {15: "MAP31", 31: "MAP32"}.get(n)
        normal = "MAP16" if n >= 31 else None if n == 30 else f"MAP{n + 1:02}"
    return tuple(names.index(label) if label else -1 for label in (normal, secret))


def run_jobs(tasks, worker, jobs):
    # Each child inherits a clean in-memory pedal. The C planner need not
    # reset hundreds of thousands of cells between maps or search profiles.
    running, passed = {}, set()
    todo = sorted(tasks, reverse=True)
    while running or todo:
        while todo and len(running) < jobs:
            index = todo.pop()
            child = os.fork()
            if not child:
                try:
                    passed_check = worker(index)
                except Exception:
                    traceback.print_exc()
                    os._exit(2)
                os._exit(0 if passed_check else 1)
            running[child] = index
        pid, status = os.wait()
        index = running.pop(pid)
        result = os.waitstatus_to_exitcode(status)
        if result not in (0, 1):
            raise RuntimeError(f"Native check failed on map index {index}, status {result}")
        if result == 0:
            passed.add(index)
    return passed


def check_campaign(reader, path, args):
    with redirect_stdout(io.StringIO()):
        names, payload = assets.pack_assets(path.read_bytes())
    assert len(names) == (36 if path.name == "DOOM.WAD" else 32)
    assert len(payload) <= assets.STORAGE_START - assets.ASSET_BASE
    ctypes.memmove(assets.ASSET_BASE, payload, len(payload))
    indices = set(range(len(names)))

    def check(index):
        reader.check_map(index, *destinations(names[index], names))
        return True

    if run_jobs(indices, check, args.jobs) != indices:
        raise RuntimeError(f"{path.name}: checkpoint or exit check failed")
    print(f"{path.name}: {len(names)} checkpoints and exit destinations verified", flush=True)
    # These exits require combat and timing, beyond the movement planner.
    arenas = {i for i in indices if names[i] in ("MAP07", "MAP30", "MAP32")}
    if run_jobs(arenas, reader.replay_arena, args.jobs) != arenas:
        raise RuntimeError(f"{path.name}: scripted arena replay failed")
    indices -= arenas
    profiles = PROFILES if args.thorough else PROFILES[:5]
    for pace, flags, order in profiles:
        if not indices:
            break

        def solve(index):
            return reader.solve_map(index, pace, flags, order, args.limit) > 0

        indices -= run_jobs(indices, solve, args.jobs)
    unresolved = [names[i] for i in sorted(indices)]
    print(f"{path.name}: {len(names) - len(indices)}/{len(names)} replays reached an exit", flush=True)
    if unresolved:
        print("Unresolved:", *unresolved, flush=True)
    return unresolved


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("--limit", type=int, default=600000)
    parser.add_argument("--thorough", action="store_true")
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()
    if args.jobs < 1 or args.limit < 100:
        parser.error("Use positive job count and at least 100 search positions")
    with tempfile.TemporaryDirectory() as tmp:
        asset_codecs.HARNESS += Path(__file__).with_suffix(".c").read_text()
        reader = asset_codecs.build_decoder(Path(tmp))
        reader.check_map.restype = None
        if not reader.reserve_flash(assets.STORAGE_START - assets.APP_START):
            raise RuntimeError("Cannot map flash on this host")
        unresolved = []
        for game in ("DOOM.WAD", "DOOM2.WAD"):
            unresolved.extend(check_campaign(reader, args.folder / game, args))
        if unresolved and args.require_all:
            raise SystemExit(1)


if __name__ == "__main__":
    main()
