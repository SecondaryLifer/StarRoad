/* SMRPG runtime -- software SNES PPU (S-PPU1 + S-PPU2). See ppu.h.
 *
 * Behaviour follows fullsnes / anomie's regs.txt, cross-checked against the
 * bsnes accuracy PPU (sfc/ppu sources) for latch, prefetch and sprite details.
 *
 * Rendering is line based: ppu_render_line() decodes every BG that the main
 * or sub screen needs into a (color, priority) line buffer, evaluates sprites
 * into a 256-entry OBJ line buffer, computes the window masks once, and then
 * runs a single compose pass (layer priority via a per-mode depth table,
 * color window, color math, brightness).
 *
 * Portability: C99, no VLAs, no intrinsics. Mode-7 math relies on two's
 * complement '&' and arithmetic '>>' for negative ints (implementation
 * defined in C99; both gcc and devkitARM gcc do this).
 *
 * Performance hooks for later: all VRAM writes funnel through vram_write()
 * (the place to mark a dirty bitmap for a tile-row decode cache), and all
 * BG tile-row decoding goes through decode_row().
 */
#include "ppu.h"

#include <string.h>

#define PPU1_VERSION 1
#define PPU2_VERSION 3   /* 5C78 revision 3 (most common; bsnes default) */

enum {
    L_BG1 = 0, L_BG2, L_BG3, L_BG4, L_OBJ, L_BACK,
    L_OBJ_NOMATH = 6     /* OBJ palette 0-3: never takes part in math */
};

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static inline int sx16(unsigned v) { return (int)((v & 0xFFFFu) ^ 0x8000u) - 0x8000; }
static inline int sx13(unsigned v) { return (int)((v & 0x1FFFu) ^ 0x1000u) - 0x1000; }
static inline int sx8(unsigned v)  { return (int)((v & 0xFFu) ^ 0x80u) - 0x80; }

/* Mode 7: 13-bit sign extend to a 10-bit signed range (bsnes clip()). */
static inline int m7clip(int n) { return (n & 0x2000) ? (n | ~1023) : (n & 1023); }

static inline uint16_t direct_color(unsigned idx, unsigned pal)
{
    /* idx = BBGGGRRR, pal = bgr  ->  0BBb00GG Gg0RRRr0 */
    return (uint16_t)(((idx << 7) & 0x6000) | ((pal << 10) & 0x1000) |
                      ((idx << 4) & 0x0380) | ((pal << 5) & 0x0040) |
                      ((idx << 2) & 0x001C) | ((pal << 1) & 0x0002));
}

/* Colour math on BGR555, branch-free: the three 5-bit channels are spread
 * into 10-bit fields (bits 0-4, 10-14, 20-24) so per-channel carries and
 * borrows land in the gap bits and can be turned into saturation masks. */
#define SPREAD(c) (((c) & 0x1Fu) | (((c) & 0x3E0u) << 5) | (((c) & 0x7C00u) << 10))
#define UNSPREAD(v) (uint16_t)(((v) & 0x1Fu) | (((v) >> 5) & 0x3E0u) | (((v) >> 10) & 0x7C00u))
#define FIELDS 0x01F07C1Fu       /* the three 5-bit fields */
#define GUARD  0x02008020u       /* bit 5 of each field */

static inline uint16_t color_blend(unsigned a, unsigned b, int sub, int half)
{
    uint32_t A = SPREAD(a), B = SPREAD(b), r;
    if (!sub) {
        r = A + B;                          /* each field 0..62 */
        if (half) {
            r = (r >> 1) & FIELDS;
        } else {
            uint32_t ov = r & GUARD;        /* field > 31 */
            r = (r | (ov - (ov >> 5))) & FIELDS;
        }
    } else {
        uint32_t keep;
        r = (A | GUARD) - B;                /* field = 32 + a - b */
        keep = r & GUARD;                   /* set where a >= b */
        r &= keep - (keep >> 5);            /* clamp negatives to 0 */
        r &= FIELDS;
        if (half) r = (r >> 1) & FIELDS;
    }
    return UNSPREAD(r);
}

static inline uint16_t color_avg(unsigned a, unsigned b)
{
    return (uint16_t)((a & b) + (((a ^ b) & 0x7BDEu) >> 1));
}

/* ------------------------------------------------------------------ */
/* Static tables                                                       */
/* ------------------------------------------------------------------ */

/* BG bit depth per mode (0 = layer absent). Mode 7 handled separately. */
static const uint8_t mode_bpp[8][4] = {
    {2, 2, 2, 2}, {4, 4, 2, 0}, {4, 4, 0, 0}, {8, 4, 0, 0},
    {8, 2, 0, 0}, {4, 2, 0, 0}, {4, 0, 0, 0}, {8, 0, 0, 0},
};

/* Layer priority, front to back (fullsnes). Entry = (layer << 4) | pri,
 * pri 1/2 = BG low/high, 1..4 = OBJ priority 0..3. 0xFF terminates. */
#define PE(l, p) (uint8_t)(((l) << 4) | (p))
static const uint8_t prio_lists[7][13] = {
    /* 0: mode 0 */
    {PE(4,4), PE(0,2), PE(1,2), PE(4,3), PE(0,1), PE(1,1), PE(4,2),
     PE(2,2), PE(3,2), PE(4,1), PE(2,1), PE(3,1), 0xFF},
    /* 1: mode 1, BG3 priority bit clear */
    {PE(4,4), PE(0,2), PE(1,2), PE(4,3), PE(0,1), PE(1,1), PE(4,2),
     PE(2,2), PE(4,1), PE(2,1), 0xFF},
    /* 2: mode 1, BG3 priority bit set */
    {PE(2,2), PE(4,4), PE(0,2), PE(1,2), PE(4,3), PE(0,1), PE(1,1),
     PE(4,2), PE(4,1), PE(2,1), 0xFF},
    /* 3: modes 2-5 */
    {PE(4,4), PE(0,2), PE(4,3), PE(1,2), PE(4,2), PE(0,1), PE(4,1),
     PE(1,1), 0xFF},
    /* 4: mode 6 */
    {PE(4,4), PE(0,2), PE(4,3), PE(4,2), PE(0,1), PE(4,1), 0xFF},
    /* 5: mode 7 */
    {PE(4,4), PE(4,3), PE(4,2), PE(0,1), PE(4,1), 0xFF},
    /* 6: mode 7 + EXTBG */
    {PE(4,4), PE(4,3), PE(1,2), PE(4,2), PE(0,1), PE(4,1), PE(1,1), 0xFF},
};
#undef PE

/* OBJ sizes [OBSEL size][large] */
static const uint8_t obj_w[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32}, {16, 64}, {32, 64}, {16, 32}, {16, 32}
};
static const uint8_t obj_h[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32}, {16, 64}, {32, 64}, {32, 64}, {32, 32}
};

static const uint16_t vram_inc_tab[4] = {1, 32, 128, 128};

/* ------------------------------------------------------------------ */
/* VRAM / OAM helpers                                                  */
/* ------------------------------------------------------------------ */

