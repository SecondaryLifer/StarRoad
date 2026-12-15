#include "game_state.h"

#include <stdio.h>
#include <string.h>

/* WRAM layout (SMRPG USA), offsets from $7E0000:
 *   $7FF800 + 0x14*id  character stats: +0 level, +1 HP, +3 max HP,
 *                      +5 speed, +6 attack, +7 defense, +8 mag attack,
 *                      +9 mag defense, +10 EXP (16-bit), +12 weapon,
 *                      +13 armor, +14 accessory
 *   $7FF8AF coins (16-bit), $7FF8B1 FP, $7FF8B2 max FP,
 *   $7FF8B3 frog coins (16-bit)
 * The stat blocks were checked against the game's starting stats (Mario
 * Lv1 20 HP, Toadstool Lv9 50, Bowser Lv8 80, Geno Lv6 45, Mallow Lv2 20);
 * coins/FP come from the disassembly's RAM map.
 *
 * SA-1 I-RAM ($3000-$37FF): $3030 room id (16-bit), $3032 party size,
 * $3033+ party character ids. The battle setup at C2:9622 reads $3032
 * (capped at 3) and then $3033,Y.
 * $7E000B is the bank byte of the interrupt-handler jump at $7E0008:
 * $C0 field/cutscene, $C2 battle, $C3 menu. */
#define IRAM_ROOM  0x30
#define IRAM_PARTY 0x32
#define MODE_BANK  0x000B
#define STATS   0x1F800
#define STATS_N 0x14
#define COINS   0x1F8AF
#define FP      0x1F8B1
#define MAX_FP  0x1F8B2
#define FROGS   0x1F8B3
#define GEAR    0x1F864         /* 30 bytes, from the disassembly RAM map */
#define ITEMS   0x1F882         /* 29 bytes */

/* Item names in ROM: 256 x 15 bytes, first byte is the icon glyph, the rest
 * font codes padded with spaces. Hammer (id 5) is at 0x3A473A. */
#define ITEM_NAMES_ROM 0x3A46EFu
#define ITEM_NAME_LEN  15
static uint8_t s_item_names[256][ITEM_NAME_LEN];
static uint8_t s_item_len[256];

void game_state_init_rom(const uint8_t *rom, size_t size) {
    if (!rom || size < ITEM_NAMES_ROM + sizeof s_item_names) return;
    memcpy(s_item_names, rom + ITEM_NAMES_ROM, sizeof s_item_names);
    for (int i = 0; i < 256; i++) {
        int n = ITEM_NAME_LEN;
        while (n > 0 && s_item_names[i][n - 1] == ' ') n--;
        s_item_len[i] = (uint8_t)n;
    }
}

int game_state_item_name(int id, const uint8_t **codes) {
    if (id < 0 || id > 255) return 0;
    *codes = s_item_names[id];
    return s_item_len[id];
}

static const char *const k_names[CHAR_COUNT] = {
    "Mario", "Toadstool", "Bowser", "Geno", "Mallow",
};

const char *game_state_char_name(int id) {
    return (id >= 0 && id < CHAR_COUNT) ? k_names[id] : "?";
}

/* SMRPG area names indexed by room ID (0..509, I-RAM $3030), derived from
 * the ROM's World Map exit links ($DD:2D64), event script transitions
 * ($DE-$E0), room music ($E0:E000), and room map headers ($DD:0040). */
static const char *const k_areas[] = {
    NULL,
    "Bandit's Way",       /*  1 */
    "Barrel Volcano",     /*  2 */
    "Bean Valley",        /*  3 */
    "Belome Temple",      /*  4 */
    "Booster Hill",       /*  5 */
    "Booster Pass",       /*  6 */
    "Booster Tower",      /*  7 */
    "Bowser's Keep",      /*  8 */
    "Factory",            /*  9 */
    "Forest Maze",        /* 10 */
    "Gate",               /* 11 */
    "Grate Guy's Casino", /* 12 */
    "Kero Sewers",        /* 13 */
    "Land's End",         /* 14 */
    "Mario's Pad",        /* 15 */
    "Marrymore",          /* 16 */
    "Midas River",        /* 17 */
    "Moleville",          /* 18 */
    "Moleville Mines",    /* 19 */
    "Monstro Town",       /* 20 */
    "Mushroom Kingdom",   /* 21 */
    "Mushroom Way",       /* 22 */
    "Nimbus Land",        /* 23 */
    "Pipe Vault",         /* 24 */
    "Rose Town",          /* 25 */
    "Rose Way",           /* 26 */
    "Sea",                /* 27 */
    "Seaside Town",       /* 28 */
    "Star Hill",          /* 29 */
    "Sunken Ship",        /* 30 */
    "Tadpole Pond",       /* 31 */
    "Vista Hill",         /* 32 */
    "Weapon World",       /* 33 */
    "Yo'ster Isle",       /* 34 */
};

