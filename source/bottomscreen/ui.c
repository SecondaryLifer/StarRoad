#include "ui.h"
#include "game_font.h"
#include "portraits.h"
#include "tex_util.h"
#include "platform/settings.h"
#include "platform/video.h"

#include <3ds.h>
#include <stdio.h>
#include <string.h>

#define SCR_W 320
#define SCR_H 240
#define TAB_Y 212
#define TAB_H (SCR_H - TAB_Y)

enum { PAGE_PARTY, PAGE_ITEMS, PAGE_SETTINGS, PAGE_INFO, PAGE_COUNT };
static const char *const k_tabs[PAGE_COUNT] = { "Party", "Items", "Options", "Info" };
static int s_page = PAGE_PARTY;
static bool s_show_gear;        /* Items page: false = items, true = equipment */

/* Settings rows (PAGE_SETTINGS), top to bottom. */
enum { SET_SCREEN, SET_FPS, SET_COUNT };
#define SET_Y0   24
#define SET_ROW  34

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

static C2D_TextBuf s_sysbuf;    /* system font fallback if the ROM font is missing */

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
    s_sysbuf = C2D_TextBufNew(256);
    make_backdrop();
}

void ui_fini(void) {
    C2D_TextBufDelete(s_sysbuf);
    if (s_bg_ok) C3D_TexDelete(&s_bg);
    s_bg_ok = false;
}

static void rect(float x, float y, float w, float h, u32 c) {
    C2D_DrawRectSolid(x, y, 0.5f, w, h, c);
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

static void text(const char *s, float x, float y, u32 c) {
    if (game_font_ok()) {
        game_font_draw(s, x, y, 1.0f, c, COL_INK);
        return;
    }
    C2D_Text t;
    C2D_TextParse(&t, s_sysbuf, s);
    C2D_DrawText(&t, C2D_WithColor, x, y - 2, 0.5f, 0.45f, 0.45f, c);
}

static int text_w(const char *s) {
    return game_font_ok() ? game_font_width(s) : (int)(strlen(s) * 6);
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

#define CARD_H 46

static void draw_member(const gs_member_t *m, float y) {
    char s[24];
    window(8, y, 304, CARD_H - 2);
    portraits_draw(m->id, 16, y + 6);

    /* Left column, laid out like the game's party box. */
    text(game_state_char_name(m->id), 48, y + 5, COL_TEXT);
    text("LV", 48, y + 17, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)m->level);
    text_right(s, 136, y + 17, COL_TEXT);
    text("HP", 48, y + 29, COL_TEXT);
    snprintf(s, sizeof s, "%3u/%3u", (unsigned)m->hp, (unsigned)m->max_hp);
    text_right(s, 136, y + 29, m->hp * 4 <= m->max_hp ? COL_LOW : COL_TEXT);

    /* Right column: what they have equipped. */
    const uint8_t gear[3] = { m->weapon, m->armor, m->accessory };
    for (int i = 0; i < 3; i++) {
        if (gear[i] == GS_NONE) text("--", 160, y + 5 + i * 12, COL_DIM);
        else item(gear[i], 160, y + 5 + i * 12, COL_TEXT);
    }
}

static void draw_party(const game_state_t *gs) {
    char s[32];
    if (!gs->valid) {
        draw_no_game();
        return;
    }
    for (int i = 0; i < gs->count; i++) draw_member(&gs->member[i], 20 + i * CARD_H);

    window(8, 160, 304, 48);
    text("Flowers", 18, 168, COL_TEXT);
    snprintf(s, sizeof s, "%u/%u", (unsigned)gs->fp, (unsigned)gs->max_fp);
    text_right(s, 150, 168, COL_TEXT);
    text("Coins", 168, 168, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)gs->coins);
    text_right(s, 300, 168, COL_TEXT);
    text("Frog Coins", 168, 184, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)gs->frog_coins);
    text_right(s, 300, 184, COL_TEXT);
    if (gs->in_battle) text("In battle", 18, 184, COL_DIM);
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
    switch (row) {
    case SET_SCREEN: return video_scale_name(video_scale());
    case SET_FPS:    return g_settings.show_fps ? "On" : "Off";
    default:         return "";
    }
}

