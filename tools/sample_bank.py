"""Plan a shared GM sample bank after the last map and score have been packed.

A zone is eight semitones, except for individual percussion keys. Group neighbouring
zones first, then split the ones with the most transposition where space permits.
The size pass and real export use the same plan. All records are word-aligned.
"""
from collections import Counter
import hashlib
import struct

DRUM = 128
TABLE_SIZE = 129 * 4
SIGNATURE = 0x39445047  # Pedal bank, native 12 kHz plus 24/48 kHz corrections
WIDE_KIT = frozenset((38, 40, 42, 44, 46, 49, 51, 52, 53, 55, 57, 59, 81))

# Reference timing measured against note onsets, not MP3 file lengths.
# Identify the actual MUS score so other WADs using the same map names
# retain their own timing. Identical songs share the same clock.
_MIX_144 = frozenset("""
e684fee5 d9466d9a 4ce28929 181a0d51 2896bb27 f369257f 3118717c b1f950a7
0ad6b168 a374f52d 9e1d6796 b977e652 86be00a6 fa014d3e 253a97e4 a6f854bd
9766ca3d c52afc25 1675ca9b 18d376a2 8a856c8d b243dfb2 61c90d43
f14e4c02 ea18c836 b9304954 5a4cce0f
""".split())


def mix_clock(blob):
    digest = hashlib.sha256(blob).hexdigest()[:8]
    if digest == "8f4673a3":  # E1M1
        return 140918
    return 144000 if digest in _MIX_144 else 140000


# Makeup gain in dB before the music-only peak limiter. Identify scores
# by their MUS bytes, including repeats under different lump names.
_MIX_LEVEL = {
    "8f4673a3": 6.5, "e684fee5": 8.5, "d9466d9a": 4.0,
    "4ce28929": 8.0, "181a0d51": 9.5, "2896bb27": 6.0,
    "f369257f": 7.5, "3118717c": 8.5, "b1f950a7": 6.5,
}


def mix_settings(blob):
    """Clock (18 bits), Q8 gain (11 bits), cymbal trim (signed 3 bits)."""
    digest = hashlib.sha256(blob).hexdigest()[:8]
    db = _MIX_LEVEL.get(digest)
    kit = {"e684fee5": -1, "d9466d9a": 3}.get(digest, 0)
    gain = 0 if db is None else round(256 * 10**(db / 20))
    return mix_clock(blob) | (gain << 18) | ((kit & 7) << 29)


def count_notes(counts, events):
    for _, _, key, velocity, program in events:
        if key < 128 and velocity:
            counts.setdefault(program, Counter())[key] += 1


def _group(program, notes):
    keys = sorted(notes)
    hits = sum(notes.values())
    if program == DRUM:
        key = keys[0]
        # Longer tails on snares, rides, open hi-hats and crashes.
        low = 1040 if key in (35, 36, 38, 40, 42, 46, 49, 51, 57) else 512
        high = 6080 if key in (46, 49, 51, 52, 55, 57, 59) else 3120
        return program, (key,), key, low, high, hits
    root = round(sum(key*n for key, n in notes.items()) / hits)
    root = max(24, min(96, root))
    zones = tuple(sorted(set(key//8 for key in keys)))
    priority = program in (24, 28, 29, 30, 33, 34, 35, 38, 48, 52)
    low = 912 if priority else 512
    high = 3904 if priority else 2352
    return program, zones, root, low, high, hits


def plan(counts, budget):
    """Return zones, roots, exact lengths and total size excluding the top table."""
    overhead = sum(512 if p == DRUM else 64 for p in counts)
    groups = []
    splits = []
    for program, notes in sorted(counts.items()):
        if program == DRUM:
            groups.extend(_group(program, {k: v}) for k, v in sorted(notes.items()))
            continue
        grouped = _group(program, notes)
        groups.append(grouped)
        # Later split positions are considered only after their parent split.
        def split(g, keys):
            if len(g[1]) < 2:
                return
            # Weighted mean square pitch error, with a floor for rare notes.
            def error(items):
                weight = sum(n**.5 for n in items.values())
                centre = sum(k*n**.5 for k,n in items.items()) / weight
                return sum((k-centre)**2 * n**.5 for k,n in items.items())
            candidates = []
            for zone in g[1][1:]:
                a = {k:n for k,n in keys.items() if k//8 < zone}
                b = {k:n for k,n in keys.items() if k//8 >= zone}
                candidates.append((error(a) + error(b), zone, a, b))
            penalty, _, a, b = min(candidates)
            left, right = _group(program, a), _group(program, b)
            splits.append((error(keys) - penalty, g, left, right))
            split(left, a)
            split(right, b)
        split(grouped, notes)
    minimum = overhead + sum(g[3]+8 for g in groups)
    # Reserve some bytes for longer attacks and drum decays before adding roots.
    for benefit, parent, left, right in sorted(splits, reverse=True):
        cost = left[3] + right[3] + 8 - parent[3]
        if parent in groups and (minimum + cost) * 1.24 <= budget:
            groups.remove(parent)
            groups.extend((left, right))
            minimum += cost
    # Allocate in proportion to usage, with diminishing returns for very common
    # instruments. Keep a little headroom in the last flash sector.
    extra = max(0, (budget - minimum - 256) * 0.96)
    weights = [min(5.0, g[5]**0.21) * (1.3 if g[0] == DRUM else 1) for g in groups]
    sizes = [g[3] for g in groups]
    # Keep every selected pitch zone. Reserve up to half of the extra bytes
    # for higher-rate samples of the most frequent snares and cymbals.
    reserve = extra / 2
    kit = [i for i, g in enumerate(groups) if g[0] == DRUM and g[2] in WIDE_KIT]
    for i in sorted(kit, key=lambda i: -groups[i][5]):
        p, zones, key, low, _, hits = groups[i]
        short = key in (38, 40, 42, 44)
        cost = (2560 if short else 3840) - low
        if reserve < cost:
            continue
        reserve -= cost
        extra -= cost
        sizes[i] += cost
        weights[i] *= 3
        groups[i] = p, zones, key, low, 5280 if short else 10800, hits
    while extra >= 8 and sum(weights):
        unit = extra / sum(weights)
        before = extra
        for i, g in enumerate(groups):
            addition = min(g[4] - sizes[i], int(unit * weights[i]) & ~7)
            sizes[i] += addition
            extra -= addition
            if sizes[i] == g[4]:
                weights[i] = 0
        if before == extra:
            break
    patches = [(p, zones, root, frames) for (p, zones, root, *_), frames in zip(groups, sizes)]
    return patches, overhead + sum(n+8 for n in sizes)


def render(patches, store, renderer):
    programs = {}
    for program, zones, root, frames in patches:
        patch = renderer(program, root, frames)
        if len(patch) != frames + 8 or struct.unpack_from("<H", patch)[0] != frames or patch[4] != root:
            raise ValueError(f"Bad GM sample for program {program}, key {root}")
        address = store(patch)
        if program not in programs:
            programs[program] = [0] * (128 if program == DRUM else 16)
        for zone in zones:
            programs[program][zone] = address
    table = [0] * 129
    for program, zones in programs.items():
        table[program] = store(struct.pack(f"<{len(zones)}I", *zones))
    return struct.pack("<129I", *table)
