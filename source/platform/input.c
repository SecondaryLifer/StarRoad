#include "input.h"
#include "core/snes.h"

#include <3ds.h>
#include <stdlib.h>

#define CPAD_DEADZONE 40   /* raw units, full deflection is ~ +-156 */
#define CSTICK_ON     70   /* edge-trigger threshold */
#define CSTICK_OFF    35   /* hysteresis re-arm threshold */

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
    if (dx * dx + dy * dy > CPAD_DEADZONE * CPAD_DEADZONE) {
        /* Eight 45-degree sectors, like a D-pad pressed diagonally: an
         * axis counts when it is more than tan(22.5) ~ 0.414 of the other
         * (106/256 in integers). The game walks in all eight directions. */
        int ax = abs(dx), ay = abs(dy);
        if (ax * 256 > ay * 106) p |= (dx > 0) ? SNES_PAD_RIGHT : SNES_PAD_LEFT;
        if (ay * 256 > ax * 106) p |= (dy > 0) ? SNES_PAD_UP : SNES_PAD_DOWN;
    }
    return p;
}

unsigned input_cstick_down(void) {
    static unsigned armed = CSTICK_LEFT | CSTICK_RIGHT | CSTICK_UP | CSTICK_DOWN;
    circlePosition cs;
    hidCstickRead(&cs);
    int dx = cs.dx, dy = cs.dy;
    unsigned fire = 0;

    if (dx > -CSTICK_OFF) armed |= CSTICK_LEFT;
    if (dx <  CSTICK_OFF) armed |= CSTICK_RIGHT;
    if (dy <  CSTICK_OFF) armed |= CSTICK_UP;
    if (dy > -CSTICK_OFF) armed |= CSTICK_DOWN;

    if (abs(dx) >= abs(dy)) {
        if (dx <= -CSTICK_ON && (armed & CSTICK_LEFT)) {
            fire |= CSTICK_LEFT;
            armed &= ~CSTICK_LEFT;
        } else if (dx >= CSTICK_ON && (armed & CSTICK_RIGHT)) {
            fire |= CSTICK_RIGHT;
            armed &= ~CSTICK_RIGHT;
        }
    } else {
        if (dy >= CSTICK_ON && (armed & CSTICK_UP)) {
            fire |= CSTICK_UP;
            armed &= ~CSTICK_UP;
        } else if (dy <= -CSTICK_ON && (armed & CSTICK_DOWN)) {
            fire |= CSTICK_DOWN;
            armed &= ~CSTICK_DOWN;
        }
    }
    return fire;
}