static uint16_t vram_addr(const ppu_t *p)
{
    unsigned a = p->vmadd;
    switch ((p->vmain >> 2) & 3) {
    case 1: a = (a & 0xFF00) | ((a & 0x001F) << 3) | ((a >> 5) & 7); break;
    case 2: a = (a & 0xFE00) | ((a & 0x003F) << 3) | ((a >> 6) & 7); break;
    case 3: a = (a & 0xFC00) | ((a & 0x007F) << 3) | ((a >> 7) & 7); break;
    default: break;
    }
    return (uint16_t)(a & 0x7FFF);
}

/* Single funnel for VRAM writes: marks the decoded-tile caches dirty. */
static inline void vram_write(ppu_t *p, unsigned addr, int hi, uint8_t val)
{
    uint16_t w = p->vram[addr];
    uint16_t n = hi ? (uint16_t)((w & 0x00FF) | (val << 8))
                    : (uint16_t)((w & 0xFF00) | val);
    if (n != w) {
        p->vram[addr] = n;
        p->dirty2[addr >> 3] = 1;
        p->dirty4[addr >> 4] = 1;
        p->dirty8[addr >> 5] = 1;
    }
}

static void oam_set_first(ppu_t *p)
{
    p->oam_first = p->oam_prio ? (uint8_t)((p->oam_addr >> 2) & 0x7F) : 0;
}

static void oam_reload(ppu_t *p)
{
    p->oam_addr = p->oam_base;
    oam_set_first(p);
}

/* ------------------------------------------------------------------ */
/* Init / reset                                                        */
/* ------------------------------------------------------------------ */

static void build_tables(ppu_t *p)
{
    int l, c, i, n;
    for (l = 0; l < 16; l++)
        for (c = 0; c < 32; c++)
            p->bright_lut[l][c] = (uint8_t)((c * l * 2 + 15) / 30); /* round(c*l/15) */

    memset(p->ztab, 0, sizeof p->ztab);
    for (c = 0; c < 7; c++) {
        for (n = 0; prio_lists[c][n] != 0xFF; n++) {}
        for (i = 0; i < n; i++) {
            uint8_t e = prio_lists[c][i];
            p->ztab[c][e >> 4][e & 15] = (uint8_t)(n - i);
        }
    }
}

void ppu_reset(ppu_t *p)
{
    int i;
    p->inidisp = 0x80;   /* forced blank */
    p->obsel = 0;
    p->bgmode = 0;
    p->mosaic = 0;
    for (i = 0; i < 4; i++) { p->bgsc[i] = 0; p->hofs[i] = 0; p->vofs[i] = 0; }
    p->bgnba[0] = p->bgnba[1] = 0;
    p->bgofs_latch = 0;
    p->m7_latch = 0;
    p->vmain = 0;
    p->vmadd = 0;
    p->vram_latch = 0;
    p->m7sel = 0;
    p->m7a = p->m7b = p->m7c = p->m7d = 0;
    p->m7x = p->m7y = p->m7hofs = p->m7vofs = 0;
    p->cgadd = 0;
    p->cg_ff = 0;
    p->cg_latch = 0;
    p->w12sel = p->w34sel = p->wobjsel = 0;
    for (i = 0; i < 4; i++) p->wh[i] = 0;
    p->wbglog = p->wobjlog = 0;
    p->tm = p->ts = p->tmw = p->tsw = 0;
    p->cgwsel = 0;
    p->cgadsub = 0;
    p->fixed_color = 0;
    p->setini = 0;
    p->overscan = 0;
    p->oam_base = 0;
    p->oam_addr = 0;
    p->oam_prio = 0;
    p->oam_first = 0;
    p->oam_latch = 0;
    p->ppu1_mdr = p->ppu2_mdr = 0;
    p->hcounter = p->vcounter = 0;
    p->hc_ff = p->vc_ff = 0;
    p->counter_latch = 0;
    p->field = 0;
    p->time_over = p->range_over = 0;
    p->mos_vcounter = 0;
}

/* Planar -> chunky: s_plane_lo[b] holds pixels 0-3 (one byte each, left
 * pixel in the lowest byte) of bitplane byte b, s_plane_hi[b] pixels 4-7. */
static uint32_t s_plane_lo[256], s_plane_hi[256];

static void build_plane_lut(void)
{
    static int built;
    int b, i;
    if (built) return;
    for (b = 0; b < 256; b++) {
        uint32_t lo = 0, hi = 0;
        for (i = 0; i < 4; i++) {
            if (b & (0x80 >> i)) lo |= 1u << (8 * i);
            if (b & (0x08 >> i)) hi |= 1u << (8 * i);
        }
        s_plane_lo[b] = lo;
        s_plane_hi[b] = hi;
    }
    built = 1;
}

void ppu_init(ppu_t *p)
{
    memset(p, 0, sizeof *p);
    build_plane_lut();
    build_tables(p);
    memset(p->dirty2, 1, sizeof p->dirty2);
    memset(p->dirty4, 1, sizeof p->dirty4);
    memset(p->dirty8, 1, sizeof p->dirty8);
    p->win_dirty = 1;
    p->obj_dirty = 1;
    ppu_reset(p);
}

/* ------------------------------------------------------------------ */
/* Register writes                                                     */
/* ------------------------------------------------------------------ */

static void write_hofs(ppu_t *p, int bg, uint8_t val)
{
    /* Stored unmasked (16-bit) so bits 8-10 of the previous value survive
     * for the next write; the renderer only uses the low 10 bits. */
    p->hofs[bg] = (uint16_t)((val << 8) | (p->bgofs_latch & ~7u) |
                             ((p->hofs[bg] >> 8) & 7u));
    p->bgofs_latch = val;
}

static void write_vofs(ppu_t *p, int bg, uint8_t val)
{
    p->vofs[bg] = (uint16_t)((val << 8) | p->bgofs_latch);
    p->bgofs_latch = val;
}

static inline uint16_t m7_word(ppu_t *p, uint8_t val)
{
    uint16_t w = (uint16_t)((val << 8) | p->m7_latch);
    p->m7_latch = val;
    return w;
}

