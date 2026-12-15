"""Linux: python3 test/asset_codecs.py [DOOM.WAD DOOM2.WAD]

Run the firmware's actual flash readers on synthetic vectors and, optionally,
every tile of every map in each supplied IWAD. All build files are temporary.
"""

import ctypes
import hashlib
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import web_assets as assets

ROOT = Path(__file__).resolve().parents[1]


HARNESS = r"""
#define _GNU_SOURCE
#include <sys/mman.h>
#define main route_main
#include "test/route.c"
#undef main
#include "nds32/effect_bits.h"

unsigned read_codes(const uint8_t *stream, uint8_t *out, unsigned count)
{
    Decoder decoder = {0};
    for (unsigned i = 0; i < count; i++) {
        out[i] = effect_code(stream, &decoder);
        decode_nibble(&decoder, out[i]);
    }
    assert(decoder.state == 65536);
    return decoder.offset;
}

/* The hardware packs a palette width into the top byte of a flash address.
   Reserve the same low addresses without replacing any host mapping. */
int reserve_flash(size_t size)
{
    return mmap((void *)APP_START, size, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0)
           == (void *)APP_START;
}

Texture tile_address(unsigned level, unsigned tile)
{
    current_map = MAP_HEADER(level);
    return TEXTURE(tile);
}

void read_geometry(unsigned index, uint8_t *out)
{
    map_index = index;
    /* A level switch may happen while a different song is playing. */
    size_t score_bytes = sizeof campaign_ram - (geometry_temp - (uint8_t *)campaign_ram);
    memset(geometry_temp, 0xa5, score_bytes);
    restart();
    for (size_t i = 0; i < score_bytes; i++) assert(geometry_temp[i] == 0xa5);
    const Sector *last = sectors + SECTOR_COUNT - 1;
    for (unsigned i = 0; i < last->first + last->count; i++) {
        memcpy(out, edge_at(i), sizeof(Edge));
        out += sizeof(Edge);
    }
    memcpy(out, sectors, SECTOR_COUNT * sizeof(Sector));
    out += SECTOR_COUNT * sizeof(Sector);
    memcpy(out, spawns, SPAWN_COUNT * sizeof(Spawn));
}

void draw_level(void)
{
    /* Exercise streamed texture references with every inventory page.
       The descriptor for an absent family is a zero-sized rectangle. */
    arsenal = 31;
    cells = rockets = shells = 50;
    has_shotgun = chaingun = 1;
    for (int i = 1; i <= LAST_SLOT; i++) {
        selected_slot = i;
        now += 2000;
        shoot();
        now += 45;
        int more = fw_draw(1);
        while (more) more = fw_draw(0);
    }
    automap = full_map = 1;
    int more = fw_draw(1);
    while (more) more = fw_draw(0);
}

void read_wall_sizes(uint8_t *out, unsigned count)
{
    memcpy(out, wall_sizes, count * sizeof(WallSize));
}

void read_pixels(Texture tile, uint8_t *out, unsigned count)
{
    for (unsigned i = 0; i < count; i++) out[i] = texel(tile, i);
}
"""


def build_decoder(tmp):
    shutil.copytree(ROOT / "nds32", tmp / "nds32")
    (tmp / "test").mkdir()
    shutil.copy(ROOT / "test/route.c", tmp / "test")
    (tmp / "build").mkdir()
    (tmp / "build/level.inc").write_text(assets.c_headers()[0])
    (tmp / "reader.c").write_text(HARNESS)
    platform = ROOT / "opengp5/platform"
    subprocess.run([
        "cc", "-O2", "-fPIC", "-shared", "-Wl,-Bsymbolic", "-fno-builtin", f"-DAPP_START={assets.APP_START}",
        f"-I{platform}/nds32", f"-I{platform}/dsp", "reader.c", "-o", "reader.so",
    ], cwd=tmp, check=True)
    reader = ctypes.CDLL(str(tmp / "reader.so"))
    reader.tile_address.restype = ctypes.c_uint32
    reader.draw_level.restype = None
    reader.read_wall_sizes.restype = None
    reader.read_pixels.restype = reader.inflate_asset.restype = reader.read_geometry.restype = None
    return reader


def test_effect_codes(reader):
    # Golden digests of the original IMA codes before entropy coding. The
    # second stream covers sub-quantizer steps, silence and saturation.
    noise = tuple(x - 128 for x in hashlib.shake_256(b"ADPCM").digest(8191))
    steps = ((0,) * 128 + (1, -1) * 64 + (2, -2) * 64 +
             (127, -128) * 32 + (-128,) * 128 + (127,) * 128) * 8
    vectors = [
        (noise, "fd3ce10a25fd10c0ac950ce9f205039fc2828c904267b59ebbe5df4341797e67"),
        (steps, "39e6583f417c31acb29f36554f6aa80b535632e17df5a5b604694a3522281f2c"),
    ]
    seen = set()
    reader.read_codes.restype = ctypes.c_uint
    for samples, digest in vectors:
        codes = ctypes.create_string_buffer(len(samples))
        packed = assets.pack_effect(samples)
        assert reader.read_codes(packed, codes, len(samples)) == len(packed)
        assert hashlib.sha256(codes.raw).hexdigest() == digest
        seen.update(codes.raw)
    assert seen == set(range(16))
    print("All 16 ADPCM codewords match the legacy stream")


