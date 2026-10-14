/* SMRPG runtime -- the machine: S-CPU bus, CPU IO registers, DMA/HDMA,
 * frame timing, APU sync. The SA-1 lives in sa1.c.
 */
#include "snes_internal.h"

#include <stdlib.h>
#include <string.h>

/* How far the S-CPU may run ahead of the SA-1 (master clocks). SMRPG has
 * timing-sensitive S-CPU/SA-1 handoffs: at 96 the Bowser's Keep flyover
 * streams a stale tilemap row (stray BG3/BG1 tiles); 48 and below match
 * bsnes. */
#define SYNC_SLICE 32

/* ------------------------------------------------------------ APU sync -- */

#define SPC_HZ    1024000
#define MASTER_HZ 21477272

static void apu_sync(snes_t *s) {
    int64_t now = s->cpu.clock;
    if (now <= s->apu_clock) return;
    s->apu_frac += (now - s->apu_clock) * (int64_t)SPC_HZ;
    s->apu_clock = now;
    int64_t n = s->apu_frac / MASTER_HZ;
    if (n > 0) {
        s->apu_frac -= n * MASTER_HZ;
        apu_run(&s->apu, (int32_t)n);
    }
}

/* ----------------------------------------------------------- counters -- */

int snes_hcounter_dot(snes_t *s) {
    int64_t d = s->cpu.clock - s->line_base;
    if (d < 0) d = 0;
    if (d >= MASTER_PER_LINE) d = MASTER_PER_LINE - 1;
    return (int)(d >> 2);
}

void snes_update_cpu_irq(snes_t *s) {
    s->cpu.irq_line = (uint8_t)(s->hv_irq_line || sa1_cpu_irq_line(s));
}

/* ----------------------------------------------------------- joypads -- */

static void autojoy_read(snes_t *s) {
    s->joy[0] = s->pad[0];
    s->joy[1] = s->pad[1];
    s->joy[2] = 0;
    s->joy[3] = 0;
    s->joy_serial[0] = 0xFFFF0000u | s->pad[0];
    s->joy_serial[1] = 0xFFFF0000u | s->pad[1];
}

/* ---------------------------------------------------------------- DMA -- */

static const uint8_t k_bpat[8][4] = {
    {0, 0, 0, 0}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1},
    {0, 1, 2, 3}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1},
};
static const uint8_t k_hdma_len[8] = {1, 2, 2, 4, 4, 4, 2, 4};

static uint8_t bbus_read(snes_t *s, uint8_t reg);
static void bbus_write(snes_t *s, uint8_t reg, uint8_t v);

static void dma_transfer_byte(snes_t *s, dma_chan_t *ch, uint32_t a_addr, uint8_t breg) {
    if (ch->dmap & 0x80) {
        snes_cpu_bus_poke(s, a_addr, bbus_read(s, breg));
    } else {
        bbus_write(s, breg, snes_cpu_bus_peek(s, a_addr));
    }
}

static void gp_dma(snes_t *s, uint8_t mask) {
    s->cpu.clock += 12;
    for (int n = 0; n < 8; n++) {
        if (!(mask & (1 << n))) continue;
        dma_chan_t *ch = &s->dma[n];
        s->cpu.clock += 8;
        uint8_t mode = ch->dmap & 7;
        int step = (ch->dmap & 0x08) ? 0 : ((ch->dmap & 0x10) ? -1 : 1);
        int i = 0;
        do {
            uint32_t a = ((uint32_t)ch->a1b << 16) | ch->a1t;
            dma_transfer_byte(s, ch, a, (uint8_t)(ch->bbad + k_bpat[mode][i & 3]));
            ch->a1t = (uint16_t)(ch->a1t + step);
            ch->das--;
            s->cpu.clock += 8;
            i++;
        } while (ch->das != 0);
    }
}