void ppu_write(ppu_t *p, uint8_t reg, uint8_t val)
{
    switch (reg & 0x3F) {
    case 0x00: p->inidisp = val; break;
    case 0x01: p->obsel = val; p->obj_dirty = 1; break;
    case 0x02:
        p->oam_base = (uint16_t)((p->oam_base & 0x200) | (val << 1));
        oam_reload(p);
        break;
    case 0x03:
        p->oam_base = (uint16_t)(((val & 1) << 9) | (p->oam_base & 0x1FE));
        p->oam_prio = (uint8_t)(val >> 7);
        oam_reload(p);
        break;
    case 0x04: {
        unsigned a = p->oam_addr;
        p->oam_addr = (uint16_t)((a + 1) & 0x3FF);
        if (!(a & 1)) p->oam_latch = val;
        if (a & 0x200) {
            p->oam[0x200 | (a & 0x1F)] = val;
            p->obj_dirty = 1;
        } else if (a & 1) {
            p->oam[a & ~1u] = p->oam_latch;
            p->oam[a] = val;
            p->obj_dirty = 1;
        }
        oam_set_first(p);   /* bsnes: first sprite tracks the live address */
        break;
    }
    case 0x05: p->bgmode = val; break;
    case 0x06: p->mosaic = val; break;
    case 0x07: case 0x08: case 0x09: case 0x0A:
        p->bgsc[reg - 0x07] = val;
        break;
    case 0x0B: p->bgnba[0] = val; break;
    case 0x0C: p->bgnba[1] = val; break;
    case 0x0D:
        p->m7hofs = m7_word(p, val);
        write_hofs(p, 0, val);
        break;
    case 0x0E:
        p->m7vofs = m7_word(p, val);
        write_vofs(p, 0, val);
        break;
    case 0x0F: write_hofs(p, 1, val); break;
    case 0x10: write_vofs(p, 1, val); break;
    case 0x11: write_hofs(p, 2, val); break;
    case 0x12: write_vofs(p, 2, val); break;
    case 0x13: write_hofs(p, 3, val); break;
    case 0x14: write_vofs(p, 3, val); break;
    case 0x15: p->vmain = val; break;
    case 0x16:
        p->vmadd = (uint16_t)((p->vmadd & 0xFF00) | val);
        p->vram_latch = p->vram[vram_addr(p)];
        break;
    case 0x17:
        p->vmadd = (uint16_t)((p->vmadd & 0x00FF) | (val << 8));
        p->vram_latch = p->vram[vram_addr(p)];
        break;
    case 0x18:
        vram_write(p, vram_addr(p), 0, val);
        if (!(p->vmain & 0x80)) p->vmadd = (uint16_t)(p->vmadd + vram_inc_tab[p->vmain & 3]);
        break;
    case 0x19:
        vram_write(p, vram_addr(p), 1, val);
        if (p->vmain & 0x80) p->vmadd = (uint16_t)(p->vmadd + vram_inc_tab[p->vmain & 3]);
        break;
    case 0x1A: p->m7sel = val; break;
    case 0x1B: p->m7a = m7_word(p, val); break;
    case 0x1C: p->m7b = m7_word(p, val); break;
    case 0x1D: p->m7c = m7_word(p, val); break;
    case 0x1E: p->m7d = m7_word(p, val); break;
    case 0x1F: p->m7x = m7_word(p, val); break;
    case 0x20: p->m7y = m7_word(p, val); break;
    case 0x21:
        p->cgadd = val;
        p->cg_ff = 0;
        break;
    case 0x22:
        if (!p->cg_ff) {
            p->cg_latch = val;
        } else {
            p->cgram[p->cgadd] = (uint16_t)(((val & 0x7F) << 8) | p->cg_latch);
            p->cgadd++;
        }
        p->cg_ff ^= 1;
        break;
    case 0x23: p->w12sel = val; p->win_dirty = 1; break;
    case 0x24: p->w34sel = val; p->win_dirty = 1; break;
    case 0x25: p->wobjsel = val; p->win_dirty = 1; break;
    case 0x26: case 0x27: case 0x28: case 0x29:
        if (p->wh[reg - 0x26] != val) { p->wh[reg - 0x26] = val; p->win_dirty = 1; }
        break;
    case 0x2A: p->wbglog = val; p->win_dirty = 1; break;
    case 0x2B: p->wobjlog = val; p->win_dirty = 1; break;
    case 0x2C: p->tm = val & 0x1F; break;
    case 0x2D: p->ts = val & 0x1F; break;
    case 0x2E: p->tmw = val & 0x1F; break;
    case 0x2F: p->tsw = val & 0x1F; break;
    case 0x30: p->cgwsel = val; break;
    case 0x31: p->cgadsub = val; break;
    case 0x32: {
        unsigned c = val & 0x1F, f = p->fixed_color;
        if (val & 0x20) f = (f & ~0x001Fu) | c;
        if (val & 0x40) f = (f & ~0x03E0u) | (c << 5);
        if (val & 0x80) f = (f & ~0x7C00u) | (c << 10);
        p->fixed_color = (uint16_t)f;
        break;
    }
    case 0x33:
        p->setini = val;
        p->overscan = (val >> 2) & 1;
        break;
    default:
        break;   /* $2134-$213F are read-only */
    }
}

/* ------------------------------------------------------------------ */
/* Register reads                                                      */
/* ------------------------------------------------------------------ */

uint8_t ppu_read(ppu_t *p, uint8_t reg, uint8_t open_bus)
{
    switch (reg & 0x3F) {
    case 0x34: case 0x35: case 0x36: {
        int32_t r = (int32_t)sx16(p->m7a) * sx8(p->m7b >> 8);
        uint32_t u = (uint32_t)r;
        p->ppu1_mdr = (uint8_t)(u >> (8 * (reg - 0x34)));
        return p->ppu1_mdr;
    }
    case 0x37:
        /* The machine performs the latch via ppu_latch_counters(). */
        return open_bus;
    case 0x38: {
        unsigned a = p->oam_addr;
        p->oam_addr = (uint16_t)((a + 1) & 0x3FF);
        p->ppu1_mdr = (a & 0x200) ? p->oam[0x200 | (a & 0x1F)] : p->oam[a];
        oam_set_first(p);
        return p->ppu1_mdr;
    }
    case 0x39:
        p->ppu1_mdr = (uint8_t)(p->vram_latch & 0xFF);
        if (!(p->vmain & 0x80)) {
            p->vram_latch = p->vram[vram_addr(p)];
            p->vmadd = (uint16_t)(p->vmadd + vram_inc_tab[p->vmain & 3]);
        }
        return p->ppu1_mdr;
    case 0x3A:
        p->ppu1_mdr = (uint8_t)(p->vram_latch >> 8);
        if (p->vmain & 0x80) {
            p->vram_latch = p->vram[vram_addr(p)];
            p->vmadd = (uint16_t)(p->vmadd + vram_inc_tab[p->vmain & 3]);
        }
        return p->ppu1_mdr;
    case 0x3B:
        if (!p->cg_ff) {
            p->ppu2_mdr = (uint8_t)(p->cgram[p->cgadd] & 0xFF);
        } else {
            p->ppu2_mdr = (uint8_t)((p->ppu2_mdr & 0x80) |
                                    ((p->cgram[p->cgadd] >> 8) & 0x7F));
            p->cgadd++;
        }
        p->cg_ff ^= 1;
        return p->ppu2_mdr;
    case 0x3C:
        if (!p->hc_ff) p->ppu2_mdr = (uint8_t)(p->hcounter & 0xFF);
        else p->ppu2_mdr = (uint8_t)((p->ppu2_mdr & 0xFE) | ((p->hcounter >> 8) & 1));
        p->hc_ff ^= 1;
        return p->ppu2_mdr;
    case 0x3D:
        if (!p->vc_ff) p->ppu2_mdr = (uint8_t)(p->vcounter & 0xFF);
        else p->ppu2_mdr = (uint8_t)((p->ppu2_mdr & 0xFE) | ((p->vcounter >> 8) & 1));
        p->vc_ff ^= 1;
        return p->ppu2_mdr;
    case 0x3E:
        p->ppu1_mdr = (uint8_t)((p->ppu1_mdr & 0x10) | PPU1_VERSION |
                                (p->range_over << 6) | (p->time_over << 7));
        return p->ppu1_mdr;
    case 0x3F:
        p->hc_ff = p->vc_ff = 0;
        p->ppu2_mdr = (uint8_t)((p->ppu2_mdr & 0x20) | PPU2_VERSION |
                                (p->counter_latch << 6) | (p->field << 7));
        /* bit 4 = 0: NTSC */
        p->counter_latch = 0;
        return p->ppu2_mdr;
    default:
        return open_bus;   /* write-only registers */
    }
}

