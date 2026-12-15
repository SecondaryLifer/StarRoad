/* SMRPG runtime -- SA-1: second 65c816, MMC banking, BW-RAM/I-RAM,
 * interrupts/messages, DMA (normal + type-1 character conversion),
 * arithmetic unit, variable-length bit reader. Register semantics follow
 * fullsnes and bsnes.
 */
#include "snes_internal.h"

#include <string.h>

/* SA-1 master-clock costs: 10.74 MHz = 2 master clocks per cycle. */
#define SA1_COST_FAST  2
#define SA1_COST_BWRAM 4

/* ------------------------------------------------------------ mapping -- */

uint32_t sa1_rom_offset(snes_t *s, uint32_t addr) {
    uint8_t bank = (uint8_t)(addr >> 16);
    uint32_t block, off;
    if (bank >= 0xC0) {
        static const int which[4] = {0, 1, 2, 3};
        uint8_t reg;
        switch (which[(bank >> 4) & 3]) {
        case 0: reg = s->r.cxb; break;
        case 1: reg = s->r.dxb; break;
        case 2: reg = s->r.exb; break;
        default: reg = s->r.fxb; break;
        }
        block = reg & 7;
        off = ((uint32_t)(bank & 0x0F) << 16) | (addr & 0xFFFF);
    } else {
        /* LoROM view at $00-$3F / $80-$BF : $8000-$FFFF */
        uint8_t reg, dflt;
        switch ((bank >> 5) & 5) {   /* bits 7 and 5 select C/D/E/F */
        case 0: reg = s->r.cxb; dflt = 0; break;
        case 1: reg = s->r.dxb; dflt = 1; break;
        case 4: reg = s->r.exb; dflt = 2; break;
        default: reg = s->r.fxb; dflt = 3; break;
        }
        block = (reg & 0x80) ? (reg & 7) : dflt;
        off = ((uint32_t)(bank & 0x1F) << 15) | (addr & 0x7FFF);
    }
    return ((block << 20) | off) & s->rom_mask;
}

static uint32_t sa1_bwram_window_offset(snes_t *s, uint32_t addr) {
    return (((uint32_t)(s->r.bmap & 0x7F) << 13) | (addr & 0x1FFF));
}

/* Bitmap view ($60-$6F, or the $6000 window with BMAP bit 7). */
static uint8_t bitmap_read(snes_t *s, uint32_t a) {
    if (s->r.bbf & 0x80) { /* 2 bpp */
        uint8_t b = s->bwram[(a >> 2) & (s->bwram_size - 1)];
        return (uint8_t)((b >> ((a & 3) * 2)) & 3);
    }
    uint8_t b = s->bwram[(a >> 1) & (s->bwram_size - 1)];
    return (uint8_t)((b >> ((a & 1) * 4)) & 15);
}

static void bitmap_write(snes_t *s, uint32_t a, uint8_t v) {
    if (s->r.bbf & 0x80) {
        uint8_t *b = &s->bwram[(a >> 2) & (s->bwram_size - 1)];
        int sh = (int)(a & 3) * 2;
        *b = (uint8_t)((*b & ~(3 << sh)) | ((v & 3) << sh));
    } else {
        uint8_t *b = &s->bwram[(a >> 1) & (s->bwram_size - 1)];
        int sh = (int)(a & 1) * 4;
        *b = (uint8_t)((*b & ~(15 << sh)) | ((v & 15) << sh));
    }
}

/* BMAP only moves the $6000-$7FFF window in banks $00-$3F/$80-$BF. */
static void sa1_map_window(snes_t *s) {
    cpu65816_t *c = &s->sa1;
    int bank, pg;
    for (bank = 0; bank < 256; bank++) {
        if (bank & 0x40) continue;
        for (pg = 6; pg < 8; pg++) {
            int i = (bank << 4) | pg;
            uint8_t *p = NULL;
            if (!(s->r.bmap & 0x80)) {
                uint32_t addr = ((uint32_t)bank << 16) | ((uint32_t)pg << 12);
                p = s->bwram + (sa1_bwram_window_offset(s, addr) & (s->bwram_size - 1));
            }
            c->rpage[i] = p;
            c->wpage[i] = p;
        }
    }
}