static void hdma_init(snes_t *s) {
    for (int n = 0; n < 8; n++) {
        dma_chan_t *ch = &s->dma[n];
        ch->hdma_terminated = 0;
        if (!(s->hdmaen & (1 << n))) continue;
        ch->a2a = ch->a1t;
        ch->ntlr = snes_cpu_bus_peek(s, ((uint32_t)ch->a1b << 16) | ch->a2a++);
        if (ch->dmap & 0x40) {
            uint8_t lo = snes_cpu_bus_peek(s, ((uint32_t)ch->a1b << 16) | ch->a2a++);
            uint8_t hi = snes_cpu_bus_peek(s, ((uint32_t)ch->a1b << 16) | ch->a2a++);
            ch->das = (uint16_t)(lo | (hi << 8));
        }
        ch->hdma_terminated = (ch->ntlr == 0);
        ch->hdma_do_transfer = 1;
        s->cpu.clock += 8;
    }
}

static void hdma_run(snes_t *s) {
    if (!s->hdmaen) return;
    s->cpu.clock += 18;
    for (int n = 0; n < 8; n++) {
        dma_chan_t *ch = &s->dma[n];
        if (!(s->hdmaen & (1 << n)) || ch->hdma_terminated) continue;
        s->cpu.clock += 8;
        if (ch->hdma_do_transfer) {
            uint8_t mode = ch->dmap & 7;
            for (int i = 0; i < k_hdma_len[mode]; i++) {
                uint32_t a;
                if (ch->dmap & 0x40) a = ((uint32_t)ch->dasb << 16) | ch->das++;
                else a = ((uint32_t)ch->a1b << 16) | ch->a2a++;
                dma_transfer_byte(s, ch, a, (uint8_t)(ch->bbad + k_bpat[mode][i]));
                s->cpu.clock += 8;
            }
        }
        ch->ntlr--;
        ch->hdma_do_transfer = (ch->ntlr & 0x80) ? 1 : 0;
        if ((ch->ntlr & 0x7F) == 0) {
            ch->ntlr = snes_cpu_bus_peek(s, ((uint32_t)ch->a1b << 16) | ch->a2a++);
            if (ch->dmap & 0x40) {
                uint8_t lo = snes_cpu_bus_peek(s, ((uint32_t)ch->a1b << 16) | ch->a2a++);
                uint8_t hi = snes_cpu_bus_peek(s, ((uint32_t)ch->a1b << 16) | ch->a2a++);
                ch->das = (uint16_t)(lo | (hi << 8));
            }
            if (ch->ntlr == 0) ch->hdma_terminated = 1;
            ch->hdma_do_transfer = 1;
        }
    }
}

/* -------------------------------------------------------------- B-bus -- */

static uint8_t bbus_read(snes_t *s, uint8_t reg) {
    if (reg < 0x40) {
        if (reg == 0x37) {
            ppu_latch_counters(&s->ppu, (uint16_t)snes_hcounter_dot(s), (uint16_t)s->vcounter);
        }
        return ppu_read(&s->ppu, reg, s->cpu.mdr);
    }
    if (reg < 0x80) {
        apu_sync(s);
        return apu_cpu_read(&s->apu, reg & 3);
    }
    if (reg == 0x80) {
        uint8_t v = s->wram[s->wram_addr];
        s->wram_addr = (s->wram_addr + 1) & 0x1FFFF;
        return v;
    }
    return s->cpu.mdr;
}

static void bbus_write(snes_t *s, uint8_t reg, uint8_t v) {
    if (reg < 0x40) {
        if (s->ppu_write_hook) s->ppu_write_hook(s, s->vcounter, snes_hcounter_dot(s), reg, v);
        ppu_write(&s->ppu, reg, v);
        return;
    }
    if (reg < 0x80) {
        apu_sync(s);
        apu_cpu_write(&s->apu, reg & 3, v);
        return;
    }
    switch (reg) {
    case 0x80:
        s->wram[s->wram_addr] = v;
        if (s->watch_hook && (int32_t)s->wram_addr >= s->watch_lo && (int32_t)s->wram_addr <= s->watch_hi)
            s->watch_hook(s, s->wram_addr, v);
        s->wram_addr = (s->wram_addr + 1) & 0x1FFFF;
        break;
    case 0x81: s->wram_addr = (s->wram_addr & 0x1FF00) | v; break;
    case 0x82: s->wram_addr = (s->wram_addr & 0x100FF) | ((uint32_t)v << 8); break;
    case 0x83: s->wram_addr = (s->wram_addr & 0x0FFFF) | ((uint32_t)(v & 1) << 16); break;
    default: break;
    }
}

