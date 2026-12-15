"""Measure nine music excerpts from a VALEDOOM pedal through one ASIO input.

On Windows, with the pedal in EFFECTS or the main menu:
    uv run --with sounddevice --with mido --with python-rtmidi tools/record_episode.py build/take

Only uses live song selection and read-only status commands.
Does not change VOL, interface settings, firmware or the pedal's file bank.
"""
import argparse
import array
import math
import os
from pathlib import Path
import struct
import sys
import time
import wave

os.environ["SD_ENABLE_ASIO"] = "1"
import sounddevice as sd

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "opengp5/tools"))
import gp5tool as gp
from gp5_link import flash_read
from web_assets import ASSET_BASE, FIELDS, STORAGE_START


def ask(link, op, args=b""):
    result = gp.ask(link, [126, op, *args], [126, op], 2)
    if not result or len(result) < 3 or result[2] != 1:
        raise RuntimeError(f"GP-5 rejected command {op:#x}. Check the firmware and open the menu.")
    return result[3:]


def episode(link):
    """Match actual song titles even when extra music comes before E1M1."""
    if not ask(link, 13).endswith(b"valedoom\0"):
        raise RuntimeError("The pedal must be running VALEDOOM")
    def read(address, size):
        if not ASSET_BASE <= address <= STORAGE_START - size:
            raise ValueError("Invalid address in campaign")
        return flash_read(link, address, size)

    def word(address):
        return int.from_bytes(read(address, 4), "little")

    def field(header, key):
        return word(header + FIELDS.index(key) * 4)

    first = word(ASSET_BASE + 4)
    table = field(first, "jukebox")
    count = field(first, "song_count") if table else word(ASSET_BASE)
    if not 9 <= count <= 256:
        raise ValueError("Select episode 1 or the full soundtrack")
    found = {}
    for i in range(count):
        header = word((table or ASSET_BASE + 4) + i * 4)
        label = read(field(header, "music_name"), 5)
        if label.startswith(b"E1M") and label[3:4] in b"123456789" and label[4:] == b":":
            found[label[:4].decode()] = i + 1
        if len(found) == 9:
            return sorted(found.items())
    raise ValueError("A soundtrack with all nine episode 1 songs is required")


def select(link, song):
    ask(link, 16, struct.pack("<HI", 0x5644, song))


def record(args, link):
    tracks = episode(link)
    args.output.mkdir(parents=True, exist_ok=True)
    for name, _ in tracks:
        target = args.output / (name + ".wav")
        if target.exists():
            raise FileExistsError(target)
    devices = [d for d in sd.query_devices() if d["name"] == args.device
               and sd.query_hostapis(d["hostapi"])["name"] == "ASIO"]
    if len(devices) != 1 or not 1 <= args.input <= devices[0]["max_input_channels"]:
        raise RuntimeError("Check ASIO device name and input number")
    device = devices[0]
    rate = int(device["default_samplerate"])
    print(args.device, "input", args.input, rate, "Hz, VOL", ask(link, 15)[0], flush=True)
    settings = sd.AsioSettings(channel_selectors=[args.input - 1])
    blocks = []
    errors = []

    def take(data, frames, timestamp, status):
        if status:
            errors.append(str(status))
        blocks.append(bytes(data))

    active = False
    try:
        with sd.RawInputStream(device=device["index"], samplerate=rate, channels=1,
                               blocksize=1024, dtype="int32", callback=take,
                               extra_settings=settings) as stream:
            time.sleep(.25)
            for name, index in tracks:
                blocks.clear()
                errors.clear()
                time.sleep(.15)
                select(link, index)
                active = True
                end = time.monotonic() + args.seconds + 2
                while len(blocks) * 1024 < (args.seconds + .5) * rate:
                    if not stream.active or time.monotonic() > end:
                        raise TimeoutError("ASIO stopped delivering samples")
                    time.sleep(.02)
                data = b"".join(blocks)
                status = struct.unpack("<15I", ask(link, 20))
                peak = max(map(abs, array.array("i", data))) / 2**31
                with wave.open(str(args.output / (name + ".wav")), "wb") as out:
                    out.setparams((1, 4, rate, 0, "NONE", ""))
                    out.writeframes(data)
                print(f"{name} peak {20 * math.log10(max(peak, 1e-10)):.2f} dBFS, "
                      f"ASIO errors {len(errors)}, DSP late {status[10]}, "
                      f"worst DSP {status[9]/status[7]:.1%}, control {status[2]/status[0]:.1%}", flush=True)
                if errors:
                    raise RuntimeError(errors[0])
                if peak >= .9999:
                    raise RuntimeError("Input overload. Reduce the input gain and repeat.")
    finally:
        if active:
            select(link, 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--device", default="Focusrite USB ASIO")
    parser.add_argument("--input", type=int, default=2)
    parser.add_argument("--seconds", type=int, default=20)
    args = parser.parse_args()
    if not 1 <= args.seconds <= 600:
        parser.error("Choose 1 to 600 seconds.")
    ports = gp.MidiPorts()
    names = [name for name in ports.names() if gp.OPEN_PORT in name]
    if len(names) != 1:
        parser.error("Connect exactly one GP-5 in normal mode.")
    link = ports.open(names[0])
    try:
        time.sleep(.25)
        record(args, link)
    finally:
        link.close()


if __name__ == "__main__":
    main()