void ppu_latch_counters(ppu_t *p, uint16_t h, uint16_t v)
{
    p->hcounter = h;
    p->vcounter = v;
    p->counter_latch = 1;
}

void ppu_frame_start(ppu_t *p)
{
    p->field ^= 1;
    p->time_over = 0;
    p->range_over = 0;
}

void ppu_vblank_start(ppu_t *p)
{
    if (!(p->inidisp & 0x80)) oam_reload(p);
}

int ppu_visible_lines(const ppu_t *p)
{
    return p->overscan ? 239 : 224;
}

/* ------------------------------------------------------------------ */
/* Mosaic                                                              */
/* ------------------------------------------------------------------ */

static void mosaic_step(ppu_t *p, int y)
{
    unsigned size = (p->mosaic >> 4) + 1u;
    int en = (p->mosaic & 0x0F) != 0;
    if (y == 1) p->mos_vcounter = (uint8_t)(en ? size + 1 : 0);
    if (p->mos_vcounter && !--p->mos_vcounter) p->mos_vcounter = (uint8_t)(en ? size : 0);
}

static inline int mosaic_voffset(const ppu_t *p)
{
    int v = (int)((p->mosaic >> 4) + 1u) - (int)p->mos_vcounter;
    return v < 0 ? 0 : v;
}

static void mosaic_h(uint16_t *col, uint8_t *pri, int width, int step)
{
    int x, k;
    for (x = 0; x < width; x += step) {
        for (k = 1; k < step && x + k < width; k++) {
            col[x + k] = col[x];
            pri[x + k] = pri[x];
        }
    }
}

/* ------------------------------------------------------------------ */
/* BG modes 0-6                                                        */
/* ------------------------------------------------------------------ */

static inline uint16_t bg_map_entry(const ppu_t *p, int bg, unsigned px, unsigned py,
                                    int tw_shift, int th_shift)
{
    unsigned sc = p->bgsc[bg];
    unsigned tx = px >> tw_shift, ty = py >> th_shift;
    unsigned off = ((ty & 31) << 5) | (tx & 31);
    if ((tx & 32) && (sc & 1)) off += 0x400;
    if ((ty & 32) && (sc & 2)) off += (sc & 1) ? 0x800 : 0x400;
    return p->vram[(((sc & 0xFC) << 8) + off) & 0x7FFF];
}

/* Decode a whole 8x8 character (2/4/8 bpp, starting at VRAM word `base`)
 * into 64 chunky bytes. */
static void decode_tile(const ppu_t *p, uint8_t *dst, uint8_t *mask, unsigned base, int bpp)
{
    int r;
    for (r = 0; r < 8; r++) {
        unsigned w0 = p->vram[(base + r) & 0x7FFF];
        uint32_t lo = s_plane_lo[w0 & 0xFF] | (s_plane_lo[w0 >> 8] << 1);
        uint32_t hi = s_plane_hi[w0 & 0xFF] | (s_plane_hi[w0 >> 8] << 1);
        if (bpp >= 4) {
            unsigned w1 = p->vram[(base + r + 8) & 0x7FFF];
            lo |= (s_plane_lo[w1 & 0xFF] << 2) | (s_plane_lo[w1 >> 8] << 3);
            hi |= (s_plane_hi[w1 & 0xFF] << 2) | (s_plane_hi[w1 >> 8] << 3);
            if (bpp == 8) {
                unsigned w2 = p->vram[(base + r + 16) & 0x7FFF];
                unsigned w3 = p->vram[(base + r + 24) & 0x7FFF];
                lo |= (s_plane_lo[w2 & 0xFF] << 4) | (s_plane_lo[w2 >> 8] << 5) |
                      (s_plane_lo[w3 & 0xFF] << 6) | (s_plane_lo[w3 >> 8] << 7);
                hi |= (s_plane_hi[w2 & 0xFF] << 4) | (s_plane_hi[w2 >> 8] << 5) |
                      (s_plane_hi[w3 & 0xFF] << 6) | (s_plane_hi[w3 >> 8] << 7);
            }
        }
        dst[r * 8 + 0] = (uint8_t)lo;
        dst[r * 8 + 1] = (uint8_t)(lo >> 8);
        dst[r * 8 + 2] = (uint8_t)(lo >> 16);
        dst[r * 8 + 3] = (uint8_t)(lo >> 24);
        dst[r * 8 + 4] = (uint8_t)hi;
        dst[r * 8 + 5] = (uint8_t)(hi >> 8);
        dst[r * 8 + 6] = (uint8_t)(hi >> 16);
        dst[r * 8 + 7] = (uint8_t)(hi >> 24);
        {
            unsigned m = 0, i;
            for (i = 0; i < 8; i++) if (dst[r * 8 + i]) m |= 1u << i;
            mask[r] = (uint8_t)m;
        }
    }
}

/* Decoded 8x8 character whose data starts at VRAM word `addr` (already a
 * multiple of 4*bpp words, any high bits are masked off). */
static inline const uint8_t *tile_at_m(ppu_t *p, unsigned addr, int bpp, const uint8_t **mask)
{
    addr &= 0x7FFF;
    if (bpp == 4) {
        unsigned t = addr >> 4;
        if (p->dirty4[t]) { decode_tile(p, p->tc4 + t * 64, p->tm4 + t * 8, t << 4, 4); p->dirty4[t] = 0; }
        *mask = p->tm4 + t * 8;
        return p->tc4 + t * 64;
    }
    if (bpp == 2) {
        unsigned t = addr >> 3;
        if (p->dirty2[t]) { decode_tile(p, p->tc2 + t * 64, p->tm2 + t * 8, t << 3, 2); p->dirty2[t] = 0; }
        *mask = p->tm2 + t * 8;
        return p->tc2 + t * 64;
    } else {
        unsigned t = addr >> 5;
        if (p->dirty8[t]) { decode_tile(p, p->tc8 + t * 64, p->tm8 + t * 8, t << 5, 8); p->dirty8[t] = 0; }
        *mask = p->tm8 + t * 8;
        return p->tc8 + t * 64;
    }
}

static inline const uint8_t *tile_at(ppu_t *p, unsigned addr, int bpp)
{
    const uint8_t *m;
    return tile_at_m(p, addr, bpp, &m);
}

static inline int win_bit(const uint32_t *m, int x)
{
    return (int)((m[x >> 5] >> (x & 31)) & 1u);
}

/* Screen depth buffer for the direct compose path. */
typedef struct {
    uint8_t  *z;      /* depth, 0 = backdrop */
    uint16_t *c;      /* colour */
    uint8_t  *l;      /* layer id (main screen only, else NULL) */
    const uint8_t  *zt;    /* z table for this layer: [pri] -> depth */
    const uint32_t *mask;  /* window mask for this layer, or NULL */
} scr_t;

static inline void put_px(scr_t *s, int x, unsigned zz, uint16_t c, uint8_t lid)
{
    if (zz > s->z[x] && !(s->mask && win_bit(s->mask, x))) {
        s->z[x] = (uint8_t)zz;
        s->c[x] = c;
        if (s->l) s->l[x] = lid;
    }
}

/* Same tile walk as render_bg_fast, but drawn straight into the main and/or
 * sub screen depth buffers. Transparent tile rows are skipped whole. */
