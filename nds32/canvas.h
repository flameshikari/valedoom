/* The pedal bank plays at 12 kHz with 24/48 kHz percussion.
   The builder renders mono samples at velocity 112
   and CC7 = 100. Normalising each sample to signed PCM8 retains quiet attacks.
   The bank and the per-program zone tables hold native 32-bit flash pointers. */
typedef struct {
    uint16_t length, loop;
    uint8_t root, release; /* 0 = family envelope, 1..12 = decay shift, 24/48 = kit rate in kHz. */
    uint16_t peak;
    int8_t pcm[];
} CanvasPatch;
_Static_assert(sizeof(CanvasPatch) == 8, "GM patch header");
typedef const CanvasPatch *const *CanvasProgram;
static const CanvasProgram *canvas_bank;
static int canvas_mix, canvas_detail, canvas_first, canvas_third;
static unsigned canvas_trim;
static int canvas_kit;

enum { CANVAS_VOICES = 16, CANVAS_DRUM = 128, CANVAS_PAIRED = 24, CANVAS_QUAD = 48,
       CANVAS_WIDE = 128 /* high bit on a pitched 24 kHz sample */ };
typedef struct {
    const CanvasPatch *patch;
    uint32_t phase, step, pitch, serial;
    int envelope, gain, target, last;
    uint16_t attack;
    uint8_t channel, key, velocity, family, release, lfo_start;
} CanvasVoice;

/* Attack length and exponential decay/release time constants in powers
   of two samples. Sustain is a fraction of 256. The recorded attacks are
   already present, so the extra ramp is short for plucked instruments. */
static const struct { uint8_t attack, decay, sustain, release; } canvas_shape[] = {
    {3, 13,   0, 9}, {3, 12,   0, 9}, /* piano, chromatic percussion */
    {4, 12, 244, 7}, {3, 13, 208, 8}, /* organ, guitar */
    {3, 13, 176, 7}, {5, 13, 216, 9}, /* bass, strings */
    {7, 13, 224,10}, {5, 12, 208, 8}, /* ensemble, brass */
    {5, 12, 204, 8}, {5, 12, 212, 8}, /* reed, pipe */
    {4, 13, 224, 8}, {7, 13, 232,10}, /* synth lead, pad */
    {6, 13, 212,10}, {3, 12,  64, 8}, /* synth FX, ethnic */
    {3, 11,   0, 8}, {3, 12,  32, 9}, /* percussive, effects */
    {2, 15, 255, 6},                  /* one-shot drums */
    {14,14, 240, 8},                  /* reverse cymbal, 1.37 s crescendo */
};
static CanvasVoice canvas_voices[CANVAS_VOICES];
static int canvas_bend[16], canvas_volume[16];
static uint8_t canvas_mod[16];
static int16_t canvas_room[1024], canvas_chorus[256];
static uint32_t canvas_serial, canvas_time;
static int canvas_tail, canvas_damp, canvas_dc;

static void canvas_reset(const CanvasProgram *bank)
{
    canvas_bank = bank;
    canvas_detail = canvas_first = canvas_third = 0;
#ifdef MIX_SCORE
    canvas_mix = bank != 0;
    canvas_trim = canvas_mix ? MIX_GAIN : 0;
    canvas_kit = canvas_mix ? MIX_KIT : 0;
#endif
    if (!bank) return;
    canvas_serial = canvas_time = 0;
    canvas_tail = canvas_damp = canvas_dc = 0;
    for (unsigned i = 0; i < CANVAS_VOICES; i++) canvas_voices[i].patch = 0;
    for (unsigned i = 0; i < 16; i++) {
        canvas_bend[i] = 0;
        canvas_volume[i] = 100;
        canvas_mod[i] = 0;
    }
    /* No libc in the browser preview. Clear once per score, without a stack copy. */
    for (unsigned i = 0; i < 1024; i++) ((volatile int16_t *)canvas_room)[i] = 0;
    for (unsigned i = 0; i < 256; i++) ((volatile int16_t *)canvas_chorus)[i] = 0;
}