def test_inflate(reader):
    generator = random.Random(44)
    cases = [
        b"", b"GP-5" * 24, generator.randbytes(70000),
        bytes(range(256)) * 384, generator.randbytes(32000) * 2,
    ]
    block_types = set()
    for raw in cases:
        stream = assets.deflate(raw)
        block_types.add((stream[0] >> 1) & 3)
        assert zlib.decompress(stream, -15) == raw
        guard = b"\xa5" * 16
        out = ctypes.create_string_buffer(guard + b"\xcc" * len(raw) + guard, len(raw) + 32)
        reader.inflate_asset(ctypes.byref(out, len(guard)), stream)
        assert out.raw == guard + raw + guard, f"DEFLATE mismatch for {len(raw)} bytes"
    assert block_types == {0, 1, 2}, block_types
    print("DEFLATE stored, fixed and dynamic blocks verified")


def check_pixels(reader, address, pixels, description):
    out = ctypes.create_string_buffer(len(pixels))
    reader.read_pixels(address, out, len(pixels))
    assert out.raw == pixels, description


def test_textures(reader):
    widths = set()
    for colours in (1, 2, 3, 5, 9, 17, 33, 65, 256):
        for size in (1, 17, 63, 227, 1023, 1024):
            raw = bytes(255 - i % colours for i in range(size))
            packed, offset, bits = assets.pack_texture(raw)
            widths.add(bits & 7)
            if bits and bits < 8:
                # The two-byte fetch of the last pixel needs a guard byte.
                assert len(packed) >= offset + (size - 1) * bits // 8 + 2
            ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
            address = (bits << 24) | (assets.ASSET_BASE + offset)
            check_pixels(reader, address, raw, (colours, size))
    # Adaptive layouts often win for seven-bit patterns. Force a plain
    # palette here so the widest direct lookup is always covered.
    raw = bytes(i % 65 for i in range(1023))
    packed, offset, bits = assets.pack_palette(raw)
    widths.add(bits)
    assert bits == 7
    ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
    check_pixels(reader, (bits << 24) | (assets.ASSET_BASE + offset), raw, "seven-bit palette")
    assert widths == set(range(8)), widths
    partial = bytes(255 if i % 32 >= 11 else i % 23 for i in range(32 * 23 + 5))
    packed, offset, bits = assets.pack_texture(partial)
    assert len(packed) < len(assets.pack_palette(partial)[0])
    ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
    check_pixels(reader, (bits << 24) | (assets.ASSET_BASE + offset), partial, "sheet edge")
    for colours in (3, 17, 256):
        # Repeat the left half, exercising both raw and indexed blocks.
        raw = bytes((x % 16 + y * 16) % colours for y in range(32) for x in range(32))
        packed, offset, bits = assets.pack_texture(raw)
        assert bits & 8 and len(packed) < len(assets.pack_palette(raw)[0])
        ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
        check_pixels(reader, (bits << 24) | (assets.ASSET_BASE + offset), raw, colours)
    for colours in (7, 255):
        # Empty rows, internal holes, asymmetric margins and a final lone pixel.
        raw = bytearray([255] * 1024)
        for y in range(1, 31):
            for x in range(y % 8, 24 + y % 7):
                if x != 12:
                    raw[y * 32 + x] = (y * 32 + x) % colours
        raw[-1] = 0
        packed, offset, bits = assets.pack_texture(bytes(raw))
        assert bits & 16 and len(packed) < len(assets.pack_palette(bytes(raw))[0])
        ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
        check_pixels(reader, (bits << 24) | (assets.ASSET_BASE + offset), bytes(raw), colours)
    for raw in (bytes([17]) * 1024, bytes(512) + bytes(range(256)) * 2):
        packed, offset, bits = assets.pack_scanlines(raw, len(raw))
        assert bits == 32
        ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
        check_pixels(reader, (bits << 24) | (assets.ASSET_BASE + offset), raw, "variable row widths")
    # Force both alternative layouts, including empty rows, eight-bit
    # indices, interior transparency and the last texel of the final row.
    for mode in (33, 34):
        raw = bytes([255]) * 128 + bytes(range(256)) + bytes([255]) * 608 + bytes(range(32))
        packed, offset, bits = assets.pack_scanlines(raw, len(raw), mode)
        assert bits == mode and len(packed) < len(raw)
        ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
        address = (bits << 24) | (assets.ASSET_BASE + offset)
        check_pixels(reader, address, raw, ("adaptive rows", mode))
        transposed = b"".join(raw[i::32] for i in range(32))
        check_pixels(reader, address | (64 << 24), transposed, ("transposed adaptive rows", mode))
    raw = bytes(255 if x < 20 else (x * y) % 31 for y in range(32) for x in range(32))
    transposed = b"".join(raw[i::32] for i in range(32))
    for data in (raw, transposed):
        packed, offset, bits = assets.pack_texture(data)
        ctypes.memmove(assets.ASSET_BASE, packed, len(packed))
        check_pixels(reader, (bits << 24) | (assets.ASSET_BASE + offset), data, "transpose")
    print("Texture widths 1–8, raw data, shared blocks, row spans and scanlines verified")