static const uint8_t k_room_area[510] = {
    /* 000 */ 21,  0,  8,  8,  8, 16, 16, 16,  8, 16,  8, 16, 16, 26,  5,  8,
    /* 010 */ 15, 21, 21, 21, 21, 21, 21, 21, 30, 30, 30, 30, 30, 21, 21, 21,
    /* 020 */ 21, 34, 34,  7,  7,  7,  7,  7,  7,  7,  7,  7, 21, 21, 21, 21,
    /* 030 */  7, 21,  0, 21, 21, 21,  5, 24, 13, 13, 13, 13, 13, 23, 13,  0,
    /* 040 */ 16, 16, 26, 17, 17, 17, 17, 17, 17, 17, 31, 31,  1,  1,  1, 26,
    /* 050 */ 26, 26, 26, 25, 25, 25, 25, 25, 32, 25, 25, 25, 12, 25, 25, 25,
    /* 060 */ 25, 25, 25, 25,  6,  6, 18, 33, 12, 18, 12, 23, 18, 23, 23, 23,
    /* 070 */ 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 24, 24, 24, 24, 24,
    /* 080 */ 24, 24, 27, 27, 27, 27, 27, 27, 27, 14, 14, 14, 14, 14, 14, 24,
    /* 090 */  8, 29, 24, 17,  1, 17, 18,  5, 16, 16, 16, 16, 16, 29, 29, 29,
    /* 0A0 */ 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 27, 30,
    /* 0B0 */ 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 15, 21, 21,
    /* 0C0 */  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7, 22, 22, 22,  1,  1,
    /* 0D0 */ 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 27, 33, 33, 33, 33,
    /* 0E0 */ 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 33, 33, 33,
    /* 0F0 */  2,  2, 10, 21, 34, 24, 34, 31,  0,  8,  0,  3,  3,  3,  3, 20,
    /* 100 */ 25, 10,  0,  7,  4,  8,  4,  4,  4,  4,  8, 20,  4,  0,  4, 19,
    /* 110 */ 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 18, 18, 18, 19, 18,
    /* 120 */ 19, 19, 19,  0, 19, 19, 19, 19, 19,  0, 19, 19, 19, 13, 17, 17,
    /* 130 */ 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 14, 14, 10,
    /* 140 */ 21,  8,  8, 21, 20, 21, 21, 21, 21, 21, 21, 21, 21, 13,  3,  3,
    /* 150 */ 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23,  3,  3,  3, 33, 11,
    /* 160 */  2, 24,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,
    /* 170 */ 23, 23, 23,  3,  3, 23, 23, 32,  8,  8,  3,  3,  3,  3,  3,  2,
    /* 180 */  2,  2,  2,  2,  2,  2,  2,  2,  2,  2,  2, 20, 20, 20, 20, 20,
    /* 190 */  8,  4, 14, 14, 14,  6,  9, 10, 23, 23, 23, 23, 23, 23, 23, 23,
    /* 1A0 */ 23, 25, 25, 25,  4,  4,  4,  4,  4,  4,  4,  4,  4, 23, 23,  8,
    /* 1B0 */  0, 33, 33,  0, 33, 23, 23,  8, 23,  0, 33, 33, 33, 33,  8, 23,
    /* 1C0 */  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8,
    /* 1D0 */  8,  8,  8,  8,  8,  9,  9,  9,  9, 33, 33, 33,  8,  8,  8,  8,
    /* 1E0 */ 21, 21, 21, 21, 21, 21, 25, 21, 21, 21, 21, 21, 21, 21, 21, 21,
    /* 1F0 */ 32, 23, 23, 23, 23, 23, 23, 23, 23,  0, 16, 33, 33,  0,
};

const char *game_state_room_name(uint16_t room) {
    static char fallback[16];
    uint16_t id = room & 0x01FFu;
    if (id < sizeof k_room_area / sizeof k_room_area[0]) {
        uint8_t a = k_room_area[id];
        if (a > 0 && a < sizeof k_areas / sizeof k_areas[0] && k_areas[a])
            return k_areas[a];
    }
    snprintf(fallback, sizeof fallback, "Area %03X", (unsigned)id);
    return fallback;
}

