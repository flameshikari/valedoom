"""Classic IWAD conversion shared by the CLI and the browser worker."""

import json
from pathlib import Path
import math
import re
import struct
import zlib

import game_audio

SIZE = 32


# The static site and native packer use the same English display names.
_catalog = Path(__file__).with_name("titles.json")
if not _catalog.exists():
    _catalog = Path(__file__).resolve().parents[1] / "src/web/builder/titles.json"
_titles = json.loads(_catalog.read_text())


def map_title(marker):
    name = _titles["maps"].get(marker)
    return f"{marker}: {name}" if name else marker


def song_title(key):
    name = "".join(chr(c) if 32 <= c <= 126 else "?" for c in key)
    entry = _titles["songs"].get(name)
    return f"{entry[0]}: {entry[1]}" if entry else name


def name(s):
    return s.rstrip(b"\0").upper()


def directory_entries(wad):
    magic, count, directory = struct.unpack_from("<4sII", wad)
    if magic != b"IWAD":
        raise ValueError("Expected a base IWAD (DOOM.WAD or DOOM2.WAD)")
    if count > 100_000 or directory + count * 16 > len(wad):
        raise ValueError("Incomplete WAD directory")
    if any(
        size and pos + size > len(wad)
        for pos, size, _ in struct.iter_unpack(
            "<II8s", wad[directory : directory + count * 16]
        )
    ):
        raise ValueError("Invalid WAD lump bounds")
    return [
        (name(n), memoryview(wad)[p : p + s])
        for p, s, n in struct.iter_unpack(
            "<II8s", wad[directory : directory + count * 16]
        )
    ]


def map_names(lumps):
    return sorted({n for n, _ in lumps if re.fullmatch(rb"E[1-9]M[1-9]|MAP[0-9]{2}", n)})


DOOM2_MUSIC = """RUNNIN STALKS COUNTD BETWEE DOOM THE_DA SHAWN DDTBLU IN_CIT DEAD
STLKS2 THEDA2 DOOM2 DDTBL2 RUNNI2 DEAD2 STLKS3 ROMERO SHAWN2 MESSAG COUNT2
DDTBL3 AMPIE THEDA3 ADRIAN MESSG2 ROMER2 TENSE SHAWN3 OPENIN EVIL ULTIMA""".split()


# Offsets in the shared menu/HUD atlas, relative to ART. The first 15 tiles
# cover the 160x80 LCD. Only the animation, faces and frame table use byte spans.
ART_ANIM, ART_FACES, ART_PANEL, ART_DIGITS, ART_FRAMES = 15, 16, 21, 26, 29
# The episode map occupies the middle 56 rows on the results screen. Map
# coordinates projected to the LCD from Doom's intermission landmarks
# (https://github.com/chocolate-doom/chocolate-doom/blob/master/src/doom/wi_stuff.c#L162).
LANDMARKS = {
    b"WIMAP0": [(92,64), (74,57), (34,50), (104,43), (58,38), (83,26), (35,27), (67,17), (35,16)],
    b"WIMAP1": [(127,16), (48,25), (94,30), (64,34), (107,39), (66,53), (104,55), (74,56), (117,62)],
    b"WIMAP2": [(78,65), (24,61), (87,40), (132,33), (65,24), (139,16), (99,24), (70,16), (140,54)],
}
SPLAT_W, SPLAT_H = 11, 7
LIGHTS = 18 + SPLAT_W * SPLAT_H
ART_LAYOUT = (f"enum {{ ART_ANIM={ART_ANIM}, ART_FACES={ART_FACES}, ART_PANEL={ART_PANEL}, "
              f"ART_DIGITS={ART_DIGITS}, ART_FRAMES={ART_FRAMES}, SPLAT_W={SPLAT_W}, "
              f"SPLAT_H={SPLAT_H}, LIGHTS={LIGHTS} }};")


