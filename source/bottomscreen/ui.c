#include "ui.h"
#include "game_font.h"
#include "portraits.h"
#include "tex_util.h"
#include "core/snes.h"
#include "platform/savestate.h"
#include "platform/settings.h"
#include "platform/video.h"

#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SCR_W 320
#define SCR_H 240
#define TAB_Y 212
#define TAB_H (SCR_H - TAB_Y)

enum { PAGE_PARTY, PAGE_ITEMS, PAGE_STATES, PAGE_SETTINGS, PAGE_INFO, PAGE_COUNT };
static const char *const k_tabs[PAGE_COUNT] = { "Party", "Items", "States", "Options", "Info" };
static int  s_page = PAGE_PARTY;
static bool s_show_gear;        /* Items page: false = items, true = equipment */
static int  s_detail_slot = -1; /* Party page: -1 = party list, 0..2 = member detail */
static bool s_gs_valid;
static int  s_gs_count;
static bool s_native_avail;
static bool s_new3ds;
static bool s_has_error;

/* Settings rows (PAGE_SETTINGS), top to bottom: 8 rows fit cleanly above TAB_Y=212. */
enum {
    SET_SCREEN,
    SET_WIDE,
    SET_RENDERER,
    SET_FRAMESKIP,
    SET_NATIVE,
    SET_FF_SPEED,
    SET_FF_MODE,
    SET_FPS,
    SET_COUNT
};
#define SET_Y0   14
#define SET_ROW  23

/* Save-state page: one row per slot with Save / Load buttons. A button
 * arms on the first tap ("Sure?") and acts on a second tap within
 * ARM_MS. */
#define ST_Y0    22
#define ST_ROW   56
#define ST_BTN_W 58
#define ST_BTN_H 26
#define ARM_MS   2500
static int  s_armed_slot = -1;
static bool s_armed_load;
static u64  s_armed_at;

static char s_note[40];
static u64  s_note_at;
#define NOTE_MS 2500

/* Colours sampled from the game's own menu (default window style): red
 * bevelled frames over a stone-grey backdrop, lavender text with a navy
 * outline. */
#define COL_FRAME1   C2D_Color32(0x98, 0x40, 0x40, 0xFF)   /* outer edge */
#define COL_FRAME2   C2D_Color32(0xE8, 0x50, 0x48, 0xFF)
#define COL_FRAME3   C2D_Color32(0xF8, 0x40, 0x48, 0xFF)
#define COL_FRAME4   C2D_Color32(0xD0, 0x48, 0x38, 0xFF)   /* inner edge */
#define COL_TEXT     C2D_Color32(0xD0, 0xD0, 0xF8, 0xFF)
#define COL_INK      C2D_Color32(0x20, 0x30, 0x78, 0xFF)   /* text outline */
#define COL_DIM      C2D_Color32(0x90, 0x90, 0xB8, 0xFF)
#define COL_LOW      C2D_Color32(0xF8, 0x78, 0x68, 0xFF)
#define COL_WHITE    C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF)
#define COL_BG       C2D_Color32(0x40, 0x40, 0x46, 0xFF)

/* Subtle SNES-style two-tone HP & FP gauge colours framed in COL_INK. */
#define COL_BAR_BG      C2D_Color32(0x1C, 0x1E, 0x32, 0xFF)
#define COL_HP_OK_HI    C2D_Color32(0x58, 0xE0, 0x70, 0xFF)
#define COL_HP_OK_LO    C2D_Color32(0x30, 0xA8, 0x48, 0xFF)
#define COL_HP_MID_HI   C2D_Color32(0xF8, 0xC8, 0x48, 0xFF)
#define COL_HP_MID_LO   C2D_Color32(0xC8, 0x88, 0x20, 0xFF)
#define COL_HP_LOW_HI   C2D_Color32(0xF8, 0x60, 0x58, 0xFF)
#define COL_HP_LOW_LO   C2D_Color32(0xB8, 0x30, 0x30, 0xFF)
#define COL_FP_HI       C2D_Color32(0xF8, 0xD8, 0x58, 0xFF)
#define COL_FP_LO       C2D_Color32(0xC8, 0x90, 0x24, 0xFF)

#define SYS_FONT_SCALE 0.45f
static C2D_TextBuf s_sysbuf;    /* system font fallback on the bottom screen */
static C2D_TextBuf s_topbuf;    /* top-screen notice text buffer */
static C2D_TextBuf s_measbuf;   /* scratch buffer for system-font width measurement */

/* Stone backdrop: a 64x64 grey value-noise tile, repeated. */
#define BG_TILE 64
static C3D_Tex s_bg;
static bool s_bg_ok;
static Tex3DS_SubTexture s_bg_sub;

