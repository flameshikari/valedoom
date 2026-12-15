/* Stream synthetic electric-guitar notes at the post-decimation link rate. */
#include "../nds32/guitar.c"
#include <assert.h>
#include <math.h>
#include <stdio.h>
unsigned char guitar_notes[CONTROL_COUNT] = DEFAULT_NOTES;
static int fx;
unsigned guitar_gate(void) { return 60; }
int practice_audio(int32_t *out) { (void)out; return 0; }
int input_meter(void) { return 0; }
void practice_measure(unsigned peak, float hz) { (void)peak; (void)hz; }
int effects_active(void) {return fx;}
void audio_link_block(int32_t out[MUSIC_WORDS]) {(void)out;}
static unsigned now;
uint32_t gp5_ms(void) {return now;}
void gp5_link_start(void (*cb)(const int32_t *, int32_t *)) {(void)cb;}
static void stream(int tag, int frames, int amplitude)
{
    static int t;
    for (int j=0; j<frames*6; j++) {
        int32_t in[VD_WORDS] = {tag}, out[VD_WORDS];
        for (int i=0; i<64; i++,t++) {
            int s = 300 + amplitude*sin(t*6.28318530718*82.41/48000.);
            in[1+i/8] = s;
        }
        receive(in,out);
    }
}

static void check_plucks(void)
{
    assert(classify(82.41f) == FIRE && classify(110.f) == FORWARD);
    guitar_notes[FIRE-1] = 64;
    assert(classify(82.41f) == QUIET && classify(329.63f) == FIRE);
    guitar_notes[FIRE-1] = 40;
    assert(!guitar_plucks());
    stream(VD_DRY,30,0);
    stream(VD_DRY,20,30);
    assert(!guitar_plucks());
    stream(VD_DRY,2,900);
    stream(VD_DRY,120,4000); /* Pick transient within cooldown, then sustain. */
    assert(guitar_plucks()==1);
    fx = 1;
    stream(VD_DRY,20,400);
    stream(VD_DRY,30,2400);
    assert(guitar_plucks()==2);
    fx = 0;
}

static void check_link_modes(void)
{
    int32_t in[9] = {VD_DRY}, out[VD_WORDS];
    receive(in,out);
    assert(out[0] == VD_GAME);
    uint32_t seq = out[VD_SEQUENCE];
    guitar_pause(1);
    receive(in,out);
    assert(out[0] == VD_AMP && (uint32_t)out[VD_SEQUENCE] == seq + 1);
    guitar_pause(0);
}

int main(void)
{
    check_plucks();
    check_link_modes();
    for (int key = NOTE_MIN; key <= NOTE_MAX; key++) {
        guitar_notes[0] = key;
        assert(classify(440 * exp2((key-69)/12.)) == FIRE);
    }
}