void sa1_map(snes_t *s) {
    cpu65816_t *c = &s->sa1;
    for (int bank = 0; bank < 256; bank++) {
        for (int pg = 0; pg < 16; pg++) {
            int i = (bank << 4) | pg;
            uint32_t addr = ((uint32_t)bank << 16) | ((uint32_t)pg << 12);
            uint8_t *r = NULL, *w = NULL;
            uint8_t cost = SA1_COST_FAST;
            if ((bank & 0x40) == 0) {
                if (pg == 0 || pg == 3) {
                    r = w = s->iram;
                } else if (pg == 6 || pg == 7) {
                    cost = SA1_COST_BWRAM;
                    if (!(s->r.bmap & 0x80)) {
                        uint32_t o = sa1_bwram_window_offset(s, addr) & (s->bwram_size - 1);
                        r = w = s->bwram + o;
                    }
                } else if (pg >= 8) {
                    r = s->rom + sa1_rom_offset(s, addr);
                    w = s->open_page;
                } else if (pg != 2) {
                    w = s->open_page;
                }
            } else if (bank >= 0x40 && bank <= 0x4F) {
                cost = SA1_COST_BWRAM;
                r = w = s->bwram + ((addr & 0x3FFFF) & (s->bwram_size - 1));
            } else if (bank >= 0x60 && bank <= 0x6F) {
                cost = SA1_COST_BWRAM;   /* bitmap view: slow path */
            } else if (bank >= 0xC0) {
                r = s->rom + sa1_rom_offset(s, addr);
                w = s->open_page;
            } else {
                w = s->open_page;
            }
            c->rpage[i] = r;
            c->wpage[i] = w;
            c->rcost[i] = cost;
        }
    }
}

/* -------------------------------------------------------- interrupts -- */

static void update_sa1_irq(snes_t *s) {
    sa1_regs_t *r = &s->r;
    s->sa1.irq_line = (uint8_t)((r->sa1_irqfl && r->sa1_irqen) ||
                                (r->timer_irqfl && r->timer_irqen) ||
                                (r->dma_irqfl && r->dma_irqen));
}

int sa1_cpu_irq_line(snes_t *s) {
    return (s->r.cpu_irqfl && s->r.cpu_irqen) || (s->r.chdma_irqfl && s->r.chdma_irqen);
}

int sa1_cpu_vector(snes_t *s, uint16_t addr, uint16_t *out) {
    if (addr == 0xFFEA && s->r.cpu_nvsw) { *out = s->r.snv; return 1; }
    if (addr == 0xFFEE && s->r.cpu_ivsw) { *out = s->r.siv; return 1; }
    return 0;
}

static int sa1_vector_hook(void *ctx, uint16_t addr, uint16_t *out) {
    snes_t *s = (snes_t *)ctx;
    switch (addr) {
    case 0xFFFC: *out = s->r.crv; return 1;
    case 0xFFEA: case 0xFFFA: *out = s->r.cnv; return 1;
    case 0xFFEE: case 0xFFFE: *out = s->r.civ; return 1;
    default: return 0;
    }
}

/* ---------------------------------------------------- internal reads -- */

/* Side-effect-free SA-1 bus read (DMA source, bit reader). */
static uint8_t sa1_peek(snes_t *s, uint32_t addr) {
    addr &= 0xFFFFFF;
    uint8_t bank = (uint8_t)(addr >> 16);
    if (bank >= 0x60 && bank <= 0x6F) return bitmap_read(s, addr & 0xFFFFF);
    const uint8_t *p = s->sa1.rpage[addr >> 12];
    if (p) return p[addr & 0xFFF];
    if ((bank & 0x40) == 0 && (addr & 0xE000) == 0x6000)
        return bitmap_read(s, sa1_bwram_window_offset(s, addr));
    return 0;
}

/* ------------------------------------------------------------- DMA --- */

