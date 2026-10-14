#include "ui.h"
#include "game_font.h"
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
static const char *const k_tabs[PAGE_COUNT] = { "Party", "Items", "Settings", "Info" };
static int s_page = PAGE_PARTY;
static bool s_show_gear;        /* Items page: false = items, true = equipment */

/* Settings rows (PAGE_SETTINGS), top to bottom. */
enum { SET_SCREEN, SET_FPS, SET_COUNT };
#define SET_Y0   30
#define SET_ROW  40

/* Colours, loosely after the game's menu windows. */
#define COL_BG_TOP     C2D_Color32(0x1C, 0x22, 0x58, 0xFF)
#define COL_BG_BOT     C2D_Color32(0x0A, 0x0C, 0x2A, 0xFF)
#define COL_OUTLINE    C2D_Color32(0x06, 0x08, 0x18, 0xFF)
#define COL_BORDER     C2D_Color32(0xD8, 0xE4, 0xFF, 0xFF)
#define COL_BORDER_DIM C2D_Color32(0x70, 0x80, 0xB8, 0xFF)
#define COL_FILL_TOP   C2D_Color32(0x34, 0x48, 0xA8, 0xFF)
#define COL_FILL_BOT   C2D_Color32(0x18, 0x22, 0x68, 0xFF)
#define COL_TEXT       C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF)
#define COL_SHADOW     C2D_Color32(0x08, 0x0A, 0x20, 0xFF)
#define COL_LABEL      C2D_Color32(0xFF, 0xE0, 0x60, 0xFF)
#define COL_DIM        C2D_Color32(0xA8, 0xB4, 0xD8, 0xFF)
#define COL_HP         C2D_Color32(0x60, 0xE0, 0x70, 0xFF)
#define COL_HP_LOW     C2D_Color32(0xF0, 0x50, 0x40, 0xFF)
#define COL_FP         C2D_Color32(0xF8, 0x90, 0xD0, 0xFF)
#define COL_BAR_BG     C2D_Color32(0x08, 0x0A, 0x24, 0xFF)
#define COL_ERROR      C2D_Color32(0xFF, 0x60, 0x60, 0xFF)

static C2D_TextBuf s_sysbuf;    /* system font fallback if the ROM font is missing */

void ui_init(void) { s_sysbuf = C2D_TextBufNew(256); }
void ui_fini(void) { C2D_TextBufDelete(s_sysbuf); }

static void rect(float x, float y, float w, float h, u32 c) {
    C2D_DrawRectSolid(x, y, 0.5f, w, h, c);
}

/* Rounded silhouette: three overlapping rects give 2 px corner cut-outs. */
static void rounded(float x, float y, float w, float h, u32 c) {
    rect(x + 2, y, w - 4, h, c);
    rect(x, y + 2, w, h - 4, c);
    rect(x + 1, y + 1, w - 2, h - 2, c);
}

/* A menu window: dark outline, light 2 px border, gradient fill. */
static void window(float x, float y, float w, float h, bool lit) {
    rounded(x, y, w, h, COL_OUTLINE);
    rounded(x + 1, y + 1, w - 2, h - 2, lit ? COL_BORDER : COL_BORDER_DIM);
    rounded(x + 3, y + 3, w - 6, h - 6, COL_OUTLINE);
    C2D_DrawRectangle(x + 4, y + 4, 0.5f, w - 8, h - 8,
                      COL_FILL_TOP, COL_FILL_TOP, COL_FILL_BOT, COL_FILL_BOT);
}

static void bar(float x, float y, float w, float h, int val, int max, u32 c) {
    rect(x - 1, y - 1, w + 2, h + 2, COL_OUTLINE);
    rect(x, y, w, h, COL_BAR_BG);
    if (max > 0 && val > 0) {
        float f = val >= max ? 1.0f : (float)val / (float)max;
        rect(x, y, w * f, h, c);
        rect(x, y, w * f, 1, C2D_Color32(0xFF, 0xFF, 0xFF, 0x60));
    }
}

