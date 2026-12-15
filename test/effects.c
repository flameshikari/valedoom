/* Compare the same audio block with each routing choice, after the bypass ramp. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../dsp/effects.h"

static void render(unsigned setting, int guitar, int music, int sound, int32_t *out)
{
    FxRack rack = {0};
    int32_t dry[64], buses[16];
    for (unsigned block = 0; block < 64; block++) {
        for (unsigned i = 0; i < 64; i++)
            dry[i] = guitar * ((int)((block*64 + i) % 200) - 100) * (int32_t)1000000;
        for (unsigned i = 0; i < 16; i += 2) {
            uint32_t a = (uint16_t)((int)((block*16+i)%50)-25) * 80u;
            uint32_t b = (uint16_t)((int)((block*16+i+1)%50)-25) * 80u;
            uint32_t pair = (a & 65535) | (b << 16);
            buses[i/2] = music ? pair : 0;
            buses[8+i/2] = sound ? pair : 0;
        }
        fx_block(&rack, setting, dry, buses, out);
    }
}
static int32_t triangle(unsigned n)
{
    int step = n % 400;
    return (step < 200 ? step - 100 : 300 - step) * 2000000;
}

static void check_amp(void)
{
    FxRack rack = {0};
    int32_t in[64], out[64];
    for (unsigned i = 0; i < 64; i++) in[i] = INT32_MAX - (int32_t)i;
    in[0] = INT32_MIN;
    fx_amp_block(&rack, FX_BYPASS, in, out);
    assert(!memcmp(in, out, sizeof in));
    fx_amp_block(&rack, FX_COUNT, in, out);
    assert(!memcmp(in, out, sizeof in));

    // The tight gate rejects a small 120 Hz input after the bypass fade.
    for (unsigned b = 0; b < 8; b++) {
        for (unsigned i = 0; i < 64; i++) in[i] = triangle(64*b + i) / 100;
        fx_amp_block(&rack, FX_RIP, in, out);
    }
    for (unsigned i = 0; i < 64; i++) assert(!out[i]);

}

static void check_pickup(unsigned mode, double peak)
{
    // Measure exactly 22 periods of a low E (82.5 Hz). A phase rotation
    // per frame keeps this test independent of the host math library.
    enum { frames = 12800 };
    const double ds = 0.010799014841148437, dc = 0.9999416889391404;
    double s = 0, c = 1, power = 0, re[3] = {0}, im[3] = {0};
    FxVoice voice = {0};
    for (unsigned i = 0; i < 2 * frames; i++) {
        double y = fx_sample(&voice, (float)(peak * s), mode);
        assert(y > -0.91 && y < 0.91);
        if (i >= frames) {
            power += y * y;
            double a = c, b = s;
            for (unsigned h = 0; h < 3; h++) {
                re[h] += y * a;
                im[h] += y * b;
                double next = a * c - b * s;
                b = a * s + b * c;
                a = next;
            }
        }
        double next = c * dc - s * ds;
        s = s * dc + c * ds;
        c = next;
    }
    double partial[3];
    for (unsigned h = 0; h < 3; h++)
        partial[h] = 2 * (re[h] * re[h] + im[h] * im[h]) / frames;
    // The octave divider should keep the pitch of the plucked string
    // audible even when a hot pickup saturates the octave path.
    if (mode == FX_SUB) assert(partial[0] > 0.10 * power && partial[0] < 0.45 * power);
    double minimum = mode == FX_CLEAN ? 0.04 : 0.10;
    assert(power > frames * minimum * minimum);
    double ratio = (partial[1] + partial[2]) / partial[0];
    if (mode == FX_CLEAN) assert(ratio < 0.03 * 0.03);
    if (mode == FX_CRUNCH) assert(ratio > 0.02 * 0.02);
    if (mode == FX_LEAD || mode == FX_RHYTHM) assert(ratio > 0.08 * 0.08);
    if (mode == FX_RIP) assert(ratio > 0.15 * 0.15);
}

/* Low E power chord at two pick levels. Measure after the gate opens,
   before the first repeat of the lead delay. */
static double chord_power(unsigned mode, float level)
{
    FxVoice voice = {0};
    double energy = 0;
    for (unsigned i = 0; i <= 9000; i++) {
        float e = triangle(i * 11 / 16) / 200000000.0f;
        float b = triangle(i * 33 / 32) / 200000000.0f;
        float octave = triangle(i * 11 / 8) / 200000000.0f;
        float sample = fx_sample(&voice, level * (0.52f*e + 0.32f*b + 0.16f*octave), mode);
        if (i > 3000) energy += sample * sample;
    }
    return energy / 6000;
}