static void dma_normal(snes_t *s) {
    sa1_regs_t *r = &s->r;
    uint8_t sd = r->dcnt & 3, dd = (r->dcnt >> 2) & 1;
    uint32_t n = r->dtc;
    uint32_t bwmask = s->bwram_size - 1;

    /* Disjoint source/destination devices: copy contiguous chunks via memcpy
     * across ROM banking boundaries, BW-RAM wrap, and I-RAM wrap. */
    if (sd == 0 || ((sd == 1) != (dd == 1))) {
        while (n > 0) {
            const uint8_t *src_ptr;
            uint8_t *dst_ptr;
            uint32_t src_rem, dst_rem, chunk;

            if (sd == 0) {
                uint32_t src = r->dsa & 0xFFFFFFu;
                uint32_t roff = sa1_rom_offset(s, src);
                uint32_t rrem = s->rom_size - roff;
                src_ptr = s->rom + roff;
                src_rem = (src >= 0xC00000u) ? (0x100000u - (src & 0xFFFFFu))
                                             : (0x8000u - (src & 0x7FFFu));
                if (src_rem > rrem) src_rem = rrem;
            } else if (sd == 1) {
                uint32_t off = r->dsa & bwmask;
                src_ptr = s->bwram + off;
                src_rem = s->bwram_size - off;
            } else {
                uint32_t off = r->dsa & 0x7FFu;
                src_ptr = s->iram + off;
                src_rem = 0x800u - off;
            }

            if (dd == 0) {
                uint32_t off = r->dda & 0x7FFu;
                dst_ptr = s->iram + off;
                dst_rem = 0x800u - off;
            } else {
                uint32_t off = r->dda & bwmask;
                dst_ptr = s->bwram + off;
                dst_rem = s->bwram_size - off;
            }

            chunk = n;
            if (chunk > src_rem) chunk = src_rem;
            if (chunk > dst_rem) chunk = dst_rem;
            memcpy(dst_ptr, src_ptr, chunk);
            r->dsa += chunk;
            r->dda += chunk;
            s->sa1.clock += 2 * (int64_t)chunk;
            n -= chunk;
        }
    } else {
        while (n--) {
            uint8_t v = (sd == 1) ? s->bwram[r->dsa & bwmask]
                                  : s->iram[r->dsa & 0x7FFu];
            if (dd == 0) s->iram[r->dda & 0x7FFu] = v;
            else s->bwram[r->dda & bwmask] = v;
            r->dsa++;
            r->dda++;
            s->sa1.clock += 2;
        }
    }
    r->dtc = 0;
    r->dma_irqfl = 1;
    update_sa1_irq(s);
}

static void cc1_set_active(snes_t *s, int on) {
    if (s->r.cc1_active == on) return;
    s->r.cc1_active = (uint8_t)on;
    snes_map_cpu_window(s);
}

static void dma_cc1_start(snes_t *s) {
    cc1_set_active(s, 1);
    s->r.chdma_irqfl = 1;
    snes_update_cpu_irq(s);
}

/* Spreads a 4-bit pixel's bitplanes 0..3 into bit 0 of bytes 0..3. */
#define CC1_NIB(n) \
    (((uint32_t)((n) & 1u)) | (((uint32_t)(((n) >> 1) & 1u)) << 8) | \
     (((uint32_t)(((n) >> 2) & 1u)) << 16) | (((uint32_t)(((n) >> 3) & 1u)) << 24))
static const uint32_t k_cc1_nib[16] = {
    CC1_NIB(0),  CC1_NIB(1),  CC1_NIB(2),  CC1_NIB(3),
    CC1_NIB(4),  CC1_NIB(5),  CC1_NIB(6),  CC1_NIB(7),
    CC1_NIB(8),  CC1_NIB(9),  CC1_NIB(10), CC1_NIB(11),
    CC1_NIB(12), CC1_NIB(13), CC1_NIB(14), CC1_NIB(15),
};
#undef CC1_NIB

/* Spreads two 2-bit pixels (nibble = p0 | (p1 << 2)) into bits 1,0 of bytes 0..1. */
#define CC1_2BPP(n) \
    ((uint16_t)((((n) & 1u) << 1) | ((((n) >> 1) & 1u) << 9) | \
                ((((n) >> 2) & 1u) << 0) | ((((n) >> 3) & 1u) << 8)))
