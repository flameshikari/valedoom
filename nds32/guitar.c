#include "guitar.h"
#include "game_audio.h"
#include "gp5_firmware.h"
#include "fx_link.h"
#include "effects.h"

#include "pitch.h"

enum { RING = 512 };
static volatile int16_t ring[RING];
static float frame[FRAME];
static volatile uint32_t written;
static uint32_t last_sample;
static int stale_ticks, confirmations;
static enum GuitarNote held, candidate;
static float previous_power;
static uint32_t last_attack;
static volatile int paused;
void guitar_pause(int value) { paused = value; }

static volatile unsigned plucks;
unsigned guitar_plucks(void) { return plucks; }

/* Measure the peak-to-peak level over six blocks (8 ms). */
static void count_plucks(const int32_t *in)
{
    static int low = 32767, high = -32768;
    static unsigned blocks, envelope, cooldown;
    if (in[0] != VD_DRY) return;
    for (unsigned i = 0; i < 8; i++) {
        int sample = (int16_t)in[i+1];
        if (sample < low) low = sample;
        if (sample > high) high = sample;
    }
    if (++blocks < 6) return;
    blocks = 0;
    unsigned level = high - low;
    low = 32767;
    high = -32768;
    if (cooldown) cooldown--;
    if (!cooldown && level > guitar_gate() * 4 + 16 && level > 2 * envelope) {
        plucks++;
        cooldown = 8;
    }
    envelope -= envelope >> 3;
    if (level > envelope) envelope = level;
}

static void receive(const int32_t *in, int32_t *out)
{
    /* A repeated block in the DMA buffer can still have a valid sync word. */
    static uint32_t sequence;
    out[VD_SEQUENCE] = (int32_t)++sequence;
    if (paused) { out[0] = VD_AMP; return; }
    count_plucks(in);
    if (effects_active()) { out[0] = VD_AMP; return; }
    out[0] = VD_GAME;
    uint32_t end = written;
    for (unsigned i = 0; i < 8; i++) {
        ring[end++ % RING] = in[0] == VD_DRY ? in[i+1] : 0;
    }
    written = end;
    if (!practice_audio(out+1)) audio_link_block(out+1);
}

void guitar_start(void) { gp5_link_start(receive); }

static enum GuitarNote classify(float hz)
{
    int key = pitch_key(hz);
    for (int j = 0; j < CONTROL_COUNT; j++)
        if (key == guitar_notes[j]) return (enum GuitarNote)(j + 1);
    return QUIET;
}

static int read_pitch(float *hz, float *level)
{
    uint32_t end = written;
    if (end == last_sample) return 0;
    last_sample = end;
    float power = 0, mean = 0;
    /* The interrupt can append at least half the ring while we copy. */
    for (int i = 0; i < FRAME; i++) {
        frame[i] = (float)ring[(end - FRAME + i) % RING];
        if (i >= FRAME - 48)
            mean += frame[i];
    }
    mean /= 48;
    for (int i = FRAME - 48; i < FRAME; i++) {
        float sample = frame[i] - mean;
        power += sample * sample;
    }
    *level = power;
    unsigned gate = guitar_gate();
    *hz = power > 48 * gate * gate ? frequency(frame) : 0;
    if (input_meter()) {
        unsigned peak = signal_span(frame);
        practice_measure(peak, peak > 50 ? (*hz ? *hz : frequency(frame)) : 0);
    }
    return 1;
}

enum GuitarNote guitar_poll(int *attack)
{
    *attack = 0;
    float hz, power;
    if (!read_pitch(&hz, &power)) {
        if (++stale_ticks >= 3) { candidate = held = QUIET; confirmations = 0; stale_ticks = 3; }
        return held;
    }
    stale_ticks = 0;
    enum GuitarNote note = classify(hz);
    uint32_t now = gp5_ms();
    if (candidate != note) {
        candidate = note;
        confirmations = 1;
    } else if (confirmations < 2)
        confirmations++;
    if (confirmations >= 2 && held != note) {
        held = note;
        *attack = note != QUIET;
    } else if (held == FIRE && note == FIRE && power > 5 * previous_power &&
               now - last_attack >= 90) {
        *attack = 1;
    }
    previous_power = power;
    if (*attack)
        last_attack = now;
    return held;
}
