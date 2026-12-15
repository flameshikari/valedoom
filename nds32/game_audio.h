#ifndef GP5_DOOM_AUDIO_H
#define GP5_DOOM_AUDIO_H
#include <stdint.h>
#include "guitar.h"
#include "music_bus.h"
enum Effect { PISTOL, DOOR, ENEMY_DOWN, HURT, DEATH, SWITCH, SHOTGUN, EXPLOSION, PICKUP, PUNCH,
    POS_ALERT, IMP_ALERT, DEMON_ALERT, CAC_ALERT, BARON_ALERT, KNIGHT_ALERT,
    IMP_DOWN, DEMON_DOWN, CAC_DOWN, BARON_DOWN, KNIGHT_DOWN,
    POS_PAIN, DEMON_PAIN, FIRE_LAUNCH, FIRE_IMPACT, DEMON_BITE, IMP_CLAW,
    LAND, TELEPORT, POWERUP, DOOR_CLOSE, LIFT_START, PLASMA, SAW,
    DOUBLE_SHOT, SWITCH_OFF, LIFT_STOP, CYBER_HOOF, SKE_SWING, ROCKET, DOUBLE_LOAD, EFFECT_COUNT,
    /* This cue uses the plasma sample at a lower rate. */
    BFG = EFFECT_COUNT };
void audio_effect(enum Effect effect);
void audio_distant(enum Effect effect, unsigned distance);
void audio_actor(enum Effect effect, unsigned distance, unsigned kind);
void audio_ambient(enum Effect alert, unsigned distance, unsigned kind);
void audio_room(unsigned height);
void audio_restart(void);
unsigned audio_loops(void);
void audio_stop_at_end(int enabled);
void audio_pause_music(int paused);
void audio_link_block(int32_t out[MUSIC_WORDS]);
/* Eight music words followed by eight sound-effect words, two signed 11.025 kHz samples per word. */
void audio_block(int32_t *out);
#endif
