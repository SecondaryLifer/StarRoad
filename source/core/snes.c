/* SMRPG runtime -- the machine: S-CPU bus, CPU IO registers, DMA/HDMA,
 * frame timing, APU sync. The SA-1 lives in sa1.c.
 */
#include "snes_internal.h"
#include "native.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* How far the S-CPU may run ahead of the SA-1 (master clocks). SMRPG has
 * timing-sensitive S-CPU/SA-1 handoffs: at 96 the Bowser's Keep flyover
 * streams a stale tilemap row (stray BG3/BG1 tiles); 48 and below match
 * bsnes. */
/* S-CPU run-ahead. The SA-1 is brought up to the S-CPU's clock before
 * every S-CPU access to memory or registers the two share (CPU_SHARED
 * pages: I-RAM, BW-RAM; SA-1 registers; DMA), so their shared accesses
 * happen in true time order whatever the slice length. What the slice
 * still bounds is how late the S-CPU notices things the SA-1 does on its
 * own: an IRQ it raises, or a sleeping SA-1 woken by a shared write. */
#ifndef SYNC_SLICE
#define SYNC_SLICE 48
#endif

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
        if (s->prof_tick) {
            uint64_t t0 = s->prof_tick();
            apu_run(&s->apu, (int32_t)n);
            s->prof.apu += s->prof_tick() - t0;
        } else {
            apu_run(&s->apu, (int32_t)n);
        }
    }
}

/* ------------------------------------------------------- SA-1 sync -- */

static inline int cpu_asleep(const cpu65816_t *c);

/* Bring the SA-1 up to `now` (an S-CPU access time). Same rules as after
 * an S-CPU slice: a sleeping or held SA-1 just has its clock moved. */
static void sa1_catch_up(snes_t *s, int64_t now) {
    if (cpu_asleep(&s->sa1)) { s->sa1.clock = now; return; }
    if (s->sa1.clock >= now) return;
    if (s->r.sa1_resb || s->r.sa1_rdyb) { s->sa1.clock = now; return; }
    cpu_run_slice(&s->sa1, now);
}

static void cpu_sync_hook(void *ctx, int64_t now) {
    sa1_catch_up((snes_t *)ctx, now);
}

/* -------------------------------------------------- deferred rendering -- */

static int plog_reserve(snes_t *s, uint32_t extra) {
    int c = s->plog_cur;
    uint32_t need = s->plog_len[c] + extra;
    if (__builtin_expect(need <= s->plog_cap[c], 1)) return 1;
    uint32_t ncap = s->plog_cap[c] ? s->plog_cap[c] * 2 : 65536;
    while (ncap < need) ncap *= 2;
    uint32_t *n = (uint32_t *)realloc(s->plog[c], ncap * sizeof *n);
    if (!n) return 0;   /* out of memory: drop (picture may glitch) */
    s->plog[c] = n;
    s->plog_cap[c] = ncap;
    return 1;
}

static inline void plog_push(snes_t *s, uint32_t e) {
    if (__builtin_expect(!plog_reserve(s, 1), 0)) return;
    int c = s->plog_cur;
    s->plog[c][s->plog_len[c]++] = e;
}

void snes_plog_push(snes_t *s, uint32_t e) {
    uint8_t b = (uint8_t)e;
    switch (e >> 24) {
    case PLOG_WSHDR:  ppu_ws_begin(&s->ppu, b & 0x3F, (int16_t)(uint16_t)(e >> 8), b >> 6); break;
    case PLOG_WSCOL:  ppu_ws_column(&s->ppu, b, (int)(uint16_t)(e >> 8)); break;
    case PLOG_WSDATA: ppu_ws_data(&s->ppu, (uint16_t)(e >> 8), b & 1); break;
    default: break;
    }
    if (s->deferred) plog_push(s, e);
}

static inline void ppu_do_write(snes_t *s, uint8_t reg, uint8_t v) {
    ppu_write(&s->ppu, reg, v);
    if (s->deferred) plog_push(s, PLOG(PLOG_WRITE, reg, v));
}

static inline uint8_t ppu_do_read(snes_t *s, uint8_t reg) {
    /* Reads that move render-relevant state: OAM/VRAM/CGRAM ports. */
    if (s->deferred && reg >= 0x38 && reg <= 0x3B) plog_push(s, PLOG(PLOG_READ, reg, 0));
    return ppu_read(&s->ppu, reg, s->cpu.mdr);
}

int snes_set_deferred_render(snes_t *s, int on) {
    if (on && !s->rppu) {
        s->rppu = (ppu_t *)malloc(sizeof *s->rppu);
        if (!s->rppu) return -1;
        /* Same state as the live PPU at this point. */
        memcpy(s->rppu, &s->ppu, sizeof *s->rppu);
        s->ppu.vram_dirty_rppu = 0;
    } else if (on && s->rppu) {
        snes_render_resync_fast(s);
    }
    s->deferred = on;
    s->plog_len[0] = s->plog_len[1] = 0;
    s->plog_frame_at[0] = s->plog_frame_at[1] = 0;
    return 0;
}

void snes_take_render_job(snes_t *s, snes_render_job_t *job) {
    int c = s->plog_cur;
    job->log = s->plog[c];
    job->len = s->plog_len[c];
    job->render_from = s->plog_frame_at[c];
    job->ppu = s->rppu;
    job->line_lo = 1;
    job->line_hi = 239;
    s->plog_cur = c ^ 1;
    s->plog_len[c ^ 1] = 0;
    s->plog_frame_at[c ^ 1] = 0;
}

