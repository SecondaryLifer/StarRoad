#include "input.h"
#include "core/snes.h"

#include <3ds.h>
#include <stdlib.h>

#define CPAD_DEADZONE 40   /* raw units, full deflection is ~ +-156 */

uint16_t input_snes_pad(uint32_t held) {
    uint16_t p = 0;
    if (held & KEY_A)      p |= SNES_PAD_A;
    if (held & KEY_B)      p |= SNES_PAD_B;
    if (held & KEY_X)      p |= SNES_PAD_X;
    if (held & KEY_Y)      p |= SNES_PAD_Y;
    if (held & KEY_L)      p |= SNES_PAD_L;
    if (held & KEY_R)      p |= SNES_PAD_R;
    if (held & KEY_START)  p |= SNES_PAD_START;
    if (held & KEY_SELECT) p |= SNES_PAD_SELECT;
    if (held & KEY_DUP)    p |= SNES_PAD_UP;
    if (held & KEY_DDOWN)  p |= SNES_PAD_DOWN;
    if (held & KEY_DLEFT)  p |= SNES_PAD_LEFT;
    if (held & KEY_DRIGHT) p |= SNES_PAD_RIGHT;

    circlePosition cp;
    hidCircleRead(&cp);
    int dx = cp.dx, dy = cp.dy;          /* +y is up */
    if (abs(dx) > CPAD_DEADZONE || abs(dy) > CPAD_DEADZONE) {
        if (abs(dx) >= abs(dy)) p |= (dx > 0) ? SNES_PAD_RIGHT : SNES_PAD_LEFT;
        else                    p |= (dy > 0) ? SNES_PAD_UP : SNES_PAD_DOWN;
    }
    return p;
}