static void draw_bg_direct(ppu_t *p, int bg, int bpp, int y, int mode, scr_t *ms, scr_t *ss)
{
    const int tile16 = (p->bgmode >> (4 + bg)) & 1;
    const int tsh = tile16 ? 4 : 3;
    const unsigned tmask = (1u << tsh) - 1;
    const unsigned chr_base = ((p->bgnba[bg >> 1] >> ((bg & 1) * 4)) & 0x0F) << 12;
    const unsigned wpc = (unsigned)bpp * 4;
    const unsigned pal_base = (mode == 0) ? (unsigned)bg * 32 : 0;
    const int direct = (bpp == 8) && (p->cgwsel & 1);
    const unsigned sy = (unsigned)y + p->vofs[bg];
    const unsigned hs = p->hofs[bg];
    int x = 0;

    while (x < 256) {
        unsigned bx = (unsigned)x + hs;
        unsigned off = bx & 7;
        int n = 8 - (int)off, k;
        uint16_t e = bg_map_entry(p, bg, bx, sy, tsh, tsh);
        unsigned ty_in = sy & tmask;
        unsigned hflip = (e >> 14) & 1;
        unsigned sub, c, ppp = (e >> 10) & 7, opaque;
        unsigned prv = (e & 0x2000) ? 2 : 1;
        const uint8_t *row, *rmask;
        if (n > 256 - x) n = 256 - x;
        if (e & 0x8000) ty_in = tmask - ty_in;
        sub = ((bx & tmask) >> 3) ^ (hflip & (unsigned)tile16);
        c = ((e & 0x3FFu) + sub + ((ty_in >> 3) << 4)) & 0x3FF;
        row = tile_at_m(p, chr_base + c * wpc, bpp, &rmask) + (ty_in & 7) * 8;
        opaque = rmask[ty_in & 7];
        if (opaque) {
            unsigned zm = ms ? ms->zt[prv] : 0, zs = ss ? ss->zt[prv] : 0;
            const uint8_t *rp = hflip ? row + 7 - off : row + off;
            const int step = hflip ? -1 : 1;
            if (direct) {
                for (k = 0; k < n; k++, rp += step) {
                    unsigned idx = *rp;
                    uint16_t col;
                    if (!idx) continue;
                    col = direct_color(idx, ppp);
                    if (ms) put_px(ms, x + k, zm, col, (uint8_t)bg);
                    if (ss) put_px(ss, x + k, zs, col, (uint8_t)bg);
                }
            } else {
                unsigned pbase = (bpp == 2) ? pal_base + ppp * 4 : (bpp == 4) ? ppp * 16 : 0;
                const uint16_t *pal = p->cgram + pbase;
                if (ms && !ss && !ms->mask) {
                    /* Main screen only, no window: the common case. */
                    uint8_t *zb = ms->z + x, *lb = ms->l + x;
                    uint16_t *cb = ms->c + x;
                    for (k = 0; k < n; k++, rp += step) {
                        unsigned idx = *rp;
                        if (idx && zm > zb[k]) {
                            zb[k] = (uint8_t)zm;
                            cb[k] = pal[idx];
                            lb[k] = (uint8_t)bg;
                        }
                    }
                } else {
                    for (k = 0; k < n; k++, rp += step) {
                        unsigned idx = *rp;
                        uint16_t col;
                        if (!idx) continue;
                        col = pal[idx];
                        if (ms) put_px(ms, x + k, zm, col, (uint8_t)bg);
                        if (ss) put_px(ss, x + k, zs, col, (uint8_t)bg);
                    }
                }
            }
        }
        x += n;
    }
}

static void render_bg(ppu_t *p, int bg, int bpp, int y, int hires, int mode)
{
    uint16_t *col = p->line_bg_col[bg];
    uint8_t  *pri = p->line_bg_pri[bg];
    const int width = hires ? 512 : 256;
    const int tile16 = (p->bgmode >> (4 + bg)) & 1;
    const int tw_shift = (hires || tile16) ? 4 : 3;
    const int th_shift = tile16 ? 4 : 3;
    const unsigned tw_mask = (1u << tw_shift) - 1;
    const unsigned th_mask = (1u << th_shift) - 1;
    const unsigned chr_base = ((p->bgnba[bg >> 1] >> ((bg & 1) * 4)) & 0x0F) << 12;
    const unsigned wpc = (unsigned)bpp * 4;   /* words per character */
    const unsigned pal_base = (mode == 0) ? (unsigned)bg * 32 : 0;
    const int direct = (bpp == 8) && (p->cgwsel & 1);
    const int opt = (mode == 2 || mode == 4 || mode == 6);
    const int mos = (p->mosaic >> bg) & 1;
    const int interlace = hires && (p->setini & 1);
    unsigned hscroll = p->hofs[bg], vscroll = p->vofs[bg];
    unsigned vpix = (unsigned)y;
    int bg3_tws = 3, bg3_ths = 3;
    int x = 0;

    if (hires) {
        hscroll <<= 1;
        if (interlace) vpix = (vpix << 1) | (unsigned)(p->field && !mos);
    }
    if (mos) vpix -= (unsigned)mosaic_voffset(p) << interlace;
    if (opt) {
        bg3_ths = ((p->bgmode >> 6) & 1) ? 4 : 3;
        bg3_tws = hires ? 3 : bg3_ths;
    }

    while (x < width) {
        unsigned hs = hscroll, vs = vscroll;
        int run_limit = width - x;
        unsigned sx, sy, tx_in, ty_in, ch, ppp, pbase, cur_sub;
        uint16_t e;
        uint8_t prv;
        const uint8_t *row = NULL;
        int run, i;

        if (opt) {
            /* Offset-per-tile: screen tile column c >= 1 uses BG3 column c-1. */
            unsigned x256 = hires ? (unsigned)x >> 1 : (unsigned)x;
            unsigned ofx = x256 + (p->hofs[bg] & 7);
            unsigned c = ofx >> 3;
            int to_b = (int)(8 - (ofx & 7));
            if (hires) to_b = to_b * 2 - (x & 1);
            if (run_limit > to_b) run_limit = to_b;
            if (c >= 1) {
                unsigned lx = (c - 1) * 8 + (p->hofs[2] & ~7u);
                uint16_t hl = bg_map_entry(p, 2, lx, p->vofs[2], bg3_tws, bg3_ths);
                unsigned valid = 0x2000u << bg;
                if (mode == 4) {
                    if (hl & valid) {
                        if (!(hl & 0x8000)) hs = (hl & ~7u) + (hscroll & 7);
                        else vs = hl;
                    }
                } else {
                    uint16_t vl = bg_map_entry(p, 2, lx, p->vofs[2] + 8u, bg3_tws, bg3_ths);
                    if (hl & valid) hs = (hl & ~7u) + (hscroll & 7);
                    if (vl & valid) vs = vl;
                }
            }
        }

        sx = (unsigned)x + hs;
        sy = vpix + vs;
        e = bg_map_entry(p, bg, sx, sy, tw_shift, th_shift);
        tx_in = sx & tw_mask;
        run = (int)(tw_mask + 1 - tx_in);
        if (run > run_limit) run = run_limit;
        ty_in = sy & th_mask;
        if (e & 0x8000) ty_in = th_mask - ty_in;
        ch = e & 0x3FF;
        ppp = (e >> 10) & 7;
        prv = (e & 0x2000) ? 2 : 1;
        pbase = (bpp == 2) ? pal_base + ppp * 4 : (bpp == 4) ? ppp * 16 : 0;
        cur_sub = ~0u;

        for (i = 0; i < run; i++) {
            unsigned px = tx_in + (unsigned)i, idx;
            if (e & 0x4000) px = tw_mask - px;
            if ((px >> 3) != cur_sub) {
                unsigned c = (ch + (px >> 3) + ((ty_in >> 3) << 4)) & 0x3FF;
                cur_sub = px >> 3;
                row = tile_at(p, chr_base + c * wpc, bpp) + (ty_in & 7) * 8;
            }
            idx = row[px & 7];
            if (!idx) {
                pri[x + i] = 0;
                continue;
            }
            pri[x + i] = prv;
            col[x + i] = direct ? direct_color(idx, ppp)
                                : p->cgram[(pbase + idx) & 0xFF];
        }
        x += run;
    }

    if (mos) {
        int step = (int)((p->mosaic >> 4) + 1) << hires;
        if (step > 1) mosaic_h(col, pri, width, step);
    }
}