void snes_render_job_run(const snes_render_job_t *job) {
    ppu_t *p = (ppu_t *)job->ppu;
    uint32_t i;
    for (i = 0; i < job->len; i++) {
        uint32_t e = job->log[i];
        uint8_t a = (uint8_t)(e >> 8), b = (uint8_t)e;
        switch (e >> 24) {
        case PLOG_WRITE:  ppu_write(p, a, b); break;
        case PLOG_READ:   (void)ppu_read(p, a, 0); break;
        case PLOG_LINE: {
            /* Skipped frames: no picture, and nothing the CPU can see
             * depends on it (the live PPU answers all CPU reads). Lines
             * outside this job's range are another thread's. */
            int y = b | ((e >> 8 & 1) << 8);
            if (i >= job->render_from && y >= job->line_lo && y <= job->line_hi) ppu_render_line(p, y);
            else ppu_skip_line(p, y);
            break;
        }
        case PLOG_FRAME:  ppu_frame_start(p); break;
        case PLOG_VBLANK: ppu_vblank_start(p); break;
        case PLOG_WSHDR:  ppu_ws_begin(p, b & 0x3F, (int16_t)(uint16_t)(e >> 8), b >> 6); break;
        case PLOG_WSCOL:  ppu_ws_column(p, b, (int)(uint16_t)(e >> 8)); break;
        case PLOG_WSDATA: ppu_ws_data(p, (uint16_t)(e >> 8), b & 1); break;
        default: break;
        }
    }
}

int snes_set_widescreen(snes_t *s, int pad) {
    if (pad < 0) pad = 0;
    if (pad > PPU_WS_MAX) pad = PPU_WS_MAX;
    if (pad && !s->ws_pad) ws_reset(s);
    s->ws_pad = pad;
    if (!pad) s->ppu.ws_frame = 0;
    if (s->rppu) {
        s->rppu->ws_pad = pad;
        s->rppu->win_dirty = 1;          /* rebuild the wide window masks */
    }
    if (s->rppu2) { s->rppu2->ws_pad = pad; s->rppu2->win_dirty = 1; }
    return 0;
}

const uint16_t *snes_render_framebuffer_n(const snes_t *s, int n) {
    const ppu_t *p = n ? s->rppu2 : s->rppu;
    return p ? p->fb : s->ppu.fb;
}

const uint16_t *snes_render_wide_n(const snes_t *s, int n, int *pad, int *stride) {
    const ppu_t *p = n ? s->rppu2 : s->rppu;
    if (!p || p->ws_pad <= 0 || !p->ws_frame) return NULL;
    if (pad) *pad = p->ws_pad;
    if (stride) *stride = PPU_WS_STRIDE;
    return p->wfb + PPU_WS_MAX - p->ws_pad;
}

const uint16_t *snes_render_wide(const snes_t *s, int *pad, int *stride) {
    if (!s->rppu || s->rppu->ws_pad <= 0 || !s->rppu->ws_frame) return NULL;
    if (pad) *pad = s->rppu->ws_pad;
    if (stride) *stride = PPU_WS_STRIDE;
    return s->rppu->wfb + PPU_WS_MAX - s->rppu->ws_pad;
}

int snes_set_render_split(snes_t *s, int on) {
    if (!on) { free(s->rppu2); s->rppu2 = NULL; return 0; }
    if (!s->rppu) return -1;
    if (!s->rppu2) {
        s->rppu2 = (ppu_t *)malloc(sizeof *s->rppu2);
        if (!s->rppu2) return -1;
        memcpy(s->rppu2, s->rppu, sizeof *s->rppu2);   /* same state, same settings */
    }
    return 0;
}

void snes_render_job_split(snes_t *s, snes_render_job_t *job, snes_render_job_t *second, int split) {
    *second = *job;
    second->ppu = s->rppu2;
    job->line_hi = split;
    second->line_lo = split + 1;
}

void snes_render_resync(snes_t *s) {
    ppu_t *r[2] = { s->rppu, s->rppu2 };
    s->ppu.vram_dirty_gpu = ~0ULL;
    s->ppu.vram_dirty_rppu = ~0ULL;
    s->ppu.cgram_dirty_gpu = 0xFFFFu;
    for (int i = 0; i < 2; i++) {
        if (!r[i]) continue;
        memcpy(r[i], &s->ppu, sizeof *r[i]);
        r[i]->ws_pad = s->ws_pad;
        r[i]->win_dirty = 1;
        memset(r[i]->ws_ext, 0, sizeof r[i]->ws_ext);
    }
    if (s->rppu) s->ppu.vram_dirty_rppu = 0;
    s->plog_len[0] = s->plog_len[1] = 0;
    s->plog_frame_at[0] = s->plog_frame_at[1] = 0;
    s->gpu_can = 0;
    s->gpu_nbands = 0;
}

void snes_drop_render_log(snes_t *s) {
    int c = s->plog_cur;
    s->plog_len[c] = 0;
    s->plog_frame_at[c] = 0;
}