static const uint16_t k_cc1_2bpp[16] = {
    CC1_2BPP(0),  CC1_2BPP(1),  CC1_2BPP(2),  CC1_2BPP(3),
    CC1_2BPP(4),  CC1_2BPP(5),  CC1_2BPP(6),  CC1_2BPP(7),
    CC1_2BPP(8),  CC1_2BPP(9),  CC1_2BPP(10), CC1_2BPP(11),
    CC1_2BPP(12), CC1_2BPP(13), CC1_2BPP(14), CC1_2BPP(15),
};
#undef CC1_2BPP

uint8_t sa1_cc1_read(snes_t *s, uint32_t addr) {
    sa1_regs_t *r = &s->r;
    uint8_t bank = (uint8_t)(addr >> 16);
    uint32_t a;
    if (bank >= 0x40 && bank <= 0x4F) a = addr & 0x3FFFF;
    else a = ((uint32_t)(r->bmaps & 0x1F) << 13) | (addr & 0x1FFF);

    unsigned cb = r->cdma & 3;          /* 0=8bpp 1=4bpp 2=2bpp */
    if (cb > 2) cb = 2;
    unsigned size = (r->cdma >> 2) & 7; /* chars per line = 1 << size */
    if (size > 5) size = 5;
    uint32_t charmask = (1u << (6 - cb)) - 1;
    uint32_t bwmask = s->bwram_size - 1;

    if ((a & charmask) == 0) {
        unsigned bpp = 2u << (2 - cb);
        unsigned bpl = (8u << size) >> cb;
        uint32_t tile = ((a - r->dsa) & bwmask) >> (6 - cb);
        uint32_t ty = tile >> size;
        uint32_t tx = tile & ((1u << size) - 1);
        uint32_t bw = r->dsa + ty * 8 * bpl + tx * bpp;
        uint8_t *iram = s->iram;
        const uint8_t *bwram = s->bwram;
        uint32_t dda = r->dda;

        if (cb == 1) {
            for (unsigned y = 0; y < 8; y++) {
                uint8_t b0 = bwram[(bw + 0) & bwmask];
                uint8_t b1 = bwram[(bw + 1) & bwmask];
                uint8_t b2 = bwram[(bw + 2) & bwmask];
                uint8_t b3 = bwram[(bw + 3) & bwmask];
                bw += bpl;
                uint32_t w = (k_cc1_nib[b0 & 15u] << 7) | (k_cc1_nib[b0 >> 4] << 6) |
                             (k_cc1_nib[b1 & 15u] << 5) | (k_cc1_nib[b1 >> 4] << 4) |
                             (k_cc1_nib[b2 & 15u] << 3) | (k_cc1_nib[b2 >> 4] << 2) |
                             (k_cc1_nib[b3 & 15u] << 1) |  k_cc1_nib[b3 >> 4];
                uint32_t p = dda + (y << 1);
                iram[(p +  0) & 0x7FFu] = (uint8_t)w;
                iram[(p +  1) & 0x7FFu] = (uint8_t)(w >> 8);
                iram[(p + 16) & 0x7FFu] = (uint8_t)(w >> 16);
                iram[(p + 17) & 0x7FFu] = (uint8_t)(w >> 24);
            }
        } else if (cb == 2) {
            for (unsigned y = 0; y < 8; y++) {
                uint8_t b0 = bwram[(bw + 0) & bwmask];
                uint8_t b1 = bwram[(bw + 1) & bwmask];
                bw += bpl;
                uint16_t w = (uint16_t)((k_cc1_2bpp[b0 & 15u] << 6) |
                                        (k_cc1_2bpp[b0 >> 4] << 4) |
                                        (k_cc1_2bpp[b1 & 15u] << 2) |
                                         k_cc1_2bpp[b1 >> 4]);
                uint32_t p = dda + (y << 1);
                iram[(p + 0) & 0x7FFu] = (uint8_t)w;
                iram[(p + 1) & 0x7FFu] = (uint8_t)(w >> 8);
            }
        } else {
            for (unsigned y = 0; y < 8; y++) {
                uint32_t w0 = 0, w1 = 0;
                for (unsigned x = 0; x < 8; x++) {
                    uint8_t bx = bwram[(bw + x) & bwmask];
                    unsigned sh = 7u - x;
                    w0 |= k_cc1_nib[bx & 15u] << sh;
                    w1 |= k_cc1_nib[bx >> 4]  << sh;
                }
                bw += bpl;
                uint32_t p = dda + (y << 1);
                iram[(p +  0) & 0x7FFu] = (uint8_t)w0;
                iram[(p +  1) & 0x7FFu] = (uint8_t)(w0 >> 8);
                iram[(p + 16) & 0x7FFu] = (uint8_t)(w0 >> 16);
                iram[(p + 17) & 0x7FFu] = (uint8_t)(w0 >> 24);
                iram[(p + 32) & 0x7FFu] = (uint8_t)w1;
                iram[(p + 33) & 0x7FFu] = (uint8_t)(w1 >> 8);
                iram[(p + 48) & 0x7FFu] = (uint8_t)(w1 >> 16);
                iram[(p + 49) & 0x7FFu] = (uint8_t)(w1 >> 24);
            }
        }
    }
    return s->iram[(r->dda + (a & charmask)) & 0x7FF];
}