def test_geometry(reader):
    # Load a mixed RAM/flash map, then switch to a small map and a raw map.
    for count, sectors in ((3400, 1), (12, 1), (12, assets.MAX_SECTORS)):
        image = bytearray(16 + len(assets.FIELDS) * 4)
        struct.pack_into("<II", image, 0, 1, assets.ASSET_BASE + 16)

        def store(data):
            image.extend(bytes(-len(image) % 4))
            address = assets.ASSET_BASE + len(image)
            image.extend(data)
            return address

        level = {
            "edges": [(i, -i, 1, 1, 1, -1, 0, 0, 0, 0, 0, 0, 0, 0) for i in range(count)],
            "sectors": [(0, 0, 0, 64, 0, 0, 0, 128, 0, 1)] * (sectors - 1)
                       + [(0, count, 0, 64, 0, 0, 0, 128, 0, 1)],
            "spawns": [(1, 2, 0, 3, -14)],
        }
        if count == 12 and sectors == 1:
            # One reverse portal, a zero-length edge, a literal override and a
            # wrapped delta with an otherwise valid 16-bit vertex on each side.
            sectors = 2
            level["sectors"] = [(0, 6, 0, 64, 0, 0, 0, 128, 0, 1),
                                (6, 6, 0, 64, 0, 0, 0, 128, 0, 1)]
            for index, fields in ((0, (-32760, 2, 0, 0, 0, -1)),
                                  (1, (32760, 3, 3, 4, 5, 1)),
                                  (2, (11, 12, 1, 0, 13, -1)),
                                  (3, (31, 32, 4, 3, 5, 0)),
                                  (6, (32763, 7, -3, -4, 5, 0))):
                level["edges"][index] = fields + level["edges"][index][6:]
        header = dict(nsectors=sectors, nspawns=1)
        assets.store_geometry(level, header, store)
        assert bool(header["geometry"]) == (sectors <= 2)
        assert bool(header["edges"]) == (count == 3400 or sectors > 2)
        for i, key in enumerate(assets.FIELDS):
            struct.pack_into("<I", image, 16 + i * 4, header.get(key, 0))
        ctypes.memmove(assets.ASSET_BASE, bytes(image), len(image))
        expected = b"".join(assets.rows(fmt, level[key]) for key, fmt in
                            (("edges", "6h6H2h"), ("sectors", "2H2h3Hh2H"), ("spawns", "5h")))
        actual = ctypes.create_string_buffer(len(expected))
        reader.read_geometry(0, actual)
        assert actual.raw == expected
    print("Split, fully compressed and raw geometry verified")


def test_wad(reader, path):
    wad = path.read_bytes()
    lumps = assets.directory_entries(wad)
    remaining = [marker.decode() for marker in assets.map_names(lumps)]
    count = pixels = 0
    while remaining:
        names, blob = assets.pack_assets(wad, selected_maps=remaining)
        assert names and names == remaining[:len(names)]
        ctypes.memmove(assets.ASSET_BASE, blob, len(blob))
        for index, name in enumerate(names):
            level = assets.collect(wad, name.encode(), lumps)
            expected = b"".join(struct.pack("<" + fmt, *row)
                                for key, fmt in (("edges", "6h6H2h"), ("sectors", "2H2h3Hh2H"), ("spawns", "5h"))
                                for row in level[key])
            actual = ctypes.create_string_buffer(len(expected))
            reader.read_geometry(index, actual)
            assert actual.raw == expected, f"{name}: geometry mismatch"
            expected = assets.rows("2H", level["wall_sizes"])
            actual = ctypes.create_string_buffer(len(expected))
            reader.read_wall_sizes(actual, len(level["wall_sizes"]))
            assert actual.raw == expected, f"{name}: wall sizes mismatch"
            reader.draw_level()
            for tile, data in enumerate(level["tiles"]):
                address = reader.tile_address(index, tile)
                relative = tile - level["art"]
                if relative in (assets.ART_ANIM, assets.ART_FRAMES):
                    # Animation metadata and frame rectangles have direct byte readers.
                    assert address >> 24 == 0, (name, tile)
                check_pixels(reader, address, bytes(data), (name, tile))
                pixels += len(data)
        remaining = remaining[len(names):]
        count += len(names)
    assert count
    print(f"{path.name}: {count} maps, {pixels:,} texture and HUD bytes verified")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        decoder = build_decoder(Path(directory))
        test_effect_codes(decoder)
        test_inflate(decoder)
        if not decoder.reserve_flash(assets.STORAGE_START - assets.APP_START):
            sys.exit("Unable to reserve the GP-5 flash address range on this host")
        test_textures(decoder)
        test_geometry(decoder)
        for filename in sys.argv[1:]:
            test_wad(decoder, Path(filename))
