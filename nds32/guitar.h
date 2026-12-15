#ifndef GP5_DOOM_GUITAR_H
#define GP5_DOOM_GUITAR_H
#include <stdint.h>
enum GuitarNote {
    QUIET,
    FIRE,
    TURN_LEFT,
    TURN_RIGHT,
    FORWARD,
    BACKWARD,
    STRAFE_LEFT,
    STRAFE_RIGHT,
    USE,
    RUN,
    NEXT_WEAPON,
};
/* MIDI pitches indexed by action - 1. Equal pitches cannot identify a string. */
#define DEFAULT_NOTES {40, 44, 46, 45, 50, 49, 51, 48, 55, 60}
enum { CONTROL_COUNT = NEXT_WEAPON, NOTE_MIN = 40, NOTE_MAX = 76 };
extern unsigned char guitar_notes[CONTROL_COUNT];
/* Approximate number of attacks since boot, independent of pitch tracking. */
unsigned guitar_plucks(void);
void guitar_start(void);
void guitar_pause(int paused);
int tuner_active(void);
int input_meter(void);
unsigned guitar_gate(void);
void practice_measure(unsigned peak, float hz);
int practice_audio(int32_t *out);
int guitar_tools_active(void);
/* Called once per game tick. An attack marks a newly played note. */
enum GuitarNote guitar_poll(int *attack);
#endif
