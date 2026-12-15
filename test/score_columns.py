"""Run both score layouts through the firmware reader, optionally on local IWADs.

python3 test/score_columns.py [/path/to/DOOM.WAD /path/to/DOOM2.WAD]
"""

import ctypes
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from game_audio import music_score, pack_score
from web_assets import deflate, directory_entries, score_columns

ROOT = Path(__file__).resolve().parents[1]

# Only the score buffer and layout flag are selected by the harness. Use
# the real DEFLATE decoder, rewind and event readers in both modes.
AUDIO = """
static int use_columns;
#define COLUMN_SCORE use_columns
static const uint8_t *score;
static const uint32_t pitch_step[128];
static const int8_t sine[256];
static const Sound sounds[EFFECT_COUNT];
"""

READER = r"""
#include "nds32/game_audio.c"
#include "nds32/packed.h"

int verify(const uint8_t *src, uint8_t *buf, unsigned length, int columns,
           const uint8_t *expected, unsigned count)
{
    inflate_asset(buf, src);
    score = buf;
    use_columns = columns;
    for (unsigned loop = 0; loop < 2; loop++) {
        rewind_score();
        for (unsigned i = 0; i < count; i++) {
            if (i) read_event();
            const uint8_t *e = expected + i * 6;
            if (ticks_left != (unsigned)(e[0] | e[1] << 8) ||
                next_event.channel != e[2] || next_event.key != e[3] ||
                next_event.velocity != e[4]) return i + 1;
            /* Only note-on events carry a patch byte. */
            if (e[3] < 128 && e[4] && next_event.timbre != e[5]) return i + 1;
        }
        if (!columns) {
            if (event_index != length) return -1;
        } else {
            const uint8_t *end = buf + 8;
            for (int i = 0; i < 4; i++) {
                end += buf[2*i] | buf[2*i+1] << 8;
                if (streams[i] != end) return -2;
            }
            if (streams[4] != buf + length) return -3;
        }
    }
    return 0;
}
"""


def build_reader(tmp):
    shutil.copytree(ROOT / "nds32", tmp / "nds32")
    (tmp / "build").mkdir()
    (tmp / "build/audio.inc").write_text(AUDIO)
    (tmp / "reader.c").write_text(READER)
    subprocess.run(["cc", "-std=c99", "-O2", "-fPIC", "-shared", "reader.c", "-o", "reader.so"],
                   cwd=tmp, check=True)
    return ctypes.CDLL(str(tmp / "reader.so"))


def check(reader, name, events):
    row = struct.Struct("<HBBBB")
    expected = b"".join(row.pack(delay, ch, 255 if ch == 255 else key, velocity, tone)
                        for delay, ch, key, velocity, tone in events)
    for columns, encode in enumerate((pack_score, score_columns)):
        raw = encode(events)
        guard = b"\xa5" * 16
        buf = ctypes.create_string_buffer(guard + bytes(len(raw)) + guard)
        result = reader.verify(deflate(raw), ctypes.byref(buf, len(guard)), len(raw), columns,
                               expected, len(events))
        assert not result, (name, encode.__name__, result)
        assert buf.raw[:-1] == guard + raw + guard


def check_midi(reader):
    # At 70 PPQN and default tempo each MIDI tick is one engine tick.
    track = bytes.fromhex("""
        00 cf 7f      00 9f 7f 7f     0e bf 01 7f    0f 07 00
        82 0d ef 00 7f    82 0e 8f 7f 00    00 99 23 40
        00 b9 7b 00   83 ff 7f ff 2f 00
    """)
    midi = struct.pack(">4sIHHH4sI", b"MThd", 6, 0, 1, 70, b"MTrk", len(track)) + track
    events, _ = music_score(midi, sampled=True)
    assert [row[0] for row in events] == [0, 14, 15, 269, 270, 0, 0, 65535]
    assert [row[2] for row in events] == [127, 131, 130, 129, 127, 35, 128, 0]
    check(reader, "MIDI controls and rests", events)
    print("MIDI controls, rests up to 65535 ticks and score rewinds verified")


def check_wad(reader, path):
    tracks = total = 0
    for name, blob in directory_entries(path.read_bytes()):
        if not name.startswith(b"D_") or bytes(blob[:4]) not in (b"MUS\x1a", b"MThd"):
            continue
        tracks += 1
        for sampled in (False, True):
            events, _ = music_score(blob, sampled=sampled, fm=not sampled)
            check(reader, (name, sampled), events)
            total += len(events)
    assert tracks, path
    print(f"{path.name}: {tracks} tracks, {total:,} FM and sampled events in both layouts verified")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        decoder = build_reader(Path(directory))
        check_midi(decoder)
        for arg in sys.argv[1:]:
            check_wad(decoder, Path(arg))
