#include "game_audio.h"
#include "fx_link.h"

typedef struct {
    uint8_t channel, key, velocity, timbre;
} MusicEvent;
typedef struct {
    const int8_t *pcm;
    unsigned size;
} Sound;
#include "../build/audio.inc"

enum { VOICES = 8, RATE = 11025 };
#include "opl.h"
#ifdef SAMPLE_BANK
#include "canvas.h"
#endif
typedef struct {
    uint32_t phase, step, serial;
    int channel, key, timbre, gain, target, life;
} Voice;
static Voice voices[VOICES];
static unsigned event_index, ticks_left, tick_phase, serial;
static unsigned score_clock, score_period;
/* Only signal natural loop boundaries here. The game loop loads the next score. */
static volatile unsigned loops;
static volatile int music_paused, stop_at_end;
void audio_stop_at_end(int enabled) { stop_at_end = enabled; }
static int end_of_track(void)
{
    /* Silence the first samples of the next pass until the game chooses a song. */
    if (stop_at_end) music_paused = 1;
    loops++;
    return stop_at_end;
}
unsigned audio_loops(void) { return loops; }
#ifdef SELECT_AUDIO_MAP
#include "effect_bits.h"
static const uint8_t *recording;
static unsigned sample_pos, sample_count;
static Decoder effects_state[EFFECT_COUNT], track;
static int recorded_sample(void)
{
    if (sample_pos == sample_count) {
        sample_pos = 0;
        track = (Decoder){0};
        if (end_of_track()) return 0;
    }
    unsigned code = (recording[sample_pos / 2] >> (4 * (sample_pos & 1))) & 15;
    sample_pos++;
    return decode_nibble(&track, code) / 2;
}
#endif
static uint32_t noise = 1;
static unsigned cursor[EFFECT_COUNT];
static uint16_t fraction[EFFECT_COUNT];
static int8_t previous_sample[EFFECT_COUNT], current_sample[EFFECT_COUNT];

/* Two early reflections on the effects bus. Keep the music bus dry. */
static int16_t reflections[256];
static unsigned reflection_pos;
static volatile unsigned room_gain;
void audio_room(unsigned height)
{
    room_gain = height >= 256 ? 8 : height / 32;
}
/* Game callbacks post requests; the audio interrupt owns all playback state. */
static volatile unsigned requests[EFFECT_COUNT], resets;
static unsigned received[EFFECT_COUNT], seen_reset;

static volatile unsigned loading_score;
void audio_pause_music(int paused) { music_paused = paused; }
void audio_restart(void)
{
    stop_at_end = 0;
#ifdef SELECT_AUDIO_MAP
    loading_score = 1;
    SELECT_AUDIO_MAP();
    PREPARE_SCORE();
#endif
    resets++;
    loading_score = 0;
}
/* Publish rate (Q7), gain and sequence in one interrupt-safe word. */
static void post_effect(enum Effect effect, unsigned distance, unsigned rate, unsigned gain)
{
    if (distance > 96) gain = gain * 384 / (distance + 288);
    requests[effect] = ((requests[effect] + 65536) & 0xffff0000u) | (rate << 8) | gain;
}

void audio_distant(enum Effect effect, unsigned distance)
{
    unsigned rate = 128;
    switch (effect) {
    case BFG: effect = PLASMA; rate = 71; break;
    default: break;
    }
    post_effect(effect, distance, rate, effect >= POS_ALERT && effect <= IMP_CLAW ? 48 : 72);
}

void audio_effect(enum Effect effect) { audio_distant(effect, 0); }

static unsigned actor_rate(unsigned kind)
{
    switch (kind) {
    case 9: return 117;
    case 65: return 108;
    case 58: return 114;
    case 3006: return 178;
    case 16: return 84;
    case 7: return 79;
    case 64: return 156;
    case 66: return 147;
    case 67: return 102;
    case 68: return 164;
    case 71: return 97;
    case 84: return 141;
    case 72: return 169;
    case 88: return 69;
    default: return 128;
    }
}

