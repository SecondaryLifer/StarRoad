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

#include <stddef.h>
#include <string.h>

typedef char ppu_tc2_align_check[(offsetof(ppu_t, tc2) & 3) == 0 ? 1 : -1];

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
        p->vram_dirty_gpu |= 1ULL << (addr >> 9);
        p->vram_dirty_rppu |= 1ULL << (addr >> 9);
        p->frame_mem_mut |= 2;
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
    p->frame_mem_mut = 0;
    p->cgram_dirty_gpu = 0xFFFFu;
    p->vram_dirty_gpu = ~0ULL;
    p->vram_dirty_rppu = ~0ULL;
}

/* Planar -> chunky: s_plane_lo[b] holds pixels 0-3 (one byte each, left
 * pixel in the lowest byte) of bitplane byte b, s_plane_hi[b] pixels 4-7.
 * s_bitrev8[b] reverses bits 7..0 -> 0..7 for tile opacity row masks.
 * s_bright_rg / s_bright_b apply brightness 0..15 in 2 table lookups. */
static uint32_t s_plane_lo[256], s_plane_hi[256];
static uint8_t  s_bitrev8[256];
static uint16_t s_bright_rg[16][1024];
static uint16_t s_bright_b[16][32];

static inline uint16_t apply_bright(unsigned c, const uint16_t *lut_rg, const uint16_t *lut_b)
{
    return (uint16_t)(lut_rg[c & 0x3FFu] | lut_b[(c >> 10) & 31u]);
}

static void build_plane_lut(void)
{
    static int built;
    int b, i, l, c;
    if (built) return;
    for (b = 0; b < 256; b++) {
        uint32_t lo = 0, hi = 0;
        uint8_t rev = 0;
        for (i = 0; i < 4; i++) {
            if (b & (0x80 >> i)) lo |= 1u << (8 * i);
            if (b & (0x08 >> i)) hi |= 1u << (8 * i);
        }
        for (i = 0; i < 8; i++) {
            if (b & (0x80 >> i)) rev |= (uint8_t)(1u << i);
        }
        s_plane_lo[b] = lo;
        s_plane_hi[b] = hi;
        s_bitrev8[b] = rev;
    }
    for (l = 0; l < 16; l++) {
        for (c = 0; c < 32; c++) {
            unsigned v = (unsigned)((c * l * 2 + 15) / 30);
            s_bright_b[l][c] = (uint16_t)(v << 10);
        }
        for (c = 0; c < 1024; c++) {
            unsigned r = (unsigned)(((c & 31) * l * 2 + 15) / 30);
            unsigned g = (unsigned)((((c >> 5) & 31) * l * 2 + 15) / 30);
            s_bright_rg[l][c] = (uint16_t)(r | (g << 5));
        }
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
    p->cgram_dirty_gpu = 0xFFFFu;
    p->vram_dirty_gpu = ~0ULL;
    p->vram_dirty_rppu = ~0ULL;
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
            p->frame_mem_mut |= 1;
        } else if (a & 1) {
            p->oam[a & ~1u] = p->oam_latch;
            p->oam[a] = val;
            p->obj_dirty = 1;
            p->frame_mem_mut |= 1;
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
            uint8_t idx = p->cgadd;
            uint16_t nv = (uint16_t)(((val & 0x7F) << 8) | p->cg_latch);
            if (p->cgram[idx] != nv) {
                p->cgram[idx] = nv;
                p->cgram_dirty_gpu |= (uint16_t)(1u << (idx >> 4));
                if (idx != 0) p->frame_mem_mut |= 4;
            }
            p->cgadd++;
        }
        p->cg_ff ^= 1;
        break;
    case 0x23: if (p->w12sel != val)  { p->w12sel = val;  p->win_dirty = 1; } break;
    case 0x24: if (p->w34sel != val)  { p->w34sel = val;  p->win_dirty = 1; } break;
    case 0x25: if (p->wobjsel != val) { p->wobjsel = val; p->win_dirty = 1; } break;
    case 0x26: case 0x27: case 0x28: case 0x29:
        if (p->wh[reg - 0x26] != val) { p->wh[reg - 0x26] = val; p->win_dirty = 1; }
        break;
    case 0x2A: if (p->wbglog != val)  { p->wbglog = val;  p->win_dirty = 1; } break;
    case 0x2B: if (p->wobjlog != val) { p->wobjlog = val; p->win_dirty = 1; } break;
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

static inline void store_tile_row(uint8_t *dst, uint32_t lo, uint32_t hi)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(dst, &lo, 4);
    memcpy(dst + 4, &hi, 4);
#else
    dst[0] = (uint8_t)lo;
    dst[1] = (uint8_t)(lo >> 8);
    dst[2] = (uint8_t)(lo >> 16);
    dst[3] = (uint8_t)(lo >> 24);
    dst[4] = (uint8_t)hi;
    dst[5] = (uint8_t)(hi >> 8);
    dst[6] = (uint8_t)(hi >> 16);
    dst[7] = (uint8_t)(hi >> 24);
#endif
}

/* Decode a whole 8x8 character (2/4/8 bpp, starting at VRAM word `base`)
 * into 64 chunky bytes. */
