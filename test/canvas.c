/* Synthetic patches exercise the sampled music path without a WAD or a bank. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct { uint8_t channel, key, velocity, timbre; } MusicEvent;
#include "../nds32/canvas.h"

static CanvasProgram bank[129];
static const CanvasPatch *zones[16], *drums[128];

static CanvasVoice *note(unsigned program, unsigned key, unsigned velocity)
{
    unsigned ch = program == 128 ? 9 : 0;
    canvas_event(&(MusicEvent){ch, key, velocity, program});
    for (unsigned i = 0; i < CANVAS_VOICES; i++) {
        CanvasVoice *v = canvas_voices + i;
        if (v->patch && !v->release && v->key == key && v->channel == ch) return v;
    }
    return NULL;
}

static int render(unsigned count)
{
    int peak = 0;
    while (count--) {
        int sample = canvas_sample();
        if (abs(sample) > peak) peak = abs(sample);
    }
    return peak;
}

static void check_pitch_and_level(void)
{
    canvas_reset(bank);
    assert(!note(111, 69, 100)); /* Missing instrument and empty drum key. */
    assert(!note(128, 37, 100));
    assert(!render(64));
    CanvasVoice *v = note(30, 60, 112);
    assert(v && v->step == 65536 && v->gain == 4096);
    render(8);
    assert(v->last == 64 * 4096 / 16);
    canvas_event(&(MusicEvent){0, 129, 127, 0});
    assert(v->step > 73400 && v->step < 73600);
    canvas_event(&(MusicEvent){0, 129, 0, 0});
    assert(v->step > 58300 && v->step < 58500);
    canvas_event(&(MusicEvent){0, 129, 64, 0});
    assert(v->step == 65536);
    canvas_event(&(MusicEvent){0, 130, 50, 0});
    assert(v->target == 1024 && v->gain == 4096);
    render(256);
    assert(v->gain == 1024);
    assert(note(30, 48, 56)->target == 256);
    assert(note(30, 0, 112)->step == 2048);
    assert(note(30, 120, 112)->step == 2097152);
}

static void check_modulation(void)
{
    canvas_reset(bank);
    CanvasVoice *v = note(30, 60, 112);
    canvas_event(&(MusicEvent){1, 131, 127, 0});
    render(8);
    assert(v->phase == 8 * 65536); /* A different channel's wheel. */
    canvas_event(&(MusicEvent){0, 129, 100, 0});
    int base = v->step;
    for (int depth = 22; depth <= 127; depth += 105) {
        canvas_event(&(MusicEvent){0, 131, depth, 0});
        int low = 0, high = 0;
        for (int i = 0; i < 2048; i++) {
            int previous = v->phase;
            canvas_sample();
            int step = (int)v->phase - previous;
            if (step < 0) step += (v->patch->length - v->patch->loop) << 16;
            if (step - base > high) high = step - base;
            if (step - base < low) low = step - base;
        }
        assert(v->step == (unsigned)base && abs(low + high) <= 2);
        assert(abs(high - base * depth / 6554) <= 2);
    }
    canvas_event(&(MusicEvent){0, 131, 0, 0});
    uint32_t previous = v->phase;
    canvas_sample();
    assert(v->phase == previous + base);
    canvas_reset(bank);
    v = note(30, 60, 112);
    render(16);
    assert(v->phase == 16 * 65536);
}

static void check_loop(CanvasPatch *p)
{
    canvas_reset(bank);
    p->length = 10;
    p->loop = 8;
    p->pcm[9] = -64;
    CanvasVoice *v = note(30, 48, 112); /* Half speed, including the wrap. */
    render(17);
    assert(v->last > 16000);
    canvas_sample();
    assert(v->last == 0);
    canvas_sample();
    assert(v->last < -16000);
    canvas_sample();
    assert(v->last == 0 && v->phase == (8u << 16));
    CanvasVoice *fast = note(30, 120, 112);
    render(100);
    assert(fast->phase == (8u << 16)); /* 16 loops per frame. */
    p->length = 128;
    p->loop = 32;
    p->pcm[9] = 64;
}

static void check_release(void)
{
    canvas_reset(bank);
    CanvasVoice *guitar = note(30, 60, 112);
    CanvasVoice *pad = note(88, 61, 112);
    render(160);
    int before = guitar->last;
    note(30, 60, 0);
    note(88, 61, 0);
    canvas_sample();
    assert(abs(guitar->last - before) < 128);
    render(2000);
    assert(!guitar->patch && pad->patch); /* Longer release on the pad. */
    render(4000);
    assert(!pad->patch);
    assert(render(300) > 0); /* Shared room still ringing. */
    render(32000);
    assert(render(1024) <= 1);
    canvas_reset(bank);
    assert(!render(2048));
}

static void check_drums(void)
{
    canvas_reset(bank);
    CanvasVoice *open = note(128, 46, 112);
    assert(open && open->step == 65536);
    render(16);
    note(128, 46, 0);
    assert(!open->release); /* Note-off must not truncate percussion. */
    CanvasVoice *closed = note(128, 42, 112);
    assert(closed && open->release);
    render(144);
    assert(!open->patch && closed->patch);
    render(111);
    int before = canvas_sample(); /* Last frame of a deliberately untrimmed hit. */
    int after = canvas_sample();
    assert(!closed->patch && abs(after - before) < 1024);
}

