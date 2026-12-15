"""Binary asset layout read directly from memory-mapped flash by the universal engine."""

from collections import Counter
import math
import struct
import zlib

import sample_bank
from game_audio import pack_effect, instruments, music_score, opl_bank, pack_score, pitch_table, sine_table

from wad_assets import (ART_ANIM, ART_FRAMES, ART_LAYOUT, collect,
                        directory_entries, firmware_labels, map_names, map_title, song_title)

APP_START = 0x10000
ASSET_BASE = 0x25a00
STORAGE_START = 0x13F000
MAX_SECTORS = 4096
MAX_SPAWNS = 4096
GEOMETRY_BYTES = 80 * 1024
GEOMETRY_ROWS = 832  # Transpose in the actor position buffer before spawning.
SCORE_BYTES = 56 * 1024
FM_SIGNATURE = 0x34445047
RECORDING_SIGNATURE = 0x35445047

# Fixed-width header shared with the NDS32 C expressions. All pointers refer to
# aligned read-only data in the app image, not addresses supplied by the IWAD.
FIELDS = (
    "signature",
    "label",
    "x",
    "y",
    "angle",
    "sector",
    "nsectors",
    "nspawns",
    "edges",
    "sectors",
    "spawns",
    "tiles",
    "colors",
    "score",
    "pitch_step",
    "sine",
    "sounds",
    "ball_a",
    "ball_b",
    "geometry", "packed_score",
    "art", "music_name", "jukebox", "song_count", "wall_sizes",
)


