"""Offline GP-5 DSP recovery test with synthetic audio, UART and SPI traffic.

    python3 -m pip install unicorn
    python3 test/dsp_recovery.py build/web-source/dsp.dat  # or a VALEDOOM firmware .bin

Adapted from OpenGP5 tools/dsp_emu_check.py, MIT, see opengp5/LICENSE.
Copyright (c) 2026 the OpenGP5 contributors
Unicorn executes the Cortex-M firmware. Timing and the control CPU are simulated.
"""
import argparse
import math
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "opengp5/tools"))
from dsp_emu_check import ADMA, IN_A, OUT_L, OUT_R, ST, UART, crc8
import gp5tool
from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_MCLASS, UC_MODE_THUMB
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_SP

DMA, SPI_CTRL = 0x40020000, 0x4000C004
GAME, AMP, DETAIL = 0x56440001, 0x56440002, 0x5644000C
TUNER = 0x7F07  # OpenGP5 UART command.


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    data = parser.parse_args().image.read_bytes()
    if data[8:12] != b"V106":
        data = dict(gp5tool.inspect(data)[0])[0x63]
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    for base, size in ((0, 0x200000), (0x10000000, 0x20000), (0x20000000, 0x8000),
                       (0x40000000, 0x100000), (0x50000000, 0x1000), (0xE0000000, 0x100000)):
        cpu.mem_map(base, size)
    cpu.mem_write(0x4000, data)
    stack, pc = struct.unpack_from("<2I", data, 0x400)
    cpu.reg_write(UC_ARM_REG_SP, stack)
    rx, tx = bytearray(), bytearray()
    sequence = restarts = 0
    mode = None
    stall = True  # Simulate the first master transfer never completing.
    stale = False

    def word(address):
        return struct.unpack("<I", cpu.mem_read(address, 4))[0]

    def status(index):
        return word(ST + 4 * index)

    def read(_, access, addr, size, value, user):
        if addr == UART + 12:
            value = min(len(rx), 31) << 4
        elif addr == UART:
            value = rx.pop(0) if rx else 0
        elif addr == ADMA or addr == ADMA + 4:
            value = 1 if addr == ADMA else 15  # All four audio channels ready.
        else:
            return
        cpu.mem_write(addr, struct.pack("<I", value))

    def write(_, access, addr, size, value, user):
        nonlocal sequence, restarts, stall
        if addr == UART:
            tx.append(value & 255)
        elif addr == SPI_CTRL and value == 0x21000:
            restarts += 1
        elif addr == DMA + 0x120:
            if not value & 1:
                cpu.mem_write(DMA + 0x20, bytes(4))  # TX explicitly disarmed.
            elif stall:
                stall = False
                cpu.mem_write(DMA + 0x20, struct.pack("<I", 2))
            elif not stale:
                # Only deliver packets when the DSP actually arms a transfer.
                frame = bytearray(1028)
                if mode is not None:
                    struct.pack_into("<II", frame, 0, 0xC0DE5A71, mode)
                    if mode:  # gp5_tuner_link sends only zero words while tuning.
                        sequence += 1
                        struct.pack_into("<16h", frame, 8, *([16000] * 16))
                        struct.pack_into("<16hI", frame, 72, *([4000] * 16), DETAIL)
                        struct.pack_into("<I", frame, 4 + 247 * 4, sequence)
                cpu.mem_write(word(DMA + 0x10C), bytes(frame))

    cpu.hook_add(UC_HOOK_MEM_READ, read, begin=0x40000000, end=0x400FFFFF)
    cpu.hook_add(UC_HOOK_MEM_WRITE, write, begin=0x40000000, end=0x400FFFFF)

    def run(instructions):
        nonlocal pc
        cpu.emu_start(pc | 1, 0, count=instructions)
        pc = cpu.reg_read(UC_ARM_REG_PC)
        assert not status(3) and not status(8), "DSP fault or UART error"

    def command(cmd, value):
        param, data = (value, 0) if cmd == TUNER else (0, value)
        payload = struct.pack("<HHII", cmd, 12, param, data)
        rx.extend(bytes([crc8(payload), 16, 0, 1]) + payload)
        tx.clear()
        run(300_000)
        assert b"\x01\x04\x00\x14" in tx, f"Missing ACK for {cmd:#x} = {value:#x}"

    def audio(next_mode, audible, label):
        nonlocal mode
        mode = next_mode
        blocks = status(13)
        run(1_200_000)
        assert status(13) > blocks + 2, f"{label} stopped processing audio"
        for channel in (OUT_L, OUT_R):
            peak = max(map(abs, struct.unpack("<128i", cpu.mem_read(channel, 512)))) / 2**31
            assert (peak > .01 if audible else peak == 0), f"{label} failed, peak {peak:.4f}"

    run(3_000_000)
    assert 0 < status(22) <= 8 and status(21) > 1, "SPI never recovered from startup stall"
    tone = [int(2**30 * math.sin(2 * math.pi * 440 * i / 48000)) for i in range(128)]
    cpu.mem_write(IN_A, struct.pack("<128i", *tone))
    command(0x1001, 0x3F800000)  # Output volume 1.0.
    command(0x7F10, 1)
    before = restarts
    audio(None, False, "No link without explicit fallback")
    assert restarts > before, "Empty link never restarted"
    command(0x7F10, 0x41)
    audio(None, True, "Local amp without sync")
    audio(0, True, "Local amp with zero mode")
    audio(AMP, True, "Normal amp")
    audio(None, True, "Dropped amp frames")
    command(0x7F10, 1)
    audio(None, False, "Local amp revoked")
    command(0x7F10, 0x41)
    audio(AMP, True, "Amp before tuner")
    command(TUNER, 1)
    audio(0, False, "OpenGP5 tuner mute")
    # While muted, the first 32 words must carry the dry guitar at 24 kHz.
    dry = struct.unpack("<32i", cpu.mem_read(word(DMA + 0x128) + 4, 128))
    expected = [(a >> 2) + (b >> 2) for a, b in zip(tone[::2], tone[1::2])]
    assert dry in (tuple(expected[:32]), tuple(expected[32:])), "Tuner input missing"
    command(TUNER, 0)
    audio(AMP, True, "Amp after tuner")
    audio(GAME, True, "Game takes over local amp")
    audio(None, False, "Lost link after leaving amp")
    cpu.mem_write(IN_A, bytes(512))
    audio(GAME, True, "Game music without guitar input")
    for busy in (True, False):
        before, skipped = restarts, status(22)
        stall, stale = busy, True
        audio(GAME, False, "Stalled DMA" if busy else "Repeated packet with idle DMA")
        assert restarts > before, "Repeated packets did not trigger a restart"
        delta = status(22) - skipped
        assert (0 < delta <= 8 if busy else delta == 0), f"Unexpected busy count {delta}"
        stale = False
        audio(GAME, True, "Music after restart")
        before = restarts
        audio(GAME, True, "Continuous packets")
        assert restarts == before, "Healthy stream triggered a restart"
    print("DSP recovery passed")


if __name__ == "__main__":
    main()