static unsigned hash2(unsigned x, unsigned y) {
    unsigned h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* Smooth noise in [0, 255] with a period that divides BG_TILE, so the tile
 * repeats without seams. */
static int noise(int x, int y, int cell, unsigned seed) {
    int n = BG_TILE / cell;
    int cx = x / cell, cy = y / cell, fx = x % cell, fy = y % cell;
    int v00 = (int)(hash2((unsigned)(cx % n), (unsigned)(cy % n) + seed) & 255);
    int v10 = (int)(hash2((unsigned)((cx + 1) % n), (unsigned)(cy % n) + seed) & 255);
    int v01 = (int)(hash2((unsigned)(cx % n), (unsigned)((cy + 1) % n) + seed) & 255);
    int v11 = (int)(hash2((unsigned)((cx + 1) % n), (unsigned)((cy + 1) % n) + seed) & 255);
    int a = v00 + (v10 - v00) * fx / cell, b = v01 + (v11 - v01) * fx / cell;
    return a + (b - a) * fy / cell;
}

static void make_backdrop(void) {
    static u32 pix[BG_TILE * BG_TILE];
    for (int y = 0; y < BG_TILE; y++)
        for (int x = 0; x < BG_TILE; x++) {
            int n = noise(x, y, 16, 1) / 2 + noise(x, y, 4, 7) / 3 +
                    (int)(hash2((unsigned)x, (unsigned)y) & 31);
            int g = 50 + n * 30 / 255;                       /* ~50..80 */
            int r = g + (int)(hash2((unsigned)y, (unsigned)x) & 7) - 3;
            int b = g + 6;
            pix[y * BG_TILE + x] = ((u32)r << 24) | ((u32)g << 16) | ((u32)b << 8) | 0xFF;
        }
    s_bg_ok = C3D_TexInit(&s_bg, BG_TILE, BG_TILE, GPU_RGBA8);
    if (!s_bg_ok) return;
    C3D_TexSetFilter(&s_bg, GPU_NEAREST, GPU_NEAREST);
    tex_upload_rgba8(&s_bg, pix, BG_TILE, BG_TILE);
    tex_sub(&s_bg_sub, 0, 0, BG_TILE, BG_TILE, BG_TILE, BG_TILE);
}

void ui_init(void) {
    s_sysbuf  = C2D_TextBufNew(1024);
    s_topbuf  = C2D_TextBufNew(512);
    s_measbuf = C2D_TextBufNew(128);
    s_native_avail = snes_native_available() != 0;
    APT_CheckNew3DS(&s_new3ds);
    make_backdrop();
}

void ui_fini(void) {
    C2D_TextBufDelete(s_measbuf);
    C2D_TextBufDelete(s_topbuf);
    C2D_TextBufDelete(s_sysbuf);
    if (s_bg_ok) C3D_TexDelete(&s_bg);
    s_bg_ok = false;
}

static void rect(float x, float y, float w, float h, u32 c) {
    C2D_DrawRectSolid(x, y, 0.5f, w, h, c);
}

static void draw_gauge(float x, float y, float w, float h, unsigned val, unsigned max,
                       u32 col_hi, u32 col_lo) {
    rect(x, y, w, h, COL_INK);
    if (w <= 2.0f || h <= 2.0f) return;
    float iw = w - 2.0f, ih = h - 2.0f;
    rect(x + 1.0f, y + 1.0f, iw, ih, COL_BAR_BG);
    if (!max || !val) return;
    if (val > max) val = max;
    float fw = (float)((int)((iw * (float)val) / (float)max + 0.5f));
    if (fw < 1.0f) fw = 1.0f;
    if (fw > iw) fw = iw;
    float top_h = ih >= 2.0f ? (float)((int)(ih * 0.5f + 0.5f)) : ih;
    rect(x + 1.0f, y + 1.0f, fw, top_h, col_hi);
    if (ih > top_h)
        rect(x + 1.0f, y + 1.0f + top_h, fw, ih - top_h, col_lo);
}

static void draw_hp_bar(float x, float y, float w, float h, unsigned hp, unsigned max_hp) {
    u32 hi = COL_HP_OK_HI, lo = COL_HP_OK_LO;
    if (max_hp && hp * 4u <= max_hp) {
        hi = COL_HP_LOW_HI; lo = COL_HP_LOW_LO;
    } else if (max_hp && hp * 2u <= max_hp) {
        hi = COL_HP_MID_HI; lo = COL_HP_MID_LO;
    }
    draw_gauge(x, y, w, h, hp, max_hp, hi, lo);
}

static void draw_fp_bar(float x, float y, float w, float h, unsigned fp, unsigned max_fp) {
    draw_gauge(x, y, w, h, fp, max_fp, COL_FP_HI, COL_FP_LO);
}

/* A menu window like the game's: a 4 px red bevel with rounded corners,
 * see-through inside. The corner pattern gives each bevel ring's colour
 * (0 = empty) for the top-left 5x5 pixels; the others are mirrored. */
static const uint8_t k_corner[5][5] = {
    { 0, 0, 1, 1, 1 },
    { 0, 1, 2, 2, 2 },
    { 1, 2, 3, 3, 3 },
    { 1, 2, 3, 4, 4 },
    { 1, 2, 3, 4, 0 },
};
static u32 ring(int k) {
    switch (k) {
    case 1:  return COL_FRAME1;
    case 2:  return COL_FRAME2;
    case 3:  return COL_FRAME3;
    default: return COL_FRAME4;
    }
}

static void window(float x, float y, float w, float h) {
    for (int k = 0; k < 4; k++) {
        rect(x + 5, y + k, w - 10, 1, ring(k + 1));            /* top */
        rect(x + 5, y + h - 1 - k, w - 10, 1, ring(k + 1));    /* bottom */
        rect(x + k, y + 5, 1, h - 10, ring(k + 1));            /* left */
        rect(x + w - 1 - k, y + 5, 1, h - 10, ring(k + 1));    /* right */
    }
    for (int cy = 0; cy < 5; cy++)
        for (int cx = 0; cx < 5; cx++) {
            int c = k_corner[cy][cx];
            if (!c) continue;
            rect(x + cx, y + cy, 1, 1, ring(c));
            rect(x + w - 1 - cx, y + cy, 1, 1, ring(c));
            rect(x + cx, y + h - 1 - cy, 1, 1, ring(c));
            rect(x + w - 1 - cx, y + h - 1 - cy, 1, 1, ring(c));
        }
}

static void draw_backdrop(float scr_w) {
    if (!s_bg_ok) {
        rect(0.0f, 0.0f, scr_w, (float)SCR_H, COL_BG);
        return;
    }
    C2D_Image bg = { &s_bg, &s_bg_sub };
    for (int y = 0; y < SCR_H; y += BG_TILE)
        for (int x = 0; x < (int)scr_w; x += BG_TILE)
            C2D_DrawImageAt(bg, (float)x, (float)y, 0.5f, NULL, 1.0f, 1.0f);
}

static void text(const char *s, float x, float y, u32 c) {
    if (game_font_ok()) {
        game_font_draw(s, x, y, 1.0f, c, COL_INK);
        return;
    }
    C2D_Text t;
    C2D_TextParse(&t, s_sysbuf, s);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x + 1.0f, y - 1.0f, 0.5f, SYS_FONT_SCALE, SYS_FONT_SCALE, COL_INK);
    C2D_DrawText(&t, C2D_WithColor, x, y - 2.0f, 0.5f, SYS_FONT_SCALE, SYS_FONT_SCALE, c);
}