static void check_high_gain(unsigned mode)
{
    double quiet = chord_power(mode, 0.03162278f);
    double loud = chord_power(mode, 0.25118864f);
    assert(quiet > 0.01 && loud > 1.4 * quiet && loud < 0.30);

    FxVoice voice = {0};
    for (unsigned i = 0; i < 24000; i++) {
        float hum = triangle(i / 2) / 200000000000.0f;
        float output = fx_sample(&voice, hum, mode);
        if (i >= 256) assert(output == 0);  // Initial bypass fade is over.
    }
    assert(voice.state.noise > 0 && !voice.state.open);
    for (unsigned i = 0; i < 4800; i++)
        fx_sample(&voice, triangle(i) / 2000000000.0f, mode);
    assert(voice.state.open);
    for (unsigned i = 0; i < 576; i++) fx_sample(&voice, 0, mode);
    assert(voice.state.open);
    for (unsigned i = 0; i < 24000; i++) fx_sample(&voice, 0, mode);
    assert(!voice.state.open && voice.state.gate < 0.00001f);
}

static void check_music_bus(void)
{
    FxRack rack = {0};
    int32_t dry[64] = {0}, out[64], buses[MUSIC_WORDS] = {0};
    buses[MUSIC_TRIM] = 256;
    buses[16] = (int32_t)0xc0004000u;
    fx_block(&rack, FX_DETAIL, dry, buses, out);
    assert(out[0] == 268435440 && out[1] == 536870880);
    assert(out[2] == 268435440 && out[3] == 0);
    assert(out[5] == -536870880 && out[7] == 0);
    buses[MUSIC_HIGH] = 0x10002000;
    fx_block(&rack, FX_DETAIL, dry, buses, out);
    assert(out[0] == 536870880 && out[2] == 402653152);
    float peak = 0;
    assert(music_master(0.25f, &peak) == 0.25f);
    assert(music_master(6, &peak) < 0.86f);
    assert(music_master(-6, &peak) > -0.86f);
    assert(music_master(0.5f, &peak) < 0.1f);
    for (unsigned i = 0; i < 6000; i++) music_master(0, &peak);
    assert(music_master(0.5f, &peak) == 0.5f);
    fx_block(&rack, FX_BYPASS, dry, buses, out);
    for (unsigned i = 0; i < 64; i++) assert(!out[i]);
    buses[0] = (int32_t)0xc0004000u;
    fx_block(&rack, FX_BYPASS, dry, buses, out);
    // +0.5 and -0.5 from the two halves of one word, each over four frames.
    assert(out[0] == 134217720 && out[3] == 536870880);
    assert(out[5] == 0 && out[7] == -536870880);
}

static void check_octave_and_echo(void)
{
    FxVoice sub = {0}, lead = {0};
    float cycle[400], correlation = 0, echo = 0;
    for (unsigned i = 0; i < 16000; i++) {
        float x = triangle(i) / 2147483648.0f;
        float bass = fx_sample(&sub, x, FX_SUB);
        if (i >= 8000) correlation += cycle[i % 400] * bass;
        cycle[i % 400] = bass;
        float sample = fx_sample(&lead, i < 2400 ? x : 0, FX_LEAD);
        if (i >= 10000 && i < FX_DELAY) assert(sample < 0.0001f && sample > -0.0001f);
        if (i >= FX_DELAY) echo += sample * sample;
    }
    assert(correlation < 0); // Lower octave flips polarity once per input cycle.
    assert(echo > 0.1f);
    // Changing presets and coming back must not resurrect the old delay line.
    for (unsigned i = 0; i < 512; i++) fx_sample(&lead, 0, FX_BYPASS);
    for (unsigned i = 0; i < 2 * FX_DELAY; i++) assert(fx_sample(&lead, 0, FX_LEAD) == 0);
}

int main(void)
{
    check_amp();
    check_high_gain(FX_RHYTHM);
    check_high_gain(FX_RIP);
    check_high_gain(FX_LEAD);
    check_music_bus();
    check_octave_and_echo();
    int32_t dry[64], wet[64];
    for (int mode = FX_CRUNCH; mode < FX_COUNT; mode++) {
        // Peak levels of -42, -30, -18 and -9 dBFS.
        check_pickup(mode, 0.00794328);
        check_pickup(mode, 0.03162278);
        check_pickup(mode, 0.12589254);
        check_pickup(mode, 0.35481339);
        render(0, 0, 1, 0, dry);
        render(mode, 0, 1, 0, wet);
        assert(!memcmp(dry, wet, sizeof dry));
        render(0, 1, 0, 0, dry);
        render(mode, 1, 0, 0, wet);
        assert(memcmp(dry, wet, sizeof dry));
        render(0, 0, 0, 1, dry);
        render(mode, 0, 0, 1, wet);
        assert(!memcmp(dry, wet, sizeof dry));
    }
}
