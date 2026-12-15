/* Guitar effects run at 48 kHz with oversampled drive stages. */
#include "../nds32/effects.h"
#include "../nds32/music_bus.h"
#include "fx_models.h"

enum { FX_DELAY = 12000 }; /* 250 ms, also used for the shorter clean taps */

typedef struct {
    float envelope, gate, bass, dc, coupling, high_cut;
    float previous, midpoint[2], history[5];
    float fundamental, tracker, octave;
    float lfo, echo;
    float pick_low, interstage, supply, noise;
    unsigned hold;
    FxFilterState body, cone;
    unsigned open, positive, polarity;
    unsigned position, filled;
    FxFilterState mids, cabinet[FX_CAB_STAGES];
} FxState;

typedef struct {
    FxState state;
    int mode;
    float wet;
    int16_t delay[FX_DELAY];
} FxVoice;

typedef struct {
    FxVoice guitar;
    float previous_music, previous_sfx, music_peak;
} FxRack;

static inline float fx_limit(float x)
{
    return __builtin_fabsf(x) > 1 ? __builtin_copysignf(1, x) : x;
}

/* Unity through the middle. Compress only the output peaks with a smooth
   knee and leave headroom for the converter and for preset transitions. */
static inline float fx_headroom(float x)
{
    float excess = __builtin_fabsf(x) - 0.66f;
    if (excess <= 0) return x;
    return __builtin_copysignf(0.66f + excess / (1 + 4 * excess), x);
}

/* Soft knee, zero slope and curvature at both clipping points. */
static inline float fx_clip(float x)
{
    float a = fx_limit(0.5f * x);
    float sq = a * a;
    return a * (1.875f + sq * (0.375f * sq - 1.25f));
}

static inline float fx_gain_stages(FxState *s, const FxModel *model, float x)
{
    float pre = fx_clip(x * model->drive);
    pre += model->bias * pre * pre;
    // AC coupling between stages removes the asymmetric stage's DC bias.
    s->coupling += 0.0026f * (pre - s->coupling);
    s->high_cut += 0.46f * (pre - s->coupling - s->high_cut);
    float power = s->high_cut * model->power;
    if (model->speaker == FX_CLOSED_BACK) {
        // Split the gain over two valves. Keep slow intermodulation
        // products out of the last stage (about 46 Hz at 96 kHz).
        float valve = fx_clip(power * 0.74f);
        valve += 0.16f * valve * valve;
        s->interstage += 0.0030f * (valve - s->interstage);
        power = (valve - s->interstage) * (1.95f - 0.36f * s->supply);
    }
    return fx_clip(power);
}

static inline float fx_drive(FxState *s, const FxModel *model, float x)
{
    float a = fx_gain_stages(s, model, 0.5f * (s->previous + x));
    float b = fx_gain_stages(s, model, x);
    s->previous = x;
    // Eleven-tap half-band decimator. Fold symmetric pairs and omit zero taps.
    float *h = s->history;
    float y = 0.005f * (b + h[4]) - 0.042f * (h[0] + h[3])
            + 0.287f * (h[1] + h[2]) + 0.5f * s->midpoint[1];
    h[4] = h[3]; h[3] = h[2]; h[2] = h[1]; h[1] = h[0]; h[0] = b;
    s->midpoint[1] = s->midpoint[0];
    s->midpoint[0] = a;
    return y;
}

static inline void fx_octave(FxState *s, float x)
{
    // Reject upper harmonics before the Schmitt trigger. The threshold
    // follows the note envelope so that a quiet tail keeps tracking.
    s->fundamental += 0.032f * (x - s->fundamental);
    s->tracker += 0.032f * (s->fundamental - s->tracker);
    float threshold = 0.00015f + 0.13f * s->envelope;
    if (s->tracker > threshold && !s->positive) {
        s->positive = 1;
        s->polarity ^= 1;
    } else if (s->tracker < -threshold) s->positive = 0;
    float divided = s->polarity ? s->envelope : -s->envelope;
    s->octave += 0.018f * (divided - s->octave);
}

static inline float fx_tap(const FxVoice *v, unsigned delay)
{
    if (v->state.filled < delay) return 0;
    unsigned index = v->state.position + FX_DELAY - delay;
    if (index >= FX_DELAY) index -= FX_DELAY;
    return v->delay[index] / 32768.0f;
}