static int text_w(const char *s) {
    if (game_font_ok()) return game_font_width(s);
    C2D_Text t;
    float w = 0.0f, h = 0.0f;
    C2D_TextBufClear(s_measbuf);
    C2D_TextParse(&t, s_measbuf, s);
    C2D_TextGetDimensions(&t, SYS_FONT_SCALE, SYS_FONT_SCALE, &w, &h);
    return (int)(w + 0.5f);
}

static void text_right(const char *s, float right, float y, u32 c) {
    text(s, right - text_w(s), y, c);
}

static void text_center(const char *s, float cx, float y, u32 c) {
    text(s, cx - text_w(s) / 2.0f, y, c);
}

/* An item name as the game draws it: icon glyph, then the name. */
static void item(int id, float x, float y, u32 c) {
    const uint8_t *codes;
    int n = game_state_item_name(id, &codes);
    if (n > 0 && game_font_ok()) game_font_draw_codes(codes, n, x, y, 1.0f, c, COL_INK);
}

/* The menu's pointing-glove cursor is glyph 0x21 of the same font. */
static void glove(float x, float y) {
    static const uint8_t g = 0x21;
    if (game_font_ok()) game_font_draw_codes(&g, 1, x, y, 1.0f, COL_WHITE, COL_INK);
}

/* ---- pages ---------------------------------------------------------- */

static void draw_no_game(void) {
    window(8, 40, 304, 64);
    text_center("Super Mario RPG", SCR_W / 2.0f, 52, COL_TEXT);
    text_center("Your party shows up here", SCR_W / 2.0f, 70, COL_DIM);
    text_center("once a game is running.", SCR_W / 2.0f, 84, COL_DIM);
}

#define PARTY_Y0 16
#define CARD_H   46

static void draw_member(const gs_member_t *m, float y) {
    char s[24];
    window(8, y, 304, CARD_H - 2);
    portraits_draw(m->id, 16, y + 6);

    /* Left column: Name, LV, HP, and subtle HP gauge bar. */
    text(game_state_char_name(m->id), 48, y + 4, COL_TEXT);
    text("LV", 48, y + 15, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)m->level);
    text_right(s, 144, y + 15, COL_TEXT);
    text("HP", 48, y + 25, COL_TEXT);
    snprintf(s, sizeof s, "%3u/%3u", (unsigned)m->hp, (unsigned)m->max_hp);
    text_right(s, 144, y + 25, m->hp * 4 <= m->max_hp ? COL_LOW : COL_TEXT);
    draw_hp_bar(48, y + 36, 96, 4, m->hp, m->max_hp);

    /* Right column: what they have equipped. */
    const uint8_t gear[3] = { m->weapon, m->armor, m->accessory };
    for (int i = 0; i < 3; i++) {
        if (gear[i] == GS_NONE) text("--", 158, y + 5 + i * 12, COL_DIM);
        else item(gear[i], 158, y + 5 + i * 12, COL_TEXT);
    }
}

