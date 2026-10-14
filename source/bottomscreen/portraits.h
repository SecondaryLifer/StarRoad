/* Party portraits: the 24x32 menu sprites the game shows in its party box.
 *
 * Mario's comes from the ROM. The others are copied out of VRAM/CGRAM the
 * first time the game's own menu shows them (they only exist once that
 * character has joined), then cached on the SD card in
 * sdmc:/3ds/SuperMarioRPG/portraits.bin so they are there next boot.
 */
#ifndef SMRPG_BOTTOMSCREEN_PORTRAITS_H
#define SMRPG_BOTTOMSCREEN_PORTRAITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "core/snes.h"
#include "bottomscreen/game_state.h"

#define PORTRAIT_W 24
#define PORTRAIT_H 32

void portraits_init(const uint8_t *rom, size_t size);   /* after C3D_Init */
void portraits_fini(void);

/* Call once per frame between snes_run_frame calls: while the game's menu
 * is open, picks up the party's portraits. */
void portraits_capture(snes_t *s, const game_state_t *gs);

/* Draw character `id` with its top-left at (x, y). False if not known yet. */
bool portraits_draw(int id, float x, float y);

#endif
