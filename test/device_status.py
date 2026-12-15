"""Sample a connected GP-5 over MIDI. This does not reset counters or write settings.

Install mido and python-rtmidi, open a level and run python test/device_status.py.
"""
import argparse
from pathlib import Path
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "opengp5/tools"))
import gp5_link


def read(link, op, args=()):
    for _ in range(3):
        data = gp5_link.ask(link, [0x7E, op, *args])
        if data and len(data) >= 3:
            return bytes(data)
    raise RuntimeError(f"No response to OpenGP5 query {op:02x}")


def sample(link):
    status = read(link, 0x14)
    if status[2] != 1 or len(status) < 63:
        raise RuntimeError("The firmware does not report processor load")
    v = struct.unpack_from("<15I", status, 3)
    counters = read(link, 0x01)
    errors = struct.unpack_from("<BBB", counters, 8)
    data = read(link, 0x11, (0xf8, 0x56, 6))
    frames = struct.unpack_from("<I4H", data, 3) if data[2] == 6 else None
    return time.monotonic(), v, errors, frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, default=15)
    duration = parser.parse_args().seconds
    if duration < 1:
        parser.error("--seconds must be positive")
    link = gp5_link.open_link()
    try:
        if read(link, 0x0d)[6:].rstrip(b"\0") != b"valedoom":
            raise RuntimeError("Expected VALEDOOM firmware")
        points = [sample(link)]
        for _ in range(duration):
            time.sleep(1)
            points.append(sample(link))
    finally:
        link.close()
    t0, first, e0, start = points[0]
    t1, last, e1, end = points[-1]
    audio = [v for _, v, _, _ in points if v[6] and v[7]]
    print(f"Duration {t1 - t0:.2f} s, DSP responses {len(audio)}/{len(points)}")
    if audio:
        load = [100 * v[8] / v[7] for v in audio]
        print(f"Sampled DSP load {sum(load)/len(load):.1f}% mean, {max(load):.1f}% peak")
        if first[6] and last[6]:
            print("Late blocks", first[10], "->", last[10])
    print("UART errors, bad frames, lost packets", e0, "->", e1)
    if not start or not end:
        print("Installed build does not expose frame and checkpoint counters")
        return
    print(f"Checkpoint {end[3]} bytes, save error {end[4]}")
    if all(frame and frame[1] and frame[2] == start[2] for _, _, _, frame in points):
        print(f"Map {start[2]}, {((end[0] - start[0]) & 0xFFFFFFFF)/(t1 - t0):.2f} FPS")
    else:
        print("FPS requires uninterrupted gameplay on one map")


if __name__ == "__main__":
    main()
