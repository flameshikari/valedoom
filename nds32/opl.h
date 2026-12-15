/* Small integer two-operator FM renderer for WAD GENMIDI patches. Operators
 * run at 2x the link rate, envelopes every four output samples. No ROMs. */
#ifndef FM_BANK
#define FM_BANK ((const uint8_t *const *)0)
#endif

enum { FM_VOICES = 18, FM_OFF = 128 << 12 };
typedef struct {
    uint32_t phase, step;
    int attenuation, sustain, attack, decay, release, level;
    int gain, multiplier, waveform, flags;
} Operator;

typedef struct {
    Operator mod, carrier;
    int channel, key, velocity, gain, fine, layer, additive, feedback;
    int last, previous, released;
    unsigned age, pitch;
} FmVoice;

static FmVoice fm_voices[FM_VOICES];
static const uint8_t *const *fm_bank;
static const int8_t *fm_wave;
static int fm_volume[16], fm_bend[16], fm_dc;
static unsigned fm_time, fm_serial;

static void fm_reset(void)
{
    fm_bank = FM_BANK;
    fm_wave = sine;
    fm_time = fm_serial = fm_dc = 0;
    for (unsigned i = 0; i < FM_VOICES; i++) fm_voices[i].age = 0;
    for (unsigned i = 0; i < 16; i++) {
        fm_volume[i] = 100;
        fm_bend[i] = 0;
    }
}

/* Attenuation in 0.75 dB units with 12 fractional bits. Each increase
 * of the rate nibble approximately halves the corresponding time. */
static int fm_rate(int nibble, int scale)
{
    if (!nibble) return 0;
    int rate = nibble * 4 + scale;
    if (rate > 60) rate = 60;
    return ((4 + (rate & 3)) << (rate >> 2)) * 5 >> 3;
}

static void fm_operator(Operator *o, const uint8_t *r, int note)
{
    static const uint8_t multiples[] = {1,2,4,6,8,10,12,14,16,18,20,20,24,24,30,30};
    static const uint8_t ksl_shift[] = {8,1,2,0};
    int scale = note / ((r[0] & 16) ? 6 : 24);
    int ksl = note > 6 ? (note - 6) * 2 / 3 : 0;
    o->flags = r[0];
    o->multiplier = multiples[r[0] & 15];
    o->waveform = r[3] & 7;
    o->phase = 0;
    o->level = (r[5] & 63) + (ksl >> ksl_shift[r[4] >> 6]);
    o->attack = fm_rate(r[1] >> 4, scale);
    o->decay = fm_rate(r[1] & 15, scale);
    o->sustain = (r[2] >> 4) == 15 ? (124 << 12) : (r[2] >> 4) << 14;
    o->release = fm_rate(r[2] & 15, scale);
    o->attenuation = o->attack >= 81920 ? 0 : FM_OFF;
    if (!o->attenuation) o->attack = 0;
    o->gain = 0;
}

static void fm_tune(FmVoice *v)
{
    /* Bend and layer detune are in 1/32 semitones. Approximate 2^(n/384)
     * over the small bend interval, keeping products within 32 bits. */
    int n = fm_bend[v->channel] + v->fine;
    int delta = (n * 1893 + (n * n * 7 >> 2)) >> 6;
    uint32_t step = (v->pitch >> 2) + (int)(v->pitch >> 16) * delta;
    v->mod.step = step * v->mod.multiplier;
    v->carrier.step = step * v->carrier.multiplier;
    v->gain = fm_volume[v->channel] * v->velocity;
}