/* ---------------------------------------------------- S-CPU registers -- */

uint8_t sa1_cpu_read(snes_t *s, uint32_t addr) {
    sa1_regs_t *r = &s->r;
    sa1_run(s, s->cpu.clock);
    switch (addr & 0xFFFF) {
    case 0x2300:
        return (uint8_t)((r->cpu_irqfl ? 0x80 : 0) | (r->cpu_ivsw ? 0x40 : 0) |
                         (r->chdma_irqfl ? 0x20 : 0) | (r->cpu_nvsw ? 0x10 : 0) |
                         (r->cmeg & 0x0F));
    case 0x230E: return 0x23;   /* version */
    default: return s->cpu.mdr;
    }
}

static void sa1_release_reset(snes_t *s) {
    int64_t now = s->cpu.clock;
    cpu_reset(&s->sa1);
    s->sa1.clock = now;
}

void sa1_cpu_write(snes_t *s, uint32_t addr, uint8_t v) {
    sa1_regs_t *r = &s->r;
    /* The SA-1 must be at least at the S-CPU's time before it sees new
     * control state, or it would act on it "in the past". */
    sa1_run(s, s->cpu.clock);
    switch (addr & 0xFFFF) {
    case 0x2200: {
        uint8_t old_resb = r->sa1_resb;
        r->sa1_irq = (v >> 7) & 1;
        r->sa1_rdyb = (v >> 6) & 1;
        r->sa1_resb = (v >> 5) & 1;
        r->sa1_nmi = (v >> 4) & 1;
        r->smeg = v & 0x0F;
        if (old_resb && !r->sa1_resb) sa1_release_reset(s);
        if (r->sa1_irq) r->sa1_irqfl = 1;
        if (r->sa1_nmi) {
            r->sa1_nmifl = 1;
            if (r->sa1_nmien) s->sa1.nmi_pending = 1;
        }
        update_sa1_irq(s);
        break;
    }
    case 0x2201:
        r->cpu_irqen = (v >> 7) & 1;
        r->chdma_irqen = (v >> 5) & 1;
        snes_update_cpu_irq(s);
        break;
    case 0x2202:
        if (v & 0x80) r->cpu_irqfl = 0;
        if (v & 0x20) r->chdma_irqfl = 0;
        snes_update_cpu_irq(s);
        break;
    case 0x2203: r->crv = (uint16_t)((r->crv & 0xFF00) | v); break;
    case 0x2204: r->crv = (uint16_t)((r->crv & 0x00FF) | (v << 8)); break;
    case 0x2205: r->cnv = (uint16_t)((r->cnv & 0xFF00) | v); break;
    case 0x2206: r->cnv = (uint16_t)((r->cnv & 0x00FF) | (v << 8)); break;
    case 0x2207: r->civ = (uint16_t)((r->civ & 0xFF00) | v); break;
    case 0x2208: r->civ = (uint16_t)((r->civ & 0x00FF) | (v << 8)); break;
    case 0x2220: r->cxb = v; snes_map_cpu(s); sa1_map(s); break;
    case 0x2221: r->dxb = v; snes_map_cpu(s); sa1_map(s); break;
    case 0x2222: r->exb = v; snes_map_cpu(s); sa1_map(s); break;
    case 0x2223: r->fxb = v; snes_map_cpu(s); sa1_map(s); break;
    case 0x2224:
        if (r->bmaps != v) { r->bmaps = v; snes_map_cpu_window(s); }
        break;
    case 0x2226: r->sbwe = v; break;
    case 0x2228: r->bwpa = v; break;
    case 0x2229: r->siwp = v; break;
    case 0x2231:
        r->cdma = v;
        if (v & 0x80) cc1_set_active(s, 0);
        break;
    case 0x2232: r->dsa = (r->dsa & 0xFFFF00) | v; break;
    case 0x2233: r->dsa = (r->dsa & 0xFF00FF) | ((uint32_t)v << 8); break;
    case 0x2234: r->dsa = (r->dsa & 0x00FFFF) | ((uint32_t)v << 16); break;
    case 0x2235: r->dda = (r->dda & 0xFFFF00) | v; break;
    case 0x2236:
        r->dda = (r->dda & 0xFF00FF) | ((uint32_t)v << 8);
        if (r->dcnt & 0x80) {
            if (!(r->dcnt & 0x20) && !(r->dcnt & 0x04)) dma_normal(s);
            else if ((r->dcnt & 0x20) && (r->dcnt & 0x10)) dma_cc1_start(s);
        }
        break;
    case 0x2237:
        r->dda = (r->dda & 0x00FFFF) | ((uint32_t)v << 16);
        if ((r->dcnt & 0x80) && !(r->dcnt & 0x20) && (r->dcnt & 0x04)) dma_normal(s);
        break;
    default: break;
    }
}

