/* Host unit tests for the software SNES PPU (source/core/ppu.c).
 *
 * Build + run (from the repo root):
 *   mkdir -p .cache && gcc -std=c99 -O2 -Wall -Wextra -Isource/core tools/host/test_ppu.c source/core/ppu.c -o .cache/test_ppu && .cache/test_ppu
 *
 * The PPU is driven only through ppu_write / ppu_read / ppu_render_line
 * (and the frame/vblank/latch hooks), the way the S-CPU would. Expected
 * pixels are computed independently in this file. The public vram/oam/
 * cgram arrays are only inspected for port-semantics tests.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "ppu.h"

static ppu_t P;
static int g_checks, g_fails;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_EQ(a, b) do { \
    long a_ = (long)(a), b_ = (long)(b); \
    g_checks++; \
    if (a_ != b_) { g_fails++; \
        printf("FAIL %s:%d: %s == %s (got 0x%lx, want 0x%lx)\n", \
               __FILE__, __LINE__, #a, #b, a_, b_); } \
} while (0)

/* ---------------------------------------------------------------- */
/* CPU-side helpers                                                  */
/* ---------------------------------------------------------------- */

static void w(unsigned addr, unsigned val) { ppu_write(&P, (uint8_t)(addr & 0x3F), (uint8_t)val); }
static uint8_t r(unsigned addr) { return ppu_read(&P, (uint8_t)(addr & 0x3F), 0xEE); }
static void w16(unsigned addr, unsigned val) { w(addr, val & 0xFF); w(addr, val >> 8); }

static void vram_set(unsigned addr, unsigned word)
{
    w(0x2115, 0x80);
    w(0x2116, addr & 0xFF);
    w(0x2117, addr >> 8);
    w(0x2118, word & 0xFF);
    w(0x2119, word >> 8);
}

static uint16_t cgcol(int i)
{
    return (uint16_t)((i & 31) | ((((i >> 5) + 1) & 31) << 5) | (((i * 3 + 7) & 31) << 10));
}

static void cg_set(int idx, unsigned color)
{
    w(0x2121, (unsigned)idx);
    w(0x2122, color & 0xFF);
    w(0x2122, color >> 8);
}

static void cg_load_all(void)
{
    int i;
    w(0x2121, 0);
    for (i = 0; i < 256; i++) {
        w(0x2122, cgcol(i) & 0xFF);
        w(0x2122, cgcol(i) >> 8);
    }
}

/* Upload an 8x8 tile of 2/4/8 bpp at word address addr. */
static void tile_upload(unsigned addr, int bpp, uint8_t pix[8][8])
{
    int row, i, pl;
    for (row = 0; row < 8; row++) {
        for (pl = 0; pl < bpp; pl += 2) {
            unsigned lo = 0, hi = 0;
            for (i = 0; i < 8; i++) {
                lo |= (unsigned)((pix[row][i] >> pl) & 1) << (7 - i);
                hi |= (unsigned)((pix[row][i] >> (pl + 1)) & 1) << (7 - i);
            }
            vram_set(addr + (unsigned)(pl / 2) * 8 + (unsigned)row, lo | (hi << 8));
        }
    }
}

static void tile_solid(unsigned addr, int bpp, int v)
{
    uint8_t pix[8][8];
    memset(pix, v, sizeof pix);
    tile_upload(addr, bpp, pix);
}

static uint8_t oam_img[544];

static void oam_clear(void)
{
    int n;
    memset(oam_img, 0, sizeof oam_img);
    for (n = 0; n < 128; n++) oam_img[n * 4] = 0x80;     /* X = 0x180: off-screen */
    for (n = 0; n < 32; n++) oam_img[0x200 + n] = 0x55;  /* X bit 8 set */
}

static void oam_spr(int n, int x9, int y, int tile, int attr, int large)
{
    unsigned sh = (unsigned)(n & 3) * 2;
    oam_img[n * 4 + 0] = (uint8_t)(x9 & 0xFF);
    oam_img[n * 4 + 1] = (uint8_t)y;
    oam_img[n * 4 + 2] = (uint8_t)tile;
    oam_img[n * 4 + 3] = (uint8_t)attr;
    oam_img[0x200 + n / 4] = (uint8_t)((oam_img[0x200 + n / 4] & ~(3u << sh)) |
                             ((unsigned)(((x9 >> 8) & 1) | (large << 1)) << sh));
}

static void oam_upload(void)
{
    int i;
    w(0x2102, 0);
    w(0x2103, 0);
    for (i = 0; i < 544; i++) w(0x2104, oam_img[i]);
}

static void reset_ppu(void)
{
    ppu_init(&P);
    w(0x2100, 0x0F);      /* display on, full brightness */
    ppu_frame_start(&P);
}

static void render_lines(int first, int last)
{
    int y;
    for (y = first; y <= last; y++) ppu_render_line(&P, y);
}

static uint16_t fbpx(int row, int x) { return P.fb[row * 256 + x]; }

/* Independent color-math reference. */
static uint16_t ref_math(unsigned a, unsigned b, int sub, int half)
{
    int ch, out = 0;
    for (ch = 0; ch < 3; ch++) {
        int x = (int)(a >> (5 * ch)) & 31, y = (int)(b >> (5 * ch)) & 31, v;
        if (!sub) { v = x + y; v = half ? v / 2 : (v > 31 ? 31 : v); }
        else { v = x - y; if (v < 0) v = 0; if (half) v /= 2; }
        out |= v << (5 * ch);
    }
    return (uint16_t)out;
}