static void draw_member_detail(const game_state_t *gs, const gs_member_t *m) {
    char s[32];

    /* Top summary window: portrait, Name, LV, EXP, HP + gauge, FP + gauge. */
    window(8, 16, 304, 56);
    portraits_draw(m->id, 18, 28);
    text(game_state_char_name(m->id), 54, 23, COL_TEXT);
    snprintf(s, sizeof s, "LV %u", (unsigned)m->level);
    text(s, 144, 23, COL_TEXT);
    snprintf(s, sizeof s, "EXP %u", (unsigned)m->exp);
    text_right(s, 300, 23, COL_TEXT);

    text("HP", 54, 39, COL_TEXT);
    snprintf(s, sizeof s, "%u/%u", (unsigned)m->hp, (unsigned)m->max_hp);
    text_right(s, 168, 39, m->hp * 4 <= m->max_hp ? COL_LOW : COL_TEXT);
    draw_hp_bar(54, 54, 114, 5, m->hp, m->max_hp);

    text("FP", 184, 39, COL_TEXT);
    snprintf(s, sizeof s, "%u/%u", (unsigned)gs->fp, (unsigned)gs->max_fp);
    text_right(s, 300, 39, COL_TEXT);
    draw_fp_bar(184, 54, 116, 5, gs->fp, gs->max_fp);

    /* Left combat stats window. */
    window(8, 74, 146, 118);
    static const char *const k_stat_lbl[5] = {
        "Speed", "Attack", "Defense", "Mg.Atk", "Mg.Def",
    };
    const unsigned vals[5] = {
        m->speed, m->attack, m->defense, m->mag_attack, m->mag_defense,
    };
    for (int i = 0; i < 5; i++) {
        float sy = 82.0f + i * 20.0f;
        text(k_stat_lbl[i], 18, sy, COL_TEXT);
        snprintf(s, sizeof s, "%u", vals[i]);
        text_right(s, 142, sy, COL_TEXT);
    }

    /* Right equipped gear window. */
    window(158, 74, 154, 118);
    static const char *const k_gear_lbl[3] = { "Weapon", "Armor", "Accessory" };
    const uint8_t gear[3] = { m->weapon, m->armor, m->accessory };
    for (int i = 0; i < 3; i++) {
        float gy = 81.0f + i * 34.0f;
        text(k_gear_lbl[i], 168, gy, COL_DIM);
        if (gear[i] == GS_NONE) text("-- None --", 168, gy + 14.0f, COL_DIM);
        else item(gear[i], 168, gy + 14.0f, COL_TEXT);
    }

    text_center("Tap card to return to party", SCR_W / 2.0f, 196, COL_DIM);
}

static void draw_party(const game_state_t *gs) {
    char s[32];
    if (!gs->valid) {
        s_detail_slot = -1;
        draw_no_game();
        return;
    }
    if (s_detail_slot >= gs->count) s_detail_slot = -1;
    if (s_detail_slot >= 0) {
        draw_member_detail(gs, &gs->member[s_detail_slot]);
        return;
    }

    for (int i = 0; i < gs->count; i++) draw_member(&gs->member[i], PARTY_Y0 + i * CARD_H);

    window(8, 154, 304, 56);
    text("Flowers", 18, 159, COL_TEXT);
    snprintf(s, sizeof s, "%u/%u", (unsigned)gs->fp, (unsigned)gs->max_fp);
    text_right(s, 148, 159, COL_TEXT);
    draw_fp_bar(18, 173, 130, 5, gs->fp, gs->max_fp);

    text("Coins", 166, 159, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)gs->coins);
    text_right(s, 300, 159, COL_TEXT);
    text("Frog Coins", 166, 174, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)gs->frog_coins);
    text_right(s, 300, 174, COL_TEXT);

    text(game_state_room_name(gs->room), 18, 190, COL_TEXT);
    if (gs->in_battle) text_right("In battle", 300, 190, COL_LOW);
}

static void draw_items(const game_state_t *gs) {
    if (!gs->valid) {
        draw_no_game();
        return;
    }
    /* Two sub-tabs in the page header: tap to switch. */
    float ex = 310 - text_w("Equip"), ix = ex - 24 - text_w("Items");
    text("Items", ix, 6, s_show_gear ? COL_DIM : COL_TEXT);
    text("Equip", ex, 6, s_show_gear ? COL_TEXT : COL_DIM);
    glove((s_show_gear ? ex : ix) - 10, 6);

    const uint8_t *list = s_show_gear ? gs->gear : gs->items;
    int n = s_show_gear ? GS_GEAR : GS_ITEMS;
    window(8, 20, 304, 190);
    int shown = 0;
    for (int i = 0; i < n; i++) {
        if (list[i] == GS_NONE) continue;
        float x = (shown & 1) ? 164 : 18, y = 28 + (shown >> 1) * 12;
        item(list[i], x, y, COL_TEXT);
        shown++;
    }
    if (!shown) text_center(s_show_gear ? "No spare equipment" : "No items", SCR_W / 2.0f, 104, COL_DIM);
}

