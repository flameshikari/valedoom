/* Browser adapters for the same firmware game loop and panel pixel format. */
#include "gp5_firmware.h"
#include "gp5_tuner.h"
#include "game_audio.h"
#include "guitar.h"
#include "pitch.h"
#include "fx_link.h"
#include "../dsp/effects.h"

static uint32_t clock_ms;
static enum GuitarNote note;
static int attack;
static uint16_t screen[GP5_SCREEN_H][GP5_SCREEN_W];

uint32_t gp5_ms(void) { return clock_ms; }
static uint32_t led_color;
void gp5_led(uint32_t color) { led_color = color; }
uint32_t ring_rgb(void)
{
    return (tuner_active() ? gp5_tuner_led() : led_color) & 0xffffffu;
}
void gp5_log(const char *fmt, ...) { (void)fmt; }
/* A keyboard pluck supplies a guitar input for auditioning the DSP without a microphone. */
static float string_delay[600];
static unsigned string_period, string_pos, noise = 1;
static void pluck(unsigned hz16, unsigned level)
{
    string_pos = 0;
    string_period = hz16 ? (48000*16u / hz16) : 0;
    if (string_period > 600) string_period = 600;
    for (unsigned i = 0; i < string_period; i++) {
        noise = noise*1664525u + 1013904223u;
        string_delay[i] = ((int)(noise >> 16) - 32768) * (level / 16777216.0f);
    }
}
/* The browser restores all records before fw_init. The firmware chooses the
   progress owner by game, exactly as on the pedal. */
typedef struct {
    uint32_t owner;
    uint8_t *bytes;
    unsigned capacity, size, pending;
} BrowserRecord;

static uint8_t stats_record[128], progress_record[2][GP5_STORE_MAX], settings_record[4], controls_record[CONTROL_COUNT];
static BrowserRecord *find_record(uint32_t owner)
{
    static BrowserRecord records[] = {
        { 0x56444331u, controls_record, sizeof controls_record, 0, 0 }, /* VDC1 */
        { 0x56445331u, stats_record, sizeof stats_record, 0, 0 }, /* VDS1 */
        { 0x56445031u, progress_record[0], sizeof progress_record[0], 0, 0 }, /* VDP1 */
        { 0x56445032u, progress_record[1], sizeof progress_record[1], 0, 0 }, /* VDP2 */
        { 0x56444631u, settings_record, sizeof settings_record, 0, 0 }, /* VDF1 */
    };
    for (unsigned i = 0; i < sizeof records / sizeof records[0]; i++)
        if (records[i].owner == owner) return &records[i];
    return 0;
}

unsigned gp5_store_load(uint32_t id, void *dst, unsigned max)
{
    BrowserRecord *r = find_record(id);
    if (!r) return 0;
    for (unsigned i = 0; i < r->size && i < max; i++)
        ((uint8_t *)dst)[i] = r->bytes[i];
    return r->size;
}

int gp5_store_save(uint32_t id, const void *src, unsigned len)
{
    BrowserRecord *r = find_record(id);
    if (!r || !len || len > r->capacity) return -1;
    for (unsigned i = 0; i < len; i++) r->bytes[i] = ((const uint8_t *)src)[i];
    r->size = r->pending = len;
    return 0;
}

uint8_t *store_ptr(uint32_t id)
{
    BrowserRecord *r = find_record(id);
    return r ? r->bytes : 0;
}
uint8_t *store_restore(uint32_t id, unsigned len)
{
    BrowserRecord *r = find_record(id);
    if (!r) return 0;
    r->size = len <= r->capacity ? len : 0;
    r->pending = 0;
    return r->size ? r->bytes : 0;
}
unsigned store_take(uint32_t id)
{
    BrowserRecord *r = find_record(id);
    if (!r) return 0;
    unsigned len = r->pending;
    r->pending = 0;
    return len;
}

/* Web Audio takes the rack's native 48 kHz output. Retain the short
   12 kHz output for existing offline renderers. Length is in link frames. */