/* ----------------------------------------------------- SA-1 registers -- */

static uint8_t sa1_read_io(void *ctx, uint32_t addr) {
    snes_t *s = (snes_t *)ctx;
    sa1_regs_t *r = &s->r;
    uint8_t bank = (uint8_t)(addr >> 16);
    if (bank >= 0x60 && bank <= 0x6F) return bitmap_read(s, addr & 0xFFFFF);
    if ((bank & 0x40) == 0) {
        uint16_t off = (uint16_t)addr;
        if ((off & 0xE000) == 0x6000) return bitmap_read(s, sa1_bwram_window_offset(s, addr));
        switch (off) {
        case 0x2301:
            return (uint8_t)((r->sa1_irqfl ? 0x80 : 0) | (r->timer_irqfl ? 0x40 : 0) |
                             (r->dma_irqfl ? 0x20 : 0) | (r->sa1_nmifl ? 0x10 : 0) |
                             (r->smeg & 0x0F));
        case 0x2302: {
            /* Latch H/V from the S-CPU timeline. */
            int64_t d = s->sa1.clock - s->line_base;
            if (d < 0) d = 0;
            r->hcr = (uint16_t)((d >> 2) & 0x1FF);
            r->vcr = (uint16_t)s->vcounter;
            return (uint8_t)r->hcr;
        }
        case 0x2303: return (uint8_t)(r->hcr >> 8);
        case 0x2304: return (uint8_t)r->vcr;
        case 0x2305: return (uint8_t)(r->vcr >> 8);
        case 0x2306: return (uint8_t)(r->mr);
        case 0x2307: return (uint8_t)(r->mr >> 8);
        case 0x2308: return (uint8_t)(r->mr >> 16);
        case 0x2309: return (uint8_t)(r->mr >> 24);
        case 0x230A: return (uint8_t)(r->mr >> 32);
        case 0x230B: return (uint8_t)(r->overflow ? 0x80 : 0);
        case 0x230C:
        case 0x230D: {
            uint32_t d = (uint32_t)sa1_peek(s, r->va) |
                         ((uint32_t)sa1_peek(s, r->va + 1) << 8) |
                         ((uint32_t)sa1_peek(s, r->va + 2) << 16);
            d >>= r->vbit;
            if (off == 0x230C) return (uint8_t)d;
            if (r->hl) {
                r->vbit = (uint8_t)(r->vbit + r->vb);
                r->va = (r->va + (r->vbit >> 3)) & 0xFFFFFF;
                r->vbit &= 7;
            }
            return (uint8_t)(d >> 8);
        }
        case 0x230E: return 0x23;
        default: break;
        }
    }
    return s->sa1.mdr;
}