/* ------------------------------------------------------------------ */
/* Mode 7                                                              */
/* ------------------------------------------------------------------ */

static void render_m7(ppu_t *p, int bg, int y)
{
    uint16_t *col = p->line_bg_col[bg];
    uint8_t  *pri = p->line_bg_pri[bg];
    const int a = sx16(p->m7a), b = sx16(p->m7b);
    const int c = sx16(p->m7c), d = sx16(p->m7d);
    const int cx = sx13(p->m7x), cy = sx13(p->m7y);
    const int hc = m7clip(sx13(p->m7hofs) - cx);
    const int vc = m7clip(sx13(p->m7vofs) - cy);
    const int rep = p->m7sel >> 6;
    const int direct = (bg == 0) && (p->cgwsel & 1);
    int yy = y, ox, oy, x;

    /* Vertical mosaic for both BG1 and EXTBG BG2 uses BG1's enable bit. */
    if (p->mosaic & 1) yy -= mosaic_voffset(p);
    if (p->m7sel & 2) yy = 255 - yy;

    ox = ((a * hc) & ~63) + ((b * vc) & ~63) + ((b * yy) & ~63) + cx * 256;
    oy = ((c * hc) & ~63) + ((d * vc) & ~63) + ((d * yy) & ~63) + cy * 256;

    for (x = 0; x < 256; x++) {
        int xx = (p->m7sel & 1) ? 255 - x : x;
        int px = (ox + a * xx) >> 8;
        int py = (oy + c * xx) >> 8;
        int oob = (px | py) & ~1023;
        unsigned tile, pix;

        if (rep == 3 && oob) tile = 0;
        else tile = p->vram[(((unsigned)py >> 3) & 127) << 7 | (((unsigned)px >> 3) & 127)] & 0xFF;
        if (rep == 2 && oob) pix = 0;
        else pix = p->vram[(tile << 6) | (((unsigned)py & 7) << 3) | ((unsigned)px & 7)] >> 8;

        if (bg == 1) {
            pri[x] = (pix & 0x80) ? 2 : 1;
            pix &= 0x7F;
        } else {
            pri[x] = 1;
        }
        if (!pix) {
            pri[x] = 0;
            continue;
        }
        col[x] = direct ? direct_color(pix, 0) : p->cgram[pix];
    }

    if ((p->mosaic >> bg) & 1) {
        int step = (p->mosaic >> 4) + 1;
        if (step > 1) mosaic_h(col, pri, 256, step);
    }
}

/* ------------------------------------------------------------------ */
/* Sprites                                                             */
/* ------------------------------------------------------------------ */

