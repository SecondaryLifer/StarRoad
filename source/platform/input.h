/* 3DS buttons -> SNES pad bits (SNES_PAD_*). */
#ifndef SMRPG_PLATFORM_INPUT_H
#define SMRPG_PLATFORM_INPUT_H

#include <stdint.h>

/* Map the current hidKeysHeld() state (call hidScanInput first). The
 * Circle Pad acts as a 4-way D-pad with a deadzone. */
uint16_t input_snes_pad(uint32_t held);

#endif