void snes_render_resync_fast(snes_t *s) {
    ppu_t *r[2] = { s->rppu, s->rppu2 };
    const ppu_t *src = &s->ppu;
    const size_t reg_off = offsetof(ppu_t, cgram);
    const size_t reg_len = offsetof(ppu_t, bright_lut) - reg_off;
    uint64_t dirty = src->vram_dirty_rppu;
    for (int i = 0; i < 2; i++) {
        ppu_t *dst = r[i];
        if (!dst) continue;
        memcpy((uint8_t *)dst + reg_off, (const uint8_t *)src + reg_off, reg_len);
        dst->ws_pad = s->ws_pad;
        dst->obj_dirty = 1;
        dst->win_dirty = 1;
        dst->ws_fill_bg = -1;
        dst->ws_frame = 0;
        memset(dst->ws_ext, 0, sizeof dst->ws_ext);
        uint64_t m = dirty;
        while (m) {
            int k = __builtin_ctzll(m);
            m &= m - 1;
            memcpy(&dst->vram[k * 512], &src->vram[k * 512], 512 * sizeof(uint16_t));
            memset(&dst->dirty2[k * 64], 1, 64);
            memset(&dst->dirty4[k * 32], 1, 32);
            memset(&dst->dirty8[k * 16], 1, 16);
        }
    }
    if (s->rppu) s->ppu.vram_dirty_rppu = 0;
    s->plog_len[0] = s->plog_len[1] = 0;
    s->plog_frame_at[0] = s->plog_frame_at[1] = 0;
}

/* GPU renderer memory snapshot.
 *
 * snes_run_frame() returns at the end of VBlank, after the game's NMI has
 * already uploaded VRAM/CGRAM/OAM for the *next* frame, while the GPU bands
 * hold this frame's registers. Drawing them together pairs frame N's scroll,
 * OBSEL, BG bases and layer enables with frame N+1's tiles, tilemaps,
 * palettes and sprite table: sprites jump around and menus flash for a frame
 * (GitHub issue #2). The snapshot keeps a copy of the three memories as they
 * were at the start of VBlank, i.e. what the visible lines showed (the GPU
 * path already refuses frames whose memory changes mid-display).
 *
 * Kept outside snes_t on purpose: snes_t's layout is part of the save-state
 * format. Only one machine at a time uses it (the 3DS app); the owner check
 * keeps any other instance on the live memories. ppu.vram_dirty_gpu and
 * ppu.cgram_dirty_gpu mean "written since the last snapshot" while it is on;
 * the masks reported to the GPU are the ones latched into the snapshot. */
typedef struct {
    const snes_t *owner;
    uint64_t vram_report;     /* snapshot blocks changed since the last take */
    uint16_t cgram_report;    /* snapshot palettes changed since the last take */
    uint16_t cgram[256];
    uint8_t  oam[544];
    uint16_t vram[0x8000];
} gpu_snap_t;
static gpu_snap_t *g_snap;

int snes_gpu_snapshot_enable(snes_t *s) {
    if (!s) return -1;
    if (g_snap && g_snap->owner == s) return 0;
    if (!g_snap) g_snap = (gpu_snap_t *)malloc(sizeof *g_snap);
    if (!g_snap) return -1;
    g_snap->owner = s;
    memcpy(g_snap->vram, s->ppu.vram, sizeof g_snap->vram);
    memcpy(g_snap->cgram, s->ppu.cgram, sizeof g_snap->cgram);
    memcpy(g_snap->oam, s->ppu.oam, sizeof g_snap->oam);
    g_snap->vram_report = ~0ULL;
    g_snap->cgram_report = 0xFFFFu;
    s->ppu.vram_dirty_gpu = 0;
    s->ppu.cgram_dirty_gpu = 0;
    return 0;
}

static inline gpu_snap_t *gpu_snap_of(const snes_t *s) {
    return (g_snap && g_snap->owner == s) ? g_snap : NULL;
}

/* Start of VBlank: latch what the visible lines just showed. */
static void gpu_snap_take(snes_t *s) {
    gpu_snap_t *g = gpu_snap_of(s);
    if (!g) return;
    uint64_t m = s->ppu.vram_dirty_gpu;
    g->vram_report |= m;
    while (m) {
        int k = __builtin_ctzll(m);
        m &= m - 1;
        memcpy(&g->vram[k * 512], &s->ppu.vram[k * 512], 512 * sizeof(uint16_t));
    }
    if (s->ppu.cgram_dirty_gpu) {
        memcpy(g->cgram, s->ppu.cgram, sizeof g->cgram);
        g->cgram_report |= s->ppu.cgram_dirty_gpu;
    }
    memcpy(g->oam, s->ppu.oam, sizeof g->oam);
    s->ppu.vram_dirty_gpu = 0;
    s->ppu.cgram_dirty_gpu = 0;
}

const uint8_t *snes_gpu_vram(const snes_t *s) {
    const gpu_snap_t *g = gpu_snap_of(s);
    return g ? (const uint8_t *)g->vram : (const uint8_t *)s->ppu.vram;
}
const uint16_t *snes_gpu_cgram(const snes_t *s) {
    const gpu_snap_t *g = gpu_snap_of(s);
    return g ? g->cgram : s->ppu.cgram;
}
const uint8_t *snes_gpu_oam(const snes_t *s) {
    const gpu_snap_t *g = gpu_snap_of(s);
    return g ? g->oam : s->ppu.oam;
}

