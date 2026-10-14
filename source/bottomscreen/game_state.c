#include "game_state.h"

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

static uint16_t rd16(const uint8_t *w, unsigned a) { return (uint16_t)(w[a] | (w[a + 1] << 8)); }

static bool read_member(const uint8_t *w, int id, gs_member_t *m) {
    unsigned b = STATS + (unsigned)id * STATS_N;
    m->id = (uint8_t)id;
    m->level = w[b];
    m->hp = rd16(w, b + 1);
    m->max_hp = rd16(w, b + 3);
    m->exp = rd16(w, b + 10);
    m->weapon = w[b + 12];
    m->armor = w[b + 13];
    m->accessory = w[b + 14];
    return m->level >= 1 && m->level <= 30 && m->max_hp >= 1 && m->max_hp <= 999 &&
           m->hp <= m->max_hp;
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
    out->count = 3;
    out->member[1] = out->member[0]; out->member[1].id = CHAR_MALLOW;
    out->member[2] = out->member[0]; out->member[2].id = CHAR_GENO; out->member[2].hp = 4;
#endif
}