static inline __attribute__((always_inline)) float fx_space(FxVoice *v, float x)
{
    FxState *s = &v->state;
    float send = x;
    if (v->mode == FX_CLEAN) {
        // Fractional, smoothly modulated 14 ms tap plus a quiet early reflection.
        s->lfo += (0.62f / 48000.0f);
        if (s->lfo >= 1) s->lfo -= 1;
        float t = 2 * s->lfo - 1;
        float delay = (672 + 432 * t * (1 - __builtin_fabsf(t)));
        unsigned whole = (unsigned)delay;
        float a = fx_tap(v, whole), b = fx_tap(v, whole + 1);
        x = 0.85f * x + 0.29f * (a + (delay - whole) * (b - a)) + 0.08f * fx_tap(v, 3072);
    } else {
        // The feedback low-pass darkens each repeat and leaves room for new notes.
        s->echo += 0.30f * (fx_tap(v, FX_DELAY) - s->echo);
        send += 0.36f * s->echo;
        x += 0.26f * s->echo;
    }
    v->delay[s->position] = (int16_t)(32767 * fx_limit(send));
    if (++s->position == FX_DELAY) s->position = 0;
    if (s->filled < FX_DELAY) s->filled++;
    return x;
}

// For low- and high-pass sections b1 = +/-2*b0 and b2 = b0.
static inline float fx_pass(FxFilterState *state, const FxFilter *f, float x, float sign)
{
    float bx = f->b0 * x;
    float y = bx + state->z1;
    state->z1 = sign * bx + f->feedback1 * y + state->z2;
    state->z2 = bx + f->feedback2 * y;
    return y;
}

static inline __attribute__((always_inline)) float fx_render(
    FxVoice *v, float x, unsigned target)
{
    if (target >= FX_COUNT) target = FX_BYPASS;
    if (v->mode != (int)target && v->wet == 0) {
        // The fill count invalidates stale delay taps without clearing 24 KB in one interrupt.
        volatile uint8_t *bytes = (volatile uint8_t *)&v->state;
        for (unsigned i = 0; i < sizeof(v->state); i++) bytes[i] = 0;
        v->mode = (int)target;
    }
    if (!v->mode) return x;

    if (v->mode != (int)target) v->wet -= (1.0f / 256);
    else if (v->wet < 1) v->wet += (1.0f / 256);

    const FxModel *model = &fx_models[v->mode];
    const FxPickup *pickup = &fx_pickups[v->mode];
    float threshold = pickup->threshold;
    FxState *s = &v->state;
    float amplitude = __builtin_fabsf(x);
    float speed = amplitude > s->envelope ? 0.040f : model->release;
    s->envelope += speed * (amplitude - s->envelope);
    int high_gain = model->speaker == FX_CLOSED_BACK;
    if (high_gain) {
        // Learn only quiet input. A ringing chord must not raise its own
        // threshold. The 12 ms hold bridges one cycle of the low E.
        if (!s->open && s->envelope < threshold)
            s->noise += 0.0002f * (s->envelope - s->noise);
        threshold += 0.75f * s->noise;
    }
    if (s->envelope > threshold) {
        s->open = 1;
        if (high_gain) s->hold = 576;
    } else if (s->hold) s->hold--;
    else if (s->envelope < threshold * 0.55f) s->open = 0;
    float goal = s->open ? fx_limit((s->envelope - 0.5f * threshold) * pickup->expand) : 0;
    if (s->hold && s->envelope < threshold && goal < s->gate) goal = s->gate;
    s->gate += (goal > s->gate ? 0.025f : 0.0025f) * (goal - s->gate);


    s->dc += 0.002f * (x - s->dc);
    float input = x - s->dc;
    if (v->mode == FX_SUB) fx_octave(s, input);
    s->bass += 0.046f * (input - s->bass);
    // A quiet pickup drives both gain stages. Ease back the boost as
    // the input envelope rises to preserve the attack of hotter notes.
    input -= pickup->bass_cut * s->bass;
    float boost = pickup->gain / (1 + pickup->sag * s->envelope);
    input *= boost;
    if (high_gain) {
        // Focus the boost on pick attack before saturation. Roll
        // off the top of the boost instead of amplifying hiss.
        s->pick_low += 0.29f * (input - s->pick_low);
        input = 0.72f * s->pick_low + 0.28f * input;
    }

    float driven;
    if (v->mode == FX_CLEAN) {
        // A single, low-gain stage keeps headroom for clean chords.
        driven = fx_clip(input * model->drive);
        driven += model->bias * driven * driven;
        s->coupling += 0.0052f * (driven - s->coupling);
        driven = (driven - s->coupling) * model->power;
    } else driven = fx_drive(s, model, input);
    if (v->mode == FX_SUB) {
        // Sum the driven guitar, separately limited sub and clean pick
        // attack before the cabinet. No octave modulation of the preamp.
        float sub = fx_clip(14.0f * boost * s->octave);
        driven = 0.52f * driven + 0.83f * sub
               + 0.80f * boost * (x - s->dc - 0.40f * s->fundamental);
    }
    if (high_gain) {
        // A slow supply reacts to the load after clipping, independently
        // of the fast input gate. Let stronger attacks through the mix.
        float load = __builtin_fabsf(driven);
        s->supply += (load > s->supply ? 0.0014f : 0.00024f) * (load - s->supply);
        float touch = fx_limit(5.5f * s->envelope);
        driven *= 0.89f + 0.34f * touch - 0.12f * s->supply;
    }
    const FxFilter *mids = &model->mids;
    float y = fx_filter(&s->mids, mids, driven) * model->output * s->gate;
    const FxFilter *cabinet = fx_speakers[model->speaker];
    y = fx_pass(&s->cabinet[0], &cabinet[0], y, -2);
    y = fx_filter(&s->cabinet[1], &cabinet[1], y);
    y = fx_pass(&s->cabinet[2], &cabinet[2], y, 2);
    y = fx_pass(&s->cabinet[3], &cabinet[3], y, 2);
    if (high_gain) {
        y = fx_filter(&s->body, &fx_body, y);
        y = fx_filter(&s->cone, &fx_cone, y);
    }
    if (v->mode == FX_CLEAN || v->mode == FX_LEAD) y = fx_space(v, y);
    y = fx_headroom(y * pickup->level);
    return x + v->wet * (y - x);
}