void snes_take_gpu_frame(snes_t *s, snes_gpu_frame_t *out) {
    if (!s || !out) return;
    out->can_gpu = s->gpu_can && s->gpu_nbands > 0;
    out->vis_lines = s->gpu_vis_lines ? s->gpu_vis_lines : ppu_visible_lines(&s->ppu);
    out->ws_pad = (s->ws_pad > 0 && s->ppu.ws_frame) ? s->ws_pad : 0;
    out->nbands = s->gpu_nbands;
    if (s->gpu_nbands > 0)
        memcpy(out->bands, s->gpu_bands, (size_t)s->gpu_nbands * sizeof(snes_gpu_band_t));
    gpu_snap_t *g = gpu_snap_of(s);
    if (g) {
        out->vram_dirty_blocks = g->vram_report;
        out->cgram_dirty_pals = g->cgram_report;
        if (out->can_gpu) {
            g->vram_report = 0;
            g->cgram_report = 0;
        }
        return;
    }
    out->vram_dirty_blocks = s->ppu.vram_dirty_gpu;
    out->cgram_dirty_pals = s->ppu.cgram_dirty_gpu;
    if (out->can_gpu) {
        s->ppu.vram_dirty_gpu = 0;
        s->ppu.cgram_dirty_gpu = 0;
    }
}

int snes_gpu_ws_layer(const snes_t *s, int bg, int16_t *tc0_out, uint64_t *have_out,
                      const uint32_t **clear_out, const uint16_t (**entries_out)[32]) {
    if (!s || bg < 0 || bg > 2 || s->ws_pad <= 0 || !s->ppu.ws_frame) return 0;
    const ppu_ws_ext_t *e = &s->ppu.ws_ext[bg];
    if (tc0_out) *tc0_out = e->tc0;
    if (have_out) *have_out = e->have;
    if (clear_out) *clear_out = e->clear;
    if (entries_out) *entries_out = e->e;
    if (e->ok) return 1;
    if (e->wrap) return 2;
    return 0;
}

const uint16_t *snes_gpu_backdrops(const snes_t *s) {
    return s->ppu.gpu_backdrops;
}

const uint16_t *snes_render_framebuffer(const snes_t *s) {
    return s->rppu ? s->rppu->fb : s->ppu.fb;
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
static const uint8_t k_bpat_max[8] = {0, 1, 0, 1, 3, 1, 0, 1};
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

#ifdef SMRPG_DEBUG_HOOKS
#define DMA_PPU_HOOK(s_, reg_, val_) do { \
    if (__builtin_expect((s_)->ppu_write_hook != NULL, 0)) \
        (s_)->ppu_write_hook((s_), (s_)->vcounter, snes_hcounter_dot(s_), (reg_), (val_)); \
} while (0)
#define DMA_PPU_TICK_BYTE(s_) ((s_)->cpu.clock += 8)
#define DMA_PPU_TICK_CHUNK(s_, cnt_) ((void)0)
#else
#define DMA_PPU_HOOK(s_, reg_, val_) ((void)0)
#define DMA_PPU_TICK_BYTE(s_) ((void)0)
#define DMA_PPU_TICK_CHUNK(s_, cnt_) ((s_)->cpu.clock += 8 * (int64_t)(cnt_))
#endif