const void *sound_chunk(unsigned length, unsigned full_rate)
{
    if (length != 128) length = 512;
    static FxRack rack;
    static const int32_t silence[64];
    int32_t dry[64];
    if (!effects_active()) string_period = 0;
    static int16_t pcm[2048];
    if (tuner_active()) {
        for (unsigned i = 0; i < 2048; i++) pcm[i] = 0;
        return pcm;
    }
    int32_t buses[MUSIC_WORDS], output[64];
    for (unsigned i = 0; i < length; i += 16) {
        if (string_period) {
            for (unsigned j = 0; j < 64; j++) {
                unsigned next = string_pos+1 == string_period ? 0 : string_pos+1;
                float sample = string_delay[string_pos];
                string_delay[string_pos] = 0.498f * (sample + string_delay[next]);
                dry[j] = (int32_t)(sample * 2147483648.0f);
                string_pos = next;
            }
        }
        const int32_t *input = string_period ? dry : silence;
        if (!effects_active()) {
            if (!practice_audio(buses)) audio_link_block(buses);
            unsigned mix = 0;
            if (buses[MUSIC_TAG] == VD_DETAIL) mix |= FX_DETAIL;
            fx_block(&rack, effects_setting() | mix, input, buses, output);
        } else fx_amp_block(&rack, effects_setting(), input, output);
        if (full_rate) {
            for (unsigned j = 0; j < 64; j++) pcm[4*i+j] = output[j] / 65536;
        } else for (unsigned j = 0; j < 16; j++) {
            int32_t sum = 0;
            for (unsigned k = 0; k < 4; k++) sum += output[j*4+k] / 65536;
            pcm[i+j] = sum / 4;
        }
    }
    return pcm;
}
void guitar_start(void) {}
void guitar_pause(int paused) { (void)paused; }
static unsigned plucks;
unsigned guitar_plucks(void) { return plucks; }
enum { TUNER_WINDOW = 4096 };
static float tuner_input[TUNER_WINDOW];
static int tuning_pending;
volatile uint32_t gp5_link_blocks;
volatile uint8_t dsp_ctl_tuner, dsp_ctl_tuner_acked;
float *tuner_input_ptr(void) { return tuner_input; }
void tuner_listen(void)
{
    if (input_meter()) {
        static float samples[FRAME];
        for (int i = 0; i < FRAME; i++) {
            float sum = 0;
            for (int j = 0; j < 8; j++) sum += tuner_input[TUNER_WINDOW - 8*FRAME + i*8+j];
            samples[i] = sum * 4096;
        }
        unsigned peak = signal_span(samples);
        practice_measure(peak, peak > 50 ? frequency(samples) : 0);
    } else if (tuner_active()) tuning_pending = 1;
}
void preview_pitch(int key, unsigned hz16, unsigned level, int held)
{
    if (key < (tuner_active() ? 31 : 40) || key > 88) hz16 = level = 0;
    if (!held && hz16 && level) plucks++;
    if (tuner_active()) {
        /* Send the keyboard through the same pitch detector as the mic.
           A triangle avoids libm and keeps fractional periods in tune. */
        unsigned phase = 0;
        const unsigned cycle = GP5_SAMPLE_RATE * 16;
        for (unsigned i = 0; i < TUNER_WINDOW; i++) {
            unsigned ramp = phase < cycle / 2 ? phase : cycle - phase;
            tuner_input[i] = hz16 ? (float)ramp / cycle - .25f : 0;
            phase = (phase + hz16) % cycle;
        }
        tuning_pending = 1;
    }
    if (input_meter()) practice_measure(level * 180, hz16 / 16.0f);
    if (effects_active()) pluck(hz16, level);
}
void preview_confirm(void) { fw_para_down(); fw_para_up(); }
void preview_turn(int n) { fw_para_turn(n); }

enum GuitarNote guitar_poll(int *new_attack)
{
    *new_attack = attack;
    return note;
}

unsigned preview_buttons;
void tick(int input, int pressed, unsigned buttons)
{
    preview_buttons = buttons;
    clock_ms += 10;
    note = input;
    attack = pressed;
    fw_tick();
}

void gp5_blit(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *pixels)
{
    for (unsigned j = 0; j < h; j++)
        for (unsigned i = 0; i < w; i++)
            screen[y + j][x + i] = pixels[j * w + i];
}

int preview_reduced_motion;
void preview_host(int online);
const void *frame(int reduced_motion, int connected)
{
    preview_host(connected);
    static int was_tuning;
    preview_reduced_motion = reduced_motion;
    if (tuner_active()) gp5_tuner_sound(GP5_TUNER_FIRMWARE_MUTED);
    gp5_tuner_poll(); /* Also releases the input ring when the tuner closes. */
    if (tuner_active()) {
        if (tuning_pending) {
            int32_t block[64];
            for (unsigned i = 0; i < TUNER_WINDOW; i += 64) {
                for (unsigned j = 0; j < 64; j++)
                    block[j] = (int32_t)(tuner_input[i+j] * 2147483520.0f);
                gp5_tuner_listen(block, 64);
            }
            tuning_pending = 0;
        }
        int more = gp5_tuner_draw(!was_tuning);
        while (more) more = gp5_tuner_draw(0);
        was_tuning = 1;
        return screen;
    }
    tuning_pending = was_tuning = 0;
    /* Finish one sweep only. Subsequent animation frames advance with tick(). */
    int more = fw_draw(1);
    while (more) more = fw_draw(0);
    return screen;
}
