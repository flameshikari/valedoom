"""Pack the level's MUS or MIDI score and DMX samples for the control processor."""

from functools import lru_cache
import io
import math
import struct


def byte(f):
    b = f.read(1)
    if not b:
        raise ValueError("Incomplete score event")
    return b[0]


def varint(f):
    value = 0
    for _ in range(5):
        n = byte(f)
        value = (value << 7) + (n & 127)
        if n < 128:
            return value
    raise ValueError("Invalid variable length integer")


def mus(blob, raw=False):
    size, offset = struct.unpack_from("<HH", blob, 4)
    f = io.BytesIO(blob[offset : offset + size])
    velocities = [100] * 16
    tick = 0
    while True:
        command = byte(f)
        ch = command & 15
        kind = (command >> 4) & 7
        # MUS reserves 15 for drums. Swap with MIDI's percussion channel.
        channel = 9 if ch == 15 else 15 if ch == 9 else ch
        if kind == 6:
            yield tick, "end", 0, 0, 0
            return
        a = byte(f)
        if raw:
            controllers = (0, 0, 1, 7, 10, 11, 91, 93, 64, 67, 120, 123, 126, 127, 121)
            if kind == 0:
                msg = [128 + channel, a, 0]
            elif kind == 1:
                if a & 128:
                    velocities[ch] = byte(f)
                msg = [144 + channel, a & 127, velocities[ch]]
            elif kind == 2:
                msg = [224 + channel, (a & 1) << 6, a >> 1]
            elif kind in (3, 4) and a < len(controllers):
                value = byte(f) if kind == 4 else 0
                msg = [192 + channel, value] if kind == 4 and a == 0 else [176 + channel, controllers[a], value]
            else:
                raise ValueError("Invalid MUS controller")
            yield tick, "raw", 0, msg, 0
        elif kind == 0:
            yield tick, "off", channel, a, 0
        elif kind == 1:
            if a & 128:
                velocities[ch] = byte(f)
            yield tick, "on", channel, a & 127, velocities[ch]
        elif kind == 2:
            yield tick, "bend", channel, a >> 1, 0
        elif kind == 3 and a in (10, 11):
            yield tick, "clear", channel, 0, 0
        elif kind == 4:
            b = byte(f)
            if a in (0, 2, 3):
                yield tick, ("program", None, "modulation", "volume")[a], channel, b, 0
        elif kind not in (2, 3):
            raise ValueError(f"Unknown MUS event {kind}")
        if command & 128:
            tick += varint(f)


def midi(blob, raw=False):
    header, fmt, tracks, division = struct.unpack_from(">IHHH", blob, 4)
    if fmt > 1 or not 0 < division < 32768:
        raise ValueError("Expected synchronous MIDI with PPQN timing")
    pos = 8 + header
    events = []
    for _ in range(tracks):
        tag, size = struct.unpack_from(">4sI", blob, pos)
        if tag != b"MTrk":
            raise ValueError("Missing MIDI track")
        f = io.BytesIO(blob[pos + 8 : pos + 8 + size])
        pos += size + 8
        tick = status = 0
        while f.tell() < size:
            tick += varint(f)
            code = byte(f)
            if code < 128:
                if not status:
                    raise ValueError("Missing MIDI running status")
                f.seek(-1, 1)
                code = status
            if code == 255:
                kind = byte(f)
                payload = f.read(varint(f))
                if kind == 81:
                    events.append((tick, "tempo", 0, int.from_bytes(payload, "big"), 0))
                if kind == 47:
                    events.append((tick, "end", 0, 0, 0))
                    break
            elif code in (240, 247):
                payload = f.read(varint(f))
                if raw:
                    events.append((tick, "raw", 0, ([240] if code == 240 else []) + list(payload), 0))
                status = 0
            elif 128 <= code < 240:
                status = code
                typ, ch = code >> 4, code & 15
                a = byte(f)
                b = 0 if typ in (12, 13) else byte(f)
                if raw:
                    events.append((tick, "raw", 0, [code, a] if typ in (12, 13) else [code, a, b], 0))
                elif typ in (8, 9):
                    events.append((tick, "on" if typ == 9 and b else "off", ch, a, b))
                elif typ == 14:
                    events.append((tick, "bend", ch, b, 0))
                elif typ == 12:
                    events.append((tick, "program", ch, a, 0))
                elif typ == 11 and a in (1, 7):
                    events.append((tick, "modulation" if a == 1 else "volume", ch, b, 0))
                elif typ == 11 and a in (120, 123):
                    events.append((tick, "clear", ch, 0, 0))
            else:
                raise ValueError(f"Unknown MIDI status {code}")
    tempo = 500000
    prev = elapsed = 0
    for tick, kind, ch, a, b in sorted(events, key=lambda e: e[0]):
        elapsed += (tick - prev) * tempo
        prev = tick
        if kind == "tempo":
            tempo = a
        else:
            yield round(elapsed * 140 / (division * 1000000)), kind, ch, a, b