/* ------------------------------------------------------- CPU IO regs -- */

static void hv_irq_schedule(snes_t *s);

static uint8_t cpuio_read(snes_t *s, uint16_t a) {
    switch (a) {
    case 0x4016: {
        uint8_t v = (uint8_t)((s->cpu.mdr & 0xFC) | ((s->joy_serial[0] >> 15) & 1));
        if (!s->joy_strobe) s->joy_serial[0] = (s->joy_serial[0] << 1) | 1;
        return v;
    }
    case 0x4017: {
        uint8_t v = (uint8_t)((s->cpu.mdr & 0xE0) | 0x1C | ((s->joy_serial[1] >> 15) & 1));
        if (!s->joy_strobe) s->joy_serial[1] = (s->joy_serial[1] << 1) | 1;
        return v;
    }
    case 0x4210: {
        uint8_t v = (uint8_t)((s->cpu.mdr & 0x70) | (s->rdnmi_flag ? 0x80 : 0) | 0x02);
        s->rdnmi_flag = 0;
        return v;
    }
    case 0x4211: {
        uint8_t v = (uint8_t)((s->cpu.mdr & 0x7F) | (s->timeup_flag ? 0x80 : 0));
        s->timeup_flag = 0;
        s->hv_irq_line = 0;
        snes_update_cpu_irq(s);
        return v;
    }
    case 0x4212: {
        int64_t d = s->cpu.clock - s->line_base;
        uint8_t v = (uint8_t)(s->cpu.mdr & 0x3E);
        if (s->in_vblank) v |= 0x80;
        if (d < 4 || d >= 1096) v |= 0x40;
        if (s->autojoy_busy_lines > 0) v |= 0x01;
        return v;
    }
    case 0x4213: return s->wrio;
    case 0x4214: return (uint8_t)s->rddiv;
    case 0x4215: return (uint8_t)(s->rddiv >> 8);
    case 0x4216: return (uint8_t)s->rdmpy;
    case 0x4217: return (uint8_t)(s->rdmpy >> 8);
    case 0x4218: return (uint8_t)s->joy[0];
    case 0x4219: return (uint8_t)(s->joy[0] >> 8);
    case 0x421A: return (uint8_t)s->joy[1];
    case 0x421B: return (uint8_t)(s->joy[1] >> 8);
    case 0x421C: return (uint8_t)s->joy[2];
    case 0x421D: return (uint8_t)(s->joy[2] >> 8);
    case 0x421E: return (uint8_t)s->joy[3];
    case 0x421F: return (uint8_t)(s->joy[3] >> 8);
    default: break;
    }
    if (a >= 0x4300 && a < 0x4380) {
        dma_chan_t *ch = &s->dma[(a >> 4) & 7];
        switch (a & 0xF) {
        case 0x0: return ch->dmap;
        case 0x1: return ch->bbad;
        case 0x2: return (uint8_t)ch->a1t;
        case 0x3: return (uint8_t)(ch->a1t >> 8);
        case 0x4: return ch->a1b;
        case 0x5: return (uint8_t)ch->das;
        case 0x6: return (uint8_t)(ch->das >> 8);
        case 0x7: return ch->dasb;
        case 0x8: return (uint8_t)ch->a2a;
        case 0x9: return (uint8_t)(ch->a2a >> 8);
        case 0xA: return ch->ntlr;
        case 0xB: case 0xF: return ch->unused;
        default: return s->cpu.mdr;
        }
    }
    return s->cpu.mdr;
}