static const char *setting_value(int row) {
    static char buf[16];
    switch (row) {
    case SET_SCREEN: return video_scale_name(video_scale());
    case SET_WIDE:   return g_settings.widescreen ? "On" : "Off";
    case SET_RENDERER: return g_settings.gpu_renderer ? "GPU: Auto" : "Software";
    case SET_FRAMESKIP:
        if (g_settings.frameskip == FRAMESKIP_AUTO) return "Auto";
        if (g_settings.frameskip == 0) return "Off";
        snprintf(buf, sizeof buf, "%d", g_settings.frameskip);
        return buf;
    case SET_NATIVE:
        if (!s_native_avail) return "N/A";
        switch (g_settings.native) {
        case NATIVE_AUTO: return s_new3ds ? "Auto: Full" : "Auto: Hot";
        case NATIVE_FULL: return "Full";
        case NATIVE_HOT:  return "Hot: O3DS";
        default:          return "Off";
        }
    case SET_FF_SPEED:
        snprintf(buf, sizeof buf, "%dx", g_settings.ff_speed);
        return buf;
    case SET_FF_MODE:
        switch (g_settings.ff_mode) {
        case FF_HOLD_ZR:   return "Hold: fast";
        case FF_TOGGLE_ZR: return "Tap: fast on/off";
        default:           return "Nothing";
        }
    case SET_FPS:    return g_settings.show_fps ? "On" : "Off";
    default:         return "";
    }
}

static void draw_settings(void) {
    static const char *const labels[SET_COUNT] = {
        "Screen", "Widescreen", "Renderer", "Frame skip", "SA-1 native",
        "Fast forward", "ZR button", "FPS counter",
    };
    for (int i = 0; i < SET_COUNT; i++) {
        float y = SET_Y0 + i * SET_ROW;
        u32 vc = (i == SET_NATIVE && !s_native_avail) ? COL_DIM : COL_TEXT;
        window(8, y, 304, SET_ROW - 3);
        text(labels[i], 20, y + 4, COL_TEXT);
        text_right(setting_value(i), 298, y + 4, vc);
    }
    text_center("Tap a row to change it", SCR_W / 2.0f, SET_Y0 + SET_COUNT * SET_ROW, COL_DIM);
}

static bool armed(int slot, bool load) {
    return s_armed_slot == slot && s_armed_load == load && osGetTime() - s_armed_at < ARM_MS;
}

static void button(const char *label, float x, float y, bool enabled) {
    window(x, y, ST_BTN_W, ST_BTN_H);
    text_center(label, x + ST_BTN_W / 2.0f, y + 7, enabled ? COL_TEXT : COL_DIM);
}

static void draw_states(void) {
    char s[40];
    for (int i = 0; i < STATE_SLOTS; i++) {
        const state_info_t *in = savestate_info(i);
        float y = ST_Y0 + i * ST_ROW;
        window(8, y, 304, ST_ROW - 4);
        snprintf(s, sizeof s, "Slot %d", i + 1);
        text(s, 20, y + 10, COL_TEXT);
        if (in->exists && in->when) {
            struct tm *tm = localtime(&in->when);
            if (tm) strftime(s, sizeof s, "%b %d  %H:%M", tm);
            else snprintf(s, sizeof s, "Saved");
            text(s, 20, y + 28, COL_DIM);
        } else {
            text(in->exists ? "Saved" : "Empty", 20, y + 28, COL_DIM);
        }
        float bx = 312 - 10 - 2 * ST_BTN_W - 6, by = y + (ST_ROW - 4 - ST_BTN_H) / 2.0f;
        button(armed(i, false) ? "Sure?" : "Save", bx, by, true);
        button(armed(i, true) ? "Sure?" : "Load", bx + ST_BTN_W + 6, by, in->exists);
    }
    text_center("In-game saves are never rolled back", SCR_W / 2.0f, ST_Y0 + STATE_SLOTS * ST_ROW + 2, COL_DIM);
}