static void fm_event(const MusicEvent *e)
{
    int ch = e->channel;
    if (e->key == 129) fm_bend[ch] = e->velocity - 64;
    if (e->key == 130) fm_volume[ch] = e->velocity;
    if (e->key >= 128 || !e->velocity) {
        for (FmVoice *v = fm_voices; v < fm_voices + FM_VOICES; v++) {
            if (!v->age || v->channel != ch) continue;
            if (e->key >= 129) fm_tune(v);
            else if (e->key == 128 || e->key == v->key) v->released = 1;
        }
        return;
    }

    const uint8_t *patch = fm_bank[e->timbre];
    if (!patch) return;
    for (int layer = 0; layer <= !!(patch[0] & 4); layer++) {
        /* Retire tails and optional layers before stealing a main note. */
        FmVoice *slot = 0;
        unsigned oldest = ~0u;
        for (FmVoice *v = fm_voices; v < fm_voices + FM_VOICES; v++) {
            if (!v->age) { slot = v; break; }
            if (layer && !v->released && !v->layer) continue;
            unsigned rank = v->age + (!v->released << 30) + (!v->layer << 29);
            if (rank < oldest) { oldest = rank; slot = v; }
        }
        if (!slot) return;
        const uint8_t *r = patch + 4 + layer * 16;
        int note = (ch == 9 ? 60 : e->key) + (int16_t)(r[14] | r[15] << 8);
        if (patch[0] & 1) note = patch[3];
        while (note < 0) note += 12;
        while (note > 95) note -= 12;
        fm_operator(&slot->mod, r, note);
        fm_operator(&slot->carrier, r + 7, note);
        slot->pitch = pitch_step[note + 12];
        slot->channel = ch;
        slot->key = e->key;
        slot->velocity = e->velocity;
        slot->layer = layer;
        slot->fine = layer ? patch[2] / 2 - 64 : 0;
        slot->additive = r[6] & 1;
        slot->feedback = (1 << ((r[6] >> 1) & 7)) >> 1;
        slot->last = slot->previous = slot->released = 0;
        slot->age = ++fm_serial;
        fm_tune(slot);
    }
}

static void fm_envelope(Operator *o, int released)
{
    static const uint16_t gain[] = {16384,15024,13777,12634,11585,10624,9742,8933};
    int a = o->attenuation;
    if (released) {
        o->attack = 0;
        a += o->release ? o->release : 5;
    }
    else if (o->attack) {
        a -= 1 + (((a >> 6) + 1) * o->attack >> 7);
        if (a <= 0) a = o->attack = 0;
    } else if (a < o->sustain) {
        a += o->decay;
        if (a > o->sustain) a = o->sustain;
    } else if (!(o->flags & 32)) a += o->release;
    o->attenuation = a > FM_OFF ? FM_OFF : a;
    int level = (a >> 12) + o->level;
    if (o->flags & 128) {
        unsigned lfo = (fm_time >> 8) & 7;
        level += lfo < 4 ? lfo : 7 - lfo;
    }
    o->gain = level >= 120 ? 0 : gain[level & 7] >> (level >> 3);
}

static inline int fm_output(Operator *o, int offset)
{
    unsigned p = ((o->phase >> 24) + offset) & 255;
    unsigned step = o->step;
    if (o->flags & 64) step += (fm_time & 1024) ? step >> 8 : -(step >> 8);
    o->phase += step;
    int s = fm_wave[p];
    switch (o->waveform) {
    case 1: if (p & 128) s = 0; break;
    case 2: s = fm_wave[p & 127]; break;
    case 3: s = (p & 64) ? 0 : fm_wave[p & 63]; break;
    case 4: s = (p & 128) ? 0 : fm_wave[p * 2]; break;
    case 5: s = (p & 128) ? 0 : fm_wave[(p * 2) & 127]; break;
    case 6: s = (p & 128) ? -127 : 127; break;
    case 7: s = 127 - (int)p; break;
    }
    return s * o->gain >> 14;
}

static int fm_sample(void)
{
    int sum = 0;
    for (FmVoice *v = fm_voices; v < fm_voices + FM_VOICES; v++) {
        if (!v->age) continue;
        if (!(fm_time & 3)) {
            fm_envelope(&v->mod, v->released);
            fm_envelope(&v->carrier, v->released);
            if (!v->carrier.attack && v->carrier.attenuation >= FM_OFF &&
                (!v->additive || (!v->mod.attack && v->mod.attenuation >= FM_OFF))) {
                v->age = 0;
                continue;
            }
        }
        int sample = 0;
        for (int i = 0; i < 2; i++) {
            int fb = (v->last + v->previous) * v->feedback >> 5;
            v->previous = v->last;
            v->last = fm_output(&v->mod, fb);
            sample += fm_output(&v->carrier, v->additive ? 0 : v->last * 8);
            if (v->additive) sample += v->last;
        }
        sum += sample * v->gain >> 10;
    }
    fm_time++;
    /* Half-wave instruments introduce a DC offset. */
    fm_dc += sum - (fm_dc >> 7);
    return sum - (fm_dc >> 7);
}