void audio_actor(enum Effect effect, unsigned distance, unsigned kind)
{
    if (kind == 66 && effect == IMP_CLAW) {
        post_effect(SKE_SWING, distance, 128, 48);
        return;
    }
    if (kind == 3006 && effect == DEMON_DOWN) effect = LAND;
    post_effect(effect, distance, actor_rate(kind), effect >= POS_ALERT ? 48 : 72);
}

void audio_ambient(enum Effect alert, unsigned distance, unsigned kind)
{
    if (kind == 16) post_effect(CYBER_HOOF, distance, 128, 32);
    else post_effect(alert, distance, actor_rate(kind) * 3 / 4, 22);
}

/* Inverse of game_audio.pack_score. The byte stream needs no aligned loads. */
static MusicEvent next_event;
#ifdef COLUMN_SCORE
static const uint8_t *streams[5];
#define SCORE_BYTE(i) (streams[0] ? *streams[i]++ : *p++)
#else
#define SCORE_BYTE(i) (*p++)
#endif
static void read_event(void)
{
    const uint8_t *p = score + event_index;
    unsigned tag = SCORE_BYTE(0);
    ticks_left = tag >> 4;
    if (ticks_left == 15) {
        ticks_left += SCORE_BYTE(1);
        if (ticks_left == 270) {
            ticks_left = SCORE_BYTE(1);
            ticks_left |= SCORE_BYTE(1) << 8;
        }
    }
    unsigned key = SCORE_BYTE(2);
    next_event.channel = tag & 15;
    next_event.key = key & 127;
    next_event.velocity = 0;
    if (key & 128) {
        unsigned value = SCORE_BYTE(3);
        if (value & 128) {
            next_event.velocity = key & 127;
            next_event.key = value;
            if (value == 255) next_event.channel = 255;
        } else {
            next_event.velocity = value;
            next_event.timbre = SCORE_BYTE(4);
        }
    }
#ifdef COLUMN_SCORE
    if (streams[0]) {
        event_index++;
        return;
    }
#endif
    event_index = p - score;
}

static void rewind_score(void)
{
    for (unsigned i = 0; i < VOICES; i++)
        voices[i].gain = voices[i].target = 0;
    event_index = tick_phase = 0;
    score_clock = 140000; /* thousandths of a tick/second */
    score_period = RATE * 1000;
#ifdef MIX_CLOCK
    if (MIX_SCORE) {
        score_period = 12000 * 1000;
        if (MIX_CLOCK >= 100000 && MIX_CLOCK <= 200000) score_clock = MIX_CLOCK;
    }
#endif
#ifdef SAMPLE_BANK
    /* A recorded level can follow a sampled intermission. Clear the
       previous bank and its high-rate corrections before entering ADPCM. */
    canvas_reset((const CanvasProgram *)SAMPLE_BANK);
#endif
#ifdef SELECT_AUDIO_MAP
    recording = 0;
    if (RECORDED_SCORE) {
        const uint8_t *header = (const uint8_t *)score;
        sample_count = ((const uint32_t *)header)[1];
        recording = header + 8;
        sample_pos = 0;
        track = (Decoder){0};
        return;
    }
#endif
#ifdef COLUMN_SCORE
    streams[0] = 0;
    if (COLUMN_SCORE) {
        const uint8_t *header = score;
        streams[0] = header + 8;
        for (int i = 0; i < 4; i++, header += 2)
            streams[i+1] = streams[i] + (header[0] | header[1] << 8);
    }
#endif
    fm_reset();
    read_event();
}

static void event(const MusicEvent *e)
{
    if (fm_bank) {
        fm_event(e);
        return;
    }
#ifdef SAMPLE_BANK
    if (canvas_bank) {
        canvas_event(e);
        return;
    }
#endif
    Voice *slot = &voices[0];
    for (unsigned i = 0; i < VOICES; i++) {
        Voice *v = &voices[i];
        if (v->channel == e->channel && (v->key == e->key || e->key == 128)) {
            if (!e->velocity)
                v->target = 0;
            else if (v->gain || v->target) {
                slot = v;
                break;
            }
        }
        if ((!v->gain && !v->target) || (slot->gain && v->serial < slot->serial))
            slot = v;
    }
    if (!e->velocity)
        return;
    *slot = (Voice){.step = pitch_step[e->key],
                    .serial = ++serial,
                    .channel = e->channel,
                    .key = e->key,
                    .timbre = e->timbre,
                    .target = e->velocity * 8,
                    .life = RATE / 8};
}

