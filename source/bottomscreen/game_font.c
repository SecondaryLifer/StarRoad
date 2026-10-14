#include "game_font.h"
#include "tex_util.h"

#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <stdlib.h>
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

/* The game's menus draw this font monospaced (8 px) with a 1 px dark
 * outline around the strokes. The atlas holds each glyph twice in 10x14
 * cells (glyph at +1,+1 so the outline fits): body on the left half,
 * outline on the right half. */
#define CELL_W  10
#define CELL_H  (GAME_FONT_H + 2)
#define CELLS_X 12                    /* 12 x 11 cells = 120 x 154 px */
#define ATLAS_W 256
#define ATLAS_H 256
#define OUTLINE_X 128
#define MONO_ADV 8

static C3D_Tex s_tex;
static bool    s_ok;
static Tex3DS_SubTexture s_body[NUM_CODES], s_line[NUM_CODES];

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

    u32 *lin = (u32 *)malloc(ATLAS_W * ATLAS_H * sizeof(u32));
    if (!lin) return false;
    memset(lin, 0, ATLAS_W * ATLAS_H * sizeof(u32));

    for (int i = 0; i < NUM_CODES; i++) {
        const uint8_t *g = rom + FONT_ROM_OFFSET + (size_t)(FIRST_CODE + i) * GLYPH_BYTES;
        int cx = (i % CELLS_X) * CELL_W, cy = (i / CELLS_X) * CELL_H;
        uint8_t body[CELL_H][CELL_W] = {{0}};
        for (int y = 0; y < GAME_FONT_H; y++)
            for (int x = 0; x < 8; x++) {
                int c = ((g[2 * y] >> (7 - x)) & 1) | (((g[2 * y + 1] >> (7 - x)) & 1) << 1);
                body[y + 1][x + 1] = c != 0;
            }
        for (int y = 0; y < CELL_H; y++)
            for (int x = 0; x < CELL_W; x++) {
                if (body[y][x]) {
                    lin[(cy + y) * ATLAS_W + cx + x] = 0xFFFFFFFFu;
                    continue;
                }
                bool edge = false;
                for (int dy = -1; dy <= 1 && !edge; dy++)
                    for (int dx = -1; dx <= 1 && !edge; dx++) {
                        int yy = y + dy, xx = x + dx;
                        edge = yy >= 0 && yy < CELL_H && xx >= 0 && xx < CELL_W && body[yy][xx];
                    }
                if (edge) lin[(cy + y) * ATLAS_W + OUTLINE_X + cx + x] = 0xFFFFFFFFu;
            }
        tex_sub(&s_body[i], cx, cy, CELL_W, CELL_H, ATLAS_W, ATLAS_H);
        tex_sub(&s_line[i], OUTLINE_X + cx, cy, CELL_W, CELL_H, ATLAS_W, ATLAS_H);
    }

    if (!C3D_TexInit(&s_tex, ATLAS_W, ATLAS_H, GPU_RGBA8)) {
        free(lin);
        return false;
    }
    C3D_TexSetFilter(&s_tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    tex_upload_rgba8(&s_tex, lin, ATLAS_W, ATLAS_H);
    free(lin);
    s_ok = true;
    return true;
}

void game_font_fini(void) {
    if (s_ok) C3D_TexDelete(&s_tex);
    s_ok = false;
}

bool game_font_ok(void) { return s_ok; }

static int adv(int code) { (void)code; return MONO_ADV; }

static void glyphs(const uint8_t *codes, int n, float x, float y, float scale,
                   const Tex3DS_SubTexture *subs, u32 color) {
    C2D_ImageTint tint;
    C2D_PlainImageTint(&tint, color, 1.0f);
    for (int i = 0; i < n; i++, x += MONO_ADV * scale) {
        int c = codes[i];
        if (c <= FIRST_CODE || c >= FIRST_CODE + NUM_CODES) continue;
        C2D_Image img = { &s_tex, &subs[c - FIRST_CODE] };
        C2D_DrawImageAt(img, x - scale, y - scale, 0.5f, &tint, scale, scale);
    }
}

int game_font_codes_width(const uint8_t *codes, int n) {
    (void)codes;
    return n * MONO_ADV;
}

int game_font_draw_codes(const uint8_t *codes, int n, float x, float y, float scale,
                         u32 color, u32 outline) {
    if (!s_ok || !codes) return 0;
    /* Whole pixels only: at a half-pixel position nearest sampling picks up
     * a column of the neighbouring cell in the atlas. */
    x = floorf(x + 0.5f);
    y = floorf(y + 0.5f);
    if (outline) glyphs(codes, n, x, y, scale, s_line, outline);
    glyphs(codes, n, x, y, scale, s_body, color);
    return (int)(n * MONO_ADV * scale);
}

int game_font_width(const char *str) {
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) w += adv(code_for(*p));
    return w;
}

int game_font_draw(const char *str, float x, float y, float scale, u32 color, u32 outline) {
    if (!s_ok || !str) return 0;
    uint8_t codes[96];
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)str; *p && n < (int)sizeof codes; p++)
        codes[n++] = (uint8_t)code_for(*p);
    return game_font_draw_codes(codes, n, x, y, scale, color, outline);
}