/* ---------------------------------------------------------------- */
/* Common BG scene: mode 1, BG1 map @0x7C00, chr @0x2000             */
/* ---------------------------------------------------------------- */

static uint8_t pat[8][8];   /* tile 1 pattern */

static int pat_v(int row, int i) { return (row + i * 3) & 15; }

static void scene_bg1(void)
{
    int row, i;
    reset_ppu();
    cg_load_all();
    w(0x2105, 0x01);         /* mode 1 */
    w(0x2107, 0x7C);         /* BG1 map 0x7C00, 32x32 */
    w(0x210B, 0x02);         /* BG1 chr 0x2000 */
    w16(0x210E, 0x3FF);      /* BG1 VOFS = -1: fb row r shows BG row r */
    w(0x212C, 0x01);         /* TM = BG1 */
    for (row = 0; row < 8; row++)
        for (i = 0; i < 8; i++) pat[row][i] = (uint8_t)pat_v(row, i);
    tile_upload(0x2000 + 16, 4, pat);           /* tile 1 */
    tile_solid(0x2000 + 48, 4, 1);              /* tile 3: solid idx 1 */
    vram_set(0x7C00 + 0, 0x0001 | (2 << 10));            /* plain   */
    vram_set(0x7C00 + 1, 0x0001 | (2 << 10) | 0x4000);   /* hflip   */
    vram_set(0x7C00 + 2, 0x0001 | (2 << 10) | 0x8000);   /* vflip   */
    vram_set(0x7C00 + 3, 0x0001 | (2 << 10) | 0xC000);   /* both    */
}

/* Expected scene_bg1 color at BG pixel (bx, by) (no scroll), 4bpp pal 2. */
static uint16_t scene_bg1_expect(int bx, int by)
{
    int tc = (bx >> 3) & 255, i = bx & 7, row = by & 7, v;
    if (by >= 8 || tc > 3) return cgcol(0);
    if (tc & 1) i = 7 - i;
    if (tc & 2) row = 7 - row;
    v = pat_v(row, i);
    return v ? cgcol(32 + v) : cgcol(0);
}

/* ---------------------------------------------------------------- */
/* Tests                                                             */
/* ---------------------------------------------------------------- */

static void test_multiply(void)
{
    reset_ppu();
    w16(0x211B, 0x1234);
    w16(0x211C, 0xFE00);      /* M7B high byte = -2 */
    CHECK_EQ(r(0x2134), 0x98);
    CHECK_EQ(r(0x2135), 0xDB);
    CHECK_EQ(r(0x2136), 0xFF); /* 0x1234 * -2 = 0xFFDB98 */
    w16(0x211B, 0x8000);
    w16(0x211C, 0x8000);      /* -32768 * -128 = 0x400000 */
    CHECK_EQ(r(0x2134), 0x00);
    CHECK_EQ(r(0x2135), 0x00);
    CHECK_EQ(r(0x2136), 0x40);
}

static void test_scroll_latch(void)
{
    reset_ppu();
    w(0x210F, 0x23); w(0x210F, 0x01);
    CHECK_EQ(P.hofs[1] & 0x3FF, 0x123);
    w(0x2110, 0x45); w(0x2110, 0x03);
    CHECK_EQ(P.vofs[1] & 0x3FF, 0x345);
    /* hofs = (cur << 8) | (prev & ~7) | ((hofs >> 8) & 7):
     * 0xFF -> 0xFF00; then 0x02 -> 0x200 | 0xF8 | 7 */
    w(0x2111, 0xFF); w(0x2111, 0x02);
    CHECK_EQ(P.hofs[2] & 0x3FF, 0x2FF);
}

static void test_vram_port(void)
{
    reset_ppu();
    w(0x2115, 0x80);
    w(0x2116, 0x00); w(0x2117, 0x20);
    w(0x2118, 0xAA); w(0x2119, 0xAA);
    w(0x2118, 0xBB); w(0x2119, 0xBB);
    w(0x2118, 0xCC); w(0x2119, 0xCC);
    CHECK_EQ(P.vram[0x2001], 0xBBBB);

    /* Prefetch: VMADD write loads the latch; a read returns the latch,
     * then refills it from the *current* address and increments. */
    w(0x2116, 0x00); w(0x2117, 0x20);
    CHECK_EQ(r(0x2139), 0xAA);
    CHECK_EQ(r(0x213A), 0xAA);
    CHECK_EQ(r(0x2139), 0xAA);
    CHECK_EQ(r(0x213A), 0xAA);
    CHECK_EQ(r(0x2139), 0xBB);
    CHECK_EQ(r(0x213A), 0xBB);

    /* Stale latch after a write without a new VMADD. */
    w(0x2116, 0x00); w(0x2117, 0x20);
    w(0x2118, 0x34); w(0x2119, 0x12);
    CHECK_EQ(P.vram[0x2000], 0x1234);
    CHECK_EQ(r(0x2139), 0xAA);

    /* Increment on low byte (VMAIN bit 7 = 0). */
    w(0x2115, 0x00);
    w(0x2116, 0x00); w(0x2117, 0x31);
    w(0x2118, 0x11); w(0x2118, 0x22);
    CHECK_EQ(P.vram[0x3100] & 0xFF, 0x11);
    CHECK_EQ(P.vram[0x3101] & 0xFF, 0x22);

    /* Increment 32. */
    w(0x2115, 0x81);
    w(0x2116, 0x00); w(0x2117, 0x30);
    w(0x2118, 0x01); w(0x2119, 0x01);
    w(0x2118, 0x02); w(0x2119, 0x02);
    CHECK_EQ(P.vram[0x3000], 0x0101);
    CHECK_EQ(P.vram[0x3020], 0x0202);

    /* Address remap mode 1: aaaaaaaaBBBccccc -> aaaaaaaacccccBBB */
    w(0x2115, 0x84);
    w(0x2116, 0x01); w(0x2117, 0x00);
    w(0x2118, 0xEF); w(0x2119, 0xBE);
    w(0x2118, 0xAD); w(0x2119, 0xDE);
    CHECK_EQ(P.vram[0x0008], 0xBEEF);
    CHECK_EQ(P.vram[0x0010], 0xDEAD);
    /* remap mode 3 */
    w(0x2115, 0x8C);
    w(0x2116, 0x81); w(0x2117, 0x05);    /* 0x0581 -> 0x0408 | 3 */
    w(0x2118, 0x77); w(0x2119, 0x66);
    CHECK_EQ(P.vram[0x040B], 0x6677);
}