static void draw_settings(void) {
    static const char *const labels[SET_COUNT] = { "Screen", "FPS counter" };
    for (int i = 0; i < SET_COUNT; i++) {
        float y = SET_Y0 + i * SET_ROW;
        window(8, y, 304, SET_ROW - 4);
        text(labels[i], 20, y + 9, COL_TEXT);
        text_right(setting_value(i), 298, y + 9, COL_TEXT);
    }
    text_center("Tap a row to change it", SCR_W / 2.0f, SET_Y0 + SET_COUNT * SET_ROW + 6, COL_DIM);
}

static void draw_info(const ui_stats_t *st, const game_state_t *gs) {
    char s[64];
    window(8, 20, 304, 160);
    float y = 30;
#define ROW(label, ...) do { snprintf(s, sizeof s, __VA_ARGS__); \
        text(label, 18, y, COL_TEXT); text_right(s, 300, y, COL_TEXT); y += 14; } while (0)
    ROW("FPS", "%.1f", (double)st->fps);
    ROW("Emulation", "%.2f ms", (double)st->emu_ms);
    ROW("Frame", "%llu", (unsigned long long)st->frame);
    ROW("Lines", "%d", st->lines);
    ROW("Audio", "%s %u", st->audio_on ? "On" : "Off", st->underruns);
    ROW("Saves written", "%u", st->saves);
    ROW("Pad", "%04X", (unsigned)st->pad);
    if (gs->valid) ROW("Room", "%03X", (unsigned)gs->room);
#undef ROW
    text_center("START+SELECT quits", SCR_W / 2.0f, 188, COL_DIM);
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

void ui_tap(int x, int y) {
    if (y >= TAB_Y) {
        int p = x * PAGE_COUNT / SCR_W;
        if (p >= 0 && p < PAGE_COUNT) s_page = p;
        return;
    }
    if (s_page == PAGE_ITEMS) {
        if (y < 20) s_show_gear = x >= 310 - text_w("Equip") - 14;
        return;
    }
    if (s_page != PAGE_SETTINGS || y < SET_Y0) return;
    int row = (y - SET_Y0) / SET_ROW;
    switch (row) {
    case SET_SCREEN: g_settings.scale = (video_scale() + 1) % VIDEO_SCALE_COUNT; break;
    case SET_FPS:    g_settings.show_fps = !g_settings.show_fps; break;
    default:         return;
    }
    settings_save();
}

void ui_draw(C3D_RenderTarget *bottom, const game_state_t *gs, const ui_stats_t *st) {
    char s[32];
    C2D_TextBufClear(s_sysbuf);
    C2D_TargetClear(bottom, COL_BG);
    C2D_SceneBegin(bottom);
    if (s_bg_ok) {
        C2D_Image bg = { &s_bg, &s_bg_sub };
        for (int y = 0; y < SCR_H; y += BG_TILE)
            for (int x = 0; x < SCR_W; x += BG_TILE)
                C2D_DrawImageAt(bg, (float)x, (float)y, 0.5f, NULL, 1.0f, 1.0f);
    }

    if (s_page != PAGE_ITEMS && g_settings.show_fps) {
        snprintf(s, sizeof s, "%.1f fps", (double)st->fps);
        text_right(s, 310, 6, COL_TEXT);
    }

    switch (s_page) {
    case PAGE_PARTY:    draw_party(gs); break;
    case PAGE_ITEMS:    draw_items(gs); break;
    case PAGE_SETTINGS: draw_settings(); break;
    case PAGE_INFO:     draw_info(st, gs); break;
    }
    if (st->error) text(st->error, 10, 196, COL_LOW);
    draw_tabs();
}