def c_headers():
    def get(name):
        return f"{bank}[{FIELDS.index(name)}]"

    def array(name, ctype):
        return f"#define {name} ((const {ctype} *)(uintptr_t)({get(name)}))"

    bank = "current_map"
    level = [
        ART_LAYOUT,
        firmware_labels(),
        f"#define CAMPAIGN ((const uint32_t *)0x{ASSET_BASE:x}u)",
        "#define MAP_COUNT ((int)CAMPAIGN[0])",
        "#define MAP_HEADER(i) ((const uint32_t *)(uintptr_t)CAMPAIGN[1+(i)])",
        # Older cached images have arbitrary asset data after the map list.
        # Only accept a bounded song header (the common GPD signature
        # and a null map label), never a patch or a playable map.
        'static inline const uint32_t *intermission_header(void) {',
        '    uint32_t address = CAMPAIGN[MAP_COUNT + 1];',
        f'    if ((address & 3) || address < {ASSET_BASE}u || address > {STORAGE_START - 4*(len(FIELDS)+1)}u) return 0;',
        '    const uint32_t *song = (const uint32_t *)(uintptr_t)address;',
        f'    return (song[0] & 0xffffffu) == 0x445047u && !song[{FIELDS.index("label")}] ? song : 0;',
        '}',
        '#define INTERMISSION_HEADER intermission_header()',
        f'#define MAP_LABEL(i) ((const char *)(uintptr_t)MAP_HEADER(i)[{FIELDS.index("label")}])',
        "#define MAP_TITLE(i) (MAP_LABEL(i) + (MAP_LABEL(i)[0] == 'E' ? 5 : 6))",
        f'#define JUKEBOX ((const uint32_t *)(uintptr_t)MAP_HEADER(0)[{FIELDS.index("jukebox")}])',
        f'#define SONG_COUNT (JUKEBOX ? (int)MAP_HEADER(0)[{FIELDS.index("song_count")}] : MAP_COUNT)',
        '#define SONG_HEADER(i) (JUKEBOX ? (const uint32_t *)(uintptr_t)JUKEBOX[i] : MAP_HEADER(i))',
        f'#define SONG_NAME(i) ((const char *)(uintptr_t)SONG_HEADER(i)[{FIELDS.index("music_name")}])',
        "const uint32_t *current_map;",
        f'int32_t campaign_ram[{(GEOMETRY_BYTES + SCORE_BYTES) // 4}];',
        '#define geometry_ram campaign_ram',
        f'#define geometry_temp ((uint8_t *)(campaign_ram + {GEOMETRY_BYTES // 4}))',
        f'#define GEOMETRY ({get("geometry")})',
        f'#define GEOMETRY_ROWS {GEOMETRY_ROWS}',
        f'#define EDGE_COUNT ({get("sectors")} / sizeof(Edge))',
        'static const uint32_t *tile_directory;',
        'static const uint16_t *map_tiles;',
        f'#define TILE_OFFSET ({get("tiles")})',
        f'#define WALL_OFFSET ({get("wall_sizes")})',
        '#define TEXTURE(n) (tile_directory[map_tiles[n]])',
        f"#define SECTOR_CAPACITY {MAX_SECTORS}",
        f"#define SPAWN_CAPACITY {MAX_SPAWNS}",
    ]
    for symbol, field in (
        ("SECTOR_COUNT", "nsectors"),
        ("SPAWN_COUNT", "nspawns"),
        ("START_X", "x"),
        ("START_Y", "y"),
        ("START_SECTOR", "sector"),
        ("START_ANGLE", "angle"),
        ("ART", "art"),
        ("BALL_A", "ball_a"),
        ("BALL_B", "ball_b"),
    ):
        level.append(f"#define {symbol} ((int32_t)({get(field)}))")
    for name, ctype, size in (
        ("edges", "Edge", 28),
        ("sectors", "Sector", 20),
        ("spawns", "Spawn", 10),
        ("colors", "Colors", 512),
        ("wall_sizes", "WallSize", 4),
    ):
        level += [
            f'_Static_assert(sizeof({ctype})=={size}, "asset ABI: {ctype}");',
            (f'#define {name} ((const {ctype} *)((GEOMETRY ? (uintptr_t)geometry_ram : 0) + {get(name)}))'
             if name in ("sectors", "spawns", "wall_sizes") else array(name, ctype)),
        ]
    # Keep the existing map and song header ABI. A short after the spawn
    # table gives the route length. The high bit selects a flash-only route.
    level += [
        '#define DEMO_RECORD ((const uint16_t *)(spawns + SPAWN_COUNT))',
        '#define DEMO_ROUTE_SIZE (*DEMO_RECORD & 0x7fffu)',
        'static inline const uint8_t *map_demo_route(void) {',
        '    if (!DEMO_ROUTE_SIZE) return (const uint8_t *)0;',
        '    if (*DEMO_RECORD & 0x8000u) return (const uint8_t *)(uintptr_t)(GEOMETRY - DEMO_ROUTE_SIZE);',
        '    return (const uint8_t *)(DEMO_RECORD + 1);',
        '}',
        '#define DEMO_ROUTE map_demo_route()',
    ]
    bank = "audio_map"
    audio = [
        "extern const uint32_t *current_map;",
        "static const uint32_t *audio_map;",
        f'#define MIX_SCORE ((audio_map[0] | 0x01000000u) == {sample_bank.SIGNATURE}u)',
        f'#define SAMPLE_BANK (MIX_SCORE ? (const uint32_t *)(uintptr_t)audio_map[{len(FIELDS)}] : 0)',
        # Sampled playback computes pitch from the sample root. The unused
        # pitch-table word stores the tempo, gain and cymbal trim.
        f'#define MIX_CLOCK (MIX_SCORE ? ({get("pitch_step")} & 0x3ffffu) : 0)',
        f'#define MIX_GAIN (({get("pitch_step")} >> 18) & 2047u)',
        f'#define MIX_KIT ((int32_t){get("pitch_step")} >> 29)',
        f'#define FM_BANK (audio_map[0] == {FM_SIGNATURE}u ? (const uint8_t *const *)(uintptr_t)audio_map[{len(FIELDS)}] : 0)',
        'extern int32_t campaign_ram[];',
        f'#define score_ram (campaign_ram + {GEOMETRY_BYTES // 4})',
        f'#define PACKED_SCORE ({get("packed_score")})',
        f'#define COLUMN_SCORE (PACKED_SCORE && {get("score")} == 1)',
        '#define SELECT_AUDIO_MAP() (audio_map = current_map)',
        'void inflate_asset(uint8_t *, const uint8_t *);',
        '#define PREPARE_SCORE() do { if (PACKED_SCORE) inflate_asset((uint8_t *)score_ram, (const uint8_t *)(uintptr_t)PACKED_SCORE); } while (0)',
        f'#define RECORDED_SCORE (audio_map[0] == {RECORDING_SIGNATURE}u)',
        '_Static_assert(sizeof(Sound)==8, "audio asset ABI");'
    ]
    for name, ctype in (
        ("score", "uint8_t"),
        ("pitch_step", "uint32_t"),
        ("sine", "int8_t"),
        ("sounds", "Sound"),
    ):
        audio.append(f'#define score ((const uint8_t *)(PACKED_SCORE ? (uintptr_t)score_ram : {get("score")}))'
                     if name == "score" else array(name, ctype))
    return "\n".join(level) + "\n", "\n".join(audio) + "\n"