static void decode_tile(const ppu_t *p, uint8_t *dst, uint8_t *mask, unsigned base, int bpp)
{
    int r;
    if (bpp == 4) {
        for (r = 0; r < 8; r++) {
            unsigned w0 = p->vram[(base + (unsigned)r) & 0x7FFF];
            unsigned w1 = p->vram[(base + (unsigned)r + 8) & 0x7FFF];
            unsigned orw = w0 | w1;
            uint32_t lo, hi;
            if (!orw) {
                memset(dst + r * 8, 0, 8);
                mask[r] = 0;
                continue;
            }
            lo = s_plane_lo[w0 & 0xFF] | (s_plane_lo[w0 >> 8] << 1) |
                 (s_plane_lo[w1 & 0xFF] << 2) | (s_plane_lo[w1 >> 8] << 3);
            hi = s_plane_hi[w0 & 0xFF] | (s_plane_hi[w0 >> 8] << 1) |
                 (s_plane_hi[w1 & 0xFF] << 2) | (s_plane_hi[w1 >> 8] << 3);
            store_tile_row(dst + r * 8, lo, hi);
            mask[r] = s_bitrev8[(orw | (orw >> 8)) & 0xFF];
        }
    } else if (bpp == 2) {
        for (r = 0; r < 8; r++) {
            unsigned w0 = p->vram[(base + (unsigned)r) & 0x7FFF];
            uint32_t lo, hi;
            if (!w0) {
                memset(dst + r * 8, 0, 8);
                mask[r] = 0;
                continue;
            }
            lo = s_plane_lo[w0 & 0xFF] | (s_plane_lo[w0 >> 8] << 1);
            hi = s_plane_hi[w0 & 0xFF] | (s_plane_hi[w0 >> 8] << 1);
            store_tile_row(dst + r * 8, lo, hi);
            mask[r] = s_bitrev8[(w0 | (w0 >> 8)) & 0xFF];
        }
    } else {
        for (r = 0; r < 8; r++) {
            unsigned w0 = p->vram[(base + (unsigned)r) & 0x7FFF];
            unsigned w1 = p->vram[(base + (unsigned)r + 8) & 0x7FFF];
            unsigned w2 = p->vram[(base + (unsigned)r + 16) & 0x7FFF];
            unsigned w3 = p->vram[(base + (unsigned)r + 24) & 0x7FFF];
            unsigned orw = w0 | w1 | w2 | w3;
            uint32_t lo, hi;
            if (!orw) {
                memset(dst + r * 8, 0, 8);
                mask[r] = 0;
                continue;
            }
            lo = s_plane_lo[w0 & 0xFF] | (s_plane_lo[w0 >> 8] << 1) |
                 (s_plane_lo[w1 & 0xFF] << 2) | (s_plane_lo[w1 >> 8] << 3) |
                 (s_plane_lo[w2 & 0xFF] << 4) | (s_plane_lo[w2 >> 8] << 5) |
                 (s_plane_lo[w3 & 0xFF] << 6) | (s_plane_lo[w3 >> 8] << 7);
            hi = s_plane_hi[w0 & 0xFF] | (s_plane_hi[w0 >> 8] << 1) |
                 (s_plane_hi[w1 & 0xFF] << 2) | (s_plane_hi[w1 >> 8] << 3) |
                 (s_plane_hi[w2 & 0xFF] << 4) | (s_plane_hi[w2 >> 8] << 5) |
                 (s_plane_hi[w3 & 0xFF] << 6) | (s_plane_hi[w3 >> 8] << 7);
            store_tile_row(dst + r * 8, lo, hi);
            mask[r] = s_bitrev8[(orw | (orw >> 8)) & 0xFF];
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

/* Widescreen masks (win_mask_ws) are offset by PPU_WS_MAX. */
static inline int win_bit_ws(const uint32_t *m, int x, int moff)
{
    return win_bit(m, x + moff);
}

/* Screen depth buffer for the direct compose path. */
typedef struct {
    uint8_t  *z;      /* depth, 0 = backdrop */
    uint16_t *c;      /* colour */
    uint8_t  *l;      /* layer id (main screen only, else NULL) */
    const uint8_t  *zt;    /* z table for this layer: [pri] -> depth */
    const uint32_t *mask;  /* window mask for this layer, or NULL */
    int moff;              /* bit index of x = 0 in mask (wide masks: PPU_WS_MAX) */
} scr_t;

static inline void put_px(scr_t *s, int x, unsigned zz, uint16_t c, uint8_t lid)
{
    if (zz > s->z[x] && !(s->mask && win_bit_ws(s->mask, x, s->moff))) {
        s->z[x] = (uint8_t)zz;
        s->c[x] = c;
        if (s->l) s->l[x] = lid;
    }
}

/* Same tile walk as render_bg_fast, but drawn straight into the main and/or
 * sub screen depth buffers. Transparent tile rows are skipped whole.
 * z_max bounds all depth values currently in the single target screen's z. */
static void draw_bg_direct(ppu_t *p, int bg, int bpp, int y, int mode, scr_t *ms, scr_t *ss,
                           int pad, unsigned z_max)
{
    const int tile16 = (p->bgmode >> (4 + bg)) & 1;
    const int tsh = tile16 ? 4 : 3;
    const unsigned tmask = (1u << tsh) - 1;
    const unsigned chr_base = ((p->bgnba[bg >> 1] >> ((bg & 1) * 4)) & 0x0F) << 12;
    const unsigned pal_base = (mode == 0) ? (unsigned)bg * 32 : 0;
    const int direct = (bpp == 8) && (p->cgwsel & 1);
    const unsigned sy = (unsigned)y + p->vofs[bg];
    const unsigned hs = p->hofs[bg];
    const int xend = 256 + pad;
    const ppu_ws_ext_t *ext = (pad && p->ws_ext[bg].ok && !tile16) ? &p->ws_ext[bg] : NULL;
    const unsigned sc = p->bgsc[bg];
    const unsigned ty = sy >> tsh;
    const unsigned map_row_base = ((sc & 0xFCu) << 8) + ((ty & 31u) << 5) +
                                  (((ty & 32u) && (sc & 2u)) ? ((sc & 1u) ? 0x800u : 0x400u) : 0u);
    const unsigned sc_x_mask = (sc & 1u) ? 32u : 0u;
    const unsigned ty0 = sy & tmask, ty1 = tmask - ty0;
    const int main_only = (ms != NULL && ss == NULL && !direct);
    const int sub_only  = (ms == NULL && ss != NULL && !direct);
    scr_t * const single = main_only ? ms : sub_only ? ss : NULL;
    const uint32_t * const smask = single ? single->mask : NULL;
    const int smoff = single ? single->moff : 0;
    const uint8_t bg_u8 = (uint8_t)bg;
    const uint32_t bg4 = (uint32_t)bg_u8 * 0x01010101u;
    uint8_t *tc_base, *tm_base, *dirty_base;
    unsigned chr_tbase, t_idx_mask, t_word_shift, pal_shift, pal_mask;
    int x = -pad;

    if (bpp == 4) {
        tc_base = p->tc4; tm_base = p->tm4; dirty_base = p->dirty4;
        t_word_shift = 4; t_idx_mask = 0x7FFu; pal_shift = 4; pal_mask = ~0u;
    } else if (bpp == 2) {
        tc_base = p->tc2; tm_base = p->tm2; dirty_base = p->dirty2;
        t_word_shift = 3; t_idx_mask = 0xFFFu; pal_shift = 2; pal_mask = ~0u;
    } else {
        tc_base = p->tc8; tm_base = p->tm8; dirty_base = p->dirty8;
        t_word_shift = 5; t_idx_mask = 0x3FFu; pal_shift = 0; pal_mask = 0u;
    }
    chr_tbase = chr_base >> t_word_shift;

    while (x < xend) {
        unsigned bx = (unsigned)x + hs;
        unsigned off = bx & 7;
        int n = 8 - (int)off, k;
        uint32_t wbits = 0;
        uint16_t e;
        if (n > xend - x) n = xend - x;
        if (smask) {
            unsigned b0 = (unsigned)(x + smoff);
            unsigned wi = b0 >> 5, sh = b0 & 31u;
            uint32_t full = (1u << n) - 1u;
            wbits = smask[wi] >> sh;
            if (sh + (unsigned)n > 32u) wbits |= smask[wi + 1] << (32u - sh);
            wbits &= full;
            if (wbits == full) {
                x += n;
                continue;
            }
        }
        if (pad && (x < 8 || x >= 248)) {
            /* Side columns and the 8-pixel seams: room map tiles, since the
             * 256-wide tilemap wraps there. */
            int tcol = ((int)x + (int)(hs & 0x3FF)) >> 3, kk = ext ? tcol - ext->tc0 : -1;
            if (ext && kk >= 0 && kk < PPU_WS_COLS && ((ext->have >> kk) & 1)) {
                unsigned row_idx = (sy >> 3) & 31;
                if ((ext->clear[kk] >> row_idx) & 1) {   /* outside the room */
                    x += n;
                    continue;
                }
                e = ext->e[kk][row_idx];
            } else if ((x < 0 || x >= 256) && !p->ws_ext[bg].wrap) {
                x += n;                     /* nothing known: leave it empty */
                continue;
            } else {
                unsigned tx = bx >> tsh;
                e = p->vram[(map_row_base + ((tx & 31u) | ((tx & sc_x_mask) << 5))) & 0x7FFFu];
            }
        } else {
            unsigned tx = bx >> tsh;
            e = p->vram[(map_row_base + ((tx & 31u) | ((tx & sc_x_mask) << 5))) & 0x7FFFu];
        }
        {
            unsigned ty_in = (e & 0x8000u) ? ty1 : ty0;
            unsigned hflip = (e >> 14) & 1u;
            unsigned sub = ((bx & tmask) >> 3) ^ (hflip & (unsigned)tile16);
            unsigned c = ((e & 0x3FFu) + sub + ((ty_in >> 3) << 4)) & 0x3FFu;
            unsigned t = (chr_tbase + c) & t_idx_mask;
            unsigned opaque;
            if (__builtin_expect(dirty_base[t], 0)) {
                decode_tile(p, tc_base + (t << 6), tm_base + (t << 3), t << t_word_shift, bpp);
                dirty_base[t] = 0;
            }
            opaque = tm_base[(t << 3) | (ty_in & 7u)];
            if (opaque) {
                unsigned prv = (e & 0x2000u) ? 2u : 1u;
                unsigned ppp = (e >> 10) & 7u;
                const uint8_t *row = tc_base + (t << 6) + ((ty_in & 7u) << 3);
                if (main_only && !wbits) {
                    const unsigned zm = ms->zt[prv];
                    const uint8_t zm_u8 = (uint8_t)zm;
                    const uint16_t *pal = p->cgram + pal_base + ((ppp << pal_shift) & pal_mask);
                    uint8_t *zb = ms->z + x, *lb = ms->l + x;
                    uint16_t *cb = ms->c + x;
                    if (zm > z_max) {
                        /* Every non-zero pixel wins unconditionally over prior layers. */
                        if (n == 8 && opaque == 0xFFu) {
                            uint32_t zm4 = (uint32_t)zm_u8 * 0x01010101u;
                            memcpy(zb, &zm4, 4);
                            memcpy(zb + 4, &zm4, 4);
                            memcpy(lb, &bg4, 4);
                            memcpy(lb + 4, &bg4, 4);
                            if (!hflip) {
                                cb[0] = pal[row[0]]; cb[1] = pal[row[1]];
                                cb[2] = pal[row[2]]; cb[3] = pal[row[3]];
                                cb[4] = pal[row[4]]; cb[5] = pal[row[5]];
                                cb[6] = pal[row[6]]; cb[7] = pal[row[7]];
                            } else {
                                cb[0] = pal[row[7]]; cb[1] = pal[row[6]];
                                cb[2] = pal[row[5]]; cb[3] = pal[row[4]];
                                cb[4] = pal[row[3]]; cb[5] = pal[row[2]];
                                cb[6] = pal[row[1]]; cb[7] = pal[row[0]];
                            }
                        } else if (n == 8) {
#define PUT_CLEAN(k, idx_e) do { \
    unsigned idx_ = (idx_e); \
    if (idx_) { zb[k] = zm_u8; cb[k] = pal[idx_]; lb[k] = bg_u8; } \
} while (0)
                            if (!hflip) {
                                PUT_CLEAN(0, row[0]); PUT_CLEAN(1, row[1]);
                                PUT_CLEAN(2, row[2]); PUT_CLEAN(3, row[3]);
                                PUT_CLEAN(4, row[4]); PUT_CLEAN(5, row[5]);
                                PUT_CLEAN(6, row[6]); PUT_CLEAN(7, row[7]);
                            } else {
                                PUT_CLEAN(0, row[7]); PUT_CLEAN(1, row[6]);
                                PUT_CLEAN(2, row[5]); PUT_CLEAN(3, row[4]);
                                PUT_CLEAN(4, row[3]); PUT_CLEAN(5, row[2]);
                                PUT_CLEAN(6, row[1]); PUT_CLEAN(7, row[0]);
                            }
#undef PUT_CLEAN
                        } else {
                            const uint8_t *rp = hflip ? row + 7 - off : row + off;
                            const int step = hflip ? -1 : 1;
                            for (k = 0; k < n; k++, rp += step) {
                                unsigned idx = *rp;
                                if (idx) {
                                    zb[k] = zm_u8;
                                    cb[k] = pal[idx];
                                    lb[k] = bg_u8;
                                }
                            }
                        }
                    } else if (n == 8 && opaque == 0xFFu) {
#define PUT_OPAQUE(k, idx_e) do { \
    if (zm > zb[k]) { zb[k] = zm_u8; cb[k] = pal[idx_e]; lb[k] = bg_u8; } \
} while (0)
                        if (!hflip) {
                            PUT_OPAQUE(0, row[0]); PUT_OPAQUE(1, row[1]);
                            PUT_OPAQUE(2, row[2]); PUT_OPAQUE(3, row[3]);
                            PUT_OPAQUE(4, row[4]); PUT_OPAQUE(5, row[5]);
                            PUT_OPAQUE(6, row[6]); PUT_OPAQUE(7, row[7]);
                        } else {
                            PUT_OPAQUE(0, row[7]); PUT_OPAQUE(1, row[6]);
                            PUT_OPAQUE(2, row[5]); PUT_OPAQUE(3, row[4]);
                            PUT_OPAQUE(4, row[3]); PUT_OPAQUE(5, row[2]);
                            PUT_OPAQUE(6, row[1]); PUT_OPAQUE(7, row[0]);
                        }
#undef PUT_OPAQUE
                    } else if (n == 8) {
#define PUT_ZTEST(k, idx_e) do { \
    unsigned idx_ = (idx_e); \
    if (idx_ && zm > zb[k]) { zb[k] = zm_u8; cb[k] = pal[idx_]; lb[k] = bg_u8; } \
} while (0)
                        if (!hflip) {
                            PUT_ZTEST(0, row[0]); PUT_ZTEST(1, row[1]);
                            PUT_ZTEST(2, row[2]); PUT_ZTEST(3, row[3]);
                            PUT_ZTEST(4, row[4]); PUT_ZTEST(5, row[5]);
                            PUT_ZTEST(6, row[6]); PUT_ZTEST(7, row[7]);
                        } else {
                            PUT_ZTEST(0, row[7]); PUT_ZTEST(1, row[6]);
                            PUT_ZTEST(2, row[5]); PUT_ZTEST(3, row[4]);
                            PUT_ZTEST(4, row[3]); PUT_ZTEST(5, row[2]);
                            PUT_ZTEST(6, row[1]); PUT_ZTEST(7, row[0]);
                        }
#undef PUT_ZTEST
                    } else {
                        const uint8_t *rp = hflip ? row + 7 - off : row + off;
                        const int step = hflip ? -1 : 1;
                        for (k = 0; k < n; k++, rp += step) {
                            unsigned idx = *rp;
                            if (idx && zm > zb[k]) {
                                zb[k] = zm_u8;
                                cb[k] = pal[idx];
                                lb[k] = bg_u8;
                            }
                        }
                    }
                } else if (sub_only && !wbits) {
                    const unsigned zs = ss->zt[prv];
                    const uint8_t zs_u8 = (uint8_t)zs;
                    const uint16_t *pal = p->cgram + pal_base + ((ppp << pal_shift) & pal_mask);
                    uint8_t *zb = ss->z + x;
                    uint16_t *cb = ss->c + x;
                    if (zs > z_max && n == 8 && opaque == 0xFFu) {
                        uint32_t zs4 = (uint32_t)zs_u8 * 0x01010101u;
                        memcpy(zb, &zs4, 4);
                        memcpy(zb + 4, &zs4, 4);
                        if (!hflip) {
                            cb[0] = pal[row[0]]; cb[1] = pal[row[1]];
                            cb[2] = pal[row[2]]; cb[3] = pal[row[3]];
                            cb[4] = pal[row[4]]; cb[5] = pal[row[5]];
                            cb[6] = pal[row[6]]; cb[7] = pal[row[7]];
                        } else {
                            cb[0] = pal[row[7]]; cb[1] = pal[row[6]];
                            cb[2] = pal[row[5]]; cb[3] = pal[row[4]];
                            cb[4] = pal[row[3]]; cb[5] = pal[row[2]];
                            cb[6] = pal[row[1]]; cb[7] = pal[row[0]];
                        }
                    } else {
                        const uint8_t *rp = hflip ? row + 7 - off : row + off;
                        const int step = hflip ? -1 : 1;
                        for (k = 0; k < n; k++, rp += step) {
                            unsigned idx = *rp;
                            if (idx && zs > zb[k]) {
                                zb[k] = zs_u8;
                                cb[k] = pal[idx];
                            }
                        }
                    }
                } else {
                    unsigned zm = ms ? ms->zt[prv] : 0, zs = ss ? ss->zt[prv] : 0;
                    const uint8_t *rp = hflip ? row + 7 - off : row + off;
                    const int step = hflip ? -1 : 1;
                    if (direct) {
                        for (k = 0; k < n; k++, rp += step) {
                            unsigned idx = *rp;
                            uint16_t col;
                            if (!idx) continue;
                            col = direct_color(idx, ppp);
                            if (ms) put_px(ms, x + k, zm, col, bg_u8);
                            if (ss) put_px(ss, x + k, zs, col, bg_u8);
                        }
                    } else {
                        const uint16_t *pal = p->cgram + pal_base + ((ppp << pal_shift) & pal_mask);
                        for (k = 0; k < n; k++, rp += step) {
                            unsigned idx = *rp;
                            uint16_t col;
                            if (!idx) continue;
                            col = pal[idx];
                            if (ms) put_px(ms, x + k, zm, col, bg_u8);
                            if (ss) put_px(ss, x + k, zs, col, bg_u8);
                        }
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
    const uint16_t *vram = p->vram;
    const uint16_t *cgram = p->cgram;
    const int a = sx16(p->m7a), b = sx16(p->m7b);
    const int c = sx16(p->m7c), d = sx16(p->m7d);
    const int cx = sx13(p->m7x), cy = sx13(p->m7y);
    const int hc = m7clip(sx13(p->m7hofs) - cx);
    const int vc = m7clip(sx13(p->m7vofs) - cy);
    const int rep = p->m7sel >> 6;
    const int flip_x = p->m7sel & 1;
    const int direct = (bg == 0) && (p->cgwsel & 1);
    int yy = y, ox, oy, ox_cur, oy_cur, da, dc, x;

    /* Vertical mosaic for both BG1 and EXTBG BG2 uses BG1's enable bit. */
    if (p->mosaic & 1) yy -= mosaic_voffset(p);
    if (p->m7sel & 2) yy = 255 - yy;

    ox = ((a * hc) & ~63) + ((b * vc) & ~63) + ((b * yy) & ~63) + cx * 256;
    oy = ((c * hc) & ~63) + ((d * vc) & ~63) + ((d * yy) & ~63) + cy * 256;
    ox_cur = flip_x ? ox + a * 255 : ox;
    oy_cur = flip_x ? oy + c * 255 : oy;
    da = flip_x ? -a : a;
    dc = flip_x ? -c : c;

    for (x = 0; x < 256; x++, ox_cur += da, oy_cur += dc) {
        int px = ox_cur >> 8;
        int py = oy_cur >> 8;
        int oob = (px | py) & ~1023;
        unsigned tile, pix;

        if (rep == 3 && oob) tile = 0;
        else tile = vram[(((unsigned)py >> 3) & 127) << 7 | (((unsigned)px >> 3) & 127)] & 0xFF;
        if (rep == 2 && oob) pix = 0;
        else pix = vram[(tile << 6) | (((unsigned)py & 7) << 3) | ((unsigned)px & 7)] >> 8;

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
        col[x] = direct ? direct_color(pix, 0) : cgram[pix];
    }

    if ((p->mosaic >> bg) & 1) {
        int step = (p->mosaic >> 4) + 1;
        if (step > 1) mosaic_h(col, pri, 256, step);
    }
}

/* ------------------------------------------------------------------ */
/* Sprites                                                             */
/* ------------------------------------------------------------------ */

static void rebuild_obj_cache(ppu_t *p)
{
    const int size = p->obsel >> 5;
    int i;
    for (i = 0; i < 128; i++) {
        unsigned hi = p->oam[0x200 + (i >> 2)] >> ((i & 3) * 2);
        unsigned large = (hi >> 1) & 1;
        p->obj_x[i] = (uint16_t)(p->oam[i * 4] | ((hi & 1) << 8));
        p->obj_y[i] = p->oam[i * 4 + 1];
        p->obj_w[i] = obj_w[size][large];
        p->obj_h[i] = obj_h[size][large];
    }
    p->obj_dirty = 0;
}

static inline void draw_obj_tile8(uint16_t *ocol, uint8_t *opri, int sx, const uint8_t *row,
                                  const uint16_t *cpal, uint8_t pv, int hflip, unsigned opaque)
{
    uint16_t *dc = ocol + sx;
    uint8_t *dp = opri + sx;
    if (opaque == 0xFFu) {
        uint32_t pv4 = (uint32_t)pv * 0x01010101u;
        memcpy(dp, &pv4, 4);
        memcpy(dp + 4, &pv4, 4);
        if (!hflip) {
            dc[0] = cpal[row[0]]; dc[1] = cpal[row[1]];
            dc[2] = cpal[row[2]]; dc[3] = cpal[row[3]];
            dc[4] = cpal[row[4]]; dc[5] = cpal[row[5]];
            dc[6] = cpal[row[6]]; dc[7] = cpal[row[7]];
        } else {
            dc[0] = cpal[row[7]]; dc[1] = cpal[row[6]];
            dc[2] = cpal[row[5]]; dc[3] = cpal[row[4]];
            dc[4] = cpal[row[3]]; dc[5] = cpal[row[2]];
            dc[6] = cpal[row[1]]; dc[7] = cpal[row[0]];
        }
        return;
    }
#define PUT_OBJ(k, idx_e) do { \
    unsigned idx_ = (idx_e); \
    if (idx_) { dc[k] = cpal[idx_]; dp[k] = pv; } \
} while (0)
    if (!hflip) {
        PUT_OBJ(0, row[0]); PUT_OBJ(1, row[1]);
        PUT_OBJ(2, row[2]); PUT_OBJ(3, row[3]);
        PUT_OBJ(4, row[4]); PUT_OBJ(5, row[5]);
        PUT_OBJ(6, row[6]); PUT_OBJ(7, row[7]);
    } else {
        PUT_OBJ(0, row[7]); PUT_OBJ(1, row[6]);
        PUT_OBJ(2, row[5]); PUT_OBJ(3, row[4]);
        PUT_OBJ(4, row[3]); PUT_OBJ(5, row[2]);
        PUT_OBJ(6, row[1]); PUT_OBJ(7, row[0]);
    }
#undef PUT_OBJ
}

static void render_obj_wide(ppu_t *p, int y, int pad);

static void render_obj(ppu_t *p, int y)
{
    uint8_t  *opri = p->line_obj_pri + PPU_WS_MAX;
    uint16_t *ocol = p->line_obj_col + PPU_WS_MAX;
    const unsigned line = (unsigned)(y - 1);   /* OBJ Y=0 shows on fb row 0 */
    const unsigned name_base = (p->obsel & 7u) << 13;
    const unsigned ns_off = (((p->obsel >> 3) & 3u) + 1) << 12;
    uint8_t list[32];
    int count = 0, items = 0, tiles = 0, i, k;
    int min_x = 256, max_x = 0;

    if (p->ws_pad > 0) {
        render_obj_wide(p, y, p->ws_pad);
        return;
    }
    if (p->obj_x0 < p->obj_x1)
        memset(opri + p->obj_x0, 0, (size_t)(p->obj_x1 - p->obj_x0));

    if (p->obj_dirty) rebuild_obj_cache(p);

    /* Range evaluation: first 32 in-range sprites from oam_first. */
    if (p->oam_first == 0) {
        for (i = 0; i < 128; i++) {
            unsigned x, w;
            if (((line - p->obj_y[i]) & 0xFFu) >= p->obj_h[i]) continue;
            x = p->obj_x[i]; w = p->obj_w[i];
            if (x > 256 && x + w - 1 < 512) continue;
            if (++items > 32) {
                p->range_over = 1;
                break;
            }
            list[count++] = (uint8_t)i;
        }
    } else {
        const unsigned first = p->oam_first;
        for (i = 0; i < 128; i++) {
            unsigned n = (first + (unsigned)i) & 127u;
            unsigned x, w;
            if (((line - p->obj_y[n]) & 0xFFu) >= p->obj_h[n]) continue;
            x = p->obj_x[n]; w = p->obj_w[n];
            if (x > 256 && x + w - 1 < 512) continue;
            if (++items > 32) {
                p->range_over = 1;
                break;
            }
            list[count++] = (uint8_t)n;
        }
    }

    /* Tile fetch runs last-to-first; drawing in that order lets lower OAM
     * indices overwrite (they win regardless of their priority bits). The
     * 34-tile time limit therefore drops the highest-priority sprites. */
    for (k = count - 1; k >= 0; k--) {
        unsigned n = list[k];
        const uint8_t *e = p->oam + n * 4;
        unsigned x = p->obj_x[n];
        unsigned w = p->obj_w[n], h = p->obj_h[n];
        unsigned attr = e[3];
        unsigned yr = (line - p->obj_y[n]) & 0xFFu;
        unsigned tw = w >> 3, t;
        unsigned base = name_base + ((attr & 1) ? ns_off : 0);
        unsigned chrx = e[2] & 15u;
        unsigned chry;
        const uint16_t *cpal = p->cgram + 128 + ((attr >> 1) & 7) * 16;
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
            unsigned mx, addr, px, opaque;
            const uint8_t *row, *rmask;
            if (x != 256 && sx >= 256 && sx + 7 < 512) continue;
            if (tiles++ >= 34) {
                p->time_over = 1;
                break;
            }
            if (sx >= 256 && sx + 7 < 512) continue;
            mx = hflip ? tw - 1 - t : t;
            addr = (base + ((chry + ((chrx + mx) & 15)) << 4)) & 0xFFF0;
            row = tile_at_m(p, addr, 4, &rmask) + (yr & 7) * 8;
            opaque = rmask[yr & 7];
            if (!opaque) continue;
            if (sx <= 248) {
                if ((int)sx < min_x) min_x = (int)sx;
                if ((int)sx + 8 > max_x) max_x = (int)sx + 8;
                draw_obj_tile8(ocol, opri, (int)sx, row, cpal, pv, hflip, opaque);
            } else {
                for (px = 0; px < 8; px++) {
                    unsigned X = (sx + px) & 511, idx;
                    if (X >= 256) continue;
                    idx = row[hflip ? 7 - px : px];
                    if (idx) {
                        ocol[X] = cpal[idx];
                        opri[X] = pv;
                        if ((int)X < min_x) min_x = (int)X;
                        if ((int)X + 1 > max_x) max_x = (int)X + 1;
                    }
                }
            }
        }
    }
    if (min_x < max_x) {
        p->obj_x0 = (int16_t)min_x;
        p->obj_x1 = (int16_t)max_x;
    } else {
        p->obj_x0 = p->obj_x1 = 0;
    }
}


/* Widescreen sprites. OBJ X is 9 bits (0-511) and the SNES shows x >= 256
 * as off the left edge (x - 512); with side columns, x < 256 + pad is on
 * the right instead. The per-line limits are doubled (64 sprites, 68
 * tiles) since the wider line holds more; nothing the CPU sees depends on
 * this PPU's flags. */
static void render_obj_wide(ppu_t *p, int y, int pad)
{
    uint8_t  *opri = p->line_obj_pri + PPU_WS_MAX;
    uint16_t *ocol = p->line_obj_col + PPU_WS_MAX;
    const unsigned line = (unsigned)(y - 1);
    const unsigned name_base = (p->obsel & 7u) << 13;
    const unsigned ns_off = (((p->obsel >> 3) & 3u) + 1) << 12;
    const int xmin = -pad, xmax = 256 + pad;   /* [xmin, xmax) */
    uint8_t list[64];
    int count = 0, tiles = 0, i, k;
    int min_x = xmax, max_x = xmin;

    if (p->obj_x0 < p->obj_x1)
        memset(opri + p->obj_x0, 0, (size_t)(p->obj_x1 - p->obj_x0));

    if (p->obj_dirty) rebuild_obj_cache(p);

    for (i = 0; i < 128 && count < 64; i++) {
        unsigned n = (p->oam_first + (unsigned)i) & 127;
        int x0;
        if (((line - p->obj_y[n]) & 0xFFu) >= p->obj_h[n]) continue;
        x0 = p->obj_x[n] < (unsigned)xmax ? (int)p->obj_x[n] : (int)p->obj_x[n] - 512;
        if (x0 + (int)p->obj_w[n] <= xmin || x0 >= xmax) continue;
        list[count++] = (uint8_t)n;
    }

    for (k = count - 1; k >= 0; k--) {
        unsigned n = list[k];
        const uint8_t *e = p->oam + n * 4;
        int x0 = p->obj_x[n] < (unsigned)xmax ? (int)p->obj_x[n] : (int)p->obj_x[n] - 512;
        unsigned w = p->obj_w[n], h = p->obj_h[n];
        unsigned attr = e[3];
        unsigned yr = (line - p->obj_y[n]) & 0xFFu;
        unsigned tw = w >> 3, t;
        unsigned base = name_base + ((attr & 1) ? ns_off : 0);
        unsigned chrx = e[2] & 15u;
        unsigned chry;
        const uint16_t *cpal = p->cgram + 128 + ((attr >> 1) & 7) * 16;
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
            int sx = x0 + (int)t * 8, px;
            unsigned mx, addr, opaque;
            const uint8_t *row, *rmask;
            if (sx + 8 <= xmin || sx >= xmax) continue;
            if (tiles++ >= 68) break;
            mx = hflip ? tw - 1 - t : t;
            addr = (base + ((chry + ((chrx + mx) & 15)) << 4)) & 0xFFF0;
            row = tile_at_m(p, addr, 4, &rmask) + (yr & 7) * 8;
            opaque = rmask[yr & 7];
            if (!opaque) continue;
            if (sx >= xmin && sx + 8 <= xmax) {
                if (sx < min_x) min_x = sx;
                if (sx + 8 > max_x) max_x = sx + 8;
                draw_obj_tile8(ocol, opri, sx, row, cpal, pv, hflip, opaque);
            } else {
                for (px = 0; px < 8; px++) {
                    int X = sx + px;
                    unsigned idx;
                    if (X < xmin || X >= xmax) continue;
                    idx = row[hflip ? 7 - px : px];
                    if (idx) {
                        ocol[X] = cpal[idx];
                        opri[X] = pv;
                        if (X < min_x) min_x = X;
                        if (X + 1 > max_x) max_x = X + 1;
                    }
                }
            }
        }
    }
    if (min_x < max_x) {
        p->obj_x0 = (int16_t)min_x;
        p->obj_x1 = (int16_t)max_x;
    } else {
        p->obj_x0 = p->obj_x1 = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Windows                                                             */
/* ------------------------------------------------------------------ */

static void fill_bits(uint32_t *m, int nwords, int b0, int b1)
{
    int w0, w1, i;
    memset(m, 0, (size_t)nwords * sizeof *m);
    if (b0 > b1) return;
    w0 = b0 >> 5;
    w1 = b1 >> 5;
    if (w0 == w1) {
        m[w0] = (~0u << (b0 & 31)) & (~0u >> (31 - (b1 & 31)));
        return;
    }
    m[w0] = ~0u << (b0 & 31);
    for (i = w0 + 1; i < w1; i++) m[i] = ~0u;
    m[w1] = ~0u >> (31 - (b1 & 31));
}

static void window_range(uint32_t m[8], unsigned lo, unsigned hi)
{
    if (lo > hi || lo >= 256) {
        memset(m, 0, 8 * sizeof *m);
        return;
    }
    if (hi >= 256) hi = 255;
    fill_bits(m, 8, (int)lo, (int)hi);
}

/* Widescreen window masks over x = -PPU_WS_MAX .. 255 + PPU_WS_MAX.
 *
 * Games mask the outer 8 pixels to hide tilemap streaming: a window
 * [8, 247] used *inverted* (layer hidden outside it). For that use, an edge
 * at or inside the border counts as reaching past the screen edge, so the
 * sides stay visible. A window used the normal way (layer hidden inside it:
 * text boxes, menus) keeps its real edges, so the sides next to a box keep
 * showing the field instead of being blanked. */
#define WS_WORDS (PPU_WS_STRIDE / 32)
static void window_range_ws(uint32_t m[WS_WORDS], unsigned lo, unsigned hi, int extend)
{
    int xlo, xhi;
    if (lo > hi) {
        memset(m, 0, WS_WORDS * sizeof *m);
        return;
    }
    xlo = (extend && lo <= 8) ? -PPU_WS_MAX : (int)lo;
    xhi = (extend && hi >= 247) ? 255 + PPU_WS_MAX : (int)hi;
    fill_bits(m, WS_WORDS, xlo + PPU_WS_MAX, xhi + PPU_WS_MAX);
}

static void compute_windows_ws(ppu_t *p, const unsigned *sel, const unsigned *logic)
{
    uint32_t w1[2][WS_WORDS], w2[2][WS_WORDS];   /* [extended?] */
    unsigned any = 0;
    int l, i;
    window_range_ws(w1[0], p->wh[0], p->wh[1], 0);
    window_range_ws(w1[1], p->wh[0], p->wh[1], 1);
    window_range_ws(w2[0], p->wh[2], p->wh[3], 0);
    window_range_ws(w2[1], p->wh[2], p->wh[3], 1);
    for (l = 0; l < 6; l++) {
        unsigned s = sel[l];
        uint32_t ia = (s & 1) ? ~0u : 0, ib = (s & 4) ? ~0u : 0, acc = 0;
        const uint32_t *a = w1[(s & 1) != 0], *b = w2[(s & 4) != 0];
        if (!(s & 0x0A)) {
            memset(p->win_mask_ws[l], 0, sizeof p->win_mask_ws[l]);
            continue;
        }
        for (i = 0; i < WS_WORDS; i++) {
            uint32_t va = a[i] ^ ia, vb = b[i] ^ ib, r;
            if (!(s & 2)) r = vb;
            else if (!(s & 8)) r = va;
            else switch (logic[l]) {
                case 0:  r = va | vb; break;
                case 1:  r = va & vb; break;
                case 2:  r = va ^ vb; break;
                default: r = ~(va ^ vb); break;
            }
            p->win_mask_ws[l][i] = r;
            acc |= r;
        }
        if (acc) any |= 1u << l;
    }
    p->win_any_ws = (uint8_t)any;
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
        uint32_t ia = (s & 1) ? ~0u : 0, ib = (s & 4) ? ~0u : 0, acc = 0;
        if (!(s & 0x0A)) {
            memset(p->win_mask[l], 0, sizeof p->win_mask[l]);
            continue;
        }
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
            acc |= r;
        }
        if (acc) any |= 1u << l;
    }
    p->win_any = (uint8_t)any;
    p->win_dirty = 0;
    if (p->ws_pad > 0) compute_windows_ws(p, sel, logic);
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
        if (lb) {
            for (x = 0; x < 256; x++) {
                unsigned zz = zt[pri[x]];
                if (zz > zb[x]) { zb[x] = (uint8_t)zz; cb[x] = col[x]; lb[x] = lid; }
            }
        } else {
            for (x = 0; x < 256; x++) {
                unsigned zz = zt[pri[x]];
                if (zz > zb[x]) { zb[x] = (uint8_t)zz; cb[x] = col[x]; }
            }
        }
    } else if (lb) {
        for (x = 0; x < 256; x++) {
            unsigned zz = zt[pri[x]];
            if (zz > zb[x] && !win_bit(mask, x)) {
                zb[x] = (uint8_t)zz; cb[x] = col[x]; lb[x] = lid;
            }
        }
    } else {
        for (x = 0; x < 256; x++) {
            unsigned zz = zt[pri[x]];
            if (zz > zb[x] && !win_bit(mask, x)) {
                zb[x] = (uint8_t)zz; cb[x] = col[x];
            }
        }
    }
}

/* OBJ onto a screen: obj_pri carries the math-eligibility flag in bit 7. */
static void pass_obj(const ppu_t *p, uint8_t *zb, uint16_t *cb, uint8_t *lb, const uint8_t *zt,
                     const uint8_t *opri, const uint16_t *ocol, const uint32_t *mask, int pad,
                     int moff)
{
    int x0 = p->obj_x0 > -pad ? p->obj_x0 : -pad;
    int x1 = p->obj_x1 < 256 + pad ? p->obj_x1 : 256 + pad;
    int x;
    if (x0 >= x1) return;
    if (!mask) {
        if (lb) {
            for (x = x0; x < x1; x++) {
                unsigned op = opri[x], zz;
                if (!op) continue;
                zz = zt[op & 7];
                if (zz > zb[x]) {
                    zb[x] = (uint8_t)zz;
                    cb[x] = ocol[x];
                    lb[x] = (op & 0x80) ? L_OBJ : L_OBJ_NOMATH;
                }
            }
        } else {
            for (x = x0; x < x1; x++) {
                unsigned op = opri[x], zz;
                if (!op) continue;
                zz = zt[op & 7];
                if (zz > zb[x]) {
                    zb[x] = (uint8_t)zz;
                    cb[x] = ocol[x];
                }
            }
        }
    } else {
        for (x = x0; x < x1; x++) {
            unsigned op = opri[x], zz;
            if (!op) continue;
            zz = zt[op & 7];
            if (zz > zb[x] && !win_bit_ws(mask, x, moff)) {
                zb[x] = (uint8_t)zz;
                cb[x] = ocol[x];
                if (lb) lb[x] = (op & 0x80) ? L_OBJ : L_OBJ_NOMATH;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Line render + compose                                               */
/* ------------------------------------------------------------------ */

/* Renders line y into out[0..255], or out[-pad .. 255 + pad] when pad > 0
 * and the line can be drawn wide. Returns the side width actually drawn
 * (0 for lines that only exist at 256: hi-res, mode 7, offset-per-tile,
 * mosaic). */
static int render_line_core(ppu_t *p, int y, uint16_t *out, int pad)
{
    int mode, hires, pseudo, need_sub, cfg, x, bg;
    unsigned present, tm, ts, used, bright;
    const uint8_t (*z)[5];
    const uint16_t *lut_rg, *lut_b;
    uint16_t backdrop, fixed;
    unsigned math_layers, clip_sel, math_sel, tmw, tsw;
    int sub_mode, half_reg, use_sub;

    mosaic_step(p, y);

    if (p->inidisp & 0x80) {          /* forced blank: no OBJ evaluation */
        memset(out - pad, 0, (size_t)(256 + 2 * pad) * sizeof *out);
        return pad;
    }
    render_obj(p, y);                 /* always, for $213E flags */
    if ((p->inidisp & 0x0F) == 0) {
        memset(out - pad, 0, (size_t)(256 + 2 * pad) * sizeof *out);
        return pad;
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
    if (pad && (hires || pseudo || mode == 7 || mode == 2 || mode == 4 || mode == 6 ||
                (p->mosaic & used & 0x0F)))
        pad = 0;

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
    bright = p->inidisp & 0x0Fu;
    lut_rg = s_bright_rg[bright];
    lut_b = s_bright_b[bright];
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
        /* Line buffers indexed x + PPU_WS_MAX so x may run from -pad. */
        uint8_t mzb[PPU_WS_STRIDE], mlb[PPU_WS_STRIDE], szb[PPU_WS_STRIDE];
        uint16_t mcb[PPU_WS_STRIDE], scb[PPU_WS_STRIDE];
        uint8_t *mz = mzb + PPU_WS_MAX, *ml = mlb + PPU_WS_MAX, *sz = szb + PPU_WS_MAX;
        uint16_t *mc = mcb + PPU_WS_MAX, *sc = scb + PPU_WS_MAX;
        const int x0 = -pad, x1 = 256 + pad;
        const size_t span = (size_t)(x1 - x0);
        const int do_math = math_layers != 0 && math_sel != 3;
        const int sub_used = do_math && use_sub;
        /* Wide lines use the widened window masks (bit x + PPU_WS_MAX). */
        const int moff = pad ? PPU_WS_MAX : 0;
        const unsigned wany = pad ? p->win_any_ws : p->win_any;
#define WMASK(l) (pad ? p->win_mask_ws[l] : p->win_mask[l])
        const uint32_t *cmask = (wany & 0x20) ? WMASK(5) : NULL;

        scr_t msc, ssc;
        const int opt = (mode == 2 || mode == 4 || mode == 6);
        unsigned mz_max = 0, sz_max = 0;

        memset(mz + x0, 0, span);
        memset(ml + x0, L_BACK, span);
        {
            uint32_t bd2 = (uint32_t)backdrop | ((uint32_t)backdrop << 16);
            for (x = x0; x + 1 < x1; x += 2) memcpy(mc + x, &bd2, 4);
            if (x < x1) mc[x] = backdrop;
        }
        if (sub_used) memset(sz + x0, 0, span);
        msc.z = mz; msc.c = mc; msc.l = ml;
        ssc.z = sz; ssc.c = sc; ssc.l = NULL;

        for (bg = 0; bg < 4; bg++) {
            const int on_main = (tm >> bg) & 1;
            const int on_sub = sub_used && ((ts >> bg) & 1);
            const uint32_t *mmask = ((tmw & wany) >> bg) & 1 ? WMASK(bg) : NULL;
            const uint32_t *smask = ((tsw & wany) >> bg) & 1 ? WMASK(bg) : NULL;
            if (!on_main && !on_sub) continue;
            if (mode != 7 && !mode_bpp[mode][bg]) continue;
            if (mode == 7 && bg > 1) continue;
            msc.zt = z[bg]; msc.mask = mmask; msc.moff = moff;
            ssc.zt = z[bg]; ssc.mask = smask; ssc.moff = moff;
            if (mode != 7 && !opt && !((p->mosaic >> bg) & 1)) {
                draw_bg_direct(p, bg, mode_bpp[mode][bg], y, mode,
                               on_main ? &msc : NULL, on_sub ? &ssc : NULL, pad,
                               on_main ? mz_max : sz_max);
                if (on_main) {
                    if (z[bg][1] > mz_max) mz_max = z[bg][1];
                    if (z[bg][2] > mz_max) mz_max = z[bg][2];
                }
                if (on_sub) {
                    if (z[bg][1] > sz_max) sz_max = z[bg][1];
                    if (z[bg][2] > sz_max) sz_max = z[bg][2];
                }
                continue;
            }
            if (mode == 7) render_m7(p, bg, y);
            else render_bg(p, bg, mode_bpp[mode][bg], y, 0, mode);
            if (on_main) {
                pass_layer(mz, mc, ml, (uint8_t)bg, z[bg], p->line_bg_pri[bg], p->line_bg_col[bg], mmask);
                if (z[bg][1] > mz_max) mz_max = z[bg][1];
                if (z[bg][2] > mz_max) mz_max = z[bg][2];
            }
            if (on_sub) {
                pass_layer(sz, sc, NULL, 0, z[bg], p->line_bg_pri[bg], p->line_bg_col[bg], smask);
                if (z[bg][1] > sz_max) sz_max = z[bg][1];
                if (z[bg][2] > sz_max) sz_max = z[bg][2];
            }
        }
        if (tm & 0x10)
            pass_obj(p, mz, mc, ml, z[4], p->line_obj_pri + PPU_WS_MAX, p->line_obj_col + PPU_WS_MAX,
                     (tmw & wany & 0x10) ? WMASK(4) : NULL, pad, moff);

        if (sub_used) {
            if (ts & 0x10)
                pass_obj(p, sz, sc, NULL, z[4], p->line_obj_pri + PPU_WS_MAX, p->line_obj_col + PPU_WS_MAX,
                         (tsw & wany & 0x10) ? WMASK(4) : NULL, pad, moff);
        }

        if (!do_math && clip_sel == 0) {
            if (bright == 15) {
                memcpy(out + x0, mc + x0, span * sizeof *out);
            } else {
                for (x = x0; x < x1; x++)
                    out[x] = apply_bright(mc[x], lut_rg, lut_b);
            }
            return pad;
        }
        if (clip_sel == 0 && math_sel == 0) {
            /* Global color math, no color-window checks per pixel. */
            if (bright == 15) {
                if (!use_sub) {
                    for (x = x0; x < x1; x++) {
                        uint16_t c = mc[x];
                        if ((math_layers >> ml[x]) & 1)
                            c = color_blend(c, fixed, sub_mode, half_reg);
                        out[x] = c;
                    }
                } else {
                    for (x = x0; x < x1; x++) {
                        uint16_t c = mc[x];
                        if ((math_layers >> ml[x]) & 1) {
                            if (sz[x]) c = color_blend(c, sc[x], sub_mode, half_reg);
                            else if (fixed) c = color_blend(c, fixed, sub_mode, 0);
                            else c &= 0x7FFFu;
                        }
                        out[x] = c;
                    }
                }
            } else if (!use_sub) {
                for (x = x0; x < x1; x++) {
                    uint16_t c = mc[x];
                    if ((math_layers >> ml[x]) & 1)
                        c = color_blend(c, fixed, sub_mode, half_reg);
                    out[x] = apply_bright(c, lut_rg, lut_b);
                }
            } else {
                for (x = x0; x < x1; x++) {
                    uint16_t c = mc[x];
                    if ((math_layers >> ml[x]) & 1) {
                        if (sz[x]) c = color_blend(c, sc[x], sub_mode, half_reg);
                        else if (fixed) c = color_blend(c, fixed, sub_mode, 0);
                        else c &= 0x7FFFu;
                    }
                    out[x] = apply_bright(c, lut_rg, lut_b);
                }
            }
            return pad;
        }
        for (x = x0; x < x1; x++) {
            unsigned cw = cmask ? (unsigned)win_bit_ws(cmask, x, moff) : 0, visible, mathok;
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
            out[x] = bright == 15 ? c : apply_bright(c, lut_rg, lut_b);
        }
        return pad;
#undef WMASK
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
            unsigned op = p->line_obj_pri[x + PPU_WS_MAX];
            zz = z[4][op & 7];
            if (zz > mz) {
                mz = zz;
                mc = p->line_obj_col[x + PPU_WS_MAX];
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
                zz = z[4][p->line_obj_pri[x + PPU_WS_MAX] & 7];
                if (zz > sz) { sz = zz; sc = p->line_obj_col[x + PPU_WS_MAX]; }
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
        out[x] = bright == 15 ? c : apply_bright(c, lut_rg, lut_b);
    }
    return 0;
}

void ppu_ws_begin(ppu_t *p, int bg, int tc0, int flags)
{
    ppu_ws_ext_t *e;
    if (bg == 3) {                   /* frame flag: draw this frame wide */
        p->ws_frame = (flags & 2) != 0;
        p->ws_fill_bg = -1;
        return;
    }
    if (bg < 0 || bg > 3) { p->ws_fill_bg = -1; return; }
    e = &p->ws_ext[bg];
    e->tc0 = (int16_t)tc0;
    e->ok = (uint8_t)((flags & 2) != 0);
    e->wrap = (uint8_t)(flags & 1);
    e->have = 0;
    p->ws_fill_bg = -1;
}

void ppu_ws_column(ppu_t *p, int bg, int col)
{
    if (bg < 0 || bg > 3 || col < 0 || col >= PPU_WS_COLS) { p->ws_fill_bg = -1; return; }
    p->ws_fill_bg = bg;
    p->ws_ext[bg].fill_col = (uint8_t)col;
    p->ws_ext[bg].fill_row = 0;
    p->ws_ext[bg].clear[col] = 0;
    p->ws_ext[bg].have |= (uint64_t)1 << col;
}

void ppu_ws_data(ppu_t *p, uint16_t entry, int clear)
{
    ppu_ws_ext_t *e;
    if (p->ws_fill_bg < 0) return;
    e = &p->ws_ext[p->ws_fill_bg];
    if (e->fill_row < 32) {
        if (clear) e->clear[e->fill_col] |= 1u << e->fill_row;
        e->e[e->fill_col][e->fill_row++] = entry;
    }
}

void ppu_skip_line(ppu_t *p, int y)
{
    if (y >= 1 && y <= 239) mosaic_step(p, y);
}

void ppu_render_line(ppu_t *p, int y)
{
    uint16_t *out, *wrow;
    int pad;

    if (y < 1 || y > 239) return;
    out = p->fb + (y - 1) * 256;
    if (p->ws_pad <= 0 || !p->ws_frame) {
        render_line_core(p, y, out, 0);
        return;
    }
    pad = p->ws_pad > PPU_WS_MAX ? PPU_WS_MAX : p->ws_pad;
    wrow = p->wfb + (y - 1) * PPU_WS_STRIDE + PPU_WS_MAX;
    if (render_line_core(p, y, wrow, pad)) {
        memcpy(out, wrow, 256 * sizeof *out);
    } else {
        /* A 256-only line: black side bars. */
        memcpy(out, wrow, 256 * sizeof *out);
        memset(wrow - pad, 0, (size_t)pad * sizeof *out);
        memset(wrow + 256, 0, (size_t)pad * sizeof *out);
    }
}