static void cpuio_write(snes_t *s, uint16_t a, uint8_t v) {
    switch (a) {
    case 0x4016:
        if (s->joy_strobe && !(v & 1)) {
            s->joy_serial[0] = 0xFFFF0000u | s->pad[0];
            s->joy_serial[1] = 0xFFFF0000u | s->pad[1];
        }
        s->joy_strobe = v & 1;
        return;
    case 0x4200: {
        uint8_t old = s->nmitimen;
        s->nmitimen = v;
        if (!(old & 0x80) && (v & 0x80) && s->rdnmi_flag && s->in_vblank)
            s->cpu.nmi_pending = 1;
        if (!(v & 0x30)) {
            s->hv_irq_line = 0;
            s->timeup_flag = 0;
            snes_update_cpu_irq(s);
        }
        hv_irq_schedule(s);
        return;
    }
    case 0x4201:
        if ((s->wrio & 0x80) && !(v & 0x80))
            ppu_latch_counters(&s->ppu, (uint16_t)snes_hcounter_dot(s), (uint16_t)s->vcounter);
        s->wrio = v;
        return;
    case 0x4202: s->wrmpya = v; return;
    case 0x4203:
        s->rdmpy = (uint16_t)(s->wrmpya * v);
        s->rddiv = (uint16_t)((v << 8) | s->wrmpya);
        return;
    case 0x4204: s->wrdiv = (uint16_t)((s->wrdiv & 0xFF00) | v); return;
    case 0x4205: s->wrdiv = (uint16_t)((s->wrdiv & 0x00FF) | (v << 8)); return;
    case 0x4206:
        s->wrdivb = v;
        if (v == 0) {
            s->rddiv = 0xFFFF;
            s->rdmpy = s->wrdiv;
        } else {
            s->rddiv = (uint16_t)(s->wrdiv / v);
            s->rdmpy = (uint16_t)(s->wrdiv % v);
        }
        return;
    case 0x4207: s->htime = (uint16_t)((s->htime & 0x100) | v); hv_irq_schedule(s); return;
    case 0x4208: s->htime = (uint16_t)((s->htime & 0x0FF) | ((v & 1) << 8)); hv_irq_schedule(s); return;
    case 0x4209: s->vtime = (uint16_t)((s->vtime & 0x100) | v); hv_irq_schedule(s); return;
    case 0x420A: s->vtime = (uint16_t)((s->vtime & 0x0FF) | ((v & 1) << 8)); hv_irq_schedule(s); return;
    case 0x420B: if (v) gp_dma(s, v); return;
    case 0x420C: s->hdmaen = v; return;
    case 0x420D:
        if ((s->memsel ^ v) & 1) {
            s->memsel = v;
            snes_map_cpu(s);
        }
        return;
    default: break;
    }
    if (a >= 0x4300 && a < 0x4380) {
        dma_chan_t *ch = &s->dma[(a >> 4) & 7];
        switch (a & 0xF) {
        case 0x0: ch->dmap = v; break;
        case 0x1: ch->bbad = v; break;
        case 0x2: ch->a1t = (uint16_t)((ch->a1t & 0xFF00) | v); break;
        case 0x3: ch->a1t = (uint16_t)((ch->a1t & 0x00FF) | (v << 8)); break;
        case 0x4: ch->a1b = v; break;
        case 0x5: ch->das = (uint16_t)((ch->das & 0xFF00) | v); break;
        case 0x6: ch->das = (uint16_t)((ch->das & 0x00FF) | (v << 8)); break;
        case 0x7: ch->dasb = v; break;
        case 0x8: ch->a2a = (uint16_t)((ch->a2a & 0xFF00) | v); break;
        case 0x9: ch->a2a = (uint16_t)((ch->a2a & 0x00FF) | (v << 8)); break;
        case 0xA: ch->ntlr = v; break;
        case 0xB: case 0xF: ch->unused = v; break;
        default: break;
        }
    }
}

/* ------------------------------------------------------ S-CPU bus io -- */

static int is_cpu_bwram(uint32_t addr) {
    uint8_t bank = (uint8_t)(addr >> 16);
    if (bank >= 0x40 && bank <= 0x4F) return 1;
    if ((bank & 0x40) == 0 && (addr & 0xE000) == 0x6000) return 1;
    return 0;
}

static uint32_t cpu_bwram_offset(snes_t *s, uint32_t addr) {
    uint8_t bank = (uint8_t)(addr >> 16);
    if (bank >= 0x40 && bank <= 0x4F) return addr & 0x3FFFF;
    return ((uint32_t)(s->r.bmaps & 0x1F) << 13) | (addr & 0x1FFF);
}