static uint32_t canvas_pitch(int delta)
{
    static const uint32_t ratios[] = {
        65536, 69433, 73562, 77936, 82570, 87480, 92682, 98193, 104032, 110218, 116772, 123715
    };
    /* Several zones can share a sample. Allow eight octaves each way. */
    if (delta < -96) delta = -96;
    if (delta > 96) delta = 96;
    int octave = (delta + 96) / 12 - 8;
    uint32_t ratio = ratios[(delta + 96) % 12];
    return octave < 0 ? ratio >> -octave : ratio << octave;
}

static void canvas_tune(CanvasVoice *v)
{
    int bend = canvas_bend[v->channel];
    v->step = v->patch->release == CANVAS_QUAD ? 262144 :
              v->patch->release == CANVAS_PAIRED ? 131072 :
              v->pitch + (((int)(v->pitch >> 4) * bend) >> 10);
    /* Velocity and CC7 each follow a squared response. Dividing by 64
       before the last multiply keeps even a 16-bit peak in uint32_t. */
    unsigned level = v->velocity * canvas_volume[v->channel];
    unsigned power = (level * level + 2048) >> 12;
    v->target = (power * v->patch->peak + 15312) / 30625; /* (112 * 100 / 64)^2 */
    if (v->channel == 9 && v->key >= 42 && v->patch->release >= CANVAS_PAIRED)
        v->target += v->target * canvas_kit / 4;
    if (v->target > 16384) v->target = 16384;
}

static int canvas_hat(int key) { return key == 42 || key == 44 || key == 46; }

static void canvas_event(const MusicEvent *e)
{
    unsigned ch = e->channel;
    if (ch >= 16 || e->velocity > 127) return;
    if (e->key == 131) {
        if (ch != 9) canvas_mod[ch] = e->velocity;
        return;
    }
    if (e->key == 129) {
        /* Q14 change in pitch for a bend of up to two semitones. */
        int n = (int)e->velocity - 64;
        canvas_bend[ch] = (n * 1893 + (n * n * 7 >> 2)) >> 6;
    }
    if (e->key == 130) canvas_volume[ch] = e->velocity;
    if (e->key >= 128 || !e->velocity) {
        for (CanvasVoice *v = canvas_voices; v < canvas_voices + CANVAS_VOICES; v++) {
            if (!v->patch || v->channel != ch) continue;
            if (e->key >= 129) canvas_tune(v);
            else if (e->key == 128) v->release = 5;
            else if (v->key == e->key && ch != 9 && !v->release) {
                unsigned release = v->patch->release & ~CANVAS_WIDE;
                v->release = release > 0 && release <= 12 ? release : canvas_shape[v->family].release;
            }
        }
        return;
    }

    int drum = e->timbre == CANVAS_DRUM;
    if (e->timbre > CANVAS_DRUM || !canvas_bank || !canvas_bank[e->timbre]) return;
    const CanvasPatch *patch = canvas_bank[e->timbre][drum ? e->key : e->key / 8];
    if (!patch || !patch->length || patch->loop >= patch->length || !patch->peak) return;
    if (patch->release == CANVAS_QUAD && ((patch->length & 3) || patch->loop)) return;
    CanvasVoice *slot = canvas_voices;
    unsigned best = ~0u;
    for (CanvasVoice *v = canvas_voices; v < canvas_voices + CANVAS_VOICES; v++) {
        if (v->patch && v->channel == ch &&
            (v->key == e->key || (drum && canvas_hat(e->key) && canvas_hat(v->key))))
            v->release = 4;
        /* Prefer free slots, quiet tails, then older held notes. Protect
           the leading edge of a fresh note even while its gain is low. */
        unsigned rank = !v->patch ? 0 : 1 + (!v->release << 16) + (!!v->attack << 15)
                        + ((v->gain * v->envelope) >> 16);
        if (rank < best || (rank == best && v->serial < slot->serial)) {
            slot = v;
            best = rank;
        }
    }
    if (slot->patch) canvas_tail += slot->last;
    slot->patch = patch;
    slot->family = e->timbre == 119 && (patch->release & CANVAS_WIDE) ? 17 : e->timbre >> 3;
    slot->channel = ch;
    slot->key = e->key;
    slot->velocity = e->velocity;
    slot->lfo_start = canvas_time >> 3;
    slot->phase = slot->envelope = slot->release = slot->last = 0;
    slot->serial = ++canvas_serial;
    slot->pitch = drum ? 65536 : canvas_pitch((int)e->key - patch->root);
    if (patch->release & CANVAS_WIDE) slot->pitch *= 2;
    slot->attack = 65536u >> canvas_shape[slot->family].attack;
    canvas_tune(slot);
    slot->gain = slot->target;
}