def menu_animation(data, patch, background, backdrop):
    """Only store pixels that change, with three palette entries per pixel."""
    lights = {}
    if backdrop in LANDMARKS:
        # WIA patches have zero offsets. These anchors are in 320x200 map
        # coordinates, before the same 160-row crop used by the menu.
        anchors = {
            b"WIMAP0": ((224,104), (184,160), (112,136), (72,112), (88,96),
                        (64,48), (192,40), (136,16), (80,16), (64,24)),
            b"WIMAP1": ((192,144),),
            b"WIMAP2": ((104,168), (40,136), (160,96), (104,80), (120,32), (40,0)),
        }[backdrop]
        palette = data[b"PLAYPAL"]
        for group, (left, top) in enumerate(anchors):
            group = 7 if backdrop == b"WIMAP1" else group
            names = [f"WIA{chr(backdrop[-1])}{group:02}{(frame + group) % 3:02}".encode() for frame in range(3)]
            if not all(name in data for name in names):
                continue
            frames = [patch(name) for name in names]
            width, height, _ = frames[0]
            if width > 24 or height > 16 or any(f[:2] != (width, height) for f in frames):
                continue
            for i, colors in enumerate(zip(*(f[2] for f in frames))):
                if len(set(colors)) == 1:
                    continue
                x, y = (left + i % width) // 2, (top + i // width - 14) // 2
                if not (0 <= x < 160 and 0 <= y < 80):
                    continue
                colors = tuple(background[y*160+x] if c == 255 else c for c in colors)
                # Preserve tiny beacons that nearest-neighbour scaling would miss.
                brightness = [sum(palette[c*3:c*3+3]) for c in colors]
                contrast = max(brightness) - min(brightness)
                if (x, y) not in lights or contrast > lights[x, y][0]:
                    lights[x, y] = (contrast, colors)
    elif b"INTERPIC" in data:
        # Doom II has a static backdrop. Let a few red embers rise in its margins.
        for x, y in ((5,29), (15,58), (54,77), (94,62), (118,43), (136,72), (151,34)):
            for frame in range(3):
                pos = x + (frame & 1), y - frame
                colors = [255] * 3
                colors[(frame + x) % 3] = (185, 178, 189)[frame]
                lights[pos] = (0, colors)
    result = bytearray()
    for (x, y), (_, colors) in sorted(lights.items()):
        if LIGHTS + len(result) + 5 >= SIZE * SIZE:
            break
        result.extend((x, y, *colors))
    result.append(255)
    return result


def geometry_id(level):
    """Fingerprint the map data used by the game, independent of WAD offsets."""
    checksum = 0
    for name in (b"THINGS", b"LINEDEFS", b"SIDEDEFS", b"VERTEXES", b"SECTORS"):
        checksum = zlib.crc32(level[name], checksum)
    return checksum