static void check_stealing(void)
{
    canvas_reset(bank);
    CanvasVoice *victim = NULL;
    for (unsigned i = 0; i < CANVAS_VOICES; i++) {
        CanvasVoice *v = note(30, 48 + i, 50);
        assert(v);
        if (i == 6) victim = v;
    }
    render(64);
    note(30, victim->key, 0);
    canvas_sample();
    int last = victim->last;
    assert(last && note(30, 84, 100) == victim);
    assert(canvas_tail == last);
    canvas_event(&(MusicEvent){0, 128, 0, 0});
    render(512);
    for (unsigned i = 0; i < CANVAS_VOICES; i++) assert(!canvas_voices[i].patch);
}

static void check_paired_kit(CanvasPatch *drum)
{
    canvas_reset(bank);
    drum->release = 24;
    for (int i = 0; i < drum->length; i += 2) {
        drum->pcm[i] = 32;
        drum->pcm[i+1] = -32;
    }
    CanvasVoice *hat = note(128, 42, 112);
    assert(hat && hat->step == 131072);
    canvas_event(&(MusicEvent){9, 129, 127, 0});
    canvas_event(&(MusicEvent){9, 131, 127, 0});
    assert(hat->step == 131072);
    for (unsigned i = 0; i < drum->length/2; i++) {
        int previous = hat->last;
        canvas_sample();
        int midpoint = (previous + hat->last) / 2 + canvas_detail;
        assert(midpoint == -hat->last && midpoint > 0);
    }
    assert(!hat->patch);
    canvas_sample();
    assert(canvas_detail == 0);
}

static void check_wide_notes(CanvasPatch *drum, CanvasPatch *melody)
{
    canvas_reset(bank);
    drum->release = CANVAS_QUAD;
    drum->length = 255;
    assert(!note(128, 42, 112));
    drum->length = 256;
    for (unsigned i = 0; i < drum->length; i++) drum->pcm[i] = 8 * (i % 4) + 8;
    CanvasVoice *hat = note(128, 42, 112);
    assert(hat && hat->step == 262144);
    for (int i = 0; i < 64; i++) {
        int previous = hat->last;
        canvas_sample();
        int mid = (previous + hat->last) / 2 + canvas_detail;
        assert((previous + mid) / 2 + canvas_first == hat->last / 4);
        assert(mid == hat->last / 2);
        assert((mid + hat->last) / 2 + canvas_third == hat->last * 3 / 4);
    }
    assert(!hat->patch);
    canvas_reset(bank);
    melody->release = CANVAS_WIDE;
    melody->loop = 32;
    for (int i = 0; i < 128; i++) melody->pcm[i] = (i & 1) ? -16 : 16;
    CanvasVoice *wide = note(30, 60, 112);
    assert(wide && wide->step == 131072);
    render(128);
    assert(wide->last < 0 && canvas_detail > 0);
    canvas_event(&(MusicEvent){0, 129, 127, 0});
    assert(wide->step > 146800);
    render(500);
    assert(wide->patch && (wide->phase >> 16) < melody->length);

    canvas_reset(bank);
    CanvasVoice *swell = note(119, 60, 112);
    assert(swell && swell->step == 131072);
    render(6000);
    int half = abs(swell->last);
    render(6000);
    assert(half > 0 && abs(swell->last) == 2 * half);
    note(119, 60, 0);
    render(4000);
    assert(!swell->patch);
}

int main(void)
{
    CanvasPatch *melody = calloc(1, sizeof *melody + 128);
    CanvasPatch *drum = calloc(1, sizeof *drum + 256);
    assert(melody && drum);
    melody->root = 60;
    melody->length = 128;
    melody->loop = 32;
    drum->length = 256;
    melody->peak = drum->peak = 4096;
    for (int i = 0; i < 128; i++) melody->pcm[i] = 64;
    for (int i = 0; i < 256; i++) drum->pcm[i] = 36;
    for (int i = 0; i < 16; i++) zones[i] = melody;
    drums[42] = drums[46] = drum;
    bank[30] = bank[88] = bank[119] = zones;
    bank[128] = drums;
    check_pitch_and_level();
    check_modulation();
    check_loop(melody);
    check_release();
    canvas_reset(bank);
    melody->release = 7;
    CanvasVoice *rhythm = note(30, 60, 112);
    render(64);
    note(30, 60, 0);
    assert(rhythm->release == 7);
    melody->release = 0;
    check_drums();
    canvas_mix = 1;
    canvas_reset(bank);
    CanvasVoice *guitar = note(30, 60, 112);
    canvas_sample();
    assert(guitar->last > 0 && canvas_chorus[0] == 2 * guitar->last);
    assert(canvas_room[0] == guitar->last);
    drums[36] = drums[38] = drum;
    canvas_reset(bank);
    note(128, 38, 112);
    int direct = canvas_sample(), send = canvas_room[0];
    assert(send > 0);
    for (int key = 36; key <= 42; key += 6) {
        canvas_reset(bank);
        note(128, key, 112);
        assert(canvas_sample() == direct);
        assert(canvas_room[0] == send / 4);
    }
    canvas_mix = 0;
    check_paired_kit(drum);
    check_stealing();
    check_wide_notes(drum, melody);
    free(drum);
    free(melody);
}