static ui_action_t tap_states(int x, int y) {
    ui_action_t act = { UI_ACT_NONE, 0 };
    if (y < ST_Y0) return act;
    int slot = (y - ST_Y0) / ST_ROW;
    if (slot < 0 || slot >= STATE_SLOTS) return act;
    float bx = 312 - 10 - 2 * ST_BTN_W - 6;
    float by = ST_Y0 + slot * ST_ROW + (ST_ROW - 4 - ST_BTN_H) / 2.0f;
    if (y < by - 4 || y > by + ST_BTN_H + 4) return act;
    bool load;
    if (x >= bx && x < bx + ST_BTN_W) load = false;
    else if (x >= bx + ST_BTN_W + 6 && x < bx + 2 * ST_BTN_W + 6) load = true;
    else return act;
    if (load && !savestate_info(slot)->exists) return act;
    if (armed(slot, load)) {
        s_armed_slot = -1;
        act.kind = load ? UI_ACT_STATE_LOAD : UI_ACT_STATE_SAVE;
        act.slot = slot;
        return act;
    }
    s_armed_slot = slot;
    s_armed_load = load;
    s_armed_at = osGetTime();
    return act;
}

static float sys_text_measure(C2D_TextBuf buf, C2D_Text *t, const char *s,
                              float sc, float max_w, float *out_sx) {
    float w = 0.0f, h = 0.0f;
    C2D_TextParse(t, buf, s);
    C2D_TextOptimize(t);
    C2D_TextGetDimensions(t, sc, sc, &w, &h);
    float sx = sc;
    if (max_w > 0.0f && w > max_w) {
        sx = sc * (max_w / w);
        w = max_w;
    }
    if (out_sx) *out_sx = sx;
    return w;
}

static void sys_text_center(C2D_TextBuf buf, const char *s, float cx, float y,
                            float sc, float max_w, u32 col) {
    if (!s || !s[0]) return;
    C2D_Text t;
    float sx = sc;
    float w = sys_text_measure(buf, &t, s, sc, max_w, &sx);
    float x = floorf(cx - w * 0.5f + 0.5f);
    float yy = floorf(y + 0.5f);
    C2D_DrawText(&t, C2D_WithColor, x + 1.0f, yy + 1.0f, 0.5f, sx, sc, COL_INK);
    C2D_DrawText(&t, C2D_WithColor, x, yy, 0.5f, sx, sc, col);
}

/* Missing-ROM / boot-problem screen, drawn on both screens in the game's
 * window style when no usable ROM was found. */
static void draw_notice_screen(float scr_w, C2D_TextBuf buf, const char *error) {
    bool wide = scr_w > 340.0f;
    float wx = wide ? 20.0f : 8.0f;
    float wy = 8.0f;
    float ww = scr_w - 2.0f * wx;
    float wh = 224.0f;
    float cx = scr_w * 0.5f;
    float max_w = ww - 24.0f;

    C2D_TextBufClear(buf);
    draw_backdrop(scr_w);
    rect(wx + 4.0f, wy + 4.0f, ww - 8.0f, wh - 8.0f, C2D_Color32(0x16, 0x18, 0x28, 0x78));
    window(wx, wy, ww, wh);

    sys_text_center(buf, "Star Road", cx, 14.0f, wide ? 0.76f : 0.72f, max_w, COL_WHITE);
    rect(wx + 16.0f, 42.0f, ww - 32.0f, 1.0f, COL_INK);
    rect(wx + 16.0f, 43.0f, ww - 32.0f, 1.0f, C2D_Color32(0x90, 0x90, 0xB8, 0x48));

    char lines[8][64];
    int n_lines = 0;
    const char *p = (error && error[0]) ? error : "No ROM found";
    while (*p && n_lines < 8) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        size_t copy = len < sizeof lines[0] - 1 ? len : sizeof lines[0] - 1;
        memcpy(lines[n_lines], p, copy);
        lines[n_lines][copy] = '\0';
        n_lines++;
        if (!nl) break;
        p = nl + 1;
    }

    float steps[8];
    float scales[8];
    u32   cols[8];
    float total_h = 0.0f;
    for (int i = 0; i < n_lines; i++) {
        const char *ln = lines[i];
        bool next_is_path = (i + 1 < n_lines) && lines[i + 1][0] == '/';
        if (!ln[0]) {
            scales[i] = 0.0f;
            cols[i]   = 0;
            steps[i]  = 6.0f;
        } else if (i == 0) {
            scales[i] = wide ? 0.60f : 0.56f;
            cols[i]   = COL_LOW;
            steps[i]  = 20.0f;
        } else if (ln[0] == '/') {
            scales[i] = wide ? 0.56f : 0.54f;
            cols[i]   = COL_FP_HI;
            steps[i]  = 25.0f;
        } else if ((i == 1 && n_lines > 2 && lines[2][0] == '\0') ||
                   !strncmp(ln, "USA version", 11) || !strncmp(ln, "CRC32", 5)) {
            scales[i] = wide ? 0.46f : 0.44f;
            cols[i]   = COL_DIM;
            steps[i]  = 16.0f;
        } else {
            scales[i] = wide ? 0.50f : 0.47f;
            cols[i]   = COL_TEXT;
            steps[i]  = next_is_path ? 19.0f : 17.0f;
        }
        total_h += (i + 1 == n_lines && ln[0] && ln[0] != '/') ? 15.0f : steps[i];
    }

    float band_top = 45.0f, band_h = 151.0f;
    float y = band_top + (total_h < band_h ? (band_h - total_h) * 0.5f : 2.0f);
    for (int i = 0; i < n_lines; i++) {
        const char *ln = lines[i];
        if (!ln[0]) {
            y += steps[i];
            continue;
        }
        if (ln[0] == '/') {
            C2D_Text t;
            float sx = scales[i];
            float tw = sys_text_measure(buf, &t, ln, scales[i], max_w - 28.0f, &sx);
            float bw = floorf(tw + 28.0f + 0.5f);
            float bh = 20.0f;
            float bx = floorf(cx - bw * 0.5f + 0.5f);
            float by = floorf(y + 0.5f);
            rect(bx, by, bw, bh, COL_INK);
            rect(bx + 1.0f, by + 1.0f, bw - 2.0f, bh - 2.0f, COL_BAR_BG);
            float tx = floorf(cx - tw * 0.5f + 0.5f);
            float ty = by + 1.0f;
            C2D_DrawText(&t, C2D_WithColor, tx + 1.0f, ty + 1.0f, 0.5f, sx, scales[i], COL_INK);
            C2D_DrawText(&t, C2D_WithColor, tx, ty, 0.5f, sx, scales[i], cols[i]);
        } else {
            sys_text_center(buf, ln, cx, y, scales[i], max_w, cols[i]);
        }
        y += steps[i];
    }

    rect(wx + 16.0f, 198.0f, ww - 32.0f, 1.0f, COL_INK);
    rect(wx + 16.0f, 199.0f, ww - 32.0f, 1.0f, C2D_Color32(0x90, 0x90, 0xB8, 0x48));
    sys_text_center(buf, "Press START + SELECT to exit", cx, 203.0f, wide ? 0.48f : 0.46f, max_w, COL_DIM);
}