def deflate(raw):
    encoder = zlib.compressobj(9, zlib.DEFLATED, -15)
    return encoder.compress(raw) + encoder.flush()


def score_columns(events):
    """Group like bytes for DEFLATE. Five cursors read directly from score RAM."""
    tags, rests, notes, volumes, patches = (bytearray() for _ in range(5))
    for delay, channel, key, velocity, tone in events:
        tags.append((min(delay, 15) << 4) | (channel & 15))
        if delay >= 15:
            rests.append(min(delay - 15, 255))
            if delay >= 270:
                rests.extend(struct.pack("<H", delay))
        if channel == 255 or key >= 128:
            notes.append(128 | velocity)
            volumes.append(255 if channel == 255 else key)
        elif velocity:
            notes.append(128 | key)
            volumes.append(velocity)
            patches.append(tone)
        else:
            notes.append(key)
    header = struct.pack("<4H", len(tags), len(rests), len(notes), len(volumes))
    return header + tags + rests + notes + volumes + patches


def pack_palette(pixels):
    """Keep palette indices exact, allowing random texel reads from flash."""
    palette = bytes(sorted(set(pixels)))
    bits = max(1, (len(palette) - 1).bit_length())
    if len(palette) + (len(pixels) * bits + 7) // 8 + 1 >= len(pixels):
        return pixels, 0, 0
    table = bytearray(256)
    for i, index in enumerate(palette):
        table[index] = i
    # The pointer starts after the reversed palette. A guard byte at the end
    # lets the panel read any two adjacent bytes, including the final texel.
    data = bytearray(reversed(palette))
    word = shift = 0
    for value in pixels.translate(table):
        word |= value << shift
        shift += bits
        if shift >= 8:
            data.append(word & 255)
            word >>= 8
            shift -= 8
    if shift:
        data.append(word)
    data.append(0)
    return bytes(data), len(palette), bits


def row_palette(lines, masks):
    """Move expensive colors to the front, reusing already widened rows."""
    # Fill the high indices first. Prefer colors adding the fewest new
    # rows to the set needing the next bit. Colors sharing a mask are tied.
    remaining = sorted(masks, key=lambda v: (masks[v].bit_count(), v))
    covered = 0
    ordered = []
    while remaining:
        index = min(range(len(remaining)), key=lambda i: (masks[remaining[i]] & ~covered).bit_count())
        value = remaining.pop(index)
        ordered.append(value)
        covered |= masks[value]
        if covered == (1 << len(lines)) - 1:
            ordered.extend(remaining)
            break
    return ordered[::-1]


