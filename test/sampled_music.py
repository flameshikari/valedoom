"""Platform-independent size and lookup tests for sampled campaigns."""
import random
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import sample_bank as bank
from game_audio import music_score, pack_score, pitch_table, sine_table
import web_assets


class SampleBankTest(unittest.TestCase):
    def test_mix_settings_pack_independent_fields(self):
        for digest, clock, level, kit in [("8f4673a3", 140918, 6.5, 0),
                                          ("e684fee5", 144000, 8.5, -1),
                                          ("d9466d9a", 144000, 4.0, 3)]:
            with self.subTest(digest=digest), patch.object(bank.hashlib, "sha256") as sha:
                sha.return_value.hexdigest.return_value = digest + "0" * 56
                settings = bank.mix_settings(b"test")
                self.assertEqual(settings & 0x3ffff, clock)
                self.assertEqual((settings >> 18) & 0x7ff, round(256 * 10**(level / 20)))
                self.assertEqual(struct.unpack("<i", struct.pack("<I", settings))[0] >> 29, kit)

    def test_mix_uses_an_independent_clock(self):
        body = bytes([0x90, 60 | 128, 112, 0x81, 16, 0x80, 60, 0, 0x60])
        song = struct.pack("<4s6H", b"MUS\x1a", len(body), 16, 1, 0, 0, 0) + body
        self.assertEqual(bank.mix_clock(song), 140000)

        def capture(program, root, frames):
            return struct.pack("<HHBBH", frames, 0, root, 0, 123) + bytes(frames)

        with patch.object(bank, "mix_clock", return_value=144000):
            genmidi = b"#OPL_II#" + bytes(175 * 36)
            fm, original = web_assets.player_data(song, genmidi)
            sampled, length = web_assets.player_data(song, b"", capture)
            self.assertEqual(web_assets.player_data(song, genmidi, capture), (sampled, length))
        self.assertEqual(length, 48000)
        self.assertEqual(original, round(144 * 11025 / 140))
        self.assertEqual(struct.unpack_from("<I", fm)[0], web_assets.FM_SIGNATURE)
        self.assertEqual(struct.unpack_from("<I", sampled)[0], 0x39445047)
        self.assertEqual(struct.unpack_from("<I", sampled, web_assets.FIELDS.index("pitch_step") * 4)[0], 144000)

    def test_program_controls(self):
        # MUS program, volume, bend, note, key-off, end.
        body = bytes([0x40, 0, 29, 0x40, 3, 86, 0x20, 200,
                      0x90, 60 | 128, 112, 1, 0x80, 60, 2, 0x60])
        data = struct.pack("<4s6H", b"MUS\x1a", len(body), 16, 1, 0, 0, 0) + body
        events, duration = music_score(data, sampled=True)
        self.assertEqual(duration, 3)
        self.assertEqual(events[:4], [(0, 0, 130, 86, 0), (0, 0, 129, 100, 0),
                                     (0, 0, 60, 112, 29), (1, 0, 60, 0, 29)])
        counts = {}
        bank.count_notes(counts, events)
        self.assertEqual(counts, {29: {60: 1}})

    def test_modulation_and_one_shot_drums(self):
        # A dropped drum release between controllers carries its delay forward.
        # The second release is exactly at the loop point. Keep the final tick.
        body = bytes([0x1f, 42 | 128, 112, 0xc2, 2, 21, 4,
                      0x8f, 42, 2, 0xc2, 2, 22, 1, 0xc2, 2, 0, 2,
                      0x3f, 10, 0x9f, 46, 3, 0x0f, 46, 0x60])
        song = struct.pack("<4s6H", b"MUS\x1a", len(body), 16, 1, 0, 0, 0) + body
        events, duration = music_score(song, sampled=True)
        self.assertEqual(duration, 12)
        self.assertEqual(events, [
            (0, 9, 42, 112, 128), (0, 2, 131, 21, 0), (6, 2, 131, 22, 0),
            (1, 2, 131, 0, 0), (2, 9, 128, 0, 128), (0, 9, 46, 112, 128),
            (4, 255, 0, 0, 0),
        ])
        self.assertEqual(pack_score(events[1:3]), bytes([2, 149, 131, 0x62, 150, 131]))
        for fm in (False, True):
            legacy, _ = music_score(song, fm=fm)
            self.assertNotIn(131, [e[2] for e in legacy])
            self.assertIn((4, 9, 42, 0, 0 if fm else 4), legacy)
            self.assertEqual(sum(e[0] for e in events), sum(e[0] for e in legacy))

    def test_midi_modulation(self):
        # PPQN 70 at the default tempo produces 140 ticks/s. Use running status.
        track = bytes([0, 0xb3, 1, 127, 2, 1, 127, 3, 1, 1, 2, 1, 0, 1, 0xff, 47, 0])
        song = struct.pack(">4sIHHH4sI", b"MThd", 6, 0, 1, 70, b"MTrk", len(track)) + track
        events, duration = music_score(song, sampled=True)
        self.assertEqual(duration, 8)
        self.assertEqual(events, [(0, 3, 131, 127, 0), (5, 3, 131, 1, 0),
                                  (2, 3, 131, 0, 0), (1, 255, 0, 0, 0)])

    def test_intermission(self):
        def song(program):
            body = bytes([0x40, 0, program, 0x90, 60 | 128, 112, 80, 0x80, 60, 2, 0x60])
            return struct.pack("<4s6H", b"MUS\x1a", len(body), 16, 1, 0, 0, 0) + body

        def sample(program, root, frames):
            return struct.pack("<HHBBH", frames, 0, root, 0, 123) + bytes(frames)

        def record(name, score, budget):
            self.assertEqual(score, song(5))
            return bytes(16)

        def level(wad, marker, lumps, sampled):
            events, _ = music_score(song(5), sampled=sampled, fm=not sampled)
            audio = dict(score=events, pitch=pitch_table(), sine=sine_table(), sounds=[("test", [1])])
            return dict(music_lump=track, audio=audio, art=0, start=(0, 0, 0, 0), fireballs=(0, 0),
                        sectors=[(0,)*10], edges=[], spawns=[], tiles=[marker, marker], colors=[], wall_sizes=[])

        def word(address):
            return struct.unpack_from("<I", image, address - web_assets.ASSET_BASE)[0]

        def field(address, name):
            return word(address + web_assets.FIELDS.index(name)*4)

        for marker, track, inter in [(b"E1M1", b"D_E1M1", b"D_INTER"), (b"MAP01", b"D_RUNNIN", b"D_DM2INT")]:
            lumps = [(marker, b""), (b"GENMIDI", b"#OPL_II#" + bytes(175*36)), (track, song(5)), (inter, song(41))]
            with patch.object(web_assets, "directory_entries", return_value=lumps), patch.object(web_assets, "collect", level):
                for full in (False, True):
                    for mode in ("bank", "fm", "recording", "recording without bank"):
                        with self.subTest(marker=marker, full=full, mode=mode):
                            sampled = mode in ("bank", "recording")
                            recorded = mode.startswith("recording")
                            options = dict(full_soundtrack=full,
                                           render_patch=sample if sampled else None,
                                           render_music=record if recorded else None)
                            _, image = web_assets.pack_assets(b"", **options)
                            first, header = word(web_assets.ASSET_BASE+4), word(web_assets.ASSET_BASE+8)
                            self.assertEqual(field(header, "sounds"), field(first, "sounds"))
                            self.assertEqual(field(first, "song_count"), 2 if full else 0)
                            jukebox = field(first, "jukebox")
                            if full:
                                self.assertEqual((word(jukebox), word(jukebox+4)), (first, header))
                            else:
                                self.assertEqual(jukebox, 0)
                            fm = not sampled and (not recorded or full)
                            expected = bank.SIGNATURE if sampled else web_assets.FM_SIGNATURE if fm else 0x32445047
                            self.assertEqual(field(first, "signature"), web_assets.RECORDING_SIGNATURE if recorded else expected)
                            self.assertEqual(field(header, "signature"), expected)
                            if sampled:
                                self.assertEqual(field(header, "pitch_step"), bank.mix_settings(song(41)))
                            if sampled or fm:
                                table = word(header + len(web_assets.FIELDS)*4)
                                self.assertTrue(word(table + 41*4))  # Only the intermission uses this patch.
                            events, _ = music_score(song(41), sampled=sampled, fm=fm)
                            raw = pack_score(events)
                            packed = field(header, "packed_score")
                            data = image[(packed or field(header, "score"))-web_assets.ASSET_BASE:]
                            self.assertEqual(zlib.decompress(data, -15) if packed else data[:len(raw)], raw)

                # With two selected maps and room for just one, the pointer
                # still follows the actual count. Missing music gives null.
                lumps.append((b"E1M2" if marker == b"E1M1" else b"MAP02", b""))
                sizes = []
                web_assets.pack_assets(b"", measure=lambda _, size, *_args: sizes.append(size))
                with patch.object(web_assets, "STORAGE_START", web_assets.APP_START + sizes[0]):
                    names, image = web_assets.pack_assets(b"")
                    self.assertEqual(names, [marker.decode()])
                    base = web_assets.ASSET_BASE
                    self.assertEqual(base + len(image), web_assets.APP_START + sizes[0])
                    directory = word(base + 12)
                    self.assertEqual(directory + 4, base + len(image))
                    self.assertTrue(image.startswith(marker, word(directory) - base))
                    ids = field(word(base + 4), "tiles") - base
                    self.assertEqual(struct.unpack_from("<HH", image, ids), (0, 0))
                    self.assertEqual(field(word(web_assets.ASSET_BASE+8), "signature"), web_assets.FM_SIGNATURE)
                lumps.remove((inter, song(41)))
                _, image = web_assets.pack_assets(b"")
                self.assertEqual(word(web_assets.ASSET_BASE+12), 0)

    def test_budget_and_zones(self):
        rnd = random.Random(226)
        events = [(1, 0, rnd.randrange(28, 89), 100, rnd.randrange(50)) for _ in range(1200)]
        events.extend((0, 9, key, 100, 128) for key in range(35, 87))
        counts = {}
        bank.count_notes(counts, events)
        sizes = []
        for budget in (0, 96000, 185000, 1_000_000):
            patches, cost = bank.plan(counts, budget)
            self.assertTrue(all(frames % 8 == 0 for _, _, _, frames in patches))
            if budget == 1_000_000:
                self.assertTrue(all(frames >= 2560 for program, _, key, frames in patches
                                    if program == bank.DRUM and key in bank.WIDE_KIT))
            blob = bytearray(b"NONE")

            def store(record):
                address = len(blob)
                self.assertEqual(address % 4, 0)
                blob.extend(record)
                return address

            def sample(program, root, frames):
                return struct.pack("<HHBBH", frames, 0, root, program, 1) + bytes(frames)

            table = struct.unpack("<129I", bank.render(patches, store, sample))
            self.assertEqual(cost, len(blob) - 4)
            if budget:
                self.assertLessEqual(cost, budget)
            sizes.append(cost)
            for _, _, key, _, program in events:
                zone = key if program == 128 else key//8
                pointer, = struct.unpack_from("<I", blob, table[program] + 4*zone)
                self.assertGreater(pointer, 0)
                self.assertEqual(blob[pointer+5], program)
                if program == 128:
                    self.assertEqual(blob[pointer+4], key)
        self.assertEqual(sizes, sorted(sizes))


if __name__ == "__main__":
    unittest.main()
