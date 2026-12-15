"""Verify classic actor types, packed DMX audio and flash estimates on a local IWAD."""
from contextlib import redirect_stdout
import io
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import game_audio
import web_assets
import wad_assets


def check(path):
    wad = Path(path).read_bytes()
    directory = wad_assets.directory_entries(wad)
    data = dict(directory)
    found = set()
    markers = set(wad_assets.map_names(directory))
    required = {3004, 9, 65, 3001, 3002, 58, 3005, 3003, 69} | set(game_audio.VOICE_FAMILIES)
    for i, (name, _) in enumerate(directory):
        if name not in markers:
            continue
        kinds = {kind for _, _, _, kind, flags in struct.iter_unpack("<5H", directory[i+1][1])
                 if flags & 7 and not flags & 16}
        actors = kinds & required
        if name == b"MAP30" and 87 in kinds:
            actors.add(3001)
        if not (actors - found):
            continue
        with redirect_stdout(io.StringIO()):
            level = wad_assets.collect(wad, name, directory)
            packed = {spawn[4] for spawn in level["spawns"] if spawn[4] >= 0}
            assert actors == packed, (name, actors, packed)
            maps = [name.decode()]
            estimates = []
            web_assets.pack_assets(wad, selected_maps=maps, measure=lambda *args: estimates.append(args[1]))
            _, blob = web_assets.pack_assets(wad, selected_maps=maps)
        offset = web_assets.ASSET_BASE
        assert estimates == [len(blob) + offset - web_assets.APP_START]
        header = struct.unpack_from("<I", blob, 4)[0]-offset
        sounds = struct.unpack_from("<I", blob, header + web_assets.FIELDS.index("sounds")*4)[0]-offset
        voices = {s[4] for s in level["spawns"]}
        voices |= {game_audio.VOICE_FAMILIES.get(k, k) for k in voices}
        for slot, (lump, needed) in enumerate(game_audio.VOICES, 10):
            ptr, count = struct.unpack_from("<II", blob, sounds+8*slot)
            if (needed and not needed.intersection(voices)) or b"DS"+lump.encode() not in data:
                assert not ptr and not count
                continue
            pcm = game_audio.dmx(bytes(data[b"DS"+lump.encode()]))
            assert count == len(pcm) and count > 0
            assert blob.startswith(game_audio.pack_effect(pcm), ptr-offset)
        found.update(packed)
        print(name.decode(), sorted(actors))
        if found == required:
            break
    assert found
    return found


if __name__ == "__main__":
    print("Verified types", sorted(set.union(*(check(path) for path in sys.argv[1:]))))