static uint8_t cpu_read_io(void *ctx, uint32_t addr) {
    snes_t *s = (snes_t *)ctx;
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t off = (uint16_t)addr;
    if (!(bank & 0x40)) {   /* $00-$3F, $80-$BF */
        if (off >= 0x2100 && off < 0x2200) return bbus_read(s, (uint8_t)off);
        if (off >= 0x2200 && off < 0x2400) return sa1_cpu_read(s, addr);
        if (off >= 0x4000 && off < 0x4400) {
            if (off < 0x4200) s->cpu.clock += 6;
            return cpuio_read(s, off);
        }
    }
    if (s->r.cc1_active && is_cpu_bwram(addr)) return sa1_cc1_read(s, addr);
    if (is_cpu_bwram(addr)) {
        return s->bwram[cpu_bwram_offset(s, addr) & (s->bwram_size - 1)];
    }
    return s->cpu.mdr;
}

static void cpu_write_io(void *ctx, uint32_t addr, uint8_t v) {
    snes_t *s = (snes_t *)ctx;
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t off = (uint16_t)addr;
    if (!(bank & 0x40)) {
        if (off >= 0x2100 && off < 0x2200) { bbus_write(s, (uint8_t)off, v); return; }
        if (off >= 0x2200 && off < 0x2400) { sa1_cpu_write(s, addr, v); return; }
        if (off >= 0x4000 && off < 0x4400) {
            if (off < 0x4200) s->cpu.clock += 6;
            cpuio_write(s, off, v);
            return;
        }
    }
    if (is_cpu_bwram(addr)) {
        s->bwram[cpu_bwram_offset(s, addr) & (s->bwram_size - 1)] = v;
        return;
    }
    if (s->watch_hook) {
        int32_t w = -1;
        if (bank == 0x7E || bank == 0x7F) w = (int32_t)(addr - 0x7E0000);
        else if (!(bank & 0x40) && off < 0x2000) w = off;   /* low mirror */
        if (w >= 0) {
            s->wram[w] = v;
            if (w >= s->watch_lo && w <= s->watch_hi) s->watch_hook(s, (uint32_t)w, v);
        }
    }
}

void snes_debug_watch_wram(snes_t *s, int32_t lo, int32_t hi) {
    s->watch_lo = lo;
    s->watch_hi = hi;
    snes_map_cpu(s);
}

/* DMA A-bus access: no timing, no B-bus/IO side effects. */
uint8_t snes_cpu_bus_peek(snes_t *s, uint32_t addr) {
    addr &= 0xFFFFFF;
    const uint8_t *p = s->cpu.rpage[addr >> 12];
    if (p) return p[addr & 0xFFF];
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t off = (uint16_t)addr;
    if (!(bank & 0x40) && off >= 0x2000 && off < 0x6000) return s->cpu.mdr;
    return cpu_read_io(s, addr);
}

void snes_cpu_bus_poke(snes_t *s, uint32_t addr, uint8_t v) {
    addr &= 0xFFFFFF;
    uint8_t *p = s->cpu.wpage[addr >> 12];
    if (p) { p[addr & 0xFFF] = v; return; }
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t off = (uint16_t)addr;
    if (!(bank & 0x40) && off >= 0x2000 && off < 0x6000) return;
    cpu_write_io(s, addr, v);
}

static int cpu_vector_hook(void *ctx, uint16_t addr, uint16_t *out) {
    return sa1_cpu_vector((snes_t *)ctx, addr, out);
}