static int music_sample(void)
{
#ifdef SELECT_AUDIO_MAP
    if (recording) return recorded_sample();
#endif
    while (!ticks_left) {
        if (next_event.channel == 255) {
            rewind_score();
            if (end_of_track()) return 0;
            continue;
        }
        event(&next_event);
        read_event();
    }
    tick_phase += score_clock;
    if (tick_phase >= score_period) {
        tick_phase -= score_period;
        ticks_left--;
    }
    if (fm_bank) return fm_sample();
#ifdef SAMPLE_BANK
    if (canvas_bank) return canvas_sample();
#endif
    int sum = 0;
    for (unsigned i = 0; i < VOICES; i++) {
        Voice *v = &voices[i];
        if (!v->gain && !v->target)
            continue;
        if (v->gain < v->target)
            v->gain += 8;
        if (v->gain > v->target)
            v->gain -= v->gain < 4 ? v->gain : 4;
        v->phase += v->step;
        unsigned p = v->phase >> 24;
        int wave = sine[p];
        switch (v->timbre) {
        case 1:
            wave = (wave + sine[(p * 2) & 255]) / 2;
            break;
        case 2:
            wave = (wave * 2 + sine[(p * 3) & 255]) / 3;
            break;
        case 3:
            wave = (wave + (p < 128 ? 96 : -96)) / 2;
            break;
        case 4:
            if (v->life > 0)
                v->life--;
            else
                v->target = 0;
            noise = noise * 1664525u + 1013904223u;
            wave = v->key <= 36 ? sine[p] : (int)(noise >> 24) - 128;
            wave = wave * v->life / (RATE / 8);
            break;
        }
        sum += wave * v->gain / 64;
    }
    return sum;
}

#ifdef __wasm__
/* The soundtrack worker loads a music-only map into a separate WASM instance. */
static int player_previous;
static float player_peak;
void player_start(void)
{
    audio_map = (const uint32_t *)0x20000;
    player_previous = 0;
    player_peak = 0;
    noise = 1;
    serial = 0;
    rewind_score();
}

const int16_t *player_chunk(void)
{
    static int16_t pcm[512];
    for (unsigned i = 0; i < 512; i++) {
        int s = music_sample();
        if (canvas_mix) {
            int mid = (player_previous + s) / 2 + canvas_clip(canvas_detail);
            int values[4] = {(player_previous + mid) / 2 + canvas_clip(canvas_first),
                             mid, (s + mid) / 2 + canvas_clip(canvas_third), s};
            float gain = music_trim(canvas_trim) / 32768.0f;
            for (int j = 0; j < 4; j++)
                pcm[i+j] = (int16_t)(32767 * music_master(values[j] * gain, &player_peak));
            i += 3;
            player_previous = s;
            continue;
        }
        pcm[i] = s < -32768 ? -32768 : s > 32767 ? 32767 : s;
    }
    return pcm;
}
#endif

/* A pitched effect must still consume every ADPCM nibble in order. Unity
   rate bypasses interpolation to reproduce the original sample exactly. */
static int effect_sample(unsigned i)
{
    const Sound *sound = &sounds[i];
    unsigned rate = (received[i] >> 8) & 255;
    unsigned phase = fraction[i];
    while (phase >= 128 && cursor[i] < sound->size) {
        previous_sample[i] = current_sample[i];
#ifdef SELECT_AUDIO_MAP
        Decoder *decoder = &effects_state[i];
        unsigned code = effect_code((const uint8_t *)sound->pcm, decoder);
        current_sample[i] = decode_nibble(decoder, code) >> 8;
#else
        current_sample[i] = sound->pcm[cursor[i]];
#endif
        cursor[i]++;
        phase -= 128;
    }
    if (phase >= 128) return 0;
    fraction[i] = phase + rate;
    int sample = current_sample[i];
    if (rate != 128)
        sample = previous_sample[i] + ((sample - previous_sample[i]) * (int)phase >> 7);
    return sample * (int)(received[i] & 255);
}