static void test_cgram_port(void)
{
    reset_ppu();
    w(0x2121, 5);
    w(0x2122, 0x34); w(0x2122, 0xF2);
    CHECK_EQ(P.cgram[5], 0x7234);
    w(0x2121, 5);
    CHECK_EQ(r(0x213B), 0x34);
    CHECK_EQ(r(0x213B) & 0x7F, 0x72);
    CHECK_EQ(r(0x213B), P.cgram[6] & 0xFF);   /* auto-increment */
    /* $2121 write resets the write flip-flop */
    w(0x2121, 7);
    w(0x2122, 0x99);
    w(0x2121, 7);
    w(0x2122, 0x21); w(0x2122, 0x43);
    CHECK_EQ(P.cgram[7], 0x4321);
}

static void test_oam_port(void)
{
    reset_ppu();
    w(0x2102, 0); w(0x2103, 0);
    w(0x2104, 0x11);
    CHECK_EQ(P.oam[0], 0x00);                 /* even write only latches */
    w(0x2104, 0x22);
    CHECK_EQ(P.oam[0], 0x11);
    CHECK_EQ(P.oam[1], 0x22);
    w(0x2104, 0x33);                          /* dangling even write */
    w(0x2102, 0x00); w(0x2103, 0x01);         /* high table */
    w(0x2104, 0x55);
    CHECK_EQ(P.oam[0x200], 0x55);             /* high table written directly */
    w(0x2104, 0x66);
    CHECK_EQ(P.oam[0x201], 0x66);
    CHECK_EQ(P.oam[2], 0x00);

    w(0x2102, 0); w(0x2103, 0);
    CHECK_EQ(r(0x2138), 0x11);
    CHECK_EQ(r(0x2138), 0x22);
    w(0x2102, 0); w(0x2103, 1);
    CHECK_EQ(r(0x2138), 0x55);
    CHECK_EQ(r(0x2138), 0x66);

    /* vblank reload to OAMADD */
    w(0x2102, 0); w(0x2103, 0);
    w(0x2104, 0xAB); w(0x2104, 0xCD);
    ppu_vblank_start(&P);
    CHECK_EQ(r(0x2138), 0xAB);
}

static void test_status_regs(void)
{
    uint8_t v;
    reset_ppu();
    CHECK_EQ(r(0x213E) & 0x0F, 1);
    CHECK_EQ(r(0x213F) & 0x0F, 3);
    CHECK_EQ(r(0x2100), 0xEE);                /* write-only -> open bus */
    CHECK_EQ(r(0x2137), 0xEE);

    ppu_latch_counters(&P, 0x123, 0x0AB);
    CHECK_EQ(r(0x213C), 0x23);
    CHECK_EQ(r(0x213C) & 1, 1);
    CHECK_EQ(r(0x213D), 0xAB);
    CHECK_EQ(r(0x213D) & 1, 0);
    v = r(0x213F);
    CHECK(v & 0x40);                          /* latch flag */
    CHECK(!(r(0x213F) & 0x40));               /* cleared by read */
    CHECK_EQ(r(0x213C), 0x23);                /* flip-flop reset by $213F */

    v = r(0x213F) & 0x80;
    ppu_frame_start(&P);
    CHECK((r(0x213F) & 0x80) != v);           /* field toggles */

    CHECK_EQ(ppu_visible_lines(&P), 224);
    w(0x2133, 0x04);
    CHECK_EQ(ppu_visible_lines(&P), 239);
}

static void test_bg_mode1_basic(void)
{
    int row, x;
    scene_bg1();
    render_lines(1, 16);
    for (row = 0; row < 16; row++)
        for (x = 0; x < 48; x++)
            CHECK_EQ(fbpx(row, x), scene_bg1_expect(x, row));
}

