/* Host regression for the patched NDS32 DMA and interrupt state machine.
   The test clock and RX/TX completion flags advance independently. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>

#define GP5_LINK_WORDS 248u
#define GP5_SAMPLE_RATE 48000u
#define GP5_CTL_MHZ 320u
#define NDS32_SR_PFMC0 0
#define __nds32__cctlva_wbinval_one_lvl(op, address) ((void)0)
#define __nds32__dsb() ((void)0)
#include <audio_link.c>

static uint32_t now = 10;
static int32_t *buffer;
static unsigned enabled, done, polls, tx_after, race;
static unsigned callbacks, starts, pauses, releases, clears;
static unsigned errors, flag_clears;

uint32_t gp5_ms(void) { return now; }
void gp5_log(const char *fmt, ...) { (void)fmt; }
void gp5_test_mtsr(uint32_t value, unsigned reg)
{
    assert(reg == NDS32_SR_INT_PEND2 && value == (1u << GP5_IRQ_SPIS_DMA));
    clears++;
}
void gp5_irq_priority(unsigned line, unsigned priority)
{
    assert(line == GP5_IRQ_SPIS_DMA && priority == 3);
}
void gp5_irq_enable(unsigned line) { assert(line == GP5_IRQ_SPIS_DMA); enabled = 1; }
void gp5_irq_disable(unsigned line)
{
    assert(line == GP5_IRQ_SPIS_DMA);
    if (race && enabled) { race = 0; gp5_link_irq(); }
    enabled = 0;
}

int gp5_spis_cs_idle(void) { return 1; }
uint32_t gp5_spis_flags(void) { return 0; }
uint32_t gp5_spis_ch_status(int tx) { return ((done >> tx) & 1u) | (tx ? 0u : errors); }
void gp5_spis_clear_flags(void)
{
    assert(!enabled);
    done = errors = 0;
    flag_clears++;
}
int gp5_tuner_link(const int32_t *in, int32_t *out, unsigned n)
{
    assert(in && out && n == GP5_LINK_WORDS);
    return 0;
}
void gp5_spis_init(void) { assert(!enabled); done = 0; starts++; }
void gp5_spis_start(const void *src, void *dst, uint32_t bytes)
{
    assert(bytes == BYTES && *(const uint32_t *)src == SYNC_N);
    buffer = dst;
    done = polls = tx_after = 0;
}
void gp5_spis_rearm(const void *src, void *dst, uint32_t bytes)
{
    assert(done == 3 && dst != buffer);
    gp5_spis_start(src, dst, bytes);
}
int gp5_spis_done(void)
{
    polls++;
    assert(polls <= 4096); /* Detect an unbounded wait before it hangs the test. */
    if (tx_after && polls >= tx_after) done |= 2;
    return done == 3;
}
unsigned gp5_spis_pause(void) { assert(!enabled); pauses++; return done; }
void gp5_spis_release(void) { assert(!enabled); releases++; buffer = NULL; }

static void receive(const int32_t *in, int32_t *out)
{
    assert(in[0] == (int32_t)callbacks + 1);
    out[0] = in[0];
    callbacks++;
}
static void deliver(unsigned flags)
{
    assert(enabled && !done);
    buffer[0] = (int32_t)SYNC_D;
    buffer[1] = (int32_t)callbacks + 1;
    done = flags;
}
static void check(unsigned elapsed) { now += elapsed; gp5_link_check(); }

int main(void)
{
    gp5_link_start(receive);
    assert(gp5_link_running() && enabled && starts == 1 && clears);
    check(0);

    /* Boot failure: one early interrupt, then both DMA flags but no new interrupt. */
    deliver(1);
    gp5_link_irq();
    assert(!callbacks && polls > 1);
    done = 3;
    check(2);
    assert(!callbacks);
    check(1);
    assert(callbacks == 1 && enabled && starts == 1);

    deliver(3);
    gp5_link_irq();
    assert(callbacks == 2);
    deliver(1);
    tx_after = 3;
    gp5_link_irq();
    assert(callbacks == 3);
    check(0);

    /* Completion while the watchdog masks the line must be consumed just once. */
    deliver(3);
    race = 1;
    check(3);
    assert(!race && callbacks == 4 && enabled && starts == 1);
    check(0);
    deliver(3);
    check(3);
    assert(callbacks == 5 && enabled && starts == 1);

    /* An incomplete transfer still needs the old 50 ms hard restart. */
    check(0);
    deliver(1);
    check(49);
    assert(starts == 1 && callbacks == 5);
    check(1);
    assert(starts == 2 && pauses && enabled && !releases);
    deliver(3);
    gp5_link_irq();
    assert(callbacks == 6 && !gp5_link_failed);

    /* A storm of incomplete IRQs must yield to the main loop, then recover.
       Keep servicing completed blocks there until a real IRQ arrives. */
    check(0);
    deliver(1);
    for (unsigned i = 0; i < 16 && enabled; i++) gp5_link_irq();
    assert(!enabled && gp5_link_failed);
    check(1);
    assert(!enabled && callbacks == 6);
    done = 3;
    check(0);
    assert(enabled && callbacks == 7);
    check(0);
    deliver(3);
    check(1);
    assert(callbacks == 8);
    deliver(3);
    gp5_link_irq();
    assert(callbacks == 9 && !gp5_link_failed && !gp5_link_lost);

    /* Upstream can recover a latched RX done + error (status 5) just by
       clearing the flags. Plain timeouts still need an immediate rearm. */
    check(0);
    deliver(1);
    check(50);
    assert(starts == 3 && !flag_clears && enabled);
    deliver(1);
    errors = 4;
    check(50);
    assert(starts == 3 && flag_clears == 1 && enabled && !done);
    deliver(3);
    gp5_link_irq();
    assert(callbacks == 10 && !gp5_link_failed && !gp5_link_lost);
    assert(gp5_link_blocks == callbacks);
    gp5_link_stop();
    check(1);
    check(51);
    assert(!gp5_link_running() && releases == 1 && !enabled && starts == 3);
    puts("Audio link IRQ, missed completion, timeout, restart and loader stop passed.");
}
