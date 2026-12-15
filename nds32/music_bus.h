#ifndef VALEDOOM_MUSIC_BUS_H
#define VALEDOOM_MUSIC_BUS_H

/* 16 frames at 12 kHz per block. The correction streams reconstruct
   percussion at 24 and 48 kHz before the music-only limiter. */
enum { MUSIC_TAG = 24, MUSIC_TRIM, MUSIC_HIGH, MUSIC_WORDS = MUSIC_HIGH + 16 };

/* Track the louder peaks with a 42 ms release. The soft knee approaches
   0.86, leaving room for the guitar and sound effects at the final mix. */
static inline float music_master(float sample, float *peak)
{
    float level = __builtin_fabsf(sample);
    float decayed = *peak * 0.9995f;
    *peak = level > decayed ? level : decayed;
    float excess = *peak - 0.68f;
    if (excess <= 0) return sample;
    return sample * ((0.68f + 0.18f * excess / (0.18f + excess)) / *peak);
}

static inline float music_trim(unsigned gain)
{
    return gain && gain <= 1536 ? gain * (1.0f / 256) : 2.0f;
}
#endif