static void arith_start(sa1_regs_t *r) {
    if (!r->acm) {
        if (!r->md) {
            r->mr = (uint32_t)((int32_t)(int16_t)r->ma * (int32_t)(int16_t)r->mb);
            r->mb = 0;
        } else {
            if (r->mb == 0) {
                r->mr = 0;
            } else {
                int32_t dividend = (int16_t)r->ma;
                int32_t divisor = r->mb;
                int32_t rem = dividend >= 0 ? dividend % divisor
                                            : ((dividend % divisor) + divisor) % divisor;
                int32_t quo = (dividend - rem) / divisor;
                r->mr = ((uint32_t)(uint16_t)rem << 16) | (uint16_t)quo;
            }
            r->ma = 0;
            r->mb = 0;
        }
    } else {
        int64_t acc = (int64_t)r->mr;
        acc += (int64_t)(int16_t)r->ma * (int64_t)(int16_t)r->mb;
        r->overflow = (uint64_t)acc >= (1ULL << 40);
        r->mr = (uint64_t)acc & ((1ULL << 40) - 1);
        r->mb = 0;
    }
}

static void sa1_write_io(void *ctx, uint32_t addr, uint8_t v) {
    snes_t *s = (snes_t *)ctx;
    sa1_regs_t *r = &s->r;
    uint8_t bank = (uint8_t)(addr >> 16);
    if (bank >= 0x60 && bank <= 0x6F) { bitmap_write(s, addr & 0xFFFFF, v); return; }
    if (bank & 0x40) return;
    uint16_t off = (uint16_t)addr;
    if ((off & 0xE000) == 0x6000) { bitmap_write(s, sa1_bwram_window_offset(s, addr), v); return; }
    switch (off) {
    case 0x2209:
        r->cpu_irq = (v >> 7) & 1;
        r->cpu_ivsw = (v >> 6) & 1;
        r->cpu_nvsw = (v >> 4) & 1;
        r->cmeg = v & 0x0F;
        if (r->cpu_irq) {
            r->cpu_irqfl = 1;
            snes_update_cpu_irq(s);
        }
        break;
    case 0x220A:
        r->sa1_irqen = (v >> 7) & 1;
        r->timer_irqen = (v >> 6) & 1;
        r->dma_irqen = (v >> 5) & 1;
        r->sa1_nmien = (v >> 4) & 1;
        update_sa1_irq(s);
        break;
    case 0x220B:
        if (v & 0x80) r->sa1_irqfl = 0;
        if (v & 0x40) r->timer_irqfl = 0;
        if (v & 0x20) r->dma_irqfl = 0;
        if (v & 0x10) r->sa1_nmifl = 0;
        update_sa1_irq(s);
        break;
    case 0x220C: r->snv = (uint16_t)((r->snv & 0xFF00) | v); break;
    case 0x220D: r->snv = (uint16_t)((r->snv & 0x00FF) | (v << 8)); break;
    case 0x220E: r->siv = (uint16_t)((r->siv & 0xFF00) | v); break;
    case 0x220F: r->siv = (uint16_t)((r->siv & 0x00FF) | (v << 8)); break;
    case 0x2210: r->tmc = v; break;
    case 0x2211: break;
    case 0x2212: r->hcnt = (uint16_t)((r->hcnt & 0xFF00) | v); break;
    case 0x2213: r->hcnt = (uint16_t)((r->hcnt & 0x00FF) | (v << 8)); break;
    case 0x2214: r->vcnt = (uint16_t)((r->vcnt & 0xFF00) | v); break;
    case 0x2215: r->vcnt = (uint16_t)((r->vcnt & 0x00FF) | (v << 8)); break;
    case 0x2225:
        if (r->bmap != v) { r->bmap = v; sa1_map_window(s); }
        break;
    case 0x2227: r->cbwe = v; break;
    case 0x222A: r->ciwp = v; break;
    case 0x2230: r->dcnt = v; break;
    case 0x2231:
        r->cdma = v;
        if (v & 0x80) cc1_set_active(s, 0);
        break;
    case 0x2232: r->dsa = (r->dsa & 0xFFFF00) | v; break;
    case 0x2233: r->dsa = (r->dsa & 0xFF00FF) | ((uint32_t)v << 8); break;
    case 0x2234: r->dsa = (r->dsa & 0x00FFFF) | ((uint32_t)v << 16); break;
    case 0x2235: r->dda = (r->dda & 0xFFFF00) | v; break;
    case 0x2236:
        r->dda = (r->dda & 0xFF00FF) | ((uint32_t)v << 8);
        if (r->dcnt & 0x80) {
            if (!(r->dcnt & 0x20) && !(r->dcnt & 0x04)) dma_normal(s);
            else if ((r->dcnt & 0x20) && (r->dcnt & 0x10)) dma_cc1_start(s);
        }
        break;
    case 0x2237:
        r->dda = (r->dda & 0x00FFFF) | ((uint32_t)v << 16);
        if ((r->dcnt & 0x80) && !(r->dcnt & 0x20) && (r->dcnt & 0x04)) dma_normal(s);
        break;
    case 0x2238: r->dtc = (uint16_t)((r->dtc & 0xFF00) | v); break;
    case 0x2239: r->dtc = (uint16_t)((r->dtc & 0x00FF) | (v << 8)); break;
    case 0x223F: r->bbf = v; break;
    case 0x2250:
        r->acm = (v >> 1) & 1;
        r->md = v & 1;
        if (r->acm) r->mr = 0;
        break;
    case 0x2251: r->ma = (uint16_t)((r->ma & 0xFF00) | v); break;
    case 0x2252: r->ma = (uint16_t)((r->ma & 0x00FF) | (v << 8)); break;
    case 0x2253: r->mb = (uint16_t)((r->mb & 0xFF00) | v); break;
    case 0x2254: r->mb = (uint16_t)((r->mb & 0x00FF) | (v << 8)); arith_start(r); break;
    case 0x2258:
        r->hl = (v >> 7) & 1;
        r->vb = v & 0x0F;
        if (r->vb == 0) r->vb = 16;
        if (!r->hl) {
            r->vbit = (uint8_t)(r->vbit + r->vb);
            r->va = (r->va + (r->vbit >> 3)) & 0xFFFFFF;
            r->vbit &= 7;
        }
        break;
    case 0x2259: r->va = (r->va & 0xFFFF00) | v; break;
    case 0x225A: r->va = (r->va & 0xFF00FF) | ((uint32_t)v << 8); break;
    case 0x225B: r->va = (r->va & 0x00FFFF) | ((uint32_t)v << 16); r->vbit = 0; break;
    default:
        if (off >= 0x2240 && off <= 0x224F) r->brf[off & 15] = v;
        break;
    }
}

/* ---------------------------------------------------------------- run -- */

void sa1_run(snes_t *s, int64_t until) {
    cpu65816_t *c = &s->sa1;
    if (c->clock >= until) return;
    if (s->r.sa1_resb || s->r.sa1_rdyb) {
        c->clock = until;
        return;
    }
    cpu_run(c, until);
}

void sa1_init(snes_t *s) {
    s->sa1.ctx = s;
    s->sa1.read_io = sa1_read_io;
    s->sa1.write_io = sa1_write_io;
    s->sa1.vector_hook = sa1_vector_hook;
    cpu_init(&s->sa1);
    s->sa1.io_cost = SA1_COST_FAST;
}

void sa1_power(snes_t *s) {
    memset(&s->r, 0, sizeof s->r);
    s->r.cxb = 0;
    s->r.dxb = 1;
    s->r.exb = 2;
    s->r.fxb = 3;
    s->r.sa1_resb = 1;
    s->r.vb = 16;
    s->sa1.clock = 0;
    s->sa1.stopped = 0;
    s->sa1.waiting = 0;
    s->sa1.irq_line = 0;
    s->sa1.nmi_pending = 0;
    sa1_map(s);
}
