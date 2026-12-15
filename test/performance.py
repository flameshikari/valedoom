"""Feed artificial plucks and a bend to both processors. No microphone or USB."""
import math
from pathlib import Path
import struct
import subprocess
import sys
import wave

base = Path("build/performance")
base.mkdir(exist_ok=True, parents=True)
rate = 48000
signal = bytearray(rate * 2 * 10)


def pluck(start, key, seconds, gain, bend=0):
    phase = 0.
    for i in range(round(seconds * rate)):
        t = i / rate
        slide = min(1., max(0., (t - .12) / .32))
        cents = bend * slide + .15 * bend * slide * math.sin(t * math.tau * 5)
        phase += math.tau * 440 * 2 ** ((key - 69 + cents / 100) / 12) / rate
        pick = min(1., t * 600, (seconds - t) * 90)
        tone = math.sin(phase) + .4 * math.exp(-t) * math.sin(2 * phase)
        tone += .27 * math.exp(-3*t) * math.sin(3*phase) + .14 * math.exp(-9*t)*math.sin(5*phase)
        sample = round(32767 * gain * pick * math.exp(-1.5*t) * tone)
        struct.pack_into("<h", signal, (round(start * rate) + i) * 2, sample)


for j, note in enumerate((45, 45, 48, 45, 52, 50, 45, 43)):
    pluck(.35 + .35*j, note, .17 if j % 3 == 0 else .30, .024)
pluck(3.2, 45, .90, .021, 100)
pluck(4.6, 40, .7, .04)
pluck(5.4, 45, .6, .04)
for j, note in enumerate((57, 60, 64, 67)):
    pluck(6.6 + j * .28, note, .22, .05)
pluck(7.8, 67, 1.4, .06, 200)
with wave.open(str(base / "dry.wav"), "wb") as w:
    w.setparams((1, 2, rate, 0, "NONE", ""))
    w.writeframes(signal)
script = base / "controls.txt"
script.write_text("""0.01 para turn 3
0.02 para click
0.03 para turn 1
0.04 para click
0.06 para click
0.09 para turn 2
0.14 para click
0.60 shot foundry
4.20 foot
4.30 para turn -1
4.35 shot guitar
4.40 para click
4.95 shot tuner
6.10 foot
6.15 para turn 1
6.20 para click
8.50 shot effects
9.50 foot
9.60 foot
9.80 shot silent
""")
subprocess.run([sys.executable, "-S", sys.argv[1], ".", "--script", script, "--check",
                "--shots", str(base), "--in", str(base / "dry.wav"),
                "--out", str(base / "performance.wav")], check=True)
with wave.open(str(base / "performance.wav"), "rb") as w:
    assert w.getframerate() == rate and w.getsampwidth() == 3

    def peak(start, end):
        w.setpos(round(start * rate))
        data = w.readframes(round((end-start) * rate))
        return max(abs(int.from_bytes(data[i:i+3], "little", signed=True))
                   for i in range(0, len(data), 3))

    assert peak(.35, 4.1) > 1 << 18, "Foundry Sub was silent"
    assert peak(4.5, 6.05) == 0, "Tuner leaked guitar or music"
    assert peak(6.6, 9.1) > 1 << 18, "Effects stayed silent after exiting the tuner"
    assert peak(9.65, 9.95) == 0, "Main menu should be silent"
    assert peak(.35, 9.95) < (1 << 23) - 1, "Digital clipping"
print("Foundry Sub, tuner output mute, effects restart and silent main menu verified")