static void gp_dma(snes_t *s, uint8_t mask) {
    s->cpu.clock += 12;
    for (int n = 0; n < 8; n++) {
        if (!(mask & (1 << n))) continue;
        dma_chan_t *ch = &s->dma[n];
        s->cpu.clock += 8;
        uint8_t mode = ch->dmap & 7;
        int step = (ch->dmap & 0x08) ? 0 : ((ch->dmap & 0x10) ? -1 : 1);
        int fast_ppu = !(ch->dmap & 0x80) && step >= 0 &&
                       ((uint32_t)ch->bbad + k_bpat_max[mode] < 0x40u);
        if (fast_ppu && s->deferred) {
            uint32_t total = ch->das ? (uint32_t)ch->das : 0x10000u;
            if (!plog_reserve(s, total)) fast_ppu = 0;
        }
        int i = 0;
        do {
            uint16_t a1t = ch->a1t;
            uint32_t a = ((uint32_t)ch->a1b << 16) | a1t;
            const uint8_t *src_page = fast_ppu ? s->cpu.rpage[a >> 12] : NULL;
            if (src_page) {
                uint32_t rem = ch->das ? (uint32_t)ch->das : 0x10000u;
                uint32_t chunk = rem;
                if (step == 1) {
                    uint32_t page_rem = 0x1000u - (a1t & 0xFFFu);
                    if (chunk > page_rem) chunk = page_rem;
                }
                const uint8_t *src = src_page + (a1t & 0xFFFu);
                ppu_t *ppu = &s->ppu;
                int c = s->plog_cur;
                uint32_t *plog = s->deferred ? s->plog[c] : NULL;
                uint32_t plen = s->deferred ? s->plog_len[c] : 0;

                if (mode == 0 || mode == 2 || mode == 6) {
                    uint8_t reg0 = ch->bbad;
                    uint32_t tag0 = PLOG(PLOG_WRITE, reg0, 0);
                    if (step == 0) {
                        uint8_t fv = *src;
                        uint32_t fe = tag0 | fv;
                        if (plog) {
                            for (uint32_t k = 0; k < chunk; k++) {
                                DMA_PPU_HOOK(s, reg0, fv);
                                ppu_write(ppu, reg0, fv);
                                plog[plen++] = fe;
                                DMA_PPU_TICK_BYTE(s);
                            }
                        } else {
                            for (uint32_t k = 0; k < chunk; k++) {
                                DMA_PPU_HOOK(s, reg0, fv);
                                ppu_write(ppu, reg0, fv);
                                DMA_PPU_TICK_BYTE(s);
                            }
                        }
                    } else if (plog) {
                        for (uint32_t k = 0; k < chunk; k++) {
                            uint8_t v = src[k];
                            DMA_PPU_HOOK(s, reg0, v);
                            ppu_write(ppu, reg0, v);
                            plog[plen++] = tag0 | v;
                            DMA_PPU_TICK_BYTE(s);
                        }
                    } else {
                        for (uint32_t k = 0; k < chunk; k++) {
                            uint8_t v = src[k];
                            DMA_PPU_HOOK(s, reg0, v);
                            ppu_write(ppu, reg0, v);
                            DMA_PPU_TICK_BYTE(s);
                        }
                    }
                } else if (mode == 1 || mode == 5) {
                    uint8_t reg0 = ch->bbad, reg1 = (uint8_t)(ch->bbad + 1);
                    uint32_t tag0 = PLOG(PLOG_WRITE, reg0, 0);
                    uint32_t tag1 = PLOG(PLOG_WRITE, reg1, 0);
                    uint32_t k = 0;
                    if (step == 0) {
                        uint8_t fv = *src;
                        uint32_t fe0 = tag0 | fv, fe1 = tag1 | fv;
                        if ((i & 1) && k < chunk) {
                            DMA_PPU_HOOK(s, reg1, fv);
                            ppu_write(ppu, reg1, fv);
                            if (plog) plog[plen++] = fe1;
                            DMA_PPU_TICK_BYTE(s);
                            k++;
                        }
                        if (plog) {
                            for (; k + 1 < chunk; k += 2) {
                                DMA_PPU_HOOK(s, reg0, fv);
                                ppu_write(ppu, reg0, fv);
                                plog[plen++] = fe0;
                                DMA_PPU_TICK_BYTE(s);
                                DMA_PPU_HOOK(s, reg1, fv);
                                ppu_write(ppu, reg1, fv);
                                plog[plen++] = fe1;
                                DMA_PPU_TICK_BYTE(s);
                            }
                        } else {
                            for (; k + 1 < chunk; k += 2) {
                                DMA_PPU_HOOK(s, reg0, fv);
                                ppu_write(ppu, reg0, fv);
                                DMA_PPU_TICK_BYTE(s);
                                DMA_PPU_HOOK(s, reg1, fv);
                                ppu_write(ppu, reg1, fv);
                                DMA_PPU_TICK_BYTE(s);
                            }
                        }
                        if (k < chunk) {
                            DMA_PPU_HOOK(s, reg0, fv);
                            ppu_write(ppu, reg0, fv);
                            if (plog) plog[plen++] = fe0;
                            DMA_PPU_TICK_BYTE(s);
                        }
                    } else {
                        if ((i & 1) && k < chunk) {
                            uint8_t v = src[k++];
                            DMA_PPU_HOOK(s, reg1, v);
                            ppu_write(ppu, reg1, v);
                            if (plog) plog[plen++] = tag1 | v;
                            DMA_PPU_TICK_BYTE(s);
                        }
                        if (plog) {
                            for (; k + 1 < chunk; k += 2) {
                                uint8_t v0 = src[k], v1 = src[k + 1];
                                DMA_PPU_HOOK(s, reg0, v0);
                                ppu_write(ppu, reg0, v0);
                                plog[plen++] = tag0 | v0;
                                DMA_PPU_TICK_BYTE(s);
                                DMA_PPU_HOOK(s, reg1, v1);
                                ppu_write(ppu, reg1, v1);
                                plog[plen++] = tag1 | v1;
                                DMA_PPU_TICK_BYTE(s);
                            }
                        } else {
                            for (; k + 1 < chunk; k += 2) {
                                uint8_t v0 = src[k], v1 = src[k + 1];
                                DMA_PPU_HOOK(s, reg0, v0);
                                ppu_write(ppu, reg0, v0);
                                DMA_PPU_TICK_BYTE(s);
                                DMA_PPU_HOOK(s, reg1, v1);
                                ppu_write(ppu, reg1, v1);
                                DMA_PPU_TICK_BYTE(s);
                            }
                        }
                        if (k < chunk) {
                            uint8_t v = src[k];
                            DMA_PPU_HOOK(s, reg0, v);
                            ppu_write(ppu, reg0, v);
                            if (plog) plog[plen++] = tag0 | v;
                            DMA_PPU_TICK_BYTE(s);
                        }
                    }
                } else {
                    for (uint32_t k = 0; k < chunk; k++) {
                        uint8_t reg = (uint8_t)(ch->bbad + k_bpat[mode][(i + (int)k) & 3]);
                        uint8_t v = step ? src[k] : *src;
                        DMA_PPU_HOOK(s, reg, v);
                        ppu_write(ppu, reg, v);
                        if (plog) plog[plen++] = PLOG(PLOG_WRITE, reg, v);
                        DMA_PPU_TICK_BYTE(s);
                    }
                }

                if (plog) s->plog_len[c] = plen;
                if (step) ch->a1t = (uint16_t)(a1t + chunk);
                ch->das = (uint16_t)((uint32_t)ch->das - chunk);
                DMA_PPU_TICK_CHUNK(s, chunk);
                i += (int)chunk;
                continue;
            }
            dma_transfer_byte(s, ch, a, (uint8_t)(ch->bbad + k_bpat[mode][i & 3]));
            ch->a1t = (uint16_t)(ch->a1t + step);
            ch->das--;
            s->cpu.clock += 8;
            i++;
        } while (ch->das != 0);
    }
}

#undef DMA_PPU_HOOK
#undef DMA_PPU_TICK_BYTE
#undef DMA_PPU_TICK_CHUNK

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
        return ppu_do_read(s, reg);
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
        ppu_do_write(s, reg, v);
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