static void test_bg_scroll(void)
{
    int row, x;
    scene_bg1();
    w16(0x210D, 5);           /* HOFS 5 */
    w16(0x210E, 0x001);       /* VOFS 1: fb row r shows BG row r+2 */
    render_lines(1, 6);
    for (row = 0; row < 6; row++)
        for (x = 0; x < 40; x++)
            CHECK_EQ(fbpx(row, x), scene_bg1_expect(x + 5, row + 2));
    /* negative scroll wraps around the 256-wide map */
    w16(0x210D, 0x3FC);       /* -4 */
    w16(0x210E, 0x3FF);
    render_lines(1, 1);
    for (x = 0; x < 4; x++) CHECK_EQ(fbpx(0, x), cgcol(0));
    for (x = 4; x < 20; x++) CHECK_EQ(fbpx(0, x), scene_bg1_expect(x - 4, 0));
}

static void test_bg_16x16_and_64wide(void)
{
    int row, x, c, i, rr;
    uint8_t t[8][8];
    scene_bg1();
    w(0x2105, 0x11);          /* mode 1, BG1 16x16 */
    /* chars 4,5,20,21 each solid with a distinct value per row */
    for (c = 0; c < 4; c++) {
        int ch = 4 + (c & 1) + (c >> 1) * 16;
        for (rr = 0; rr < 8; rr++)
            for (i = 0; i < 8; i++) t[rr][i] = (uint8_t)(1 + c * 2 + (i >= 4 ? 1 : 0));
        tile_upload(0x2000 + (unsigned)ch * 16, 4, t);
    }
    vram_set(0x7C00, 4 | (1 << 10));
    vram_set(0x7C01, 4 | (1 << 10) | 0x4000);   /* hflip 16x16 */
    vram_set(0x7C02, 0);
    vram_set(0x7C03, 0);
    render_lines(1, 16);
    for (row = 0; row < 16; row++) {
        for (x = 0; x < 32; x++) {
            int bx = x & 15, sub, v;
            if (x >= 16) bx = 15 - bx;
            sub = (bx >> 3) + ((row >> 3) << 1);
            v = 1 + sub * 2 + ((bx & 7) >= 4 ? 1 : 0);
            CHECK_EQ(fbpx(row, x), cgcol(16 + v));
        }
    }

    /* 64x32 map at 0x7800: tile columns 32+ live at base + 0x400 = 0x7C00,
     * which holds the scene_bg1 entries. */
    scene_bg1();
    w(0x2107, 0x78 | 1);
    render_lines(1, 1);
    for (x = 0; x < 40; x++) CHECK_EQ(fbpx(0, x), cgcol(0));
    w16(0x210D, 256);
    render_lines(1, 1);
    for (x = 0; x < 40; x++) CHECK_EQ(fbpx(0, x), scene_bg1_expect(x, 0));
    w16(0x210D, 256 - 8);
    render_lines(1, 1);
    for (x = 8; x < 40; x++) CHECK_EQ(fbpx(0, x), scene_bg1_expect(x - 8, 0));
}

static void test_mode0_palettes_and_bg3_priority(void)
{
    int x;
    uint8_t t[8][8];
    int rr, i;
    reset_ppu();
    cg_load_all();
    /* Mode 0: BG2 2bpp, palette 1 -> CGRAM 32 + 4 + idx */
    w(0x2105, 0x00);
    w(0x2108, 0x78);          /* BG2 map 0x7800 */
    w(0x210B, 0x30);          /* BG2 chr 0x3000 */
    w16(0x2110, 0x3FF);
    w(0x212C, 0x02);
    for (rr = 0; rr < 8; rr++)
        for (i = 0; i < 8; i++) t[rr][i] = (uint8_t)((rr + i) & 3);
    tile_upload(0x3000 + 8, 2, t);
    vram_set(0x7800, 1 | (1 << 10));
    render_lines(1, 1);
    for (x = 0; x < 8; x++) {
        int v = x & 3;
        CHECK_EQ(fbpx(0, x), v ? cgcol(32 + 4 + v) : cgcol(0));
    }

    /* Mode 1 BG3 priority bit: BG3 high-pri tile in front of BG1 high */
    scene_bg1();
    w(0x2109, 0x74);          /* BG3 map 0x7400 */
    w(0x210C, 0x03);          /* BG3 chr 0x3000 */
    w16(0x2112, 0x3FF);
    tile_solid(0x3000 + 8, 2, 2);
    vram_set(0x7400, 1 | 0x2000);             /* BG3 tile 1, high pri */
    vram_set(0x7C00, 3 | (2 << 10) | 0x2000); /* BG1 solid, high pri */
    w(0x212C, 0x05);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 0), cgcol(32 + 1));      /* BG1 wins without bit 3 */
    w(0x2105, 0x09);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 0), cgcol(2));           /* BG3 wins with bit 3 */
}

static void test_direct_color(void)
{
    uint8_t t[8][8];
    int rr, i, x;
    reset_ppu();
    cg_load_all();
    w(0x2105, 0x03);          /* mode 3: BG1 8bpp */
    w(0x2107, 0x7C);
    w(0x210B, 0x02);
    w16(0x210E, 0x3FF);
    w(0x212C, 0x01);
    for (rr = 0; rr < 8; rr++)
        for (i = 0; i < 8; i++) t[rr][i] = (uint8_t)(0x25 * i + 0x41);
    tile_upload(0x2000 + 32, 8, t);
    vram_set(0x7C00, 1 | (5 << 10));
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(t[0][x]));
    w(0x2130, 0x01);
    render_lines(1, 1);
    for (x = 0; x < 8; x++) {
        unsigned v = t[0][x], pal = 5;
        unsigned R = ((v & 7) * 4) + ((pal & 1) ? 2 : 0);
        unsigned G = (((v >> 3) & 7) * 4) + ((pal & 2) ? 2 : 0);
        unsigned B = (((v >> 6) & 3) * 8) + ((pal & 4) ? 4 : 0);
        CHECK_EQ(fbpx(0, x), R | (G << 5) | (B << 10));
    }
}

