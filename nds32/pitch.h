#ifndef VALEDOOM_PITCH_H
#define VALEDOOM_PITCH_H

enum { WINDOW = 96, MAX_LAG = 76, FRAME = WINDOW + MAX_LAG };
static inline unsigned signal_span(const float *samples)
{
    float low = samples[0], high = low;
    for (int i = 1; i < FRAME; i++) {
        if (samples[i] < low) low = samples[i];
        if (samples[i] > high) high = samples[i];
    }
    return (unsigned)(high - low);
}

static inline float frequency(const float *frame)
{
    /* First strong local minimum of the waveform difference gives the
       fundamental period. Interpolate between sample lags for adjacent frets. */
    float diff[MAX_LAG + 1];
    float sum = 0;
    for (int lag = 1; lag <= MAX_LAG; lag++) {
        float err = 0;
        for (int i = 0; i < WINDOW; i++) {
            float delta = frame[i] - frame[i + lag];
            err += delta * delta;
        }
        sum += err;
        diff[lag] = sum > 0 ? err * lag / sum : 1;
        int k = lag - 1;
        if (k < 8 || diff[k] > 0.13f || diff[k] >= diff[k - 1] || diff[k] > diff[lag])
            continue;
        float offset = (diff[k - 1] - diff[lag]) / (2 * (diff[k - 1] + diff[lag] - 2 * diff[k]));
        float period = k + offset;
        return (GP5_SAMPLE_RATE / 8.0f) / period;
    }
    return 0;
}

static inline int pitch_key(float hz)
{
    static const float octave[] = {82.407f,87.307f,92.499f,97.999f,103.826f,110.0f,
                                   116.541f,123.471f,130.813f,138.591f,146.832f,155.563f};
    for (unsigned offset = 0; offset <= NOTE_MAX - NOTE_MIN; offset++) {
        float center = octave[offset % 12] * (1u << (offset / 12));
        if (hz > center * .974f && hz < center * 1.026f) return NOTE_MIN + offset;
    }
    return 0;
}
#endif