def collect(wad, marker=None, lumps=None, sampled=False):
    if lumps is None:
        lumps = directory_entries(wad)
    data = dict(lumps)
    marker = marker or (b"MAP01" if b"MAP01" in data else b"E1M1")
    label = marker.decode("ascii")
    music = b"D_" + marker
    if marker.startswith(b"MAP"):
        n = int(marker[3:]) - 1
        music = b"D_" + DOOM2_MUSIC[n].encode() if 0 <= n < len(DOOM2_MUSIC) else b"D_RUNNIN"
    if marker.startswith(b"E4") and music not in data:
        music = b"D_" + "E3M4 E3M2 E3M3 E1M5 E2M7 E2M4 E2M6 E2M5 E1M9".split()[int(marker[-1:])-1].encode()
    if music not in data:
        music = b"D_RUNNIN" if b"D_RUNNIN" in data else b"D_E1M1"
    first = next(i for i, (n, _) in enumerate(lumps) if n == marker)
    level = dict(lumps[first + 1 : first + 11])
    # The standalone jukebox imports the asset helpers without campaign data.
    from demo_routes import route_data
    demo = route_data(label, geometry_id(level))
    if not isinstance(demo, bytes) or len(demo) > 32767:
        raise ValueError(f"{label} needs a demo route of at most 32767 bytes")

    def records(key, fmt):
        return list(struct.iter_unpack("<" + fmt, level[key]))

    def patch(key):
        blob = data[key]
        w, h = struct.unpack_from("<HH", blob)
        if not (0 < w <= 2048 and 0 < h <= 2048):
            raise ValueError("Invalid patch dimensions")
        pixels = bytearray([255]) * (w * h)
        for x in range(w):
            (pos,) = struct.unpack_from("<I", blob, 8 + 4 * x)
            last = -1
            while blob[pos] != 255:
                y, size = blob[pos : pos + 2]
                if y <= last:
                    y += last
                last = y
                for dy, color in enumerate(blob[pos + 3 : pos + 3 + size]):
                    if y + dy < h:
                        pixels[(y + dy) * w + x] = color
                pos += size + 4
        return w, h, pixels

    atlas, ids = [], {}

    def tile(key, w, h, pix):
        ids[key] = len(atlas)
        atlas.append(
            [
                pix[(y * h // SIZE) * w + x * w // SIZE]
                for y in range(SIZE)
                for x in range(SIZE)
            ]
        )
        return ids[key]

    tile(b"-", 1, 1, [96])
    pnames = [name(r[0]) for r in struct.iter_unpack("8s", data[b"PNAMES"][4:])]
    definitions = {}
    for table in (b"TEXTURE1", b"TEXTURE2"):
        blob = data.get(table, b"")
        if blob:
            for (off,) in struct.iter_unpack(
                "<I", blob[4 : 4 + 4 * struct.unpack_from("<I", blob)[0]]
            ):
                key, _, w, h, _, n = struct.unpack_from("<8sIHHIH", blob, off)
                definitions[name(key)] = (
                    w,
                    h,
                    list(
                        struct.iter_unpack("<hhHhh", blob[off + 22 : off + 22 + n * 10])
                    ),
                )

    wall_sizes = [(64, 64)]  # Fallback wall tile at index zero.

    # Store only sequences actually referenced by this level. Width and
    # height need at most twelve bits, leaving two nibbles for count/phase.
    animations = {}
    for stem, count in ((b"BLODGR", 4), (b"SLADRIP", 3), (b"BLODRIP", 4),
                        (b"FIREBLU", 2), (b"ROCKRED", 3), (b"BFALL", 4),
                        (b"SFALL", 4), (b"WFALL", 4), (b"DBRAIN", 4)):
        sequence = tuple(stem + str(n+1).encode() for n in range(count))
        if all(frame in definitions for frame in sequence):
            animations.update(dict.fromkeys(sequence, sequence))

    def texture(key):
        key = name(key)
        if key not in ids and key in animations:
            sequence = animations[key]
            for phase, frame in enumerate(sequence):
                index = static_texture(frame)
                w, h = wall_sizes[index]
                wall_sizes[index] = (w | (len(sequence) << 12), h | (phase << 12))
        return static_texture(key)

    def static_texture(key, overlay=False):
        key = name(key)
        if not overlay and key in ids:
            return ids[key]
        if key not in definitions:
            return 0
        w, h, parts = definitions[key]
        if not (0 < w <= 2048 and 0 < h <= 2048):
            raise ValueError("Invalid texture dimensions")
        pixels = bytearray([96]) * (w * h)
        for ox, oy, idx, _, _ in parts:
            pw, ph, art = patch(pnames[idx])
            for y in range(max(0, -oy), min(ph, h - oy)):
                for x in range(max(0, -ox), min(pw, w - ox)):
                    color = art[y * pw + x]
                    if color != 255:
                        pixels[(y + oy) * w + x + ox] = color
        index = tile(b"pressed/" + key if overlay else key, w, h, pixels)
        wall_sizes.extend([(64, 64)] * (index + 1 - len(wall_sizes)))
        wall_sizes[index] = (w, h)
        if not overlay and key.startswith((b"SW1", b"SW2")):
            other = (b"SW2" if key.startswith(b"SW1") else b"SW1") + key[3:]
            if other in definitions and definitions[other][:2] == (w, h):
                # The wall renderer substitutes changed pixels only. The transparent
                # margin of this second tile compresses to a few bytes.
                changed = static_texture(other, True)
                atlas[changed] = [255 if a == b else b for a, b in zip(atlas[index], atlas[changed])]
                wall_sizes[index] = (w | 0xF000, h)
        return index

    verts = records(b"VERTEXES", "hh")
    sides = records(b"SIDEDEFS", "hh8s8s8sH")
    sectors = records(b"SECTORS", "hh8s8shhh")
    edges = [[] for s in sectors]
    lines = records(b"LINEDEFS", "7H")
    stair_tags = {line[4] for line in lines if line[3] in (7, 8, 100, 127) and line[4]}
    stair_links = set()
    if stair_tags:
        # Keep the first forward link to the same floor material on each step.
        links = {}
        for *_, front, back in lines:
            if front == 65535 or back == 65535:
                continue
            src, dst = sides[front][-1], sides[back][-1]
            if src != dst and sectors[src][2] == sectors[dst][2]:
                links.setdefault(src, dst)
        for src, sector in enumerate(sectors):
            if sector[-1] not in stair_tags:
                continue
            while src in links and (src, links[src]) not in stair_links:
                stair_links.add((src, links[src]))
                src = links[src]
    switch_count = 0
    for a, b, flags, action, tag, right, left in lines:
        if action and switch_count < 127 and any(
            tex.startswith((b"SW1", b"SW2"))
            for idx in (right, left) if idx != 65535 for tex in sides[idx][2:5]
        ):
            switch_count += 1
            flags = (flags & 127) | (switch_count << 7)
        else:
            flags &= 127
        for side, other, v, end in ((right, left, a, b), (left, right, b, a)):
            if side == 65535:
                continue
            x_offset, y_offset, upper, lower, mid, sec = sides[side]
            dest = -1 if other == 65535 else sides[other][-1]
            # Lines inside one sector can still trigger doors, lifts or exits.
            # Store both directions so the point-in-sector parity is unchanged.
            if sec == dest and not action:
                continue
            x, y = verts[v]
            dx, dy = verts[end][0] - x, verts[end][1] - y
            edges[sec].append(
                (
                    x,
                    y,
                    dx,
                    dy,
                    round(math.hypot(dx, dy)),
                    dest,
                    0 if side == left and action in (39, 97) else action,
                    # Packed bit 1 preserves the direction of staircase links.
                    (flags & (0xFF80 | 1 | 8 | 16 | 64)) | (2 if side == right and (sec, dest) in stair_links else 0),
                    # The renderer uses the middle on solid walls, and the
                    # upper/lower spans on portals, including closed doors.
                    texture(mid) if dest < 0 else 0,
                    texture(upper) if dest >= 0 else 0,
                    texture(lower) if dest >= 0 else 0,
                    tag, x_offset, y_offset,
                )
            )
    boundaries = [e for group in edges for e in group]
    start = 0
    sector_rows = []
    for (floor, ceil, flat, sky, light, special, sector_tag), group in zip(sectors, edges):

        def flat_id(key):
            if name(key) == b"F_SKY1":
                if marker.startswith(b"E"):
                    sky_key = b"SKY" + marker[1:2]
                else:
                    n = int(marker[3:])
                    sky_key = b"SKY1" if n < 12 else b"SKY2" if n < 21 else b"SKY3"
                return texture(sky_key if sky_key in definitions else b"SKY1")
            symbol = b"flat/" + name(key)
            if symbol not in ids:
                tile(symbol, 64, 64, data[name(key)])
            return ids[symbol]

        for sequence in ((b"NUKAGE1", b"NUKAGE2", b"NUKAGE3"),
                         (b"FWATER1", b"FWATER2", b"FWATER3", b"FWATER4"),
                         (b"LAVA1", b"LAVA2", b"LAVA3", b"LAVA4"),
                         (b"BLOOD1", b"BLOOD2", b"BLOOD3")):
            if name(flat) in sequence and all(k in data for k in sequence):
                group_key = b"anim/" + sequence[0]
                if group_key not in ids:
                    ids[group_key] = len(atlas)
                    for k in sequence:
                        tile(b"frame/" + k, 64, 64, data[k])
                floor_id, frame_count = ids[group_key], len(sequence)
                break
        else:
            floor_id, frame_count = flat_id(flat), 1
        sector_rows.append(
            (
                start,
                len(group),
                floor,
                ceil,
                floor_id,
                flat_id(sky),
                int(name(sky) == b"F_SKY1"),
                # High byte stores the sector effect without growing the record.
                light, sector_tag, frame_count | ((special & 255) << 8),
            )
        )
        start += len(group)

    # Some decorative sectors consist of a single, unclosed edge. Testing
    # them as polygons can place an entire room in the wrong sector (MAP16).
    # Resolve positions against the IWAD's BSP while building, not on the GP-5.
    nodes = records(b"NODES", "12h2H")
    subsectors = records(b"SSECTORS", "2H")
    segments = records(b"SEGS", "6H")

    def sector_at(x, y, optional=False):
        if nodes:
            child = len(nodes) - 1
            for _ in range(len(nodes) + 1):
                if child & 0x8000:
                    _, first = subsectors[child & 0x7FFF]
                    _, _, _, line, side, _ = segments[first]
                    if side not in (0, 1):
                        raise ValueError("Invalid BSP segment side")
                    return sides[lines[line][5 + side]][-1]
                nx, ny, dx, dy, *_, right, left = nodes[child]
                if dx == 0:
                    back = dy > 0 if x <= nx else dy < 0
                elif dy == 0:
                    back = dx < 0 if y <= ny else dx > 0
                else:
                    back = dx * (y - ny) >= dy * (x - nx)
                child = left if back else right
            raise ValueError("Cyclic BSP tree")
        for i, group in enumerate(edges):
            crossings = sum(
                1
                for ex, ey, dx, dy, *_ in group
                if (ey > y) != (ey + dy > y) and x < ex + (y - ey) * dx / dy
            )
            if crossings % 2:
                return i
        if optional:
            return -1
        raise ValueError(f"Thing outside map at {x},{y}")

    actors = []
    actor_frames = {}
    # Poses are stand, walk, attack (2), death (3), walk (2), pain.
    # Repeated letters are references to one stored frame in the campaign.
    families = {3004: b"POSS", 9: b"SPOS", 3001: b"TROO", 3003: b"BOSS",
                69: b"BOS2", 65: b"CPOS", 3002: b"SARG", 58: b"SARG", 3005: b"HEAD",
                3006: b"SKUL", 7: b"SPID", 16: b"CYBR", 64: b"VILE", 66: b"SKEL",
                67: b"FATT", 68: b"BSPI", 71: b"PAIN", 72: b"KEEN", 84: b"SSWV", 88: b"BBRN"}
    poses = {
        b"TROO": b"ABEGIJKCDH", b"BOSS": b"ABEGIJKCDH", b"BOS2": b"ABEGIJKCDH",
        b"HEAD": b"AABDEFGCDE", b"SKUL": b"ABCDFHKABC", b"SPID": b"ABHHJMSABH",
        b"CYBR": b"ABEFHKPABE", b"VILE": b"ABGKRTZABK", b"SKEL": b"ABJJMOQABJ",
        b"FATT": b"ABHHKNTABH", b"BSPI": b"ABHHJMPABH", b"PAIN": b"ABEEHKMABE",
        b"KEEN": b"AAAABFLAAB", b"SSWV": b"ABFFJLNABF", b"BBRN": b"AAAABBBAAB",
    }
    # Resolve each frame in constant time, including combined rotation lumps.
    sprite_keys = {key[:6]: key for key in reversed(data) if len(key) >= 6}
    angled = {prefix for prefix in families.values()
              if prefix + b"A5" in sprite_keys and
              (prefix + b"A3" in sprite_keys or prefix + b"A7" in sprite_keys)}
    wave = 0
    things = records(b"THINGS", "hhhHH")
    mixed_wave = marker == b"MAP30" and any(t[3] == 66 and t[4] & 7 and not t[4] & 16 for t in things)
    x, y, angle, *_ = next(t for t in things if t[3] == 1)
    spawn = (x, y, angle, sector_at(x, y))
    for x, y, angle, kind, flags in things:
        if kind == 14:
            sec = sector_at(x, y, optional=True)
            if sec >= 0:
                actors.append((x, y, sec, angle, -14))
            continue
        if not flags & 7 or flags & 16:
            continue
        # The sector index uses 12 bits. Keep the three difficulty flags
        # above it, with zero denoting a spawn shared by all skills.
        mask = (flags & 7) << 12 if flags & 7 != 7 else 0
        if kind == 2035:
            group = b"barrel"
            if group not in ids:
                ids[group] = len(atlas)
                for key in (b"BAR1A0", b"BAR1B0", b"BEXPA0", b"BEXPB0", b"BEXPC0", b"BEXPD0", b"BEXPE0"):
                    sprite = key if key in data else b"BAR1A0"
                    tile(key, *patch(sprite))
            sec = sector_at(x, y, optional=True)
            if sec >= 0:
                actors.append((x, y, sec | mask, ids[group], -2035))
            continue
        decor = {2028: (b"COLU", b"A"), 34: (b"CAND", b"A"),
                 35: (b"CBRA", b"A"), 44: (b"TBLU", b"ABCD"), 45: (b"TGRN", b"ABCD"),
                 46: (b"TRED", b"ABCD")}.get(kind)
        if decor:
            family, frames = decor
            group = b"decor/" + family
            if group not in ids and all(family + bytes([f]) + b"0" in data for f in frames):
                ids[group] = len(atlas)
                for f in frames:
                    key = family + bytes([f]) + b"0"
                    tile(key, *patch(key))
            sec = sector_at(x, y, optional=True)
            if sec >= 0 and group in ids:
                actors.append((x, y, sec | mask, ids[group], -30000-len(frames)))
            continue
        item = {2003: b"LAUNA0", 2004: b"PLASA0", 2005: b"CSAWA0", 2006: b"BFUGA0",
                82: b"SGN2A0", 2010: b"ROCKA0", 2046: b"BROKA0", 2047: b"CELLA0", 17: b"CELPA0",
                2002: b"MGUNA0", 2007: b"CLIPA0", 2048: b"AMMOA0", 2011: b"STIMA0", 2012: b"MEDIA0", 2001: b"SHOTA0", 2008: b"SHELA0", 2049: b"SBOXA0",
                8: b"BPAKA0", 2023: b"PSTRA0",
                2022: b"PINVA0", 2024: b"PINSA0", 2025: b"SUITA0", 2026: b"PMAPA0", 2045: b"PVISA0",
                2014: b"BON1A0", 2015: b"BON2A0", 2018: b"ARM1A0", 2019: b"ARM2A0",
                2013: b"SOULA0", 83: b"MEGAA0", 5: b"BKEYA0", 6: b"YKEYA0", 13: b"RKEYA0",
                38: b"RSKUA0", 39: b"YSKUA0", 40: b"BSKUA0"}.get(kind)
        if item in data:
            if item not in ids:
                tile(item, *patch(item))
            sec = sector_at(x, y, optional=True)
            if sec >= 0:
                actors.append((x, y, sec | mask, ids[item], -kind))
            continue
        # Final arena summons reuse the map's sprite sets. The release order
        # shares the high five bits with the facing of ordinary idle actors.
        facing = 0
        if marker == b"MAP30" and kind == 87:
            wave += 1
            if wave > 15:
                continue
            facing = 16 + wave
            kind = 66 if mixed_wave and wave % 4 == 0 else 3001
        family = families.get(kind)
        if family:
            if family not in actor_frames:
                actor_frames[family] = len(atlas)
                sequence = poses.get(family, b"ABEFHIJCDG")
                frames = [(f, 1) for f in sequence]
                if family in angled:
                    side = 3 if family + b"A3" in sprite_keys else 7
                    frames.extend(((ord("A"), side), (ord("A"), 5)))
                    final = {b"POSS": b"L", b"SPOS": b"L", b"TROO": b"M",
                             b"SARG": b"N", b"CPOS": b"L"}.get(family)
                    if final:
                        frames.extend(((ord("B"), side), (final[0], 1)))
                for frame, rotation in frames:
                    prefix = family + bytes([frame])
                    key = sprite_keys.get(prefix + bytes([48 + rotation])) or sprite_keys.get(prefix + b"0")
                    if key is not None:
                        if key in ids:
                            atlas.append(atlas[ids[key]])
                        else:
                            index = tile(key, *patch(key))
                            if rotation == 7:
                                # Some WADs store the opposite side first.
                                pixels = atlas[index]
                                for row in range(0, len(pixels), SIZE):
                                    pixels[row:row+SIZE] = reversed(pixels[row:row+SIZE])
                    elif len(atlas) > actor_frames[family]:
                        atlas.append(atlas[-1])
                    else:
                        raise ValueError(f"Missing front sprite for {family.decode()}")
            sec = sector_at(x, y, optional=True)
            if sec >= 0:
                if not facing and family in angled:
                    facing = 1 + ((angle + 22) // 45) % 8
                if actor_frames[family] >= 2048:
                    raise ValueError("Too many sprite tiles")
                descriptor = actor_frames[family] | (facing << 11)
                actors.append((x, y, sec | mask, descriptor if descriptor < 32768 else descriptor - 65536, kind))
    fireballs = []
    for frame in (b"BAL1A0", b"BAL1B0"):
        fireballs.append(tile(frame, *patch(frame)) if frame in data else -1)

    def graphic(key, width, height):
        if key not in data:
            return bytearray([255]) * (width * height)
        w, h, pix = patch(key)
        return bytearray(pix[(y*h//height)*w+x*w//width] for y in range(height) for x in range(width))

    def sheet(pixels, width, height):
        first = len(atlas)
        for y in range(0, height, SIZE):
            for x in range(0, width, SIZE):
                # Rectangles clip reads to the sheet. Keep the 32-pixel stride
                # but omit the unused tail of the last row and all empty rows.
                rows, n = min(SIZE, height-y), min(SIZE, width-x)
                block = bytearray([255]) * ((rows-1)*SIZE+n)
                for dy in range(rows):
                    block[dy*SIZE:dy*SIZE+n] = pixels[(y+dy)*width+x:(y+dy)*width+x+n]
                atlas.append(block)
        return first

    # Match the WAD backdrop framing on the workbench's 160x80 LCD.
    key = {b"E1": b"WIMAP0", b"E2": b"WIMAP1", b"E3": b"WIMAP2"}.get(marker[:2])
    if key not in data:
        key = b"INTERPIC"
    bg = bytearray(160 * 80)
    if key in data:
        width, height, pixels = patch(key)
        crop = min(height, width / 2)
        top = (height - crop) * .34
        for y in range(80):
            row = int(top + (y + .5) * crop / 80) * width
            for x in range(160):
                bg[y*160+x] = pixels[row + int((x + .5) * width / 160)]
    art = sheet(bg, 160, 80)
    markers = bytearray(c for xy in LANDMARKS.get(key, [(0, 0)] * 9) for c in xy)
    markers.extend(graphic(b"WISPLAT", SPLAT_W, SPLAT_H))
    markers.extend(menu_animation(data, patch, bg, key))
    atlas.append(markers)
    # Split the loader portrait across four unused corners of the HUD face tiles.
    loader = graphic(b"STFOUCH0" if b"STFOUCH0" in data else b"STFST01", 30, 30)
    for damage in range(5):
        block = bytearray([255]) * (SIZE * SIZE)
        for pose in range(3):
            key = f"STFST{damage}{pose}".encode()
            pixels = graphic(key if key in data else f"STFST{damage}0".encode(), 15, 15)
            start = (pose % 2)*16 + (pose // 2)*16*SIZE
            for y in range(15):
                block[start+y*SIZE:start+y*SIZE+15] = pixels[y*15:y*15+15]
        if damage < 4:
            for y in range(15):
                src = (damage // 2 * 15 + y) * 30 + damage % 2 * 15
                dst = (16 + y) * SIZE + 16
                block[dst:dst+15] = loader[src:src+15]
        else:
            portrait = graphic(b"STFGOD0" if b"STFGOD0" in data else b"STFST01", 15, 15)
            for y in range(15):
                dst = (16 + y) * SIZE + 16
                block[dst:dst+15] = portrait[y*15:y*15+15]
        atlas.append(block)
    panel = graphic(b"STBAR", 160, 16)
    arms = graphic(b"STARMS", 20, 16)
    for i, pixel in enumerate(arms):
        if pixel != 255:
            panel[(i//20)*160 + 52 + i%20] = pixel
    # STBAR's baked captions lose strokes when halved. Letter them at LCD
    # resolution on a clean sample of the original metal panel.
    letters = {"A": (2,5,7,5,5), "B": (6,5,6,5,6), "E": (7,4,6,4,7),
               "H": (5,5,7,5,5), "L": (4,4,4,4,7), "M": (5,7,7,5,5),
               "O": (2,5,5,5,2), "R": (6,5,6,5,5), "S": (3,4,2,1,6),
               "T": (7,2,2,2,2), "U": (5,5,5,5,7)}
    palette = data[b"PLAYPAL"][:768]
    ink = max(range(255), key=lambda i: min(palette[i*3:i*3+3]))
    metal = panel[160+2:160+10]
    def clear_field(left, top, right, bottom):
        for y in range(top, bottom):
            for x in range(left, right):
                panel[y*160+x] = metal[(x+y)%8]
    def caption(left, top, text):
        for i, char in enumerate(text):
            for y, bits in enumerate(letters[char]):
                for x in range(3):
                    if bits & (4 >> x):
                        panel[(top+y)*160 + left+i*4+x] = ink
    for left, right, text in ((2,24,"AMMO"), (26,51,"HEALTH"), (53,71,"ARMS"), (90,117,"ARMOR")):
        clear_field(left, 10, right, 16)
        caption((left+right-4*len(text)+1)//2, 11, text)
    clear_field(126, 0, 159, 16)
    caption(128, 2, "BUL")
    caption(128, 9, "SHL")
    sheet(panel, 160, 16)
    digits = bytearray([255]) * (66 * 8)
    for i, key in enumerate([b"STTNUM%d" % n for n in range(10)] + [b"STTPRCNT"]):
        glyph = graphic(key, 6, 8)
        for y in range(8):
            digits[y*66+i*6:y*66+i*6+6] = glyph[y*6:y*6+6]
    sheet(digits, 66, 8)
    # Preserve the WAD patch origins across a whole firing sequence. The
    # compact descriptor stores each frame's LCD rectangle and first tile.
    descriptors = bytearray()
    weapon_base = len(atlas)
    assert weapon_base == art + ART_FRAMES
    atlas.append(descriptors)
    families = ((b"PISG", b"ABCD", b"PISF", b"A"), (b"SHTG", b"ABCD", b"SHTF", b"AB"),
                (b"CHGG", b"AB", b"CHGF", b"AB"), (b"PUNG", b"ABCD", b"", b""),
                (b"MISG", b"AB", b"MISF", b"B"), (b"PLSG", b"AB", b"PLSF", b"A"),
                (b"BFGG", b"AB", b"BFGF", b"A"), (b"SAWG", b"AC", b"", b""),
                (b"SHT2", b"ABDG", b"SHT2", b"I"))
    for family, poses, flash_family, flashes in families:
        idle = family + b"A0"
        if idle not in data:
            # Absent families (e.g. the double shotgun in the first game)
            # still reserve descriptor slots, but never allocate image tiles.
            descriptors.extend(bytes(10 * (len(poses) + len(flashes))))
            continue
        _, idle_h, _, idle_y = struct.unpack_from("<HHhh", data[idle])
        baseline = idle_h - idle_y
        for prefix, sequence in ((family, poses), (flash_family, flashes)):
            for letter in sequence:
                key = prefix + bytes([letter]) + b"0"
                key = key if key in data else idle
                w, h, ox, oy = struct.unpack_from("<HHhh", data[key])
                width, height = max(1, round(w/2)), max(1, round(h*64/168))
                left, top = round(-ox/2), 64 + round((-oy-baseline)*64/168)
                pixels = graphic(key, width, height)
                # Crop after resampling to preserve every visible LCD pixel,
                # including the origin of the animation when the player moves.
                rows = [y for y in range(height) if pixels[y*width:(y+1)*width].strip(b"\xff")]
                if not rows:
                    descriptors.extend(bytes(10))
                    continue
                columns = [x for x in range(width) if pixels[x::width].strip(b"\xff")]
                y0, y1 = rows[0], rows[-1] + 1
                x0, x1 = columns[0], columns[-1] + 1
                cropped = b"".join(pixels[y*width+x0:y*width+x1] for y in range(y0, y1))
                tile_index = sheet(cropped, x1-x0, y1-y0) - weapon_base
                descriptors.extend(struct.pack("<hhHHH", left+x0, top+y0, x1-x0, y1-y0, tile_index))

    rgb = data[b"PLAYPAL"][:768]
    palettes = []
    for light in range(8):
        row = []
        for r, g, b in struct.iter_unpack("BBB", rgb):
            r, g, b = [c * (light + 3) // 10 for c in (r, g, b)]
            value = (b >> 3) << 11 | (g >> 2) << 5 | r >> 3
            row.append((value >> 8) | (value & 255) << 8)
        palettes.append(row)
    return dict(
        art=art, label=label, demo=demo,
        start=spawn,
        fireballs=fireballs,
        edges=boundaries,
        sectors=sector_rows,
        spawns=actors,
        tiles=atlas,
        wall_sizes=wall_sizes,
        colors=palettes,
        music_lump=music,
        audio=game_audio.collect(data, music, sampled, {row[4] for row in actors}),
    )


def firmware_labels():
    """Generate the same ABOUT fields for both level.inc formats at compile time."""
    meta = json.loads((Path(__file__).resolve().parents[1] / "firmware.json").read_text())
    return f'#define VALEDOOM_VERSION {json.dumps(meta["version"])}'


def compile_level(wad, out, audio, marker=None):
    level = collect(wad, marker)
    print(firmware_labels(), file=out)
    print(f'#define MAP_TITLE(i) {json.dumps(map_title(level["label"]))}', file=out)
    print(f'#define LEVEL_NAME "{level["label"]}"', file=out)
    demo = level["demo"]
    print(f"#define DEMO_ROUTE_SIZE {len(demo)}u", file=out)
    if demo:
        print("static const uint8_t level_demo[] = {", file=out)
        for i in range(0, len(demo), 24):
            print("    " + ",".join(map(str, demo[i:i+24])) + ",", file=out)
        print("};", file=out)
        print("#define DEMO_ROUTE ((const uint8_t *)level_demo)", file=out)
    else:
        print("#define DEMO_ROUTE ((const uint8_t *)0)", file=out)
    print(
        "enum { START_X=%d, START_Y=%d, START_ANGLE=%d, START_SECTOR=%d };"
        % level["start"],
        file=out,
    )
    print(f'enum {{ ART={level["art"]} }};', file=out)
    print(ART_LAYOUT, file=out)
    print(f'#define SONG_NAME(i) {json.dumps(song_title(level["music_lump"]))}', file=out)
    print("enum { BALL_A=%d, BALL_B=%d };" % tuple(level["fireballs"]), file=out)
    for ctype, symbol in (
        ("Edge", "edges"),
        ("Sector", "sectors"),
        ("Spawn", "spawns"),
        ("Tile", "tiles"),
        ("WallSize", "wall_sizes"),
        ("Colors", "colors"),
    ):
        print(f"static const {ctype} {symbol}[] = {{", file=out)
        for row in level[symbol]:
            print("    {" + ",".join(map(str, row)) + "},", file=out)
        print("};", file=out)
    game_audio.emit(level["audio"], audio)
    print(
        f"{level['label']}: {len(level['sectors'])} sectors, {len(level['tiles'])} tiles"
    )