static void test_mosaic(void)
{
    int row, x;
    scene_bg1();
    w(0x2106, 0x31);          /* size 4, BG1 */
    ppu_frame_start(&P);
    render_lines(1, 8);
    for (row = 0; row < 8; row++)
        for (x = 0; x < 32; x++)
            CHECK_EQ(fbpx(row, x), scene_bg1_expect(x & ~3, row & ~3));
}

static void test_offset_per_tile(void)
{
    int x;
    scene_bg1();
    w(0x2105, 0x02);          /* mode 2 */
    w(0x2109, 0x74);          /* BG3 map 0x7400 (OPT table) */
    vram_set(0x7C00, 0);
    vram_set(0x7C01, 0x0001 | (2 << 10));       /* must be skipped */
    vram_set(0x7C02, 0);
    vram_set(0x7C03, 0);
    vram_set(0x7C09, 0x0001 | (2 << 10));       /* column 9 */
    vram_set(0x7400, 0x2000 | 64);              /* BG1 valid, hscroll 64 for column 1 */
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(0));
    for (x = 8; x < 16; x++) CHECK_EQ(fbpx(0, x), scene_bg1_expect(x - 8, 0));
    for (x = 16; x < 24; x++) CHECK_EQ(fbpx(0, x), cgcol(0));
}

static uint8_t spat[8][8];
static int spat_v(int row, int i) { return (row + i) & 7; }

static void scene_sprites(void)
{
    int rr, i;
    scene_bg1();
    w(0x2101, 0x00);          /* 8x8/16x16, base 0 */
    for (rr = 0; rr < 8; rr++)
        for (i = 0; i < 8; i++) spat[rr][i] = (uint8_t)spat_v(rr, i);
    tile_upload(2 * 16, 4, spat);       /* OBJ tile 2 */
    tile_solid(3 * 16, 4, 1);           /* OBJ tile 3 solid */
    tile_solid(0x1000 + 2 * 16, 4, 9);  /* second name table tile 2 */
    w(0x212C, 0x11);
    oam_clear();
}

static void test_sprites_basic(void)
{
    int row, x;
    scene_sprites();
    oam_spr(0, 4, 0, 2, 0x30, 0);       /* prio 3, pal 0 */
    oam_spr(1, 508, 16, 2, 0x30, 0);    /* X = -4 */
    oam_spr(2, 64, 16, 2, 0x31 | 0x40 | (5 << 1), 0);  /* name table 2, hflip, pal 5 */
    oam_spr(3, 80, 16, 2, 0x30 | 0x40 | 0x80, 0);      /* h+v flip */
    oam_upload();
    render_lines(1, 24);
    for (row = 0; row < 8; row++) {
        for (x = 0; x < 16; x++) {
            uint16_t want = scene_bg1_expect(x, row);
            if (x >= 4 && x < 12 && spat_v(row, x - 4)) want = cgcol(128 + spat_v(row, x - 4));
            CHECK_EQ(fbpx(row, x), want);
        }
    }
    for (x = 0; x < 4; x++) {
        int v = spat_v(0, x + 4);
        CHECK_EQ(fbpx(16, x), v ? cgcol(128 + v) : cgcol(0));
    }
    CHECK_EQ(fbpx(16, 4), cgcol(0));
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(17, 64 + x), cgcol(128 + 80 + 9));
    for (row = 0; row < 8; row++)
        for (x = 0; x < 8; x++) {
            int v = spat_v(7 - row, 7 - x);
            CHECK_EQ(fbpx(16 + row, 80 + x), v ? cgcol(128 + v) : cgcol(0));
        }
}

static void test_sprite_priority(void)
{
    int x;
    scene_sprites();
    vram_set(0x7C00, 3 | (2 << 10) | 0x2000);  /* BG1 solid, high pri */
    vram_set(0x7C01, 3 | (2 << 10));           /* BG1 solid, low pri */
    oam_spr(0, 0, 0, 3, 0x20, 0);              /* prio 2 over high BG */
    oam_spr(1, 8, 0, 3, 0x20 | (1 << 1), 0);   /* prio 2 over low BG */
    oam_spr(2, 16, 0, 3, 0x10, 0);             /* prio 1, no BG */
    oam_upload();
    vram_set(0x7C02, 3 | (2 << 10));           /* low BG under prio-1 sprite */
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 0), cgcol(32 + 1));       /* BG1 high beats OBJ prio 2 */
    CHECK_EQ(fbpx(0, 8), cgcol(144 + 1));      /* OBJ prio 2 beats BG1 low */
    CHECK_EQ(fbpx(0, 16), cgcol(32 + 1));      /* BG1 low beats OBJ prio 1 */
    oam_spr(0, 0, 0, 3, 0x30, 0);              /* prio 3 beats BG1 high */
    oam_upload();
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 0), cgcol(128 + 1));

    /* Lower OAM index wins regardless of priority bits */
    scene_sprites();
    oam_spr(0, 40, 0, 2, 0x00, 0);             /* prio 0, pal 0 */
    oam_spr(1, 40, 0, 3, 0x30 | (1 << 1), 0);  /* prio 3, pal 1 solid */
    oam_upload();
    render_lines(1, 1);
    for (x = 0; x < 8; x++) {
        int v = spat_v(0, x);
        CHECK_EQ(fbpx(0, 40 + x), v ? cgcol(128 + v) : cgcol(144 + 1));
    }
    /* Priority rotation: OAMADD = sprite 1 with bit 7 -> sprite 1 first */
    w(0x2102, 0x02); w(0x2103, 0x80);
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, 40 + x), cgcol(144 + 1));
}