static inline int canvas_voice(CanvasVoice *v)
{
    const CanvasPatch *p = v->patch;
    int env = v->envelope;
    if (v->release) {
        env -= 1 + (env >> v->release);
        if (env <= 0) { v->patch = 0; return 0; }
    } else if (v->attack) {
        env += v->attack;
        if (env == 65536) v->attack = 0;
    } else {
        unsigned sustain = canvas_shape[v->family].sustain, decay = canvas_shape[v->family].decay;
        int diff = env - (int)(sustain << 8);
        if (diff > 0) env -= 1 + (diff >> decay);
        if (!env) { v->patch = 0; return 0; }
    }
    v->envelope = env;
    int change = v->target - v->gain;
    if (change) v->gain += (change + (change > 0 ? 15 : -15)) / 16;

    unsigned step = v->step;
    int mod = canvas_mod[v->channel];
    if (mod) {
        /* CC1 vibrato, independent of the pitch wheel. Two parabolic
           half-waves approximate a 5.86 Hz sine at 12 kHz, ±33 cents at
           full depth. Restart the phase at each pluck, even before CC1. */
        int u = (int)((canvas_time - (v->lfo_start << 3) + 320) & 2047) - 1024;
        int lfo = u * (1024 - (u < 0 ? -u : u)) >> 7;
        step += ((int)(step >> 8) * ((lfo * mod * 5) >> 8)) >> 10;
    }
    unsigned pos = v->phase >> 16, fraction = v->phase & 65535;
    unsigned next = pos + 1 == p->length ? p->loop : pos + 1;
    int a = p->pcm[pos], b = next ? p->pcm[next] : 0;
    if (p->release == CANVAS_QUAD) {
        /* Encode the difference from linear interpolation. Other voices
           still use one envelope step and one sample per 12 kHz tick. */
        int gain = (v->gain * (env >> 4)) >> 12;
        int x1 = a * gain >> 4, x2 = b * gain >> 4;
        int x3 = p->pcm[pos+2] * gain >> 4, x4 = p->pcm[pos+3] * gain >> 4;
        canvas_first += x1 - (v->last + x2) / 2;
        canvas_third += x3 - (x2 + x4) / 2;
        canvas_detail += x2 - (v->last + x4) / 2;
        v->last = x4;
    } else if (p->release == CANVAS_PAIRED) {
        /* Two consecutive kit samples share one envelope update. Send the
           second in the normal mix and only the missing midpoint separately. */
        int gain = (v->gain * (env >> 4)) >> 12;
        int end = (b * gain) >> 4;
        canvas_detail += ((a * gain) >> 4) - (v->last + end) / 2;
        v->last = end;
    } else {
        int pcm = a * 256 + (b - a) * (int)(fraction >> 8);
        int sample = ((pcm * v->gain >> 12) * (env >> 4)) >> 12;
        if (p->release & CANVAS_WIDE) {
            unsigned half = fraction + (step >> 1);
            unsigned at = pos + (half >> 16);
            int end = 0;
            if (at >= p->length && p->loop)
                at = p->loop + (at - p->length) % (p->length - p->loop);
            if (at < p->length) {
                unsigned after = at + 1 == p->length ? p->loop : at + 1;
                int first = p->pcm[at], second = after ? p->pcm[after] : 0;
                int y = first * 256 + (second - first) * (int)((half >> 8) & 255);
                end = ((y * v->gain >> 12) * (env >> 4)) >> 12;
            }
            canvas_detail += sample - (v->last + end) / 2;
            sample = end;
        }
        v->last = sample;
    }

    /* Preserve fractional pitch even across a wrap. A highly transposed
       voice may skip more than one short loop in a single output sample. */
    fraction += step;
    pos += fraction >> 16;
    if (pos >= p->length) {
        if (!p->loop) {
            v->patch = 0;
            canvas_tail += v->last;
            return v->last;
        }
        pos = p->loop + (pos - p->length) % (p->length - p->loop);
    }
    v->phase = (pos << 16) | (fraction & 65535);
    return v->last;
}

