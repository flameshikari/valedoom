#ifndef VALEDOOM_EFFECTS_H
#define VALEDOOM_EFFECTS_H
enum GuitarPreset {
    FX_BYPASS, FX_CRUNCH, FX_RHYTHM, FX_SUB, FX_CLEAN, FX_RIP, FX_LEAD, FX_COUNT
};
enum { FX_DETAIL = 32 };
unsigned effects_setting(void);
int effects_active(void);
#endif