/* Builds the S-CPU page table from the current MMC/BW-RAM/MEMSEL state. */
void snes_map_cpu(snes_t *s) {
    cpu65816_t *c = &s->cpu;
    int fast = s->memsel & 1;
    for (int bank = 0; bank < 256; bank++) {
        for (int pg = 0; pg < 16; pg++) {
            int i = (bank << 4) | pg;
            uint32_t addr = ((uint32_t)bank << 16) | ((uint32_t)pg << 12);
            uint8_t *r = NULL, *w = NULL;
            uint8_t cost = 8;
            if (bank == 0x7E || bank == 0x7F) {
                r = w = s->wram + ((addr - 0x7E0000) & 0x1FFFF);
            } else if ((bank & 0x40) == 0) {
                /* $00-$3F, $80-$BF */
                if (pg < 2) {
                    r = w = s->wram + (pg << 12);
                } else if (pg == 2) {
                    cost = 6;
                } else if (pg == 3) {
                    r = w = s->iram;
                    cost = 6;
                } else if (pg == 4 || pg == 5) {
                    cost = 6;
                } else if (pg == 6 || pg == 7) {
                    if (!s->r.cc1_active) {
                        uint32_t o = (((uint32_t)(s->r.bmaps & 0x1F) << 13) | ((pg & 1) << 12)) & (s->bwram_size - 1);
                        r = w = s->bwram + o;
                    }
                } else {
                    uint32_t ro = sa1_rom_offset(s, addr);
                    r = s->rom + ro;
                    w = s->open_page;
                    if ((bank & 0x80) && fast) cost = 6;
                }
            } else if (bank >= 0x40 && bank <= 0x4F) {
                if (!s->r.cc1_active) {
                    uint32_t o = (addr & 0x3FFFF) & (s->bwram_size - 1);
                    r = w = s->bwram + o;
                }
            } else if (bank >= 0xC0) {
                uint32_t ro = sa1_rom_offset(s, addr);
                r = s->rom + ro;
                w = s->open_page;
                if (fast) cost = 6;
            } else {
                /* $50-$7D: open bus */
                w = s->open_page;
            }
            if (s->watch_hook && w && w >= s->wram && w < s->wram + sizeof s->wram) {
                int32_t off = (int32_t)(w - s->wram);
                if (s->watch_hi >= off && s->watch_lo < off + 0x1000) w = NULL;
            }
            c->rpage[i] = r;
            c->wpage[i] = w;
            c->rcost[i] = cost;
        }
    }
}

/* ------------------------------------------------------------- timing -- */

static void hv_irq_schedule(snes_t *s) {
    s->hv_irq_time = -1;
    uint8_t mode = (s->nmitimen >> 4) & 3;
    if (!mode) return;
    if ((mode & 2) && s->vtime != s->vcounter) return;
    int64_t h = (mode & 1) ? (int64_t)s->htime * 4 + 14 : 10;
    int64_t t = s->line_base + h;
    if (t < s->cpu.clock) {
        /* Already past the point in this line. Only V-only IRQs written
         * during their own line fire late; skip the rest. */
        return;
    }
    s->hv_irq_time = t;
}

static void hv_irq_fire(snes_t *s) {
    s->hv_irq_time = -1;
    s->timeup_flag = 1;
    s->hv_irq_line = 1;
    snes_update_cpu_irq(s);
}

static void run_until(snes_t *s, int64_t t) {
    while (s->cpu.clock < t) {
        int64_t end = s->cpu.clock + SYNC_SLICE;
        if (end > t) end = t;
        if (s->hv_irq_time >= 0 && s->hv_irq_time < end) {
            end = s->hv_irq_time;
            if (end <= s->cpu.clock) {
                hv_irq_fire(s);
                continue;
            }
        }
        cpu_run(&s->cpu, end);
        if (s->hv_irq_time >= 0 && s->cpu.clock >= s->hv_irq_time) hv_irq_fire(s);
        sa1_run(s, s->cpu.clock);
    }
}

void snes_run_frame(snes_t *s) {
    int vis = ppu_visible_lines(&s->ppu);
    s->frame_base = s->cpu.clock;
    for (int line = 0; line < LINES_PER_FRAME; line++) {
        s->vcounter = line;
        s->line_base = s->frame_base + (int64_t)line * MASTER_PER_LINE;
        if (line == 0) {
            s->in_vblank = 0;
            s->rdnmi_flag = 0;
            ppu_frame_start(&s->ppu);
            hdma_init(s);
        }
        if (line >= 1 && line <= vis) ppu_render_line(&s->ppu, line);
        if (line == vis + 1) {
            s->in_vblank = 1;
            s->rdnmi_flag = 1;
            ppu_vblank_start(&s->ppu);
            if (s->nmitimen & 0x80) s->cpu.nmi_pending = 1;
            if (s->nmitimen & 0x01) {
                autojoy_read(s);
                s->autojoy_busy_lines = 3;
            }
        } else if (s->autojoy_busy_lines > 0) {
            s->autojoy_busy_lines--;
        }
        hv_irq_schedule(s);
        run_until(s, s->line_base + HDMA_H);
        if (line <= vis) hdma_run(s);
        run_until(s, s->line_base + MASTER_PER_LINE);
    }
    /* Frames are a fixed length; carry any overshoot into the next. */
    apu_sync(s);
    s->frames++;
}