static void test_sprite_rect_vflip(void)
{
    /* 16x32 small sprite with vflip: each 16x16 half flips separately. */
    uint8_t t[8][8];
    int cy, l;
    scene_sprites();
    w(0x2101, 0xC0);          /* size 6: 16x32 / 32x64 */
    for (cy = 0; cy < 4; cy++) {
        memset(t, 0, sizeof t);
        for (l = 0; l < 8; l++) memset(t[l], 1 + cy * 3 + (l == 7 ? 1 : 0) + (l == 0 ? 2 : 0), 8);
        tile_upload((unsigned)((4 + cy) * 16) * 16, 4, t);
        tile_upload((unsigned)((4 + cy) * 16 + 1) * 16, 4, t);
    }
    /* char row cy line l value: 1+3cy (+1 if l==7, +2 if l==0) */
    oam_spr(0, 100, 31, 0x40, 0x30 | 0x80, 0);
    oam_upload();
    render_lines(1, 64);
    /* fb row 31+k shows sprite row k */
    CHECK_EQ(fbpx(31 + 0,  100), cgcol(128 + 1 + 3 * 1 + 1));   /* yr=15: cy1 l7 */
    CHECK_EQ(fbpx(31 + 8,  100), cgcol(128 + 1 + 3 * 0 + 1));   /* yr=7:  cy0 l7 */
    CHECK_EQ(fbpx(31 + 15, 100), cgcol(128 + 1 + 3 * 0 + 2));   /* yr=0:  cy0 l0 */
    CHECK_EQ(fbpx(31 + 16, 100), cgcol(128 + 1 + 3 * 3 + 1));   /* yr=31: cy3 l7 */
    CHECK_EQ(fbpx(31 + 31, 105), cgcol(128 + 1 + 3 * 2 + 2));   /* yr=16: cy2 l0 */
    CHECK_EQ(fbpx(31 + 32, 100), cgcol(0));
}

static void test_sprite_limits(void)
{
    int n, x;
    /* range over: 33 sprites on one line, the 33rd is dropped */
    scene_sprites();
    for (n = 0; n < 33; n++) oam_spr(n, n == 32 ? 200 : 120, 50, 3, 0x30, 0);
    oam_upload();
    ppu_frame_start(&P);
    CHECK_EQ(r(0x213E) & 0xC0, 0x00);
    render_lines(1, 51);
    CHECK_EQ(r(0x213E) & 0xC0, 0x40);
    CHECK_EQ(fbpx(50, 120), cgcol(128 + 1));
    CHECK_EQ(fbpx(50, 200), cgcol(0));
    ppu_frame_start(&P);
    CHECK_EQ(r(0x213E) & 0xC0, 0x00);

    /* time over: 9 x 32x32 sprites = 36 tiles; sprite 0 (fetched last)
     * loses its last two tiles */
    scene_sprites();
    w(0x2101, 0xA0);          /* 32x32 / 64x64 */
    for (n = 0; n < 4; n++) {
        tile_solid((unsigned)(0x80 + n * 16) * 16, 4, 1);
        tile_solid((unsigned)(0x81 + n * 16) * 16, 4, 1);
        tile_solid((unsigned)(0x82 + n * 16) * 16, 4, 1);
        tile_solid((unsigned)(0x83 + n * 16) * 16, 4, 1);
    }
    oam_spr(0, 0, 100, 0x80, 0x30, 0);
    for (n = 1; n < 9; n++) oam_spr(n, 150, 100, 0x80, 0x30 | (1 << 1), 0);
    oam_upload();
    ppu_frame_start(&P);
    render_lines(1, 101);
    CHECK_EQ(r(0x213E) & 0xC0, 0x80);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(100, x), cgcol(128 + 1));
    for (x = 16; x < 32; x++) CHECK_EQ(fbpx(100, x), cgcol(0));
    CHECK_EQ(fbpx(100, 150), cgcol(144 + 1));
}