def pack_scanlines(pixels, limit, mode=32):
    """Each scanline, 8x4 block, or cropped span uses its own palette prefix."""
    lines = [pixels[i:i+32] for i in range(0, 1024, 32)]
    if mode == 33:
        lines = [b"".join(row[x:x+8] for row in lines[y:y+4])
                 for y in range(0, 32, 4) for x in range(0, 32, 8)]
    if mode == 34:
        left = [32 - len(line.lstrip(b"\xff")) for line in lines]
        lines = [line.strip(b"\xff") for line in lines]

    masks = {}
    minimum = 0
    for i, line in enumerate(lines):
        colors = set(line)
        minimum += ((len(colors) - 1).bit_length() * len(line) + 7) // 8
        for value in colors:
            masks[value] = masks.get(value, 0) | (1 << i)
    overhead = len(masks) + (96 if mode == 34 else 33) + 1
    if not masks or overhead + minimum >= limit:
        return None

    frequency = Counter(pixels)
    old = sorted(masks, key=lambda v: (-masks[v].bit_count(), -frequency[v], v))
    best = None
    for palette in (old, row_palette(lines, masks)):
        table = bytearray(256)
        for i, value in enumerate(palette):
            table[value] = i
        encoded = [line.translate(table) for line in lines]
        widths = [max(line, default=0).bit_length() for line in encoded]
        if mode == 34:
            widths = [width or 1 for width in widths]
        size = overhead + sum((len(line)*width + 7)//8 for line, width in zip(lines, widths))
        if size < limit:
            limit = size
            best = palette, encoded, widths
    if best is None:
        return None
    palette, encoded, widths = best
    directory = bytearray()
    data = bytearray()
    for i, (line, width) in enumerate(zip(encoded, widths)):
        if mode == 34:
            # 5 bits of left margin, 3 of depth, 10 of offset and 6 of length.
            directory.append(((width - 1) << 5) | (left[i] & 31))
            directory.extend(struct.pack("<H", len(data) | (len(line) << 10)))
        else:
            # Four bytes per bit per line. Subtract consecutive offsets to
            # recover the bit width directly without a second table.
            directory.append(len(data) // 4)
        word = 0
        for index in reversed(line):
            word = (word << width) | index
        data.extend(word.to_bytes((len(line) * width + 7)//8, "little"))
    if mode != 34:
        directory.append(len(data) // 4)
    data.append(0)
    return bytes(reversed(palette)) + directory + data, len(palette), mode


def pack_texture(pixels):
    """Choose the smaller orientation without changing any source pixels."""
    # The last tile in a sheet may have an incomplete bottom row. Temporary
    # transparent padding lets it use the same span and block formats as a
    # full tile. No padding is emitted unless that representation is smaller.
    partial = None
    if len(pixels) != 1024:
        partial = pack_palette(pixels)
        if len(pixels) > 1024 or len(partial[0]) <= 34:
            return partial
        pixels = pixels.ljust(1024, b"\xff")
    normal = pack_rows(pixels)
    if partial is not None and len(partial[0]) <= len(normal[0]):
        normal = partial
    transposed = b"".join(pixels[i::32] for i in range(32))
    data, offset, flags = pack_rows(transposed)
    if len(data) < len(normal[0]):
        return data, offset, flags | 64
    return normal


def pack_rows(pixels):
    """Choose the smallest lossless representation with random pixel access."""
    flat = pack_palette(pixels)
    if len(pixels) != 1024 or len(flat[0]) <= 64:
        return flat
    blocks = {}
    directory = bytearray()
    for y in range(0, 1024, 128):
        for x in range(y, y + 32, 4):
            block = pixels[x:x+4] + pixels[x+32:x+36] + pixels[x+64:x+68] + pixels[x+96:x+100]
            directory.append(blocks.setdefault(block, len(blocks)))
    best = flat
    if len(blocks) < 64:
        data, offset, bits = pack_palette(b"".join(blocks))
        if len(data) + len(directory) < len(best[0]):
            # Bit 3 marks the block directory after the reversed palette.
            best = data[:offset] + directory + data[offset:], offset, bits | 8

    if 255 in pixels and len(best[0]) > 66:
        # Bit 4 marks 32 row spans and a final end offset. Each row packs
        # its left margin in five bits and its starting index in eleven.
        spans = []
        visible = bytearray()
        for start in range(0, 1024, 32):
            row = pixels[start:start+32].lstrip(b"\xff")
            left = 32 - len(row) if row else 0
            spans.append((left << 11) | len(visible))
            visible.extend(row.rstrip(b"\xff"))
        if len(visible) < len(pixels):
            data, offset, bits = pack_palette(bytes(visible))
            if len(data) + 66 < len(best[0]):
                directory = struct.pack("<33H", *spans, len(visible))
                best = data[:offset] + directory + data[offset:], offset, bits | 16
    for mode in ((32, 33, 34) if 255 in pixels else (32, 33)):
        best = pack_scanlines(pixels, len(best[0]), mode) or best
    return best


def store_instruments(bank, events, addresses, store):
    for index, patch in instruments(bank, events):
        if not addresses[index]:
            addresses[index] = store(patch, True)


def player_data(blob, genmidi, render_patch=None):
    """A single music-only map for the browser player, without level or SFX data."""
    bank = b"" if render_patch else opl_bank(genmidi)
    events, duration = music_score(blob, sampled=bool(render_patch), fm=bool(bank))
    data = bytearray((len(FIELDS) + 1) * 4)

    def store(raw, share=False):
        data.extend(bytes(-len(data) % 4))
        address = 0x20000 + len(data)
        data.extend(raw)
        return address

    patches = [0] * 175
    store_instruments(bank, events, patches, store)
    header = dict(signature=FM_SIGNATURE if bank else 0x32445047,
                  pitch_step=store(struct.pack("<128I", *pitch_table())),
                  sine=store(struct.pack("<256b", *sine_table())),
                  score=store(pack_score(events)))
    table = store(struct.pack("<175I", *patches)) if bank else 0
    if render_patch:
        counts = {}
        sample_bank.count_notes(counts, events)
        planned, _ = sample_bank.plan(counts, STORAGE_START - 0x20000 - len(data) - sample_bank.TABLE_SIZE)
        table = store(sample_bank.render(planned, store, render_patch))
        header.update(signature=sample_bank.SIGNATURE, pitch_step=sample_bank.mix_settings(blob))
    struct.pack_into(f"<{len(FIELDS)+1}I", data, 0, *(header.get(k, 0) for k in FIELDS), table)
    if len(data) > STORAGE_START - 0x20000:
        raise ValueError("Track is too large for the pedal player")
    clock = (header["pitch_step"] & 0x3ffff) if render_patch else 140000
    return bytes(data), round(duration * (48000 if render_patch else 11025) * 1000 / clock)


def rows(fmt, values):
    pack = struct.Struct("<" + fmt).pack
    return b"".join(pack(*row) for row in values)


def encode_edges(edges, sectors, count):
    """Predict directed geometry without changing edge order or sidedef data."""
    packed = bytearray(count * 28)
    reverse = {}
    prev_x = prev_y = 0
    for owner, (first, size, *_) in enumerate(sectors):
        if first >= count:
            break
        for index in range(first, min(first + size, count)):
            x, y, dx, dy, length, neighbor, *attributes = edges[index]
            if not (0 <= length <= 32767 and -32768 <= dx <= 32767 and -32768 <= dy <= 32767):
                raise ValueError("Edge exceeds the GP-5 coordinate range")
            end_x, end_y = x + dx, y + dy
            # A portal's opposite side is already in RAM on the second visit.
            # Keep its local row number in the otherwise implicit length field.
            reference = reverse.get((neighbor, owner, end_x, end_y, x, y, length))
            if reference is not None:
                coordinates = (0, 0, 0, 0, -1 - reference)
            else:
                if neighbor > owner:
                    reverse[owner, neighbor, x, y, end_x, end_y, length] = index - first
                # Zero predicts the rounded length. Keep exceptions literal.
                code = 0 if length == round(math.hypot(dx, dy)) else length + 1
                if code > 32767:
                    raise ValueError("Edge length cannot be encoded")
                coordinates = (x - prev_x, y - prev_y, dx, dy, code)
            # Zero is a solid wall. An internal trigger has a zero delta too,
            # so use the first value outside the signed sector-delta range.
            next_sector = 0 if neighbor < 0 else -MAX_SECTORS if neighbor == owner else neighbor - owner
            # ZigZag the signed 16-bit residuals. The high byte is usually zero,
            # even for negative values. Position deltas wrap modulo 65536.
            words = [((v << 1) ^ -((v >> 15) & 1)) & 65535 for v in (*coordinates, next_sector)]
            struct.pack_into("<12H2h", packed, index * 28, *words, *attributes)
            prev_x, prev_y = end_x, end_y
    return packed


def compress_geometry(raw):
    # A shorter history often helps zlib avoid long, costly offsets
    # between unrelated columns. Both variants are raw DEFLATE streams.
    local = zlib.compressobj(9, zlib.DEFLATED, -11, 6)
    return min(deflate(raw), local.compress(raw) + local.flush(), key=len)


def store_geometry(level, header, store, tile_ids=()):
    # Keep sectors and actors together in RAM. Large maps leave only
    # overflow edges in flash, in their original random-access layout.
    edge_stride = struct.calcsize("<6h6H2h")
    sector_data = rows("2H2h3Hh2H", level["sectors"])
    spawn_data = rows("5h", level["spawns"])
    walls = rows("2H", level.get("wall_sizes", ()))
    demo = level.get("demo", b"")
    if len(demo) > 32767:
        raise ValueError("Demo route exceeds its 15-bit length")
    # Keep the following texture ID table halfword aligned. Reserve the
    # length before choosing how many edges fit in the geometry buffer.
    table_size = len(tile_ids) * 2 + len(walls) + 2
    available = GEOMETRY_BYTES - len(sector_data) - len(spawn_data) - table_size
    count = min(len(level["edges"]), max(0, available // edge_stride))
    header.update(edges=0, sectors=count * edge_stride, geometry=0)
    header["spawns"] = header["sectors"] + len(sector_data)
    if count:
        geometry = bytearray()
        for data, stride in ((encode_edges(level["edges"], level["sectors"], count), edge_stride),
                             (sector_data, 20), (spawn_data, 10)):
            block = GEOMETRY_ROWS * stride
            for pos in range(0, len(data), block):
                stop = min(pos + block, len(data))
                for i in range(stride):
                    column = data[pos + i:stop:stride]
                    if stride == 20 and i < 2:
                        column = bytes((x - y) & 255 for x, y in zip(column, b"\0" + column))
                    geometry.extend(column)
        # Consecutive animation frames generally occupy consecutive global IDs.
        tables = bytearray()
        previous = 0
        for tile in tile_ids:
            tables.extend(struct.pack("<H", (tile - previous) & 65535))
            previous = tile
        tables.extend(walls)
        # Keep a raw flash copy immediately before the stream if the demo
        # would displace geometry, reach score RAM, or compress poorly.
        offset = len(geometry) + 2
        prefix = bytes(-len(demo) % 4) + demo
        tag = len(demo) | (0x8000 if demo else 0)
        compressed = compress_geometry(geometry + struct.pack("<H", tag) + tables)
        padded = len(demo) + len(demo) % 2
        if demo and offset + padded + len(tables) <= GEOMETRY_BYTES:
            inline = struct.pack("<H", len(demo)) + demo.ljust(padded, b"\0")
            candidate = compress_geometry(geometry + inline + tables)
            if len(candidate) <= len(prefix) + len(compressed):
                compressed = candidate
                prefix = b""
                offset += padded
        if len(compressed) < offset + len(tables):
            header["tiles"] = offset
            header["wall_sizes"] = offset + len(tile_ids) * 2
            header["geometry"] = store(prefix + compressed) + len(prefix)
            if count < len(level["edges"]):
                header["edges"] = store(rows("6h6H2h", level["edges"][count:]))
            return
    edge_data = rows("6h6H2h", level["edges"])
    base = store(edge_data + sector_data + spawn_data + struct.pack("<H", len(demo)) + demo)
    header.update(edges=base, sectors=base + len(edge_data),
                  spawns=base + len(edge_data) + len(sector_data))
    header["tiles"] = store(struct.pack(f"<{len(tile_ids)}H", *tile_ids))
    header["wall_sizes"] = store(walls)


def pack_assets(wad, start=None, selected_maps=None, render_music=None, render_patch=None, full_soundtrack=False, measure=None, *, generaluser=False):
    sample_signature = 0x38445047 if generaluser else sample_bank.SIGNATURE
    lumps = directory_entries(wad)
    maps = map_names(lumps)
    if selected_maps is not None:
        selected = {name.encode("ascii") for name in selected_maps}
        if not selected or not selected.issubset(maps):
            raise ValueError("Select available campaign maps")
        maps = [name for name in maps if name in selected]
    if not maps:
        raise ValueError("No classic maps in IWAD")
    if start:
        first = start.upper().encode("ascii")
        if first not in maps:
            raise ValueError(f"Map {start} is missing from this IWAD")
        maps = maps[maps.index(first):]
    # One count, one address per playable map, then intermission and texture directory pointers.
    image = bytearray(4 * (len(maps) + 3))
    cursor = len(image)
    shared = {}

    def store(raw, share=False):
        nonlocal cursor
        if share and raw in shared:
            return shared[raw]
        padding = -cursor % 4
        address = ASSET_BASE + cursor + padding
        if not measure:
            image.extend(bytes(padding))
            image.extend(raw)
        cursor += padding + (raw if isinstance(raw, int) else len(raw))
        if share:
            shared[raw] = address
        return address

    counts, counted, planned = {}, set(), []
    textures = {}
    # Only commit directory entries for maps that fit the flash budget.
    tile_directory = {}
    accepted_tiles = 0

    def store_texture(pixels):
        if pixels not in textures:
            data, offset, bits = pack_texture(pixels)
            textures[pixels] = (store(data, True) + offset) | (bits << 24)
        return textures[pixels]

    def store_score(events):
        raw = pack_score(events)
        compressed = deflate(raw) if len(raw) <= SCORE_BYTES else raw
        if 256 <= len(raw) <= SCORE_BYTES - 8:
            columns = deflate(score_columns(events))
            if len(columns) < min(len(raw), len(compressed)):
                return 1, store(columns, True)
        if len(compressed) < len(raw):
            return 0, store(compressed, True)
        return store(raw, True), 0

    tracks = dict(lumps)
    intermission = b"D_DM2INT" if maps[0].startswith(b"MAP") else b"D_INTER"
    # Recorded maps can share one sampled bank for intermission and jukebox
    # songs. FM uses the instruments from GENMIDI.
    use_opl = not render_patch and (not render_music or full_soundtrack)
    bank = opl_bank(tracks.get(b"GENMIDI", b"")) if use_opl else b""
    fm = bool(bank) and not render_music
    patches = [0] * 175
    table = store(bytes(175 * 4)) if bank else 0
    if render_patch:
        table = store(bytes(sample_bank.TABLE_SIZE))
    songs = {}
    for key, blob in tracks.items():
        if not full_soundtrack and key != intermission:
            continue
        if not key.startswith(b"D_") or bytes(blob[:4]) not in (b"MUS\x1a", b"MThd"):
            continue
        events, _ = music_score(blob, sampled=bool(render_patch), fm=bool(bank))
        if render_patch:
            sample_bank.count_notes(counts, events)
            counted.add(key)
        store_instruments(bank, events, patches, store)
        fmt, packed = store_score(events)
        songs[key] = dict(signature=sample_signature if render_patch else FM_SIGNATURE if bank else 0x32445047,
                          music_name=store(song_title(key).encode() + b"\0", True),
                          score=fmt, packed_score=packed)
    song_count = len(songs) if full_soundtrack else 0
    jukebox = store(bytes(song_count*4)) if song_count else 0
    # Reserve all track headers before deciding how many maps fit.
    song_headers = {key: store(bytes((len(FIELDS) + 1)*4)) for key in songs}
    play_maps = {}
    recordings = {}
    names = []
    sound_table = None
    effects = {}
    for marker in maps:
        before = cursor
        level = collect(wad, marker, lumps, sampled=render_patch is not None)
        header = dict(signature=0x32445047, jukebox=jukebox, song_count=song_count, label=store(marker + b"\0" + map_title(marker.decode()).encode() + b"\0"))
        header.update(art=level["art"], music_name=store(song_title(level["music_lump"]).encode() + b"\0", True))
        header.update(zip(("x", "y", "angle", "sector"), level["start"]))
        header.update(zip(("ball_a", "ball_b"), level["fireballs"]))
        header.update(nsectors=len(level["sectors"]), nspawns=len(level["spawns"]))
        if not 0 < header["nsectors"] <= MAX_SECTORS or header["nspawns"] > MAX_SPAWNS:
            raise ValueError(f"{marker.decode()} exceeds game object memory")
        # Animation and frame descriptors are read as byte spans.
        tile_ids = []
        for i, tile in enumerate(level["tiles"]):
            index = i - level["art"]
            pixels = bytes(tile)
            address = (store(pixels, True) if index in (ART_ANIM, ART_FRAMES)
                       else store_texture(pixels))
            tile_ids.append(tile_directory.setdefault(address, len(tile_directory)))
        store_geometry(level, header, store, tile_ids)
        header["colors"] = store(rows("256H", level["colors"]), True)
        audio = level["audio"]
        if render_music:
            track = level["music_lump"]
            if track not in recordings:
                budget = STORAGE_START - ASSET_BASE - cursor - 4 * len(tile_directory)
                try:
                    recording = render_music(marker.decode(), bytes(tracks[track]), budget)
                except OverflowError as error:
                    if not names:
                        raise ValueError(f"{marker.decode()} recording exceeds flash capacity") from error
                    cursor = before
                    del image[before:]
                    break
                recordings[track] = store(recording)
            header["signature"] = RECORDING_SIGNATURE
            header["score"] = recordings[track]
            header["packed_score"] = 0
        else:
            header["score"], header["packed_score"] = store_score(audio["score"])
        header["pitch_step"] = (sample_bank.mix_settings(tracks[level["music_lump"]]) if render_patch and not render_music
                                else store(struct.pack("<128I", *audio["pitch"]), True))
        header["sine"] = store(struct.pack("<256b", *audio["sine"]), True)
        # One shared directory, even if a different level supplies the music.
        if sound_table is None:
            sound_table = store(bytes(8 * len(audio["sounds"])))
        header["sounds"] = sound_table
        new_effects = {}
        for index, (_, pcm) in enumerate(audio["sounds"]):
            if pcm and index not in effects:
                packed = pack_effect(tuple(pcm))
                new_effects[index] = (store(packed), len(pcm))
        extra = []
        if render_patch and not render_music:
            header["signature"] = sample_signature
            extra.append(table)
            if level["music_lump"] not in counted:
                sample_bank.count_notes(counts, audio["score"])
                counted.add(level["music_lump"])
        elif fm:
            store_instruments(bank, audio["score"], patches, store)
            header["signature"] = FM_SIGNATURE
            extra.append(table)
        words = [header[k] & 0xffffffff for k in FIELDS] + extra
        addr = store(struct.pack(f"<{len(words)}I", *words))
        end = ASSET_BASE + cursor + 4 * len(tile_directory)
        if render_patch:
            candidate, size = sample_bank.plan(counts, STORAGE_START - end)
            end += size
            if end <= STORAGE_START:
                planned = candidate
        if measure:
            effects.update(new_effects)
            measure(marker.decode(), end - APP_START, len(names)+1, len(maps))
            names.append(marker.decode())
            continue
        if end > STORAGE_START:
            del image[before:]
            cursor = before
            if not names:
                raise ValueError(f"{marker.decode()} exceeds the GP-5 flash limit")
            break
        effects.update(new_effects)
        struct.pack_into("<I", image, 4 + 4*len(names), addr)
        accepted_tiles = len(tile_directory)
        play_maps[level["music_lump"]] = addr
        names.append(marker.decode())
        if len(names) == 1:
            common_audio = {k: header[k] for k in ("pitch_step", "sine", "sounds")}
    if measure:
        return names, None
    directory = store(struct.pack(f"<{accepted_tiles}I", *list(tile_directory)[:accepted_tiles]))
    struct.pack_into("<I", image, 4 * (len(names) + 2), directory)
    for index, entry in effects.items():
        struct.pack_into("<II", image, sound_table-ASSET_BASE + index*8, *entry)
    if render_patch:
        raw = sample_bank.render(planned, store, render_patch)
        image[table-ASSET_BASE:table-ASSET_BASE+len(raw)] = raw
        if ASSET_BASE + len(image) > STORAGE_START:
            raise ValueError("Instrument bank exceeds flash capacity")
    elif table:
        # A map that did not fit may have introduced instruments only it uses.
        used = [addr if addr < directory else 0 for addr in patches]
        struct.pack_into("<175I", image, table - ASSET_BASE, *used)
    for i, (name, song) in enumerate(songs.items()):
        addr = play_maps.get(name, song_headers[name])
        if name not in play_maps:
            song.update(common_audio)
            if render_patch:
                song["pitch_step"] = sample_bank.mix_settings(tracks[name])
            struct.pack_into(f"<{len(FIELDS)+1}I", image, addr-ASSET_BASE, *(song.get(k, 0) for k in FIELDS), table)
        if jukebox:
            struct.pack_into("<I", image, jukebox-ASSET_BASE+i*4, addr)
    # The flash budget may have truncated the selected list. Readers use
    # MAP_COUNT, so the pointer follows the last map that actually fit.
    struct.pack_into("<I", image, 4*(len(names)+1), song_headers.get(intermission, 0))
    struct.pack_into("<I", image, 0, len(names))
    return names, bytes(image)
