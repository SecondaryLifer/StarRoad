#include "game_state.h"

/* WRAM layout (SMRPG USA), offsets from $7E0000:
 *   $7FF800 + 0x14*id  character stats: +0 level, +1 HP, +3 max HP,
 *                      +5 speed, +6 attack, +7 defense, +8 mag attack,
 *                      +9 mag defense, +10 EXP (16-bit), +12 weapon,
 *                      +13 armor, +14 accessory
 *   $7FF8AF coins (16-bit), $7FF8B1 FP, $7FF8B2 max FP,
 *   $7FF8B3 frog coins (16-bit)
 * The stat blocks were checked against the game's starting stats (Mario
 * Lv1 20 HP, Toadstool Lv9 50, Bowser Lv8 80, Geno Lv6 45, Mallow Lv2 20);
 * coins/FP come from the disassembly's RAM map. */
#define STATS   0x1F800
#define STATS_N 0x14
#define COINS   0x1F8AF
#define FP      0x1F8B1
#define MAX_FP  0x1F8B2
#define FROGS   0x1F8B3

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
    return m->level >= 1 && m->level <= 30 && m->max_hp >= 1 && m->max_hp <= 999 &&
           m->hp <= m->max_hp;
}

void game_state_read(snes_t *s, game_state_t *out) {
    const uint8_t *w = snes_wram(s);
    out->valid = false;
    out->count = 0;
    if (!w) return;

    /* TODO(party): read the real party slots once their address is known;
     * until then the panel shows Mario alone. */
    if (!read_member(w, CHAR_MARIO, &out->member[0])) return;
    out->count = 1;

    out->fp = w[FP];
    out->max_fp = w[MAX_FP];
    out->coins = rd16(w, COINS);
    out->frog_coins = rd16(w, FROGS);
    if (out->max_fp == 0 || out->max_fp > 99 || out->fp > out->max_fp) return;
    out->valid = true;
}