static inline int canvas_clip(int x)
{
    return x < -32768 ? -32768 : x > 32767 ? 32767 : x;
}

static int canvas_sample(void)
{
    canvas_detail = canvas_first = canvas_third = 0;
    /* A short shared fade retains the last value when a voice is stolen. */
    canvas_tail = canvas_tail * 15 / 16;
    int melodic = 0, drums = canvas_tail, dry = 0, guitar = 0;
    for (CanvasVoice *v = canvas_voices; v < canvas_voices + CANVAS_VOICES; v++) {
        if (!v->patch) continue;
        int sample = canvas_voice(v);
        if (v->channel == 9) {
            drums += sample;
            /* Send kick and hi-hats to the room at a quarter of the
               snare/crash level. Keep the direct attack at its original level. */
            if (v->key == 35 || v->key == 36 || canvas_hat(v->key))
                dry += sample;
        } else {
            melodic += sample;
            if (v->family == 3) guitar += sample;
        }
    }
    unsigned t = canvas_time++;
    /* Fractional chorus, about 15 ms with a 0.34 Hz sweep. Leave the drum
       attacks dry. A shared, damped three-tap room follows the whole mix. */
    int u = (int)(t & 32767) - 16384;
    int delay = 167 * 256 + ((u * (16384 - (u < 0 ? -u : u))) >> 14);
    unsigned index = t - (delay >> 8);
    int a = canvas_chorus[index & 255], b = canvas_chorus[(index - 1) & 255];
    int wet = a + (((b - a) * (delay & 255)) >> 8);
    /* Double the send for GM guitars only. Preserve the dry pick attack,
       and feed the room from both the direct guitar and the moving tap. */
    canvas_chorus[t & 255] = canvas_clip(melodic + guitar);
    int mix = melodic + drums + wet / 9;
    int echo = canvas_room[(t - 443) & 1023] + canvas_room[(t - 709) & 1023]
             + canvas_room[(t - 937) & 1023];
    canvas_damp += (echo / 3 - canvas_damp) / 2;
    canvas_room[t & 1023] = canvas_clip((mix + guitar - (dry - dry / 4)) / 2 + canvas_damp * 5 / 8);
    mix += canvas_damp / 4;
    mix -= canvas_dc >> 8;
    canvas_dc += mix;
    if (canvas_mix) {
        mix += mix / 4;
        canvas_detail += canvas_detail / 4;
        canvas_first += canvas_first / 4;
        canvas_third += canvas_third / 4;
    }
    if (mix > 24576) mix = 24576 + (mix - 24576) / 4;
    if (mix < -24576) mix = -24576 + (mix + 24576) / 4;
    return canvas_clip(mix);
}
