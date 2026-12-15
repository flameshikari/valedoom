/* Exercise every PCM voice and the end marker of the compiled score. */
#include "../nds32/game_audio.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fm(void)
{
    /* A sine carrier with a muted modulator and a silent secondary layer. */
    static const uint8_t patch[36] = {
        [0]=4, [2]=132, [4]=32, [5]=240, [9]=63,
        [11]=32, [12]=240, [13]=15,
        [27]=32, [28]=240, [29]=15, [32]=63
    };
    static const uint8_t *const bank[175] = {patch};
    fm_reset();
    fm_bank = bank;
    fm_event(&(MusicEvent){0,69,100,0});
    assert(fm_voices[0].age && fm_voices[1].age);
    assert(fm_voices[1].carrier.step > fm_voices[0].carrier.step);
    for (int pass = 0; pass < 2; pass++) {
        int positive = 0, crossings = 0;
        for (int i = 0; i < RATE; i++) {
            int sample = fm_sample();
            if (!positive && sample > 0) crossings++;
            positive = sample > 0;
        }
        int expected = pass ? 493 : 440;
        assert(crossings >= expected - 1 && crossings <= expected + 1);
        fm_event(&(MusicEvent){0,129,127,0});
    }
    fm_event(&(MusicEvent){0,130,0,0});
    assert(fm_voices[0].gain == 0 && !fm_voices[0].released);
    fm_event(&(MusicEvent){0,128,0,0});
    for (int i = 0; i < RATE/10; i++) fm_sample();
    assert(!fm_voices[0].age && !fm_voices[1].age);
}

static unsigned effect_peak(unsigned distance)
{
    int32_t block[16];
    audio_restart();
    audio_distant(PISTOL, distance);
    unsigned peak = 0;
    for (unsigned n = 0; n < sounds[PISTOL].size; n += 16) {
        audio_block(block);
        for (int w = 8; w < 16; w++) {
            for (int shift = 0; shift <= 16; shift += 16) {
                unsigned value = abs((int16_t)((uint32_t)block[w] >> shift));
                if (value > peak) peak = value;
            }
        }
    }
    return peak;
}

static void check_variants(void)
{
    int32_t dry[16], wet[16];
    if (!sounds[PISTOL].size) return;
    audio_restart();
    audio_actor(PISTOL, 0, 7);
    audio_block(dry);
    assert(cursor[PISTOL] > 0 && cursor[PISTOL] < 16);
    audio_actor(PISTOL, 0, 68);
    audio_block(dry);
    assert(cursor[PISTOL] > 16);
    audio_ambient(PISTOL, 0, 68);
    audio_block(dry);
    assert((received[PISTOL] & 255) < 48);
    if (sounds[SKE_SWING].size) {
        audio_actor(IMP_CLAW, 0, 66);
        audio_block(dry);
        assert(cursor[SKE_SWING] == 16);
    }
    if (sounds[CYBER_HOOF].size) {
        audio_ambient(BARON_ALERT, 0, 16);
        audio_block(dry);
        assert(cursor[CYBER_HOOF] == 16);
    }
    /* Both passes must preserve the identical score. Reflections should
       become audible only on the effects bus after the first delay. */
    int32_t reference[64][16];
    for (unsigned pass = 0; pass <= 1; pass++) {
        audio_room(pass ? 256 : 0);
        audio_restart();
        audio_effect(PISTOL);
        int differs = 0;
        for (unsigned i = 0; i < 64; i++) {
            if (!pass) {
                audio_block(reference[i]);
                continue;
            }
            audio_block(wet);
            assert(!memcmp(reference[i], wet, 8 * sizeof(int32_t)));
            if (memcmp(reference[i]+8, wet+8, 8 * sizeof(int32_t))) {
                assert(i >= 141 / 16);
                differs = 1;
            }
        }
        assert(!pass || differs);
    }
    audio_room(0);
}

int main(void)
{
    check_fm();
    check_variants();
    if (sounds[PISTOL].size) {
        unsigned near = effect_peak(0);
        assert(near && effect_peak(96) == near);
        assert(effect_peak(480) * 2 == near);
    }
    int32_t block[16], baseline[16];
    audio_restart();
    audio_block(baseline);
    unsigned event = event_index, phase = tick_phase, left = ticks_left;
    audio_pause_music(1);
    for (int i = 0; i < 1000; i++) {
        audio_block(block);
        for (int w = 0; w < 8; w++) assert(!block[w]);
    }
    assert(event == event_index && phase == tick_phase && left == ticks_left);
    audio_pause_music(0);
    audio_block(block);
    assert(tick_phase != phase);
    for (unsigned i = 0; i < EFFECT_COUNT; i++) {
        audio_restart();
        if (!sounds[i].size) continue;
        audio_effect((enum Effect)i);
        audio_block(block);
        assert(cursor[i] == 16);
        int differs = memcmp(block, baseline, sizeof(block)) != 0;
        for (unsigned n = 16; n < sounds[i].size; n += 16) {
            audio_block(block);
            if (sounds[i].pcm[n])
                differs = 1;
        }
        assert(differs && cursor[i] == sounds[i].size);
    }
    audio_restart();
    unsigned previous = 0, before = audio_loops();
    for (unsigned i = 0; i < 10u * 60u * RATE / 16u; i++) {
        audio_block(block);
        if (event_index < previous) {
            assert(audio_loops() == before + 1);
            audio_stop_at_end(1);
            ticks_left = 0;
            next_event.channel = 255;
            audio_block(block);
            assert(music_paused && audio_loops() == before + 2);
            for (int w = 0; w < 8; w++) assert(block[w] == 0);
            audio_pause_music(0);
            audio_block(block);
            assert(!music_paused && audio_loops() == before + 2);
            printf("Verified %d samples and score loop at %.2f s\n", EFFECT_COUNT, (double)i * 16 / RATE);
            return 0;
        }
        previous = event_index;
    }
    return 1;
}