#ifdef GP5_FAST
GP5_FAST
#endif
static float fx_process(FxVoice *v, float x, unsigned target)
{
    return fx_render(v, x, target);
}

static inline float fx_sample(FxVoice *v, float x, int target)
{
    return fx_process(v, x, target);
}

/* Guitar-only output is full-scale Q31. Preserve every input bit in bypass. */
static inline void fx_amp_block(FxRack *rack, unsigned setting, const int32_t *dry, int32_t *out)
{
    unsigned preset = setting & 7;
    for (unsigned i = 0; i < 64; i++) {
        float y = fx_process(&rack->guitar, dry[i] / 2147483648.0f, preset);
        out[i] = rack->guitar.mode ? (int32_t)(y * 2147483520.0f) : dry[i];
    }
}

#ifdef GP5_FAST
GP5_FAST
#endif
static void fx_block(FxRack *rack, unsigned setting, const int32_t *input, const int32_t *game, int32_t *out)
{
    int preset = setting & 7;
    float trim = (setting & FX_DETAIL) ? music_trim(game[MUSIC_TRIM]) : 1;
    if (!(setting & FX_DETAIL)) rack->music_peak = 0;
    for (unsigned n = 0; n < 16; n++) {
        unsigned shift = 16 * (n % 2);
        float music = (int16_t)((uint32_t)game[n/2] >> shift) / 32768.0f;
        float sfx = (int16_t)((uint32_t)game[8+n/2] >> shift) / 32768.0f;
        float previous_music = rack->previous_music, previous_sfx = rack->previous_sfx;
        /* Reconstruct the two original 24 kHz percussion samples. */
        float detail = (setting & FX_DETAIL) ?
            (int16_t)((uint32_t)game[16+n/2] >> shift) * (1.0f / 32768.0f) : 0;
        for (unsigned j = 0; j < 4; j++) {
            unsigned i = 4*n+j;
            float t = (j+1)*0.25f;
            float m = previous_music + t*(music-previous_music);
            m += detail * (j == 1 ? 1.0f : j == 3 ? 0.0f : 0.5f);
            if (setting & FX_DETAIL) {
                if (!(j & 1)) m += (int16_t)((uint32_t)game[MUSIC_HIGH+n] >> (j * 8))
                                    * (1.0f / 32768.0f);
                m = music_master(m * trim, &rack->music_peak);
            }
            float dry_sfx = previous_sfx + t*(sfx-previous_sfx);
            float g = fx_sample(&rack->guitar, input[i]/2147483648.0f, preset);
            float game_mix = fx_limit(m + dry_sfx);
            float sum = g + game_mix;
            out[i] = (int32_t)(sum * 1073741760.0f);
        }
        rack->previous_music = music;
        rack->previous_sfx = sfx;
    }
}