/* -------------------------------------------------------------- setup -- */

snes_t *snes_create(void) {
    snes_t *s = (snes_t *)calloc(1, sizeof *s);
    if (!s) return NULL;
    ppu_init(&s->ppu);
    apu_init(&s->apu);
    s->cpu.ctx = s;
    s->cpu.read_io = cpu_read_io;
    s->cpu.write_io = cpu_write_io;
    s->cpu.vector_hook = cpu_vector_hook;
    cpu_init(&s->cpu);
    sa1_init(s);
    s->bwram_size = 0x2000;
    return s;
}

void snes_destroy(snes_t *s) {
    if (!s) return;
    free(s->rom);
    free(s);
}

int snes_load_rom(snes_t *s, const uint8_t *rom, size_t size) {
    if (size < 0x8000) return -1;
    uint32_t alloc = 1;
    while (alloc < size) alloc <<= 1;
    if (alloc < 0x400000) alloc = 0x400000;
    uint8_t *p = (uint8_t *)malloc(alloc);
    if (!p) return -1;
    /* Mirror a non-power-of-two image up to the allocation. */
    for (uint32_t o = 0; o < alloc; o += (uint32_t)size) {
        uint32_t n = (uint32_t)size;
        if (o + n > alloc) n = alloc - o;
        memcpy(p + o, rom, n);
    }
    free(s->rom);
    s->rom = p;
    s->rom_size = alloc;
    s->rom_mask = alloc - 1;
    /* SA-1 LoROM header at $7FC0: RAM size byte at $7FD8 (1 << n KB). */
    uint8_t ram = rom[0x7FD8];
    uint32_t bw = ram ? (1024u << ram) : 0x2000;
    if (bw > BWRAM_ALLOC) bw = BWRAM_ALLOC;
    if (bw < 0x800) bw = 0x800;
    s->bwram_size = bw;
    return 0;
}

void snes_reset(snes_t *s) {
    memset(s->wram, 0x55, sizeof s->wram);
    memset(s->iram, 0, sizeof s->iram);
    memset(s->dma, 0xFF, sizeof s->dma);
    for (int i = 0; i < 8; i++) {
        s->dma[i].hdma_do_transfer = 0;
        s->dma[i].hdma_terminated = 0;
    }
    s->nmitimen = 0;
    s->wrio = 0xFF;
    s->memsel = 0;
    s->hdmaen = 0;
    s->rdnmi_flag = s->timeup_flag = s->hv_irq_line = 0;
    s->hv_irq_time = -1;
    s->wram_addr = 0;
    s->htime = s->vtime = 0x1FF;
    s->frames = 0;
    ppu_reset(&s->ppu);
    apu_reset(&s->apu);
    sa1_power(s);
    snes_map_cpu(s);
    s->cpu.clock = 0;
    s->line_base = 0;
    s->frame_base = 0;
    s->apu_clock = 0;
    s->apu_frac = 0;
    cpu_reset(&s->cpu);
}

void snes_set_pad(snes_t *s, int port, uint16_t buttons) {
    if (port >= 0 && port < 2) s->pad[port] = buttons;
}

const uint16_t *snes_framebuffer(const snes_t *s) { return s->ppu.fb; }
int snes_visible_lines(const snes_t *s) { return ppu_visible_lines(&s->ppu); }

int snes_read_audio(snes_t *s, int16_t *out, int max_frames) {
    return apu_read_samples(&s->apu, out, max_frames);
}

uint8_t *snes_sram(snes_t *s) { return s->bwram; }
size_t snes_sram_size(const snes_t *s) { return s->bwram_size; }
uint8_t *snes_wram(snes_t *s) { return s->wram; }
const uint8_t *snes_vram(const snes_t *s) { return (const uint8_t *)s->ppu.vram; }
uint64_t snes_frame_count(const snes_t *s) { return s->frames; }
