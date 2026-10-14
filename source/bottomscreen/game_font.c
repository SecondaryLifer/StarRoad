#include "game_font.h"

#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <string.h>

/* SMRPG (USA): 8x12 2bpp glyphs, rows stored as (plane 0, plane 1) byte
 * pairs, 24 bytes per glyph, indexed by character code. Code 0x20 is space,
 * 0x41 'A', 0x61 'a'. Punctuation does not follow ASCII: 0x21-0x29 and
 * 0x3B-0x3E are item icons, '.' is 0x81, '!' 0x7B, '-' 0x7D, ':' 0x8E
 * (read off the decoded atlas; MainFont.txt in the disassembly is the
 * dialog table and differs). Offset found by matching the name-entry
 * screen's text against the ROM. */
#define FONT_ROM_OFFSET 0x2490FEu
#define GLYPH_BYTES     24
#define FIRST_CODE      0x20
#define NUM_CODES       0x80          /* 0x20..0x9F */

#define ATLAS_W 128
#define ATLAS_H 128
#define CELLS_X (ATLAS_W / 8)         /* 16 glyphs per row, 8 rows of 12 px */

static C3D_Tex s_tex;
static bool    s_ok;
static Tex3DS_SubTexture s_sub[NUM_CODES];
static uint8_t s_adv[NUM_CODES];

static int code_for(unsigned char c) {
    switch (c) {
    case '.': return 0x81;
    case '!': return 0x7B;
    case '-': return 0x7D;
    case '\'': return 0x7E;
    case '"': return 0x82;
    case ':': return 0x8E;
    case ';': return 0x8F;
    case '<': return 0x90;
    case '>': return 0x91;
    case '#': return 0x93;
    case '+': return 0x94;
    case '%': return 0x96;
    case '*': return 0x9A;
    default:  return (c >= 0x20 && c < 0x7F) ? c : '?';
    }
}

bool game_font_init(const uint8_t *rom, size_t size) {
    if (!rom || size < FONT_ROM_OFFSET + (FIRST_CODE + NUM_CODES) * GLYPH_BYTES) return false;

    u32 *lin = (u32 *)linearAlloc(ATLAS_W * ATLAS_H * sizeof(u32));
    if (!lin) return false;
    memset(lin, 0, ATLAS_W * ATLAS_H * sizeof(u32));

    for (int i = 0; i < NUM_CODES; i++) {
        const uint8_t *g = rom + FONT_ROM_OFFSET + (size_t)(FIRST_CODE + i) * GLYPH_BYTES;
        int cx = (i % CELLS_X) * 8, cy = (i / CELLS_X) * GAME_FONT_H;
        int right = -1;
        for (int y = 0; y < GAME_FONT_H; y++) {
            for (int x = 0; x < 8; x++) {
                int c = ((g[2 * y] >> (7 - x)) & 1) | (((g[2 * y + 1] >> (7 - x)) & 1) << 1);
                if (!c) continue;
                /* RGBA8 texel 0xRRGGBBAA: white, colour 1 solid, 2/3 softer */
                lin[(cy + y) * ATLAS_W + cx + x] = 0xFFFFFF00u | (c == 1 ? 0xFF : 0x90);
                if (x > right) right = x;
            }
        }
        s_adv[i] = (uint8_t)(right < 0 ? 4 : right + 2);
        Tex3DS_SubTexture *s = &s_sub[i];
        s->width = 8;
        s->height = GAME_FONT_H;
        s->left = (float)cx / ATLAS_W;
        s->right = (float)(cx + 8) / ATLAS_W;
        s->top = 1.0f - (float)cy / ATLAS_H;
        s->bottom = 1.0f - (float)(cy + GAME_FONT_H) / ATLAS_H;
    }

    if (!C3D_TexInit(&s_tex, ATLAS_W, ATLAS_H, GPU_RGBA8)) {
        linearFree(lin);
        return false;
    }
    C3D_TexSetFilter(&s_tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    /* Swizzle by hand: 8x8 tiles, Morton order inside a tile. Image row 0
     * is stored first and samples at t = 1.0 (checked in Azahar). */
    u32 *dst = (u32 *)s_tex.data;
    for (int y = 0; y < ATLAS_H; y++) {
        int v = y;
        for (int x = 0; x < ATLAS_W; x++) {
            unsigned tile = (unsigned)((v >> 3) * (ATLAS_W >> 3) + (x >> 3));
            unsigned m = (x & 1) | ((v & 1) << 1) | ((x & 2) << 1) |
                         ((v & 2) << 2) | ((x & 4) << 2) | ((v & 4) << 3);
            dst[tile * 64 + m] = lin[y * ATLAS_W + x];
        }
    }
    GSPGPU_FlushDataCache(s_tex.data, s_tex.size);
    linearFree(lin);
    s_ok = true;
    return true;
}

void game_font_fini(void) {
    if (s_ok) C3D_TexDelete(&s_tex);
    s_ok = false;
}

bool game_font_ok(void) { return s_ok; }

static int adv(int code) {
    return (code >= FIRST_CODE && code < FIRST_CODE + NUM_CODES) ? s_adv[code - FIRST_CODE] : 4;
}

/* Draw one glyph by font code; returns its advance. */
static int glyph(int code, float x, float y, float scale, const C2D_ImageTint *tint) {
    if (code > FIRST_CODE && code < FIRST_CODE + NUM_CODES) {
        C2D_Image img = { &s_tex, &s_sub[code - FIRST_CODE] };
        C2D_DrawImageAt(img, x, y, 0.5f, tint, scale, scale);
    }
    return adv(code);
}

int game_font_codes_width(const uint8_t *codes, int n) {
    int w = 0;
    for (int i = 0; i < n; i++) w += adv(codes[i]);
    return w;
}

int game_font_draw_codes(const uint8_t *codes, int n, float x, float y, float scale,
                         u32 color, u32 shadow) {
    if (!s_ok || !codes) return 0;
    /* Whole pixels only: at a half-pixel position nearest sampling picks up
     * a column of the neighbouring glyph in the atlas. */
    x = floorf(x + 0.5f);
    y = floorf(y + 0.5f);
    C2D_ImageTint tint;
    float pen;
    if (shadow) {
        C2D_PlainImageTint(&tint, shadow, 1.0f);
        pen = x + scale;
        for (int i = 0; i < n; i++) pen += glyph(codes[i], pen, y + scale, scale, &tint) * scale;
    }
    C2D_PlainImageTint(&tint, color, 1.0f);
    pen = x;
    for (int i = 0; i < n; i++) pen += glyph(codes[i], pen, y, scale, &tint) * scale;
    return (int)(pen - x);
}

int game_font_width(const char *str) {
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) w += adv(code_for(*p));
    return w;
}

int game_font_draw(const char *str, float x, float y, float scale, u32 color, u32 shadow) {
    if (!s_ok || !str) return 0;
    uint8_t codes[96];
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)str; *p && n < (int)sizeof codes; p++)
        codes[n++] = (uint8_t)code_for(*p);
    return game_font_draw_codes(codes, n, x, y, scale, color, shadow);
}
