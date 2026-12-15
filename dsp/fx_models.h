/* Voicings at 48 kHz. Biquads are normalised by a0, with feedback signs
   folded into the last two coefficients for transposed direct form II. */
typedef struct { float b0, b1, b2, feedback1, feedback2; } FxFilter;
typedef struct { float z1, z2; } FxFilterState;

static inline float fx_filter(FxFilterState *state, const FxFilter *f, float x)
{
    float y = f->b0 * x + state->z1;
    state->z1 = f->b1 * x + f->feedback1 * y + state->z2;
    state->z2 = f->b2 * x + f->feedback2 * y;
    return y;
}

enum FxSpeaker { FX_OPEN_BACK, FX_CLOSED_BACK, FX_BASS_CAB };
enum { FX_CAB_STAGES = 4 };

/* Each cabinet has a resonant high-pass, a cone presence peak and a fourth-
   order Butterworth rolloff. All coefficients are from analytic filters. */
static const FxFilter fx_speakers[][FX_CAB_STAGES] = {
    [FX_OPEN_BACK] = { /* 73 Hz, +2 dB at 2.4 kHz, rolloff at 5.9 kHz */
        {0.99457733f, -1.98915467f, 0.99457733f, 1.98910926f, -0.98920008f},
        {1.02112663f, -1.74691295f, 0.81568635f, 1.74691295f, -0.83681298f},
        {0.08624773f,  0.17249546f, 0.08624773f, 0.87105873f, -0.21604966f},
        {0.11195438f,  0.22390876f, 0.11195438f, 1.13068296f, -0.57850047f},
    },
    [FX_CLOSED_BACK] = { /* 86 Hz, +3.8 dB at 3.15 kHz, rolloff at 4.7 kHz */
        {0.99565745f, -1.99131490f, 0.99565745f, 1.99125181f, -0.99137800f},
        {1.05164377f, -1.65994891f, 0.76015575f, 1.65994891f, -0.81179953f},
        {0.05979565f,  0.11959131f, 0.05979565f, 1.06527117f, -0.30445378f},
        {0.07509411f,  0.15018823f, 0.07509411f, 1.33781618f, -0.63819264f},
    },
    [FX_BASS_CAB] = { /* 35 Hz, +1.5 dB at 1.8 kHz, rolloff at 3.7 kHz */
        {0.99673296f, -1.99346593f, 0.99673296f, 1.99345547f, -0.99347639f},
        {1.01217956f, -1.81908572f, 0.85859583f, 1.81908572f, -0.87077540f},
        {0.04020937f,  0.08041874f, 0.04020937f, 1.23759901f, -0.39843649f},
        {0.04880942f,  0.09761884f, 0.04880942f, 1.50229881f, -0.69753649f},
    },
};

typedef struct {
    float release;                 /* envelope follower */
    float drive, bias;             /* first gain stage */
    float power, output;           /* second gain stage and level trim */
    enum FxSpeaker speaker;
    FxFilter mids;
} FxModel;

static const FxModel fx_models[] = {
    [FX_CRUNCH] = { /* Open, touch-sensitive drive, +2.4 dB at 1050 Hz */
        0.0007f, 6.0f, 0.18f, 1.6f, 0.43f, FX_OPEN_BACK,
        {1.02208907f, -1.84363490f, 0.83909806f, 1.84363490f, -0.86118713f}
    },
    [FX_RHYTHM] = { /* Dense low mids, -4 dB at 650 Hz */
        0.0013f, 13.0f, 0.07f, 2.9f, 0.30f, FX_CLOSED_BACK,
        {0.97739966f, -1.87072712f, 0.90011944f, 1.87072712f, -0.87751910f}
    },
    [FX_SUB] = { /* Low octave plus the original note, -2.5 dB at 490 Hz */
        0.0008f, 7.5f, 0.06f, 1.8f, 0.45f, FX_BASS_CAB,
        {0.99012159f, -1.91705597f, 0.93088458f, 1.91705597f, -0.92100618f}
    },
    [FX_CLEAN] = { /* Headroom for chords with chorus, -3 dB at 470 Hz */
        0.0004f, 3.0f, 0.045f, 1.12f, 0.87f, FX_OPEN_BACK,
        {0.98724411f, -1.90902849f, 0.92540299f, 1.90902849f, -0.91264710f}
    },
    [FX_RIP] = { /* Fast gate, tight input bass, -5.5 dB at 475 Hz */
        0.0025f, 23.0f, 0.04f, 4.6f, 0.27f, FX_CLOSED_BACK,
        {0.98081474f, -1.91449997f, 0.93739195f, 1.91449997f, -0.91820669f}
    },
    [FX_LEAD] = { /* Sustained mid-forward lead, +4 dB at 960 Hz */
        0.0005f, 12.0f, 0.12f, 2.5f, 0.26f, FX_CLOSED_BACK,
        {1.03640352f, -1.86073174f, 0.83911725f, 1.86073174f, -0.87552078f}
    },
};

/* A pickup can be much quieter than the line-level synth. The threshold
   sets the gate opening level, expand softens the transition, and sag
   reduces the input boost as hotter pickups drive the amp. */
typedef struct {
    float threshold, gain, sag, level, bass_cut, expand;
} FxPickup;

static const FxPickup fx_pickups[] = {
    [FX_CRUNCH] = {0.0012f, 12.0f, 16.0f, 1.05f, 0.32f, 225.0f},
    [FX_RHYTHM] = {0.0019f, 20.0f, 23.0f, 1.09f, 0.67f, 142.0f},
    [FX_SUB]    = {0.0012f,  5.8f, 24.0f, 1.18f, 0.08f, 210.0f},
    [FX_CLEAN]  = {0.0009f,  4.7f, 21.0f, 1.60f, 0.16f, 300.0f},
    [FX_RIP]    = {0.0024f, 25.0f, 26.0f, 1.22f, 0.82f, 155.0f},
    [FX_LEAD]   = {0.0014f, 13.0f, 14.0f, 1.25f, 0.46f, 150.0f},
};

/* Extra closed-back guitar voicing at 48 kHz. The body peak reinforces
   muted low strings. The narrow dip softens the cone peak's upper edge. */
static const FxFilter fx_body = { /* 116 Hz, Q 1.25, +2.4 dB */
    1.001674658f, -1.989246706f, 0.987801395f, 1.989246706f, -0.989476053f
};
static const FxFilter fx_cone = { /* 4070 Hz, Q 3, -4.5 dB */
    0.960034555f, -1.552529242f, 0.842282026f, 1.552529242f, -0.802316581f
};
