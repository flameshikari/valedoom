"""Exercise guitar input in the menu and game through the OpenGP5 simulator."""

import math
from pathlib import Path
import random
import re
import struct
import subprocess
import sys
import wave

root = Path("build/guitar")
root.mkdir(parents=True, exist_ok=True)
rate = 48000
pcm = bytearray()
random_source = random.Random(1)
events = ["0.001 foot"]


def phrase(hz, seconds, gain=0.16):
    for i in range(round(rate * seconds)):
        t = i / rate
        phase = 2 * math.pi * hz * t
        tone = math.sin(phase) + 0.6 * math.sin(2 * phase) + 0.21 * math.sin(3 * phase)
        envelope = min(1, t * 400) * math.exp(-t * 1.6)
        value = gain * envelope * tone + random_source.uniform(-0.0004, 0.0004)
        pcm.extend(struct.pack("<h", round(value * 32767)))


def shot(name):
    events.append(f"{len(pcm) / (2 * rate):.4f} shot {name}")


# The pedal buttons alone select Play. Movement, Use and Fire notes in the
# menu must neither select an entry nor carry a pending attack into the game.
phrase(0, 0.1)
for hz in (103.83, 116.54, 110.00, 130.81, 82.41):
    phrase(hz, 0.14)
    phrase(0, 0.08)
events.append(f"{len(pcm) / (2 * rate):.4f} para click")
phrase(0, 0.2)
shot("start")
phrase(110.00, 0.24, 0.04)  # soft A2, sixth string fret 5
phrase(0, 0.42)  # Let the camera settle after steps and drops.
shot("walked")
phrase(0, 0.18)
shot("stopped")
phrase(146.83, 0.24)
phrase(0, 0.12)
shot("back")
phrase(103.83, 0.25)
phrase(116.54, 0.3)  # change fret without a silent gap
phrase(138.59, 0.21)
phrase(155.56, 0.21)
phrase(130.81, 0.20)  # C3, fifth string fret 3
phrase(0, 0.12)
phrase(82.41, 0.5)  # held shot fires once
phrase(0, 0.12)
phrase(80.70, 0.18)  # slightly flat, second articulation
phrase(0, 0.12)
phrase(196.00, 0.5)  # open third string: run
phrase(0, 0.12)
phrase(261.63, 0.4)  # third string fret 5: cycle once
phrase(0, 0.12)
phrase(98.00, 0.22)  # G2 is unassigned
phrase(0, 0.12)
phrase(349.23, 0.3)  # unassigned F4
phrase(0, 0.18)
phrase(110.00, 0.09)  # still in the game
phrase(0, 0.12)
with wave.open(str(root / "notes.wav"), "wb") as w:
    w.setparams((1, 2, rate, 0, "NONE", ""))
    w.writeframes(pcm)
script = root / "shots.txt"
script.write_text("\n".join(events) + "\n")
result = subprocess.run(
    [
        sys.executable,
        "-S",  # Keep the simulator's raw PPM frames.
        sys.argv[1],
        ".",
        "--in",
        str(root / "notes.wav"),
        "--script",
        str(script),
        "--check",
        "--shots",
        str(root),
        "--out",
        str(root / "out.wav"),
    ],
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT,
    text=True,
)
print(result.stdout)
result.check_returncode()
notes = list(map(int, re.findall(r"guitar (\d+)", result.stdout)))
assert notes == [4, 5, 2, 3, 6, 7, 8, 1, 1, 9, 10, 4], notes


def screen(name):
    # Compare upper map geometry. Moving actors and the HUD can change at rest.
    raw = (root / (name + ".ppm")).read_bytes()
    return raw[-160*80*3:][:160*20*3]


assert screen("start") != screen("walked")
assert screen("walked") == screen("stopped")
print(
    "Guitar WAV: menu ignored plucks, ten game bindings, mute, unassigned pitches and repeated shots OK"
)