static void test_color_math(void)
{
    int x;
    uint16_t fixed = (uint16_t)(3 | (4 << 5) | (5 << 10));
    scene_bg1();
    w(0x2132, 0x20 | 3); w(0x2132, 0x40 | 4); w(0x2132, 0x80 | 5);

    w(0x2131, 0x01);          /* add, BG1 */
    render_lines(1, 1);
    for (x = 0; x < 40; x++) {
        uint16_t m = scene_bg1_expect(x, 0);
        CHECK_EQ(fbpx(0, x), m == cgcol(0) ? m : ref_math(m, fixed, 0, 0));
    }
    w(0x2131, 0x81);          /* sub */
    render_lines(1, 1);
    for (x = 0; x < 40; x++) {
        uint16_t m = scene_bg1_expect(x, 0);
        CHECK_EQ(fbpx(0, x), m == cgcol(0) ? m : ref_math(m, fixed, 1, 0));
    }
    w(0x2131, 0xC1);          /* sub, half */
    render_lines(1, 1);
    for (x = 0; x < 40; x++) {
        uint16_t m = scene_bg1_expect(x, 0);
        CHECK_EQ(fbpx(0, x), m == cgcol(0) ? m : ref_math(m, fixed, 1, 1));
    }
    w(0x2131, 0x60);          /* add half on backdrop only */
    render_lines(1, 1);
    for (x = 0; x < 40; x++) {
        uint16_t m = scene_bg1_expect(x, 0);
        CHECK_EQ(fbpx(0, x), m != cgcol(0) ? m : ref_math(m, fixed, 0, 1));
    }

    /* Sub screen source: BG2 solid only in column 0. Half applies where
     * the sub screen is opaque; where it is transparent the fixed color
     * is used and the result is NOT halved. */
    w(0x2108, 0x78);
    w(0x210B, 0x22);          /* BG2 chr 0x2000 too */
    w16(0x2110, 0x3FF);
    vram_set(0x7800, 3 | (4 << 10));
    w(0x212D, 0x02);          /* TS = BG2 */
    w(0x2130, 0x02);          /* CGWSEL: sub screen */
    w(0x2131, 0x41);          /* add half, BG1 */
    render_lines(1, 1);
    for (x = 0; x < 16; x++) {
        uint16_t m = scene_bg1_expect(x, 0);
        uint16_t want;
        if (m == cgcol(0)) want = m;
        else if (x < 8) want = ref_math(m, cgcol(64 + 1), 0, 1);
        else want = ref_math(m, fixed, 0, 0);
        CHECK_EQ(fbpx(0, x), want);
    }

    /* OBJ: only palettes 4-7 take part in math */
    scene_sprites();
    w(0x2132, 0x20 | 3); w(0x2132, 0x40 | 4); w(0x2132, 0x80 | 5);
    oam_spr(0, 40, 0, 3, 0x30 | (1 << 1), 0);   /* pal 1 */
    oam_spr(1, 48, 0, 3, 0x30 | (5 << 1), 0);   /* pal 5 */
    oam_upload();
    w(0x2131, 0x10);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 40), cgcol(144 + 1));
    CHECK_EQ(fbpx(0, 48), ref_math(cgcol(208 + 1), fixed, 0, 0));
}

static void test_windows(void)
{
    int x;
    uint16_t fixed = (uint16_t)(3 | (4 << 5) | (5 << 10));
    scene_bg1();
    vram_set(0x7C00, 3 | (2 << 10));
    vram_set(0x7C01, 3 | (2 << 10));
    w(0x2126, 2); w(0x2127, 5);    /* W1 = 2..5 */
    w(0x2128, 4); w(0x2129, 10);   /* W2 = 4..10 */
#define SOLID cgcol(32 + 1)
#define BACK  cgcol(0)
    w(0x2123, 0x02);               /* BG1: W1 inside */
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), SOLID);   /* TMW off */
    w(0x212E, 0x01);
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), (x >= 2 && x <= 5) ? BACK : SOLID);
    w(0x2123, 0x03);               /* W1 outside */
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), (x >= 2 && x <= 5) ? SOLID : BACK);
    w(0x2123, 0x0A);               /* W1 & W2 */
    w(0x212A, 0x01);               /* AND */
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), (x >= 4 && x <= 5) ? BACK : SOLID);
    w(0x212A, 0x02);               /* XOR */
    render_lines(1, 1);
    for (x = 0; x < 16; x++) {
        int in = ((x >= 2 && x <= 5) != (x >= 4 && x <= 10));
        CHECK_EQ(fbpx(0, x), in ? BACK : SOLID);
    }
    w(0x212A, 0x00);               /* OR */
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), (x >= 2 && x <= 10) ? BACK : SOLID);

    /* Color window: clip to black inside W1, then outside. */
    w(0x2123, 0x00); w(0x212E, 0x00);
    w(0x2125, 0x20);               /* color window uses W1 */
    w(0x2130, 0x80);
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), (x >= 2 && x <= 5) ? 0 : SOLID);
    w(0x2130, 0x40);
    render_lines(1, 1);
    for (x = 0; x < 16; x++) CHECK_EQ(fbpx(0, x), (x >= 2 && x <= 5) ? SOLID : 0);

    /* Math only inside the color window; clip-to-black + add = fixed. */
    w(0x2132, 0x20 | 3); w(0x2132, 0x40 | 4); w(0x2132, 0x80 | 5);
    w(0x2131, 0x01);
    w(0x2130, 0x10);
    render_lines(1, 1);
    for (x = 0; x < 16; x++)
        CHECK_EQ(fbpx(0, x), (x >= 2 && x <= 5) ? ref_math(SOLID, fixed, 0, 0) : SOLID);
    w(0x2130, 0xC0);               /* always black, math always */
    w(0x2131, 0x41);               /* half is suppressed when clipped */
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 0), fixed);
#undef SOLID
#undef BACK
}

static uint16_t m7img[0x4000];

