#ifndef VALEDOOM_FX_LINK_H
#define VALEDOOM_FX_LINK_H

/* Keep the existing SPI frame size and identifiers for game, pitch and guitar audio. */
enum {
    VD_GAME = 0x56440001, VD_AMP, VD_DRY = 0x56440007,
    VD_DETAIL = 0x5644000C,
    VD_WORDS = 248, VD_SEQUENCE = VD_WORDS - 1,
    VD_LOCAL_AMP = 0x40
};
#endif