static void render_obj(ppu_t *p, int y)
{
    uint8_t  *opri = p->line_obj_pri;
    uint16_t *ocol = p->line_obj_col;
    const unsigned line = (unsigned)(y - 1);   /* OBJ Y=0 shows on fb row 0 */
    const int size = p->obsel >> 5;
    const unsigned name_base = (p->obsel & 7u) << 13;
    const unsigned ns_off = (((p->obsel >> 3) & 3u) + 1) << 12;
    uint8_t list[32];
    int count = 0, items = 0, tiles = 0, i, k;

    memset(opri, 0, 256);

    if (p->obj_dirty) {
        for (i = 0; i < 128; i++) {
            unsigned hi = p->oam[0x200 + (i >> 2)] >> ((i & 3) * 2);
            unsigned large = (hi >> 1) & 1;
            p->obj_x[i] = (uint16_t)(p->oam[i * 4] | ((hi & 1) << 8));
            p->obj_w[i] = obj_w[size][large];
            p->obj_h[i] = obj_h[size][large];
        }
        p->obj_dirty = 0;
    }

    /* Range evaluation: first 32 in-range sprites from oam_first. */
    for (i = 0; i < 128; i++) {
        unsigned n = (p->oam_first + (unsigned)i) & 127;
        unsigned x = p->obj_x[n], w = p->obj_w[n];
        if (((line - p->oam[n * 4 + 1]) & 0xFF) >= p->obj_h[n]) continue;
        if (x > 256 && x + w - 1 < 512) continue;
        if (++items > 32) {
            p->range_over = 1;
            break;
        }
        list[count++] = (uint8_t)n;
    }

    /* Tile fetch runs last-to-first; drawing in that order lets lower OAM
     * indices overwrite (they win regardless of their priority bits). The
     * 34-tile time limit therefore drops the highest-priority sprites. */
    for (k = count - 1; k >= 0; k--) {
        unsigned n = list[k];
        const uint8_t *e = p->oam + n * 4;
        unsigned hi = p->oam[0x200 + (n >> 2)] >> ((n & 3) * 2);
        unsigned x = e[0] | ((hi & 1) << 8);
        unsigned large = (hi >> 1) & 1;
        unsigned w = obj_w[size][large], h = obj_h[size][large];
        unsigned attr = e[3];
        unsigned yr = (line - e[1]) & 0xFF;
        unsigned tw = w >> 3, t;
        unsigned base = name_base + ((attr & 1) ? ns_off : 0);
        unsigned chrx = e[2] & 15u;
        unsigned chry;
        unsigned pal = 128 + ((attr >> 1) & 7) * 16;
        uint8_t pv = (uint8_t)(((attr >> 4) & 3) + 1);
        int hflip = (attr & 0x40) != 0;

        if (((attr >> 1) & 7) >= 4) pv |= 0x80;
        if (attr & 0x80) {
            if (w == h) yr = h - 1 - yr;
            else if (yr < w) yr = w - 1 - yr;
            else yr = w + (w - 1) - (yr - w);
        }
        yr &= 255;
        chry = ((((unsigned)e[2] >> 4) + (yr >> 3)) & 15) << 4;

        for (t = 0; t < tw; t++) {
            unsigned sx = (x + t * 8) & 511;
            unsigned mx, addr, px;
            const uint8_t *row;
            if (x != 256 && sx >= 256 && sx + 7 < 512) continue;
            if (tiles++ >= 34) {
                p->time_over = 1;
                break;
            }
            mx = hflip ? tw - 1 - t : t;
            addr = (base + ((chry + ((chrx + mx) & 15)) << 4)) & 0xFFF0;
            row = tile_at(p, addr, 4) + (yr & 7) * 8;
            for (px = 0; px < 8; px++) {
                unsigned X = (sx + px) & 511, idx;
                if (X >= 256) continue;
                idx = row[hflip ? 7 - px : px];
                if (idx) {
                    ocol[X] = p->cgram[pal + idx];
                    opri[X] = pv;
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Windows                                                             */
/* ------------------------------------------------------------------ */

static void window_range(uint32_t m[8], unsigned lo, unsigned hi)
{
    unsigned x;
    memset(m, 0, 8 * sizeof *m);
    for (x = lo; x <= hi && x < 256; x++) m[x >> 5] |= 1u << (x & 31);
}

/* Rebuilds the per-layer window bitmasks (only when a window register
 * changed since the last line). */
static void compute_windows(ppu_t *p)
{
    uint32_t w1[8], w2[8];
    unsigned sel[6], logic[6], any = 0;
    int l, i;

    sel[0] = p->w12sel & 15; sel[1] = p->w12sel >> 4;
    sel[2] = p->w34sel & 15; sel[3] = p->w34sel >> 4;
    sel[4] = p->wobjsel & 15; sel[5] = p->wobjsel >> 4;
    for (l = 0; l < 4; l++) logic[l] = (p->wbglog >> (2 * l)) & 3;
    logic[4] = p->wobjlog & 3;
    logic[5] = (p->wobjlog >> 2) & 3;
    window_range(w1, p->wh[0], p->wh[1]);
    window_range(w2, p->wh[2], p->wh[3]);

    for (l = 0; l < 6; l++) {
        unsigned s = sel[l];
        uint32_t ia = (s & 1) ? ~0u : 0, ib = (s & 4) ? ~0u : 0;
        if (!(s & 0x0A)) {
            memset(p->win_mask[l], 0, sizeof p->win_mask[l]);
            continue;
        }
        any |= 1u << l;
        for (i = 0; i < 8; i++) {
            uint32_t va = w1[i] ^ ia, vb = w2[i] ^ ib, r;
            if (!(s & 2)) r = vb;
            else if (!(s & 8)) r = va;
            else switch (logic[l]) {
                case 0:  r = va | vb; break;
                case 1:  r = va & vb; break;
                case 2:  r = va ^ vb; break;
                default: r = ~(va ^ vb); break;
            }
            p->win_mask[l][i] = r;
        }
    }
    p->win_any = (uint8_t)any;
    p->win_dirty = 0;
}

/* Per-pixel layer bits for the hi-res compose path. */
static void windows_to_line(ppu_t *p)
{
    int x, l;
    if (!p->win_any) {
        memset(p->line_win, 0, 256);
        return;
    }
    for (x = 0; x < 256; x++) {
        unsigned bits = 0;
        for (l = 0; l < 6; l++)
            bits |= ((p->win_mask[l][x >> 5] >> (x & 31)) & 1u) << l;
        p->line_win[x] = (uint8_t)bits;
    }
}


/* One layer onto a screen's depth buffer: keeps the front-most pixel. */
static void pass_layer(uint8_t *zb, uint16_t *cb, uint8_t *lb, uint8_t lid,
                       const uint8_t *zt, const uint8_t *pri, const uint16_t *col,
                       const uint32_t *mask)
{
    int x;
    if (!mask) {
        for (x = 0; x < 256; x++) {
            unsigned zz = zt[pri[x]];
            if (zz > zb[x]) { zb[x] = (uint8_t)zz; cb[x] = col[x]; if (lb) lb[x] = lid; }
        }
    } else {
        for (x = 0; x < 256; x++) {
            unsigned zz = zt[pri[x]];
            if (zz > zb[x] && !win_bit(mask, x)) {
                zb[x] = (uint8_t)zz; cb[x] = col[x]; if (lb) lb[x] = lid;
            }
        }
    }
}

/* OBJ onto a screen: obj_pri carries the math-eligibility flag in bit 7. */
static void pass_obj(uint8_t *zb, uint16_t *cb, uint8_t *lb, const uint8_t *zt,
                     const uint8_t *opri, const uint16_t *ocol, const uint32_t *mask)
{
    int x;
    for (x = 0; x < 256; x++) {
        unsigned op = opri[x], zz;
        if (!op) continue;
        zz = zt[op & 7];
        if (zz > zb[x] && !(mask && win_bit(mask, x))) {
            zb[x] = (uint8_t)zz;
            cb[x] = ocol[x];
            if (lb) lb[x] = (op & 0x80) ? L_OBJ : L_OBJ_NOMATH;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Line render + compose                                               */
/* ------------------------------------------------------------------ */

void ppu_render_line(ppu_t *p, int y)
{
    uint16_t *out;
    int mode, hires, pseudo, need_sub, cfg, x, bg;
    unsigned present, tm, ts, used;
    const uint8_t (*z)[5];
    const uint8_t *lut;
    uint16_t backdrop, fixed;
    unsigned math_layers, clip_sel, math_sel, tmw, tsw;
    int sub_mode, half_reg, use_sub;

    if (y < 1 || y > 239) return;
    mosaic_step(p, y);
    out = p->fb + (y - 1) * 256;

    if (p->inidisp & 0x80) {          /* forced blank: no OBJ evaluation */
        memset(out, 0, 256 * sizeof *out);
        return;
    }
    render_obj(p, y);                 /* always, for $213E flags */
    if ((p->inidisp & 0x0F) == 0) {
        memset(out, 0, 256 * sizeof *out);
        return;
    }

    mode = p->bgmode & 7;
    hires = (mode == 5 || mode == 6);
    pseudo = (p->setini >> 3) & 1;
    /* The sub screen only matters for hi-res and for color math that
     * reads it (CGWSEL bit 1, some layer enabled, math not "never"). */
    need_sub = hires || pseudo ||
               ((p->cgwsel & 2) && (p->cgadsub & 0x3F) && ((p->cgwsel >> 4) & 3) != 3);

    switch (mode) {
    case 0:  cfg = 0; present = 0x1F; break;
    case 1:  cfg = (p->bgmode & 8) ? 2 : 1; present = 0x17; break;
    case 6:  cfg = 4; present = 0x11; break;
    case 7:
        if (p->setini & 0x40) { cfg = 6; present = 0x13; }
        else                  { cfg = 5; present = 0x11; }
        break;
    default: cfg = 3; present = 0x13; break;   /* modes 2-5 */
    }

    tm = p->tm & present;
    ts = need_sub ? (p->ts & present) : 0;
    used = tm | ts;

    if (hires || pseudo) {
        if (mode == 7) {
            if (used & 1) render_m7(p, 0, y);
            if (used & 2) render_m7(p, 1, y);
        } else {
            for (bg = 0; bg < 4; bg++)
                if (((used >> bg) & 1) && mode_bpp[mode][bg])
                    render_bg(p, bg, mode_bpp[mode][bg], y, hires, mode);
        }
    }

    if (p->win_dirty) compute_windows(p);

    z = (const uint8_t (*)[5])p->ztab[cfg];
    lut = p->bright_lut[p->inidisp & 0x0F];
    backdrop = p->cgram[0];
    fixed = p->fixed_color;
    math_layers = p->cgadsub & 0x3F;
    sub_mode = (p->cgadsub >> 7) & 1;
    half_reg = (p->cgadsub >> 6) & 1;
    use_sub = (p->cgwsel >> 1) & 1;
    clip_sel = p->cgwsel >> 6;
    math_sel = (p->cgwsel >> 4) & 3;
    tmw = p->tmw;
    tsw = p->tsw;

    if (!hires && !pseudo) {
        uint8_t mz[256], ml[256], sz[256];
        uint16_t mc[256], sc[256];
        const int bright = p->inidisp & 0x0F;
        const int do_math = math_layers != 0 && math_sel != 3;
        const int sub_used = do_math && use_sub;
        const uint32_t *cmask = (p->win_any & 0x20) ? p->win_mask[5] : NULL;

        scr_t msc, ssc;
        const int opt = (mode == 2 || mode == 4 || mode == 6);

        memset(mz, 0, sizeof mz);
        memset(ml, L_BACK, sizeof ml);
        for (x = 0; x < 256; x++) mc[x] = backdrop;
        if (sub_used) memset(sz, 0, sizeof sz);
        msc.z = mz; msc.c = mc; msc.l = ml;
        ssc.z = sz; ssc.c = sc; ssc.l = NULL;

        for (bg = 0; bg < 4; bg++) {
            const int on_main = (tm >> bg) & 1;
            const int on_sub = sub_used && ((ts >> bg) & 1);
            const uint32_t *mmask = ((tmw & p->win_any) >> bg) & 1 ? p->win_mask[bg] : NULL;
            const uint32_t *smask = ((tsw & p->win_any) >> bg) & 1 ? p->win_mask[bg] : NULL;
            if (!on_main && !on_sub) continue;
            if (mode != 7 && !mode_bpp[mode][bg]) continue;
            if (mode == 7 && bg > 1) continue;
            msc.zt = z[bg]; msc.mask = mmask;
            ssc.zt = z[bg]; ssc.mask = smask;
            if (mode != 7 && !opt && !((p->mosaic >> bg) & 1)) {
                draw_bg_direct(p, bg, mode_bpp[mode][bg], y, mode,
                               on_main ? &msc : NULL, on_sub ? &ssc : NULL);
                continue;
            }
            if (mode == 7) render_m7(p, bg, y);
            else render_bg(p, bg, mode_bpp[mode][bg], y, 0, mode);
            if (on_main)
                pass_layer(mz, mc, ml, (uint8_t)bg, z[bg], p->line_bg_pri[bg], p->line_bg_col[bg], mmask);
            if (on_sub)
                pass_layer(sz, sc, NULL, 0, z[bg], p->line_bg_pri[bg], p->line_bg_col[bg], smask);
        }
        if (tm & 0x10)
            pass_obj(mz, mc, ml, z[4], p->line_obj_pri, p->line_obj_col,
                     (tmw & p->win_any & 0x10) ? p->win_mask[4] : NULL);

        if (sub_used) {
            if (ts & 0x10)
                pass_obj(sz, sc, NULL, z[4], p->line_obj_pri, p->line_obj_col,
                         (tsw & p->win_any & 0x10) ? p->win_mask[4] : NULL);
        }

        if (!do_math && clip_sel == 0) {
            if (bright == 15) {
                memcpy(out, mc, sizeof mc);
            } else {
                for (x = 0; x < 256; x++) {
                    unsigned c = mc[x];
                    out[x] = (uint16_t)(lut[c & 31] | (lut[(c >> 5) & 31] << 5) |
                                        (lut[(c >> 10) & 31] << 10));
                }
            }
            return;
        }
        for (x = 0; x < 256; x++) {
            unsigned cw = cmask ? (unsigned)win_bit(cmask, x) : 0, visible, mathok;
            uint16_t c;
            visible = clip_sel == 0 ? 1 : clip_sel == 1 ? cw : clip_sel == 2 ? !cw : 0;
            mathok  = math_sel == 0 ? 1 : math_sel == 1 ? cw : math_sel == 2 ? !cw : 0;
            c = visible ? mc[x] : 0;
            if (do_math && mathok && ((math_layers >> ml[x]) & 1)) {
                uint16_t other;
                int half;
                if (use_sub && sz[x]) { other = sc[x]; half = half_reg && visible; }
                else if (use_sub)     { other = fixed; half = 0; }
                else                  { other = fixed; half = half_reg && visible; }
                c = color_blend(c, other, sub_mode, half);
            }
            out[x] = bright == 15 ? c : (uint16_t)(lut[c & 31] | (lut[(c >> 5) & 31] << 5) |
                                                   (lut[(c >> 10) & 31] << 10));
        }
        return;
    }

    windows_to_line(p);
    for (x = 0; x < 256; x++) {
        const unsigned wb = p->line_win[x];
        const unsigned me = tm & ~(tmw & wb);
        const unsigned im = hires ? (unsigned)x * 2 + 1 : (unsigned)x;
        unsigned mz = 0, ml = L_BACK, sz = 0, zz, cw, visible, mathok;
        uint16_t mc = backdrop, sc = fixed, c;

        /* main screen */
        for (bg = 0; bg < 4; bg++) {
            if (!((me >> bg) & 1)) continue;
            zz = z[bg][p->line_bg_pri[bg][im]];
            if (zz > mz) { mz = zz; mc = p->line_bg_col[bg][im]; ml = (unsigned)bg; }
        }
        if (me & 0x10) {
            unsigned op = p->line_obj_pri[x];
            zz = z[4][op & 7];
            if (zz > mz) {
                mz = zz;
                mc = p->line_obj_col[x];
                ml = (op & 0x80) ? L_OBJ : L_OBJ_NOMATH;
            }
        }

        /* sub screen */
        if (need_sub) {
            const unsigned se = ts & ~(tsw & wb);
            const unsigned is = hires ? (unsigned)x * 2 : (unsigned)x;
            for (bg = 0; bg < 4; bg++) {
                if (!((se >> bg) & 1)) continue;
                zz = z[bg][p->line_bg_pri[bg][is]];
                if (zz > sz) { sz = zz; sc = p->line_bg_col[bg][is]; }
            }
            if (se & 0x10) {
                zz = z[4][p->line_obj_pri[x] & 7];
                if (zz > sz) { sz = zz; sc = p->line_obj_col[x]; }
            }
        }

        /* color window: {always, inside, outside, never} */
        cw = (wb >> 5) & 1;
        visible = clip_sel == 0 ? 1 : clip_sel == 1 ? cw : clip_sel == 2 ? !cw : 0;
        mathok  = math_sel == 0 ? 1 : math_sel == 1 ? cw : math_sel == 2 ? !cw : 0;

        c = visible ? mc : 0;
        if (mathok && ((math_layers >> ml) & 1)) {
            uint16_t other;
            int half;
            if (use_sub && sz) { other = sc;    half = half_reg && visible; }
            else if (use_sub)  { other = fixed; half = 0; }  /* transparent sub */
            else               { other = fixed; half = half_reg && visible; }
            c = color_blend(c, other, sub_mode, half);
        }
        if (hires || pseudo) {
            /* Simple hi-res: blend the sub (even) and main (odd) pixels. */
            uint16_t even = sz ? sc : backdrop;
            c = color_avg(even, c);
        }
        out[x] = (uint16_t)(lut[c & 31] | (lut[(c >> 5) & 31] << 5) |
                            (lut[(c >> 10) & 31] << 10));
    }
}