static void m7_upload(void)
{
    unsigned i;
    w(0x2115, 0x80);
    w(0x2116, 0); w(0x2117, 0);
    for (i = 0; i < 0x4000; i++) { w(0x2118, m7img[i] & 0xFF); w(0x2119, m7img[i] >> 8); }
}

static int m7_t1(int row, int col) { return 1 + row * 8 + col; }
static int m7_t2(int row, int col) { return 100 + ((row * 8 + col) & 15); }

static void test_mode7(void)
{
    int x, i;
    reset_ppu();
    cg_load_all();
    memset(m7img, 0, sizeof m7img);
    for (i = 0; i < 64; i++) {
        m7img[64 + i] |= (uint16_t)(m7_t1(i >> 3, i & 7) << 8);
        m7img[128 + i] |= (uint16_t)(m7_t2(i >> 3, i & 7) << 8);
        m7img[i] |= (uint16_t)((200 + (i & 7)) << 8);
    }
    m7img[0] |= 1;           /* map (0,0) = tile 1 */
    m7img[1] |= 2;           /* map (1,0) = tile 2 */
    m7img[127] |= 1;         /* map (127,0) = tile 1 */
    m7_upload();
    w(0x2105, 0x07);
    w(0x212C, 0x01);
    w16(0x211B, 0x0100); w16(0x211C, 0); w16(0x211D, 0); w16(0x211E, 0x0100);
    w16(0x211F, 0); w16(0x2120, 0);
    w16(0x210D, 0); w16(0x210E, 0);

    /* identity: fb row 0 is line 1 -> map row 0, char row 1 */
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(m7_t1(1, x)));
    for (x = 8; x < 16; x++) CHECK_EQ(fbpx(0, x), cgcol(m7_t2(1, x - 8)));
    for (x = 16; x < 24; x++) CHECK_EQ(fbpx(0, x), cgcol(200 + (x & 7)));

    /* horizontal flip */
    w(0x211A, 0x01);
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, 255 - x), cgcol(m7_t1(1, x)));
    w(0x211A, 0x00);

    /* 2x horizontal scale */
    w16(0x211B, 0x0200);
    render_lines(1, 1);
    for (x = 0; x < 4; x++) CHECK_EQ(fbpx(0, x), cgcol(m7_t1(1, x * 2)));
    for (x = 4; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(m7_t2(1, x * 2 - 8)));
    w16(0x211B, 0x0100);

    /* scroll -8: out-of-range handling by M7SEL repetition mode */
    w16(0x210D, 0x1FF8);
    render_lines(1, 1);       /* wrap: map col 127 = tile 1 */
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(m7_t1(1, x)));
    CHECK_EQ(fbpx(0, 8), cgcol(m7_t1(1, 0)));
    w(0x211A, 0x80);          /* transparent */
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(0));
    CHECK_EQ(fbpx(0, 8), cgcol(m7_t1(1, 0)));
    w(0x211A, 0xC0);          /* tile 0 fill */
    render_lines(1, 1);
    for (x = 0; x < 8; x++) CHECK_EQ(fbpx(0, x), cgcol(200 + x));
    w(0x211A, 0x00);
    w16(0x210D, 0);

    /* EXTBG: BG2 uses bit 7 as priority, colors from low 7 bits */
    w(0x2133, 0x40);
    w(0x212C, 0x02);
    render_lines(1, 1);
    for (x = 8; x < 16; x++) CHECK_EQ(fbpx(0, x), cgcol(m7_t2(1, x - 8) & 0x7F));
    w(0x2133, 0x00);
}

static void test_brightness_blank(void)
{
    scene_bg1();
    cg_set(0, 0x7FFF);
    w(0x2100, 0x07);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 100), 14 | (14 << 5) | (14 << 10));   /* round(31*7/15) */
    w(0x2100, 0x0F);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 100), 0x7FFF);
    w(0x2100, 0x00);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 100), 0);
    w(0x2100, 0x8F);
    render_lines(1, 1);
    CHECK_EQ(fbpx(0, 100), 0);
    CHECK_EQ(fbpx(0, 0), 0);
}

static void test_pseudo_hires(void)
{
    scene_bg1();
    vram_set(0x7C00, 3 | (2 << 10));
    w(0x2133, 0x08);          /* pseudo hi-res, sub screen empty -> backdrop */
    render_lines(1, 1);
    {
        unsigned a = cgcol(32 + 1), b = cgcol(0), want = 0;
        int ch;
        for (ch = 0; ch < 3; ch++)
            want |= ((((a >> (5 * ch)) & 31) + ((b >> (5 * ch)) & 31)) / 2) << (5 * ch);
        CHECK_EQ(fbpx(0, 0), want);
    }
}

int main(void)
{
    test_multiply();
    test_scroll_latch();
    test_vram_port();
    test_cgram_port();
    test_oam_port();
    test_status_regs();
    test_bg_mode1_basic();
    test_bg_scroll();
    test_bg_16x16_and_64wide();
    test_mode0_palettes_and_bg3_priority();
    test_direct_color();
    test_mosaic();
    test_offset_per_tile();
    test_sprites_basic();
    test_sprite_priority();
    test_sprite_rect_vflip();
    test_sprite_limits();
    test_color_math();
    test_windows();
    test_mode7();
    test_brightness_blank();
    test_pseudo_hires();

    printf("test_ppu: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
