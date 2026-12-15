#include "effects.h"
#include "../nds32/fx_link.h"
_Static_assert(VD_WORDS == GP5_LINK_WORDS && VD_SEQUENCE > (int)MUSIC_WORDS, "Audio link size");
_Static_assert(GP5_BLOCK == 64 && GP5_SAMPLE_RATE == 48000, "Audio format");
static FxRack rack GP5_LARGE;
static unsigned setting = FX_CRUNCH;
static unsigned local_amp;
static void fw_init(void) {}

/* OpenGP5 restarts a stalled slave on the control core. Its SPI master
   also needs a way out if the previous DMA never completes. The early
   hook runs after spi1_take and before the next transfer, never during
   loader handover. ST[22] counts skipped starts, even with stale RX data. */
static void fw_link_early(const int32_t *in, int32_t *lo)
{
    (void)in; (void)lo;
#if defined(AUDIO_SPI1) && !defined(GP5_HOST)
    static uint32_t last_busy, busy, empty, attempts, last_seq, stale;
    const int32_t *li = gp5_link_in();
    uint32_t seq = li[VD_SEQUENCE];
    uint32_t skipped = ST[22];
    busy = skipped != last_busy ? busy + 1 : 0;
    last_busy = skipped;
    empty = li[0] ? 0 : empty + 1;
    stale = seq && seq == last_seq ? stale + 1 : 0;
    last_seq = seq;
    /* Allow normal startup, a single late frame and the slave's 50 ms
       retry. An empty stream for 64 blocks is about 85 ms at 48 kHz. */
    if (busy < 8 && stale < 8 && empty < 64) return;
    spi1_quiet();
    spi1_init();
    lo[0] = 0; /* discard the pending return packet */
    if (attempts++ < 2)
        gp5_log("SPI restart: busy %u, stale %u, empty %u, starts %u",
                (unsigned)busy, (unsigned)stale, (unsigned)empty, (unsigned)ST[21]);
    last_seq = stale = busy = empty = 0;
#endif
}

static void send_pitch(const int32_t *in, int32_t *lo)
{
    lo[0] = VD_DRY;
    for (unsigned group = 0; group < 8; group++) {
        int32_t sum = 0;
        for (unsigned j = 0; j < 8; j++) sum += in[group*8+j] / 65536;
        lo[1 + group] = sum / 8;
    }
}

GP5_FAST static void fw_process(const int32_t *in, int32_t *left, int32_t *right)
{
    static int32_t previous;
    const int32_t *li = gp5_link_in();
    int32_t *lo = gp5_link_out();
    int32_t mode = li[0];
    /* A missing packet is all zeros. Only the explicit EFFECTS command
       permits fallback. A valid game frame takes priority. */
    if (!mode && local_amp) mode = VD_AMP;
    if (mode && mode != VD_AMP) local_amp = 0;
    lo[0] = 0;
    if (previous != mode) {
        rack.guitar.mode = 0;
        rack.guitar.wet = 0;
        rack.previous_music = rack.previous_sfx = rack.music_peak = 0;
        previous = mode;
    }
    if (mode == VD_GAME || mode == VD_AMP) {
        send_pitch(in, lo);
        if (mode == VD_GAME)
            fx_block(&rack, setting
                     | (li[1 + MUSIC_TAG] == VD_DETAIL ? FX_DETAIL : 0), in, li + 1, left);
        else fx_amp_block(&rack, setting, in, left);
        for (unsigned i = 0; i < GP5_BLOCK; i++) right[i] = left[i];
        return;
    }

    for (unsigned i = 0; i < GP5_BLOCK; i++) right[i] = left[i] = 0;
}

static int fw_command(uint32_t cmd, const uint8_t *p, uint32_t size)
{
    if (cmd != 0x7f10 || size < 12 || p[4] || p[5] || p[6] || p[7]) return 0;
    if (!(p[8] & ~(VD_LOCAL_AMP | 7)) && !p[9] && !p[10] && !p[11]) {
        setting = p[8] & ~VD_LOCAL_AMP;
        local_amp = p[8] & VD_LOCAL_AMP;
    }
    gp5_ack();
    return 1;
}