static void text(const char *s, float x, float y, u32 c) {
    if (game_font_ok()) {
        game_font_draw(s, x, y, 1.0f, c, COL_SHADOW);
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
    if (n > 0 && game_font_ok()) game_font_draw_codes(codes, n, x, y, 1.0f, c, COL_SHADOW);
}

/* ---- pages ---------------------------------------------------------- */

static void draw_party(const game_state_t *gs) {
    char s[48];
    if (!gs->valid) {
        window(8, 30, 304, 76, true);
        text_center("Super Mario RPG", SCR_W / 2.0f, 46, COL_LABEL);
        text_center("Party status shows up here", SCR_W / 2.0f, 66, COL_TEXT);
        text_center("once a game is running.", SCR_W / 2.0f, 80, COL_TEXT);
        return;
    }

    float y = 24;
    for (int i = 0; i < gs->count; i++, y += 46) {
        const gs_member_t *m = &gs->member[i];
        window(8, y, 304, 42, true);
        text(game_state_char_name(m->id), 18, y + 7, COL_TEXT);
        if (m->weapon != GS_NONE) item(m->weapon, 110, y + 7, COL_DIM);
        snprintf(s, sizeof s, "%u", (unsigned)m->level);
        text_right(s, 300, y + 7, COL_TEXT);
        text_right("Lv", 300 - text_w(s) - 4, y + 7, COL_LABEL);

        text("HP", 18, y + 23, COL_LABEL);
        bar(40, y + 26, 170, 6, m->hp, m->max_hp,
            m->hp * 4 <= m->max_hp ? COL_HP_LOW : COL_HP);
        snprintf(s, sizeof s, "%u/%u", (unsigned)m->hp, (unsigned)m->max_hp);
        text_right(s, 300, y + 23, COL_TEXT);
    }

    /* Shared FP and money. */
    window(8, 164, 304, 44, true);
    text("FP", 18, 171, COL_LABEL);
    bar(40, 174, 170, 6, gs->fp, gs->max_fp, COL_FP);
    snprintf(s, sizeof s, "%u/%u", (unsigned)gs->fp, (unsigned)gs->max_fp);
    text_right(s, 300, 171, COL_TEXT);

    text("Coins", 18, 188, COL_LABEL);
    snprintf(s, sizeof s, "%u", (unsigned)gs->coins);
    text(s, 18 + text_w("Coins") + 6, 188, COL_TEXT);
    snprintf(s, sizeof s, "%u", (unsigned)gs->frog_coins);
    text_right(s, 300, 188, COL_TEXT);
    text_right("Frog Coins", 300 - text_w(s) - 6, 188, COL_LABEL);
}


static void draw_items(const game_state_t *gs) {
    if (!gs->valid) {
        draw_party(gs);
        return;
    }
    /* Two sub-tabs in the page header: tap to switch. */
    text_right("Equipment", 310, 6, s_show_gear ? COL_TEXT : COL_DIM);
    text_right("Items", 310 - text_w("Equipment") - 12, 6, s_show_gear ? COL_DIM : COL_TEXT);

    const uint8_t *list = s_show_gear ? gs->gear : gs->items;
    int n = s_show_gear ? GS_GEAR : GS_ITEMS;
    window(8, 22, 304, 186, true);
    int shown = 0;
    for (int i = 0; i < n; i++) {
        if (list[i] == GS_NONE) continue;
        float x = (shown & 1) ? 162 : 18, y = 30 + (shown >> 1) * 12;
        item(list[i], x, y, COL_TEXT);
        shown++;
    }
    if (!shown) text_center(s_show_gear ? "No spare equipment." : "No items.", SCR_W / 2.0f, 104, COL_DIM);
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
        window(8, y, 304, SET_ROW - 6, true);
        text(labels[i], 18, y + 11, COL_TEXT);
        text_right(setting_value(i), 300, y + 11, COL_LABEL);
    }
    text_center("Tap a row to change it.", SCR_W / 2.0f,
                SET_Y0 + SET_COUNT * SET_ROW + 4, COL_DIM);
}

static void draw_info(const ui_stats_t *st) {
    char s[64];
    window(8, 24, 304, 150, true);
    float y = 34;
    snprintf(s, sizeof s, "%.1f", (double)st->fps);
    text("FPS", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT); y += 16;
    snprintf(s, sizeof s, "%.2f ms", (double)st->emu_ms);
    text("Emulation per frame", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT); y += 16;
    snprintf(s, sizeof s, "%llu", (unsigned long long)st->frame);
    text("Frame", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT); y += 16;
    snprintf(s, sizeof s, "%d", st->lines);
    text("Lines", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT); y += 16;
    snprintf(s, sizeof s, "%s, %u underruns", st->audio_on ? "On" : "Off", st->underruns);
    text("Audio", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT); y += 16;
    snprintf(s, sizeof s, "%u", st->saves);
    text("Saves written", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT); y += 16;
    snprintf(s, sizeof s, "%04X", (unsigned)st->pad);
    text("Pad", 18, y, COL_LABEL); text_right(s, 300, y, COL_TEXT);
    text_center("START + SELECT quits", SCR_W / 2.0f, 184, COL_DIM);
}

static void draw_tabs(void) {
    float w = (float)SCR_W / PAGE_COUNT;
    for (int i = 0; i < PAGE_COUNT; i++) {
        float x = i * w;
        bool on = i == s_page;
        rounded(x + 2, TAB_Y, w - 4, TAB_H + 4, COL_OUTLINE);
        rounded(x + 3, TAB_Y + 1, w - 6, TAB_H + 2, on ? COL_BORDER : COL_BORDER_DIM);
        C2D_DrawRectangle(x + 5, TAB_Y + 3, 0.5f, w - 10, TAB_H,
                          on ? COL_FILL_TOP : COL_FILL_BOT, on ? COL_FILL_TOP : COL_FILL_BOT,
                          COL_FILL_BOT, COL_FILL_BOT);
        text_center(k_tabs[i], x + w / 2, TAB_Y + 9, on ? COL_TEXT : COL_DIM);
    }
}

void ui_tap(int x, int y) {
    if (y >= TAB_Y) {
        int p = x * PAGE_COUNT / SCR_W;
        if (p >= 0 && p < PAGE_COUNT) s_page = p;
        return;
    }
    if (s_page == PAGE_ITEMS) {
        if (y < 20) s_show_gear = x >= 310 - game_font_width("Equipment") - 6;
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
    C2D_TargetClear(bottom, COL_BG_BOT);
    C2D_SceneBegin(bottom);
    C2D_DrawRectangle(0, 0, 0.5f, SCR_W, SCR_H, COL_BG_TOP, COL_BG_TOP, COL_BG_BOT, COL_BG_BOT);

    text(k_tabs[s_page], 10, 6, COL_LABEL);
    if (g_settings.show_fps && s_page != PAGE_ITEMS) {
        snprintf(s, sizeof s, "%.1f fps", (double)st->fps);
        text_right(s, 310, 6, COL_TEXT);
    }

    switch (s_page) {
    case PAGE_PARTY:    draw_party(gs); break;
    case PAGE_ITEMS:    draw_items(gs); break;
    case PAGE_SETTINGS: draw_settings(); break;
    case PAGE_INFO:     draw_info(st); break;
    }
    if (st->error) text(st->error, 10, 196, COL_ERROR);
    draw_tabs();
}
