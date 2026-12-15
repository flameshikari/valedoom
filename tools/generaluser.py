"""Render a compact, offline GeneralUser GS source bank for the two web workers."""

import ctypes as c
from pathlib import Path
import struct
import sys


def main(source, destination):
    lib = c.CDLL("libfluidsynth.so.3")
    ptr, integer, string = c.c_void_p, c.c_int, c.c_char_p

    def bind(name, result, *args):
        fn = getattr(lib, name)
        fn.restype = result
        fn.argtypes = args
        return fn

    settings = bind("new_fluid_settings", ptr)()
    set_int = bind("fluid_settings_setint", integer, ptr, string, integer)
    for setting in (b"synth.chorus.active", b"synth.reverb.active", b"synth.threadsafe-api"):
        set_int(settings, setting, 0)
    bind("fluid_settings_setnum", integer, ptr, string, c.c_double)(settings, b"synth.sample-rate", 24000)
    synth = bind("new_fluid_synth", ptr, ptr)(settings)
    font = bind("fluid_synth_sfload", integer, ptr, string, integer)(synth, source.encode(), 1)
    if font < 0:
        raise ValueError("Unable to load GeneralUser GS")
    select = bind("fluid_synth_program_select", integer, ptr, integer, integer, integer, integer)
    start = bind("fluid_synth_noteon", integer, ptr, integer, integer, integer)
    stop = bind("fluid_synth_all_sounds_off", integer, ptr, integer)
    render = bind("fluid_synth_write_float", integer, ptr, integer, ptr, integer, integer, ptr, integer, integer)
    samples = (c.c_float * 48000)()
    out = bytearray(b"VGM1")
    for program in range(129):
        drum = program == 128
        channel = 9 if drum else 0
        if select(synth, channel, font, 128 if drum else 0, 0 if drum else program):
            raise ValueError(f"Missing program {program}")
        for key in (range(128) if drum else range(30, 91, 12)):
            count = 48000 if program == 119 else 24576
            if drum:
                count = 24000
            stop(synth, channel)
            render(synth, 128, samples, 0, 1, samples, 0, 1)
            start(synth, channel, key, 112)
            right = (c.c_float * count)()
            if render(synth, count, samples, 0, 1, right, 0, 1):
                raise ValueError("Sample render failed")
            mono = [(a + b) * 0.5 for a, b in zip(samples, right)]
            peak = max(map(abs, mono))
            if peak < 1e-6:
                continue
            scale = 127 / peak
            out.extend(struct.pack("<BBHf", program, key, count, peak / 127))
            out.extend(bytes(round(v * scale) & 255 for v in mono))
    Path(destination).write_bytes(out)


if __name__ == "__main__":
    main(*sys.argv[1:])
