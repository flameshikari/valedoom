#ifndef VALEDOOM_EFFECT_BITS_H
#define VALEDOOM_EFFECT_BITS_H
#include <stdint.h>

typedef struct {
    int16_t value;
    uint8_t index, previous;
    unsigned state, offset;
} Decoder;

static const uint16_t steps[] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55,
    60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411,
    1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500,
    20350, 22385, 24623, 27086, 29794, 32767
};

static int decode_nibble(Decoder *state, unsigned code)
{
    static const int8_t jumps[] = {-1,-1,-1,-1,2,4,6,8};
    int step = steps[state->index], delta = step >> 3;
    if (code & 4) delta += step;
    if (code & 2) delta += step >> 1;
    if (code & 1) delta += step >> 2;
    int value = state->value + ((code & 8) ? -delta : delta);
    if (value > 32767) value = 32767;
    if (value < -32768) value = -32768;
    int index = state->index + jumps[code & 7];
    state->index = index < 0 ? 0 : index > 88 ? 88 : index;
    state->value = value;
    return value;
}

/* Byte-normalized rANS, inverse of game_audio.pack_effect. Each row
   contains 15 cumulative frequencies with implicit bounds 0 and 256. */
static inline unsigned effect_code(const uint8_t *stream, Decoder *decoder)
{
    if (!decoder->offset) {
        decoder->state = stream[60] | stream[61] << 8 | stream[62] << 16;
        decoder->offset = 63;
    }
    unsigned prev = decoder->previous;
    unsigned context = 2 * ((prev & 7) > 1) + ((prev >> 3) ^ (decoder->value < 0));
    const uint8_t *cdf = stream + 15 * context;
    unsigned slot = decoder->state & 255;
    unsigned symbol = 0;
    for (unsigned step = 8; step; step >>= 1)
        if (slot >= cdf[symbol + step - 1]) symbol += step;
    unsigned low = symbol ? cdf[symbol - 1] : 0;
    unsigned high = symbol < 15 ? cdf[symbol] : 256;
    unsigned state = (high - low) * (decoder->state >> 8) + slot - low;
    if (state < 65536) state = (state << 8) | stream[decoder->offset++];
    decoder->state = state;
    unsigned sign = (symbol ^ prev) & 8;
    unsigned magnitude = symbol & 7;
    unsigned step = steps[decoder->index];
    if (step < 1024) {
        /* Recover the IMA magnitude from the ranked 8-bit source grid.
           Three comparisons implement min(7, 4 * distance / step). */
        unsigned first = sign ? ((decoder->value - 1) & 255) + 1 : (-decoder->value & 255);
        unsigned delta = 4 * (first + 256 * magnitude);
        magnitude = 0;
        for (unsigned bit = 4; bit; bit >>= 1) {
            if (delta >= step * bit) {
                magnitude += bit;
                delta -= step * bit;
            }
        }
    }
    decoder->previous = sign | magnitude;
    return decoder->previous;
}
#endif
