/* Live game state for the bottom screen, read from SNES WRAM between
 * frames (the emulation runs on the same thread, so a read is consistent). */
#ifndef SMRPG_BOTTOMSCREEN_GAME_STATE_H
#define SMRPG_BOTTOMSCREEN_GAME_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "core/snes.h"

enum { CHAR_MARIO, CHAR_TOADSTOOL, CHAR_BOWSER, CHAR_GENO, CHAR_MALLOW, CHAR_COUNT };

typedef struct {
    uint8_t  id;              /* CHAR_* */
    uint8_t  level;
    uint16_t hp, max_hp;
    uint8_t  speed, attack, defense, mag_attack, mag_defense;
    uint16_t exp;
    uint8_t  weapon, armor, accessory;   /* item ids, 0xFF = none */
} gs_member_t;

#define GS_ITEMS 29
#define GS_GEAR  30
#define GS_NONE  0xFF

typedef struct {
    bool        valid;        /* false before a file is loaded (title, intro) */
    bool        in_battle, in_menu;
    uint16_t    room;
    int         count;        /* party size, 1-3 */
    gs_member_t member[3];
    uint8_t     fp, max_fp;
    uint16_t    coins, frog_coins;
    uint8_t     items[GS_ITEMS];     /* consumables / key items, GS_NONE = empty */
    uint8_t     gear[GS_GEAR];       /* unequipped weapons, armor, accessories */
} game_state_t;

/* Copy the item name table out of the ROM image (call before it is freed). */
void game_state_init_rom(const uint8_t *rom, size_t size);

void game_state_read(snes_t *s, game_state_t *out);

/* Item name as raw font codes, icon byte first, trailing spaces trimmed.
 * Returns the length (0 if unknown). */
int game_state_item_name(int id, const uint8_t **codes);
const char *game_state_char_name(int id);
const char *game_state_room_name(uint16_t room);

#endif
