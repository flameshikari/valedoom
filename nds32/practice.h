#ifndef VALEDOOM_PRACTICE_H
#define VALEDOOM_PRACTICE_H

/* The audio interrupt owns the sample clock. A tempo change keeps the
   current beat fraction. Tap and restart request a fresh downbeat. */
static volatile unsigned practice, tempo = 120, running, restart_click, beat;
static volatile unsigned click_age;
static unsigned last_tap, tap_valid;
enum { CAL_READY, CAL_QUIET, CAL_PLAY, CAL_REVIEW, CAL_RETRY, CAL_ERROR };
static unsigned cal_step, cal_time, noise_peak, play_peak, proposed;
static unsigned input_peak, input_hz, input_key, input_time;

int input_meter(void)
{
    return practice == GUITAR_MONITOR ? 1 : practice == GUITAR_CALIBRATION ? 2 : 0;
}

void practice_measure(unsigned peak, float hz)
{
    input_peak = peak;
    input_time = gp5_ms();
    input_hz = (unsigned)(hz + 0.5f);
    input_key = pitch_key(hz);
    if (cal_step == CAL_QUIET && peak > noise_peak) noise_peak = peak;
    if (cal_step == CAL_PLAY && input_key && peak > play_peak) play_peak = peak;
}

static void practice_tick(void)
{
    unsigned now = gp5_ms();
    if (now - input_time > 150) input_peak = input_hz = input_key = 0;
    if (cal_step == CAL_QUIET && now - cal_time >= 1200) {
        cal_time = now;
        cal_step = CAL_PLAY;
    } else if (cal_step == CAL_PLAY && now - cal_time >= 3000) {
        /* Peak-to-peak input. Keep the RMS gate above the noise but below
           a softly picked note. Do not accept silence or a clipped take. */
        if (play_peak < 160 || play_peak < noise_peak * 5 || play_peak >= 64000 ||
            noise_peak > gate_levels[7]) {
            cal_step = CAL_RETRY;
            return;
        }
        unsigned target = play_peak / 48;
        if (target < noise_peak) target = noise_peak;
        proposed = 0;
        while (proposed < 7 && gate_levels[proposed] < target) proposed++;
        cal_step = CAL_REVIEW;
    }
}

static void practice_enter(unsigned mode)
{
    audio_pause_music(1);
    input_peak = input_hz = input_key = noise_peak = play_peak = 0;
    cal_step = CAL_READY;
    tap_valid = 0;
    restart_click = running = 1;
    practice = mode;
}

static void practice_press(void)
{
    if (practice == GUITAR_METRONOME) {
        running = !running;
        if (running) restart_click = 1;
    } else if (practice == GUITAR_CALIBRATION) {
        if (cal_step == CAL_REVIEW || cal_step == CAL_ERROR) {
            unsigned previous = gate_index;
            gate_index = proposed;
            if (settings_save()) practice = 0;
            else { gate_index = previous; cal_step = CAL_ERROR; }
        } else if (cal_step == CAL_READY || cal_step == CAL_RETRY) {
            cal_step = CAL_QUIET;
            noise_peak = play_peak = 0;
            cal_time = gp5_ms();
        }
    } else practice = 0;
    if (!practice) audio_pause_music(!global_music());
}

static void practice_tap(unsigned now)
{
    unsigned delta = now - last_tap;
    if (tap_valid && delta >= 200 && delta <= 2000)
        tempo = (60000 + delta / 2) / delta;
    last_tap = now;
    tap_valid = 1;
    restart_click = running = 1;
}

int practice_audio(int32_t *out)
{
    if (!practice) return 0;
    for (unsigned i = 0; i < MUSIC_WORDS; i++) out[i] = 0;
    if (practice != GUITAR_METRONOME || !running) return 1;
    static unsigned phase;
    if (restart_click) {
        restart_click = 0;
        phase = click_age = beat = 0;
    }
    for (unsigned i = 0; i < 16; i++) {
        if (phase >= 12000 * 60) {
            phase -= 12000 * 60;
            beat = (beat + 1) & 3;
            click_age = 0;
        }
        if (click_age < 192) {
            static const int8_t wave[] = {0, 20, 35, 40, 35, 20, 0, -20, -35, -40, -35, -20};
            int sample = wave[(beat ? click_age : click_age * 2) % 12] * (192 - (int)click_age);
            out[8 + i/2] |= (uint32_t)(uint16_t)sample << (16 * (i & 1));
        }
        click_age++;
        phase += tempo;
    }
    return 1;
}
#endif