void ui_draw_top_notice(C3D_RenderTarget *top, const char *error) {
    (void)top;   /* the scene is already open on the top screen */
    draw_notice_screen(400.0f, s_topbuf, error);
}

void ui_notify(const char *msg) {
    snprintf(s_note, sizeof s_note, "%s", msg);
    s_note_at = osGetTime();
}

void ui_cycle_page(int delta) {
    if (s_has_error) return;
    int p = (s_page + (delta % PAGE_COUNT) + PAGE_COUNT) % PAGE_COUNT;
    s_page = p;
    if (s_page == PAGE_STATES) savestate_scan();
    s_armed_slot = -1;
}

static void draw_info(const ui_stats_t *st, const game_state_t *gs) {
    char s[64];
    window(8, 16, 304, 176);
    float y = 24;
#define ROW(label, ...) do { snprintf(s, sizeof s, __VA_ARGS__); \
        text(label, 18, y, COL_TEXT); text_right(s, 300, y, COL_TEXT); y += 13; } while (0)
    ROW("FPS", "%.1f  %.0f%%%s", (double)st->fps, (double)st->speed_pct,
        st->fast_forward ? " >>" : "");
    ROW("Emulation", "%.2f ms", (double)st->emu_ms);
    {
        int tier = st->native_active ? settings_resolve_native(g_settings.native, st->new3ds) : NATIVE_OFF;
        const char *eng = tier == NATIVE_FULL ? "Native: Full"
                        : tier == NATIVE_HOT  ? "Native: Hot"
                                              : "Interpreter";
        ROW("SA-1 engine", "%s", eng);
    }
    ROW("Console", "%s", st->new3ds ? "New 3DS" : "Old 3DS");
    ROW("Renderer", "%s", st->gpu_active ? "GPU: PICA200" : (st->render_mode ? st->render_mode : "?"));
    ROW("Drawn frames", "%.0f%%  %.1f ms", (double)st->drawn_pct, (double)st->worker_ms);
    ROW("Frame", "%llu", (unsigned long long)st->frame);
    ROW("Lines", "%d", st->lines);
    ROW("Audio", "%s %u", st->audio_on ? "On" : "Off", st->underruns);
    ROW("Saves written", "%u", st->saves);
    ROW("Pad", "%04X", (unsigned)st->pad);
    if (gs->valid) ROW("Location", "%s #%03X", game_state_room_name(gs->room), (unsigned)gs->room);
#undef ROW
    text_center("START+SELECT quits", SCR_W / 2.0f, 196, COL_DIM);
}

static void draw_tabs(void) {
    float w = (float)SCR_W / PAGE_COUNT;
    for (int i = 0; i < PAGE_COUNT; i++) {
        float x = i * w;
        bool on = i == s_page;
        window(x + 2, TAB_Y, w - 4, TAB_H + 6);     /* bottom edge runs off screen */
        float tx = x + w / 2 - text_w(k_tabs[i]) / 2.0f + (on ? 5 : 0);
        text(k_tabs[i], tx, TAB_Y + 9, on ? COL_TEXT : COL_DIM);
        if (on) glove(tx - 11, TAB_Y + 9);
    }
}

