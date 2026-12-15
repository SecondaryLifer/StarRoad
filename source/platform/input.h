/* 3DS buttons -> SNES pad bits (SNES_PAD_*) and New 3DS C-Stick shortcuts. */
#ifndef SMRPG_PLATFORM_INPUT_H
#define SMRPG_PLATFORM_INPUT_H

#include <stdint.h>

enum {
    CSTICK_LEFT  = 1u << 0,
    CSTICK_RIGHT = 1u << 1,
    CSTICK_UP    = 1u << 2,
    CSTICK_DOWN  = 1u << 3,
};

/* Map the current hidKeysHeld() state (call hidScanInput first). The
 * Circle Pad acts as a 4-way/8-way D-pad with a deadzone. */
uint16_t input_snes_pad(uint32_t held);

/* Edge-triggered New 3DS C-Stick directions with hysteresis (fires at 70,
 * re-arms below 35). Returns CSTICK_* bits; 0 on Old 3DS or when idle. */
unsigned input_cstick_down(void);

#endif
