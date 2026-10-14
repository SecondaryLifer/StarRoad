/* Live game state for the bottom screen, read from SNES WRAM between
 * frames (the emulation runs on the same thread, so a read is consistent). */
#ifndef SMRPG_BOTTOMSCREEN_GAME_STATE_H
#define SMRPG_BOTTOMSCREEN_GAME_STATE_H

#include <stdbool.h>
#include <stdint.h>
#include "core/snes.h"

enum { CHAR_MARIO, CHAR_TOADSTOOL, CHAR_BOWSER, CHAR_GENO, CHAR_MALLOW, CHAR_COUNT };

typedef struct {
    uint8_t  id;              /* CHAR_* */
    uint8_t  level;
    uint16_t hp, max_hp;
    uint16_t exp;
} gs_member_t;

typedef struct {
    bool        valid;        /* false before a file is loaded (title, intro) */
    int         count;
    gs_member_t member[3];
    uint8_t     fp, max_fp;
    uint16_t    coins, frog_coins;
} game_state_t;

void game_state_read(snes_t *s, game_state_t *out);
const char *game_state_char_name(int id);

#endif