ui_action_t ui_tap(int x, int y) {
    ui_action_t none = { UI_ACT_NONE, 0 };
    if (s_has_error) return none;
    if (y >= TAB_Y) {
        int p = x * PAGE_COUNT / SCR_W;
        if (p >= 0 && p < PAGE_COUNT) s_page = p;
        if (s_page == PAGE_STATES) savestate_scan();
        s_armed_slot = -1;
        return none;
    }
    if (s_page == PAGE_PARTY) {
        if (!s_gs_valid || s_gs_count < 1) return none;
        if (s_detail_slot >= 0) {
            s_detail_slot = -1;
            return none;
        }
        if (x >= 8 && x < 312 && y >= PARTY_Y0) {
            int slot = (y - PARTY_Y0) / CARD_H;
            int rel  = (y - PARTY_Y0) % CARD_H;
            if (slot >= 0 && slot < s_gs_count && rel < CARD_H - 2)
                s_detail_slot = slot;
        }
        return none;
    }
    if (s_page == PAGE_ITEMS) {
        if (y < 20) s_show_gear = x >= 310 - text_w("Equip") - 14;
        return none;
    }
    if (s_page == PAGE_STATES) return tap_states(x, y);
    if (s_page != PAGE_SETTINGS || y < SET_Y0) return none;
    int row = (y - SET_Y0) / SET_ROW;
    switch (row) {
    case SET_SCREEN: g_settings.scale = (video_scale() + 1) % VIDEO_SCALE_COUNT; break;
    case SET_WIDE:   g_settings.widescreen = !g_settings.widescreen; break;
    case SET_RENDERER:
        g_settings.gpu_renderer = g_settings.gpu_renderer ? GPU_RENDER_OFF : GPU_RENDER_AUTO;
        break;
    case SET_FRAMESKIP:   /* Auto, Off, 1, 2, 3, Auto, ... */
        g_settings.frameskip = g_settings.frameskip >= FRAMESKIP_MAX ? FRAMESKIP_AUTO
                                                                     : g_settings.frameskip + 1;
        break;
    case SET_NATIVE:
        if (!s_native_avail) {
            ui_notify("SA-1 native unavailable");
            return none;
        }
        switch (g_settings.native) {
        case NATIVE_AUTO: g_settings.native = NATIVE_FULL; break;
        case NATIVE_FULL: g_settings.native = NATIVE_HOT;  break;
        case NATIVE_HOT:  g_settings.native = NATIVE_OFF;  break;
        default:          g_settings.native = NATIVE_AUTO; break;
        }
        break;
    case SET_FF_SPEED: g_settings.ff_speed = g_settings.ff_speed >= 4 ? 2 : g_settings.ff_speed + 1; break;
    case SET_FF_MODE:  g_settings.ff_mode = (g_settings.ff_mode + 1) % FF_MODE_COUNT; break;
    case SET_FPS:    g_settings.show_fps = !g_settings.show_fps; break;
    default:         return none;
    }
    settings_save();
    return none;
}

void ui_clear_target(C3D_RenderTarget *bottom) {
    /* C2D_Color32 packs ABGR; C3D_RenderTargetClear expects RGBA8. */
    C3D_RenderTargetClear(bottom, C3D_CLEAR_ALL, __builtin_bswap32(COL_BG), 0);
}

void ui_draw(C3D_RenderTarget *bottom, const game_state_t *gs, const ui_stats_t *st) {
    char s[32];
    s_gs_valid = gs->valid;
    s_gs_count = gs->count;
    s_native_avail = st->native_available;
    s_new3ds = st->new3ds;
    s_has_error = st->error != NULL;

    C2D_SceneBegin(bottom);
    if (st->error) {
        draw_notice_screen((float)SCR_W, s_sysbuf, st->error);
        return;
    }

    C2D_TextBufClear(s_sysbuf);
    draw_backdrop((float)SCR_W);

    if (s_page != PAGE_ITEMS && g_settings.show_fps) {
        snprintf(s, sizeof s, "%.1f fps %.0f%%%s",
                 (double)st->fps, (double)st->speed_pct,
                 st->fast_forward ? " >>" : "");
        text_right(s, 310, 2, COL_TEXT);
    } else if (s_page != PAGE_ITEMS && st->fast_forward) {
        text_right(">>", 310, 2, COL_TEXT);
    }

    switch (s_page) {
    case PAGE_PARTY:    draw_party(gs); break;
    case PAGE_ITEMS:    draw_items(gs); break;
    case PAGE_STATES:   draw_states(); break;
    case PAGE_SETTINGS: draw_settings(); break;
    case PAGE_INFO:     draw_info(st, gs); break;
    }
    if (s_note[0] && osGetTime() - s_note_at < NOTE_MS) {
        rect(64, 186, 192, 20, COL_BG);           /* windows are see-through */
        window(60, 182, 200, 28);
        text_center(s_note, SCR_W / 2.0f, 190, COL_TEXT);
    }
    draw_tabs();
}