static void hv_irq_schedule(snes_t *s, int line_start);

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
        hv_irq_schedule(s, 0);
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
    case 0x4207: s->htime = (uint16_t)((s->htime & 0x100) | v); hv_irq_schedule(s, 0); return;
    case 0x4208: s->htime = (uint16_t)((s->htime & 0x0FF) | ((v & 1) << 8)); hv_irq_schedule(s, 0); return;
    case 0x4209: s->vtime = (uint16_t)((s->vtime & 0x100) | v); hv_irq_schedule(s, 0); return;
    case 0x420A: s->vtime = (uint16_t)((s->vtime & 0x0FF) | ((v & 1) << 8)); hv_irq_schedule(s, 0); return;
    case 0x420B: if (v) { sa1_catch_up(s, s->cpu.clock); gp_dma(s, v); } return;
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
        if (off >= 0x2200 && off < 0x2400) { sa1_catch_up(s, s->cpu.clock); return sa1_cpu_read(s, addr); }
        if (off >= 0x4000 && off < 0x4400) {
            if (off < 0x4200) s->cpu.clock += 6;
            return cpuio_read(s, off);
        }
    }
    if (is_cpu_bwram(addr)) sa1_catch_up(s, s->cpu.clock);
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
        if (off >= 0x2200 && off < 0x2400) { sa1_catch_up(s, s->cpu.clock); sa1_cpu_write(s, addr, v); return; }
        if (off >= 0x4000 && off < 0x4400) {
            if (off < 0x4200) s->cpu.clock += 6;
            cpuio_write(s, off, v);
            return;
        }
    }
    if (is_cpu_bwram(addr)) {
        sa1_catch_up(s, s->cpu.clock);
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

/* Re-maps only what BMAPS / character conversion affect: the $6000-$7FFF
 * window in banks $00-$3F/$80-$BF and banks $40-$4F. During type-1
 * character conversion those reads must go through the slow path. */
void snes_map_cpu_window(snes_t *s) {
    cpu65816_t *c = &s->cpu;
    int bank, pg;
    if (s->watch_hook) { snes_map_cpu(s); return; }
    for (bank = 0; bank < 256; bank++) {
        if (bank & 0x40) {
            if (bank > 0x4F) continue;
            for (pg = 0; pg < 16; pg++) {
                int i = (bank << 4) | pg;
                uint8_t *p = s->r.cc1_active ? NULL
                    : s->bwram + (((((uint32_t)bank << 16) | ((uint32_t)pg << 12)) & 0x3FFFF) & (s->bwram_size - 1));
                c->rpage[i] = c->wpage[i] = p;
            }
            continue;
        }
        for (pg = 6; pg < 8; pg++) {
            int i = (bank << 4) | pg;
            uint32_t o = (((uint32_t)(s->r.bmaps & 0x1F) << 13) | ((uint32_t)(pg & 1) << 12)) & (s->bwram_size - 1);
            uint8_t *p = s->r.cc1_active ? NULL : s->bwram + o;
            c->rpage[i] = c->wpage[i] = p;
        }
    }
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
                    cost = 6 | CPU_SHARED;
                } else if (pg == 4 || pg == 5) {
                    cost = 6;
                } else if (pg == 6 || pg == 7) {
                    cost |= CPU_SHARED;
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
                cost |= CPU_SHARED;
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

static void hv_irq_schedule(snes_t *s, int line_start) {
    s->hv_irq_time = -1;
    uint8_t mode = (s->nmitimen >> 4) & 3;
    if (!mode) return;
    if ((mode & 2) && s->vtime != s->vcounter) return;
    int64_t h = (mode & 1) ? (int64_t)s->htime * 4 + 14 : 10;
    int64_t t = s->line_base + h;
    if (!line_start && t < s->cpu.clock) {
        /* Already past the point on a mid-line register write; skip. At
         * scanline start we keep `t` even if the previous line's last
         * instruction slightly overshot h=10..14 so V-IRQ/H=0 IRQ is not
         * dropped. */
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

/* The S-CPU is asleep (WAI or an idle poll) with nothing to wake it: run
 * the SA-1 alone, slice by slice, until the S-CPU gets an interrupt or
 * `end` is reached. If the SA-1 is idle too, nothing can change before
 * `end`, so both jump there. */
static inline int cpu_asleep(const cpu65816_t *c) { return cpu_sleeping(c); }

/* The S-CPU is asleep (WAI or an idle poll): run the SA-1 alone until the
 * S-CPU would wake (the SA-1 core checks that every 32 master clocks) or
 * `end`. If the SA-1 idles too, nothing can change before `end`. */
static void run_sa1_while_cpu_sleeps(snes_t *s, int64_t end) {
    if (s->r.sa1_resb || s->r.sa1_rdyb) {
        if (s->sa1.clock < end) s->sa1.clock = end;
    } else if (s->sa1.clock < end) {
        s->sa1.wake_watch = &s->cpu;
        /* A virtually spinning S-CPU is checked once per loop period: it
         * resumes at the start of the iteration the change fell into, so
         * finer checks wouldn't change where it resumes. */
        s->sa1.wake_poll = s->cpu.spin_period ? s->cpu.spin_period : 0;
        cpu_run(&s->sa1, end);
        s->sa1.wake_watch = NULL;
        s->sa1.wake_poll = 0;
    }
    if (s->sa1.clock > s->cpu.clock) s->cpu.clock = s->sa1.clock < end ? s->sa1.clock : end;
}

static void run_until(snes_t *s, int64_t t) {
    while (s->cpu.clock < t) {
        if (cpu_asleep(&s->cpu)) {
            int64_t end = t;
            if (s->hv_irq_time >= 0 && s->hv_irq_time < end) end = s->hv_irq_time;
            if (end > s->cpu.clock) {
                if (s->sa1.clock < s->cpu.clock) sa1_run(s, s->cpu.clock);
                run_sa1_while_cpu_sleeps(s, end);
            }
            if (s->cpu.spin_period && !cpu_asleep(&s->cpu)) {
                /* Woken from virtual spinning: resume at the start of the
                 * loop iteration the spinning CPU would be in now, so its
                 * next poll happens when it would have. */
                int64_t now = s->sa1.clock < end ? s->sa1.clock : end;
                int64_t k = (now - s->cpu.spin_t0) / s->cpu.spin_period;
                if (k < 0) k = 0;
                s->cpu.clock = s->cpu.spin_t0 + k * s->cpu.spin_period;
                s->cpu.spin_period = 0;
            } else if (s->cpu.clock < end) s->cpu.clock = end;
            if (s->hv_irq_time >= 0 && s->cpu.clock >= s->hv_irq_time) hv_irq_fire(s);
            continue;
        }
        s->cpu.spin_period = 0;
        int64_t end = s->cpu.clock + SYNC_SLICE;
        if (end > t) end = t;
        if (s->hv_irq_time >= 0 && s->hv_irq_time < end) {
            end = s->hv_irq_time;
            if (end <= s->cpu.clock) {
                hv_irq_fire(s);
                continue;
            }
        }
        cpu_run_slice(&s->cpu, end);
        if (s->hv_irq_time >= 0 && s->cpu.clock >= s->hv_irq_time) hv_irq_fire(s);
        /* Same as sa1_run(s, s->cpu.clock), without the call chain. */
        if (cpu_asleep(&s->sa1)) s->sa1.clock = s->cpu.clock;   /* nothing to do */
        else if (s->sa1.clock < s->cpu.clock) {
            if (s->r.sa1_resb || s->r.sa1_rdyb) s->sa1.clock = s->cpu.clock;
            else cpu_run_slice(&s->sa1, s->cpu.clock);
        }
    }
}

void snes_set_profile_clock(snes_t *s, uint64_t (*tick)(void)) {
    s->prof_tick = tick;
    memset(&s->prof, 0, sizeof s->prof);
    s->prof_cpu_insns0 = s->cpu.insns;
    s->prof_sa1_insns0 = s->sa1.insns;
}

void snes_profile(snes_t *s, snes_profile_t *out) {
    *out = s->prof;
    out->cpu_insns = (uint32_t)(s->cpu.insns - s->prof_cpu_insns0);
    out->sa1_insns = (uint32_t)(s->sa1.insns - s->prof_sa1_insns0);
    memset(&s->prof, 0, sizeof s->prof);
    s->prof_cpu_insns0 = s->cpu.insns;
    s->prof_sa1_insns0 = s->sa1.insns;
}

static void run_frame_inner(snes_t *s);

void snes_run_frame(snes_t *s) {
    if (s->prof_tick) {
        uint64_t t0 = s->prof_tick();
        run_frame_inner(s);
        s->prof.frame += s->prof_tick() - t0;
        s->prof.frames++;
    } else {
        run_frame_inner(s);
    }
}

static void gpu_record_line(snes_t *s, int line, int *seen_active) {
    ppu_t *p = &s->ppu;
    p->gpu_backdrops[line - 1] = p->cgram[0];
    if (!s->gpu_can) return;

    int blank = (p->inidisp & 0x80) || ((p->inidisp & 0x0F) == 0);
    if (*seen_active && p->frame_mem_mut) {
        s->gpu_can = 0;
        return;
    }
    if (!blank) {
        if (!*seen_active) {
            *seen_active = 1;
            p->frame_mem_mut = 0;
        }
        if ((p->bgmode & 7) > 1 ||
            (p->setini & 0x09) ||
            ((p->mosaic & 0xF0) && (p->mosaic & (p->tm | p->ts) & 0x0F))) {
            s->gpu_can = 0;
            return;
        }
    }

    snes_gpu_band_t cur;
    memset(&cur, 0, sizeof cur);
    if (blank) {
        cur.inidisp = 0x80;
    } else {
        cur.inidisp = p->inidisp;
        cur.obsel   = p->obsel;
        cur.bgmode  = p->bgmode;
        for (int i = 0; i < 4; i++) {
            cur.bgsc[i] = p->bgsc[i];
            cur.hofs[i] = (uint16_t)(p->hofs[i] & 0x3FFu);
            cur.vofs[i] = (uint16_t)(p->vofs[i] & 0x3FFu);
            cur.wh[i]   = p->wh[i];
        }
        cur.bgnba[0] = p->bgnba[0];
        cur.bgnba[1] = p->bgnba[1];
        cur.tm       = p->tm;
        cur.ts       = p->ts;
        cur.tmw      = p->tmw;
        cur.tsw      = p->tsw;
        cur.w12sel   = p->w12sel;
        cur.w34sel   = p->w34sel;
        cur.wobjsel  = p->wobjsel;
        cur.wbglog   = p->wbglog;
        cur.wobjlog  = p->wobjlog;
        cur.cgwsel   = p->cgwsel;
        cur.cgadsub  = p->cgadsub;
        cur.fixed_color = p->fixed_color;
    }

    const size_t cmp_off = offsetof(snes_gpu_band_t, inidisp);
    if (s->gpu_nbands > 0 &&
        memcmp((const uint8_t *)&s->gpu_bands[s->gpu_nbands - 1] + cmp_off,
               (const uint8_t *)&cur + cmp_off, sizeof(cur) - cmp_off) == 0) {
        s->gpu_bands[s->gpu_nbands - 1].y1 = (uint16_t)line;
    } else if (s->gpu_nbands < SNES_GPU_MAX_BANDS) {
        cur.y0 = cur.y1 = (uint16_t)line;
        s->gpu_bands[s->gpu_nbands++] = cur;
    } else {
        s->gpu_can = 0;
    }
}

static void run_frame_inner(snes_t *s) {
    int vis = ppu_visible_lines(&s->ppu);
    int seen_active = 0;
    s->frame_base = s->cpu.clock;
    for (int line = 0; line < LINES_PER_FRAME; line++) {
        s->vcounter = line;
        s->line_base = s->frame_base + (int64_t)line * MASTER_PER_LINE;
        if (line == 0) {
            s->in_vblank = 0;
            s->rdnmi_flag = 0;
            ppu_frame_start(&s->ppu);
            if (s->deferred) {
                s->plog_frame_at[s->plog_cur] = s->plog_len[s->plog_cur];
                plog_push(s, PLOG(PLOG_FRAME, 0, 0));
            }
            if (s->ws_pad > 0) ws_capture(s);
            else s->ppu.ws_frame = 0;
            s->gpu_can = 1;
            s->gpu_nbands = 0;
            s->gpu_vis_lines = vis;
            s->ppu.frame_mem_mut = 0;
            hdma_init(s);
        }
        if (line >= 1 && line <= vis) {
            gpu_record_line(s, line, &seen_active);
            if (s->deferred) {
                plog_push(s, PLOG(PLOG_LINE, line >> 8, line & 0xFF));
            } else if (s->prof_tick) {
                uint64_t t0 = s->prof_tick();
                ppu_render_line(&s->ppu, line);
                s->prof.ppu += s->prof_tick() - t0;
            } else {
                ppu_render_line(&s->ppu, line);
            }
        }
        if (line == vis + 1) {
            s->in_vblank = 1;
            s->rdnmi_flag = 1;
            gpu_snap_take(s);
            ppu_vblank_start(&s->ppu);
            if (s->deferred) plog_push(s, PLOG(PLOG_VBLANK, 0, 0));
            if (s->nmitimen & 0x80) s->cpu.nmi_pending = 1;
            if (s->nmitimen & 0x01) {
                autojoy_read(s);
                s->autojoy_busy_lines = 3;
            }
        } else if (s->autojoy_busy_lines > 0) {
            s->autojoy_busy_lines--;
        }
        hv_irq_schedule(s, 1);
        if (s->cpu.waiting == 2) { s->cpu.waiting = 0; s->cpu.spin_period = 0; }
        run_until(s, s->line_base + HDMA_H);
        if (line <= vis) hdma_run(s);
        if (s->cpu.waiting == 2) { s->cpu.waiting = 0; s->cpu.spin_period = 0; }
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
    s->cpu.is_scpu = 1;
    s->cpu.excl_lo = s->wram;
    s->cpu.excl_hi = s->wram + sizeof s->wram;
    cpu_init(&s->cpu);
    s->cpu.sync_hook = cpu_sync_hook;
    sa1_init(s);
    s->bwram_size = 0x2000;
    return s;
}

void snes_destroy(snes_t *s) {
    if (!s) return;
    if (g_snap && g_snap->owner == s) {
        free(g_snap);
        g_snap = NULL;
    }
    free(s->rppu);
    free(s->rppu2);
    free(s->plog[0]);
    free(s->plog[1]);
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
    /* Translated SA-1 code, if a module made from this ROM is linked. */
    s->sa1.native_on = cpu_native_init(s->rom, s->rom_size) > 0;
    return 0;
}

__attribute__((weak)) void cpu_native_set_tier(int tier);

void snes_set_native(snes_t *s, int on) {
    if (on > 0 && cpu_native_set_tier) cpu_native_set_tier(on);
    s->sa1.native_on = (uint8_t)(on > 0 && cpu_native_bitmaps != NULL);
}

int snes_native_available(void) {
    return cpu_native_bitmaps != NULL;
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
    s->gpu_can = 0;
    s->gpu_nbands = 0;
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
const uint8_t *snes_iram(const snes_t *s) { return s->iram; }
const uint16_t *snes_cgram(const snes_t *s) { return s->ppu.cgram; }
const uint8_t *snes_oam(const snes_t *s) { return s->ppu.oam; }
uint8_t snes_obsel(const snes_t *s) { return s->ppu.obsel; }
uint8_t snes_bgmode(const snes_t *s) { return s->ppu.bgmode; }
uint64_t snes_frame_count(const snes_t *s) { return s->frames; }

static uint32_t fnv_bytes(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

void snes_state_checksums(const snes_t *s, uint32_t *wram, uint32_t *vram, uint32_t *bwram) {
    *wram = fnv_bytes(s->wram, sizeof s->wram);
    *vram = fnv_bytes((const uint8_t *)s->ppu.vram, sizeof s->ppu.vram);
    *bwram = fnv_bytes(s->bwram, s->bwram_size);
}