void audio_block(int32_t *out)
{
    if (loading_score) {
        for (int i = 0; i < 16; i++) out[i] = 0;
        return;
    }
    if (seen_reset != resets) {
        seen_reset = resets;
        rewind_score();
        for (unsigned i = 0; i < 256; i++) reflections[i] = 0;
        for (unsigned i = 0; i < EFFECT_COUNT; i++)
            cursor[i] = sounds[i].size;
    }
    uint8_t active[EFFECT_COUNT];
    unsigned count = 0;
    for (unsigned i = 0; i < EFFECT_COUNT; i++) {
        if (received[i] != requests[i]) {
            received[i] = requests[i];
            cursor[i] = 0;
            fraction[i] = 128;
            current_sample[i] = 0;
#ifdef SELECT_AUDIO_MAP
            effects_state[i] = (Decoder){0};
#endif
        }
        if (cursor[i] < sounds[i].size) active[count++] = i;
    }
    for (int w = 0; w < 8; w++) {
        uint32_t packed = 0, effects = 0;
        for (int half = 0; half < 2; half++) {
            int mix = music_paused ? 0 :
#ifdef MIX_CLOCK
                      canvas_mix ? 0 : /* Render natively in audio_link_block. */
#endif
                      music_sample();
            int sfx = 0;
            for (unsigned j = 0; j < count; j++) {
                unsigned i = active[j];
                if (cursor[i] < sounds[i].size) sfx += effect_sample(i);
            }
            unsigned echo = reflection_pos++ & 255;
            int taps = reflections[(echo - 141) & 255] - reflections[echo] / 2;
            reflections[echo] = sfx > 32767 ? 32767 : sfx < -32768 ? -32768 : sfx;
            sfx += (taps * (int)room_gain) >> 6;
            if (mix > 32767)
                mix = 32767;
            if (mix < -32768)
                mix = -32768;
            if (sfx > 32767) sfx = 32767;
            if (sfx < -32768) sfx = -32768;
            effects |= (uint32_t)(uint16_t)sfx << (16 * half);
            packed |= (uint32_t)(uint16_t)mix << (16 * half);
        }
        out[w] = (int32_t)packed;
        out[8+w] = (int32_t)effects;
    }
}

/* Convert 11025 Hz effects and recordings to the 12 kHz link. The pedal
 * bank renders directly at link rate and adds percussion corrections. */
void audio_link_block(int32_t out[MUSIC_WORDS])
{
    static int32_t source[16];
    static unsigned pos = 16, phase;
    static int prior[2], next[2];
    out[MUSIC_TAG] = 0;
    for (unsigned i = 0; i < 16; i++) {
        phase += 147;
        if (phase >= 160) {
            phase -= 160;
            if (pos == 16) { audio_block(source); pos = 0; }
            for (int bus = 0; bus < 2; bus++) {
                prior[bus] = next[bus];
                next[bus] = (int16_t)((uint32_t)source[8*bus + pos/2] >> (16*(pos&1)));
            }
            pos++;
        }
        int extra = 0, music = 0;
#ifdef MIX_CLOCK
        out[MUSIC_HIGH+i] = 0;
        if (canvas_mix && !music_paused && !loading_score && seen_reset == resets) {
            music = music_sample();
            extra = canvas_clip(canvas_detail);
            out[MUSIC_TAG] = VD_DETAIL;
            out[MUSIC_TRIM] = canvas_trim;
            out[MUSIC_HIGH+i] = (uint16_t)canvas_clip(canvas_first) |
                          ((uint32_t)(uint16_t)canvas_clip(canvas_third) << 16);
        }
#endif
        for (int bus = 0; bus < 3; bus++) {
            int value = bus == 2 ? extra : prior[bus] + (next[bus] - prior[bus]) * (int)phase / 160;
#ifdef MIX_CLOCK
            if (!bus) value = canvas_clip(value + music);
#else
            (void)music;
#endif
            int word = bus*8 + i/2;
            if (!(i & 1)) out[word] = (uint16_t)value;
            else out[word] |= (int32_t)((uint32_t)(uint16_t)value << 16);
        }
    }
}