def opl_bank(genmidi):
    """Return only the 175 instrument definitions, excluding the name table."""
    end = 8 + 175 * 36
    if len(genmidi) < end or bytes(genmidi[:8]) != b"#OPL_II#":
        return b""
    return bytes(genmidi[8:end])


def instruments(bank, events):
    """A single-voice GENMIDI patch doesn't need the second operator pair."""
    if bank:
        for index in sorted({tone for _, _, key, vel, tone in events if key < 128 and vel}):
            start = index * 36
            yield index, bank[start:start + (36 if bank[start] & 4 else 20)]


def music_score(blob, sampled=False, fm=False):
    blob = bytes(blob)
    if blob.startswith(b"MUS\x1a"):
        events = mus(blob)
    elif blob.startswith(b"MThd"):
        events = midi(blob)
    else:
        raise ValueError("Unsupported score format")
    program, volume = [0] * 16, [100] * 16
    controls = {"bend": (129, [64] * 16), "volume": (130, volume)}
    if sampled and not fm:
        controls["modulation"] = (131, [0] * 16)
    score = []
    end = last = last_original = 0
    for tick, kind, ch, a, b in events:
        end = max(tick, end)
        if kind == "end":
            continue
        if not 0 <= a <= 127 or not 0 <= b <= 127:
            raise ValueError("Invalid MIDI event")
        if kind == "program":
            program[ch] = a
            continue
        if kind in controls:
            key, controller = controls[kind]
            if controller[ch] == a:
                continue
            controller[ch] = a
            if not (fm or sampled):
                continue
            velocity, tone = a, 0
        elif kind in ("off", "on", "clear"):
            key = 128 if kind == "clear" else a
            if fm:
                if ch == 9 and key != 128 and not 35 <= key <= 81:
                    continue
                velocity = b if kind == "on" else 0
                tone = (128 + key - 35 if ch == 9 else program[ch]) if velocity else 0
            elif sampled:
                tone = 128 if ch == 9 else program[ch]
                velocity = b if kind == "on" else 0
            else:
                tone = 4 if ch == 9 else (program[ch] // 8) % 4
                velocity = max(1, b * volume[ch] // 127) if kind == "on" and volume[ch] else 0
        else:
            continue
        # Keep the original loop boundary even when the last event is a
        # discarded note-off or a modulation change exactly at the end.
        if key != 131:
            last_original = tick
        if sampled and not fm and ch == 9 and key < 128 and not velocity:
            # One-shot percussion ends naturally or is choked by a new hit.
            continue
        if tick - last > 65535:
            raise ValueError("Score rest exceeds supported duration")
        score.append((tick - last, ch, key, velocity, tone))
        last = tick
    if not score or not end:
        raise ValueError("Empty level music")
    tail = end - last + (end == last_original)
    if tail > 65535:
        raise ValueError("Score ending exceeds supported duration")
    score.append((tail, 255, 0, 0, 0))

    return score, end


def pack_score(events):
    """Delta/channel byte, then key-off, key-on + velocity + patch, or control.

    The high bit of the second data byte distinguishes controls from velocity.
    A long pause uses one extra byte, or three for rests of 270 ticks or more.
    """
    data = bytearray()
    for delay, channel, key, velocity, tone in events:
        data.append((min(delay, 15) << 4) | (channel & 15))
        if delay >= 15:
            data.append(min(delay - 15, 255))
            if delay >= 270:
                data.extend(struct.pack("<H", delay))
        if channel == 255 or key >= 128:
            data.extend((128 | velocity, 255 if channel == 255 else key))
        elif velocity:
            data.extend((128 | key, velocity, tone))
        else:
            data.append(key)
    return bytes(data)


def pitch_table():
    return [round(2**32 * 440 * 2 ** ((n - 69) / 12) / 11025) % 2**32 for n in range(128)]


def sine_table():
    return [round(127 * math.sin(2 * math.pi * i / 256)) for i in range(256)]


# Index order matches enum Effect. Only include voices for types on this map.
HUMANS = {3004, 9, 65}
DEMONS = {3002, 58}
CASTERS = {3001, 3003, 69, 3005}
# Extra families use alternate playback rates on these samples. Keep this
# mapping in sync with monster_voice so single-map builds include each cue.
VOICE_FAMILIES = {
    3006: 3002, 16: 3003, 7: 65, 64: 3001, 66: 69, 67: 3003, 68: 3005,
    71: 3005, 84: 65, 72: 3004, 88: 3004,
}
VOICES = (
    ("POSIT1", HUMANS), ("BGSIT1", {3001}), ("SGTSIT", DEMONS), ("CACSIT", {3005}),
    ("BRSSIT", {3003}), ("KNTSIT", {69}), ("BGDTH1", {3001}), ("SGTDTH", DEMONS),
    ("CACDTH", {3005}), ("BRSDTH", {3003}), ("KNTDTH", {69}), ("POPAIN", HUMANS | {3001}),
    ("DMPAIN", DEMONS | (CASTERS - {3001})), ("FIRSHT", CASTERS), ("FIRXPL", CASTERS | {-2004}),
    ("SGTATK", DEMONS), ("CLAW", {3001, 3003, 69, 68, 71}),
    ("OOF", None), ("TELEPT", {-14}),
    ("GETPOW", {-83, -2013, -2022, -2023, -2024, -2025, -2026, -2045}),
    ("BDCLS", None), ("STNMOV", None), ("PLASMA", None), ("SAWIDL", None),
    ("DSHTGN", None), ("SWTCHX", None), ("PSTOP", None),
    ("HOOF", {16}), ("SKESWG", {66}), ("RLAUNC", None), ("DBLOAD", None),
)


@lru_cache(maxsize=48)
def dmx(raw):
    fmt, rate, length = struct.unpack_from("<HHI", raw)
    if fmt != 3 or not 4000 <= rate <= 44100 or not 32 < length <= len(raw) - 8:
        raise ValueError("Invalid DMX sample")
    pcm = raw[24 : 8 + length - 16]
    if rate == 11025:
        return tuple(v - 128 for v in pcm)
    samples = []
    for i in range(len(pcm) * 11025 // rate):
        start = i * rate // 11025
        stop = min(len(pcm), max(start + 1, (i + 1) * rate // 11025))
        samples.append(sum(pcm[start:stop]) // (stop - start) - 128)
    return tuple(samples)


# IMA ADPCM. Each effect starts with a fresh decoder.
STEPS = (7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767)


def _effect_cdf(counts):
    """Allocate 256 rANS slots. Each of the 16 symbols needs at least one."""
    total = sum(counts)
    if not total:
        return list(range(0, 257, 16))
    widths = [max(1, round(256 * count / total)) for count in counts]
    while sum(widths) != 256:
        step = 1 if sum(widths) < 256 else -1
        # Adjust the slot with the smallest coding penalty.
        best = max((count * math.log2((w + step) / w), k)
                   for k, (count, w) in enumerate(zip(counts, widths)) if w + step > 0)
        widths[best[1]] += step
    limits = [0]
    for width in widths:
        limits.append(limits[-1] + width)
    return limits


@lru_cache(maxsize=48)
def pack_effect(samples):
    """Preserve each IMA code with a byte-renormalized rANS stream.

    Four small distributions model whether the previous step was large
    and whether it moved the predictor toward or away from zero. The
    decoder already has both values, so no context flags go into flash.
    """
    histograms = [[0] * 16 for _ in range(4)]
    symbols = bytearray()
    predictor = index = previous = 0
    for sample in samples:
        step = STEPS[index]
        diff = sample * 256 - predictor
        code = min(7, abs(diff) * 4 // step)
        context = 2 * ((previous & 7) > 1) + ((previous >> 3) ^ (predictor < 0))
        nibble = code | (8 if diff < 0 else 0)
        # Samples lie on a multiple-of-256 grid. When the quantizer bins
        # are narrower than the grid, skip unreachable magnitude codes.
        # Rank the first grid point in the bin, even for saturated code 7.
        rank = code
        if step < 1024:
            first = (predictor - 1) % 256 + 1 if diff < 0 else (-predictor) % 256
            rank = (code * step - 4 * first + 1023) // 1024
        symbol = rank | ((nibble ^ previous) & 8)
        histograms[context][symbol] += 1
        symbols.append(context * 16 + symbol)
        previous = nibble
        delta = (step >> 3) + (step if code & 4 else 0) + (step >> 1 if code & 2 else 0) + (step >> 2 if code & 1 else 0)
        predictor = max(-32768, min(32767, predictor + (-delta if diff < 0 else delta)))
        index = max(0, min(88, index + (-1,-1,-1,-1,2,4,6,8)[code]))

    tables = [_effect_cdf(histogram) for histogram in histograms]
    # Encoding backwards lets the audio interrupt decode forwards. Only the
    # 15 interior CDF boundaries need to be stored for each context.
    state = 1 << 16
    output = bytearray()
    for packed in reversed(symbols):
        cdf = tables[packed >> 4]
        symbol = packed & 15
        low = cdf[symbol]
        width = cdf[symbol + 1] - low
        if state >= width << 16:
            output.append(state & 255)
            state >>= 8
        state = (state // width << 8) + state % width + low
    header = bytes(bound for cdf in tables for bound in cdf[1:-1])
    return header + state.to_bytes(3, "little") + bytes(reversed(output))


def collect(data, music, sampled=False, kinds=None):
    bank = b"" if sampled else opl_bank(data.get(b"GENMIDI", b""))
    score, end = music_score(data[music], sampled, fm=bool(bank))
    names = "PISTOL DOROPN PODTH1 PLPAIN PLDETH SWTCHN SHOTGN BAREXP ITEMUP PUNCH".split()
    if kinds is not None:
        kinds = set(kinds) | {VOICE_FAMILIES[k] for k in kinds if k in VOICE_FAMILIES}
    sounds = []
    for name, needed in [(n, None) for n in names] + list(VOICES):
        lump = b"DS" + name.encode()
        raw = data.get(lump)
        if needed and kinds is not None and not kinds.intersection(needed):
            raw = None
        sounds.append((lump.decode().lower(), dmx(bytes(raw)) if raw else ()))
    print(f"{music.decode()}: {end / 140:.1f} s, {len(score) - 1} events")
    return dict(
        score=score,
        sounds=sounds,
        bank=bank,
        pitch=pitch_table(),
        sine=sine_table(),
    )


def emit(audio, out):
    def array(decl, values, width=48):
        print(f"static const {decl} = {{", file=out)
        for i in range(0, len(values), width):
            print(",".join(str(v) for v in values[i : i + width]) + ",", file=out)
        print("};", file=out)

    if audio["bank"]:
        patches = ["0"] * 175
        for index, patch in instruments(audio["bank"], audio["score"]):
            patches[index] = f"patch_{index}"
            array(f"uint8_t patch_{index}[]", patch)
        array("uint8_t *const opl_patches[175]", patches, 16)
        print("#define FM_BANK opl_patches", file=out)
    array("uint8_t score[]", pack_score(audio["score"]))
    array("uint32_t pitch_step[128]", audio["pitch"])
    array("int8_t sine[256]", audio["sine"])
    sounds = []
    for symbol, samples in audio["sounds"]:
        if not samples:
            sounds.append("{0,0}")
            continue
        array(f"int8_t {symbol}[]", samples)
        sounds.append("{" + symbol + ",sizeof(" + symbol + ")}")
    array("Sound sounds[]", sounds, 1)