static uint16_t rd16(const uint8_t *w, unsigned a) { return (uint16_t)(w[a] | (w[a + 1] << 8)); }

/* In battle the game works on copies: each party member's stat block is
 * copied to $7EFA90 + $80 * slot (slot = count - 1 - party index; battle
 * setup at C2:9600, slot bases from the table at C2:0127) and flower points
 * to $7EFA0C/$7EFA0D (C2:91ED). The field blocks are only written back
 * after the battle. */
#define BATTLE_STATS 0xFA90
#define BATTLE_SLOT  0x80
#define BATTLE_FP    0xFA0C

static bool read_member_at(const uint8_t *w, unsigned b, int id, gs_member_t *m) {
    m->id = (uint8_t)id;
    m->level = w[b];
    m->hp = rd16(w, b + 1);
    m->max_hp = rd16(w, b + 3);
    m->speed = w[b + 5];
    m->attack = w[b + 6];
    m->defense = w[b + 7];
    m->mag_attack = w[b + 8];
    m->mag_defense = w[b + 9];
    m->exp = rd16(w, b + 10);
    m->weapon = w[b + 12];
    m->armor = w[b + 13];
    m->accessory = w[b + 14];
    return m->level >= 1 && m->level <= 30 && m->max_hp >= 1 && m->max_hp <= 999 &&
           m->hp <= m->max_hp;
}

static bool read_member(const uint8_t *w, int id, gs_member_t *m) {
    return read_member_at(w, STATS + (unsigned)id * STATS_N, id, m);
}

void game_state_read(snes_t *s, game_state_t *out) {
    const uint8_t *w = snes_wram(s);
    out->valid = false;
    out->count = 0;
    if (!w) return;

    const uint8_t *iram = snes_iram(s);
    int n = iram[IRAM_PARTY];
    if (n < 1 || n > 3) return;
    for (int i = 0; i < n; i++) {
        int id = iram[IRAM_PARTY + 1 + i];
        if (id >= CHAR_COUNT || !read_member(w, id, &out->member[i])) return;
    }
    out->count = n;
    out->room = (uint16_t)(iram[IRAM_ROOM] | (iram[IRAM_ROOM + 1] << 8));
    out->in_battle = w[MODE_BANK] == 0xC2;
    out->in_menu = w[MODE_BANK] == 0xC3;

    out->fp = w[FP];
    out->max_fp = w[MAX_FP];
    if (out->in_battle) {
        /* Live battle values, where they look right for this party (the
         * copies are made when the battle starts). */
        for (int i = 0; i < n; i++) {
            gs_member_t b;
            unsigned slot = (unsigned)(n - 1 - i);
            if (read_member_at(w, BATTLE_STATS + slot * BATTLE_SLOT, out->member[i].id, &b) &&
                b.level == out->member[i].level && b.max_hp == out->member[i].max_hp)
                out->member[i] = b;
        }
        if (w[BATTLE_FP + 1] == out->max_fp && w[BATTLE_FP] <= out->max_fp) out->fp = w[BATTLE_FP];
    }
    out->coins = rd16(w, COINS);
    out->frog_coins = rd16(w, FROGS);
    memcpy(out->items, w + ITEMS, GS_ITEMS);
    memcpy(out->gear, w + GEAR, GS_GEAR);
    if (out->max_fp == 0 || out->max_fp > 99 || out->fp > out->max_fp) return;
    out->valid = true;
#ifdef SMRPG_UI_TEST   /* make EXTRA_CFLAGS=-DSMRPG_UI_TEST: sample items to look at */
    for (int i = 0; i < 16; i++) out->items[i] = (uint8_t)(0x60 + i);
    for (int i = 0; i < 9; i++) out->gear[i] = (uint8_t)(5 + i);
    out->member[0].weapon = 5;
    out->member[0].armor = 0x25;
    out->member[0].accessory = 0x4C;
    out->count = 3;
    out->member[1] = out->member[0];
    out->member[1].id = CHAR_MALLOW;
    out->member[1].hp = out->member[1].max_hp / 2;
    out->member[1].weapon = 6;
    out->member[1].armor = 0x26;
    out->member[2] = out->member[0];
    out->member[2].id = CHAR_GENO;
    out->member[2].hp = 4;
    out->member[2].weapon = 9;
    out->member[2].armor = 0x2C;
#endif
}
