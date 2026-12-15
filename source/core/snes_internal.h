/* SMRPG runtime -- machine internals shared by snes.c and sa1.c. */
#ifndef SMRPG_CORE_SNES_INTERNAL_H
#define SMRPG_CORE_SNES_INTERNAL_H

#include "snes.h"
#include "cpu65816.h"
#include "ppu.h"
#include "apu.h"

#define MASTER_PER_LINE  1364
#define LINES_PER_FRAME  262
#define HDMA_H           1104   /* master-clock offset of the HDMA point */

#define BWRAM_ALLOC      0x40000  /* 256 KB address space, mirrored by size */

typedef struct {
    uint8_t  dmap, bbad, a1b, dasb, ntlr, unused;
    uint16_t a1t, das, a2a;
    uint8_t  hdma_do_transfer, hdma_terminated;
} dma_chan_t;

typedef struct {
    /* S-CPU side ($2200-$2202, $2220-$2229) */
    uint8_t  cpu_irqen, chdma_irqen;
    uint8_t  cpu_irqfl, chdma_irqfl;
    uint8_t  cxb, dxb, exb, fxb;
    uint8_t  bmaps, sbwe, siwp;
    /* SA-1 control (CCNT bits as written by the S-CPU) */
    uint8_t  sa1_irq, sa1_rdyb, sa1_resb, sa1_nmi, smeg;
    uint16_t crv, cnv, civ;
    /* SA-1 side ($2209-$220F) */
    uint8_t  cpu_irq, cpu_ivsw, cpu_nvsw, cmeg;
    uint16_t snv, siv;
    uint8_t  sa1_irqen, timer_irqen, dma_irqen, sa1_nmien;
    uint8_t  sa1_irqfl, timer_irqfl, dma_irqfl, sa1_nmifl;
    uint8_t  sa1_irqcl, timer_irqcl, dma_irqcl, sa1_nmicl;
    /* timer */
    uint8_t  tmc;
    uint16_t hcnt, vcnt;
    uint16_t hcr, vcr;             /* latched counters ($2302-$2305) */
    /* BW-RAM / I-RAM */
    uint8_t  bmap, cbwe, bwpa, ciwp;
    /* DMA */
    uint8_t  dcnt, cdma;
    uint32_t dsa, dda;
    uint16_t dtc;
    uint8_t  bbf;
    uint8_t  brf[16];
    uint8_t  cc1_active;           /* type-1 character conversion window */
    /* arithmetic */
    uint8_t  md, acm, overflow;
    uint16_t ma, mb;
    uint64_t mr;
    /* variable-length bit processing */
    uint8_t  hl, vb, vbit;
    uint32_t va;
} sa1_regs_t;

struct snes {
    cpu65816_t cpu;
    cpu65816_t sa1;
    ppu_t      ppu;
    apu_t      apu;

    uint8_t   *rom;
    uint32_t   rom_size;
    uint32_t   rom_mask;
    uint8_t    wram[0x20000];
    uint8_t    iram[0x1000];     /* 2 KB used; the upper half is a sink */
    uint8_t    bwram[BWRAM_ALLOC];
    uint32_t   bwram_size;       /* real size from the header */
    uint8_t    open_page[0x1000];/* sink for unmapped writes */

    /* timing */
    int64_t    frame_base;       /* master clock of the current frame start */
    int64_t    line_base;
    int        vcounter;
    uint64_t   frames;
    int        in_vblank;
    int        autojoy_busy_lines;

    /* S-CPU IO */
    uint8_t    nmitimen, wrio, wrmpya, wrdivb, memsel;
    uint16_t   wrdiv, rddiv, rdmpy, htime, vtime;
    uint8_t    rdnmi_flag, timeup_flag, hv_irq_line;
    int64_t    hv_irq_time;      /* absolute master clock of the pending H/V IRQ in this line, or -1 */
    uint16_t   pad[2];
    uint16_t   joy[4];
    uint8_t    joy_strobe;
    uint32_t   joy_serial[2];
    uint32_t   wram_addr;
    dma_chan_t dma[8];
    uint8_t    hdmaen;

    /* APU sync */
    int64_t    apu_clock;        /* master clock the APU has been run to */
    int64_t    apu_frac;

    sa1_regs_t r;

    /* Deferred rendering: double-buffered PPU command logs + render PPU. */
    int        deferred;
    ppu_t     *rppu;
    ppu_t     *rppu2;            /* second render PPU (split rendering) */
    uint32_t  *plog[2];
    uint32_t   plog_cap[2], plog_len[2];
    uint32_t   plog_frame_at[2];  /* index of the newest PLOG_FRAME */
    int        plog_cur;

    /* Widescreen (render-side only; see ws.c). */
    int        ws_pad;
    struct {
        int8_t   ml;              /* room-map layer matched to this BG, -1 none */
        int16_t  dx, dy;          /* world tile = unwrapped screen tile + d */
        uint32_t retry_at;        /* frame of the next search after a miss */
        uint8_t  fails;           /* searches in a row that found nothing */
        uint8_t  bgsc;            /* tilemap setup the state is for */
    } ws_cal[3];
    uint16_t   ws_room;           /* room id ($3030) the calibration is for */
    uint8_t    ws_wide;           /* current frames are shown wide */
    uint8_t    ws_good, ws_bad;   /* hysteresis counters */

    /* Profiling (optional). */
    uint64_t (*prof_tick)(void);
    snes_profile_t prof;
    uint64_t prof_cpu_insns0, prof_sa1_insns0;

    /* Debug: WRAM write watchpoint (host tools only). wram offset range
     * [watch_lo, watch_hi]; set via snes_debug_watch_wram(). */
    int32_t watch_lo, watch_hi;
    void (*watch_hook)(snes_t *s, uint32_t wram_off, uint8_t v);

    /* Debug: called for every PPU register write (host tools only). */
    void (*ppu_write_hook)(snes_t *s, int line, int dot, uint8_t reg, uint8_t v);

    /* Per-frame hardware GPU band summary (value-only, rebuilt every frame). */
    int             gpu_can;
    int             gpu_vis_lines;
    int             gpu_nbands;
    snes_gpu_band_t gpu_bands[SNES_GPU_MAX_BANDS];
};

/* Render log entries (snes.c, ws.c). */
enum { PLOG_WRITE = 0, PLOG_READ, PLOG_LINE, PLOG_FRAME, PLOG_VBLANK,
       PLOG_WSHDR, PLOG_WSCOL, PLOG_WSDATA };
#define PLOG(op, a, b) (((uint32_t)(op) << 24) | ((uint32_t)(a) << 8) | (uint32_t)(b))

/* snes.c */
void    snes_plog_push(snes_t *s, uint32_t e);

/* ws.c */
void    ws_capture(snes_t *s);
void    ws_reset(snes_t *s);

uint8_t snes_cpu_bus_peek(snes_t *s, uint32_t addr);   /* DMA A-bus read */
void    snes_cpu_bus_poke(snes_t *s, uint32_t addr, uint8_t v);
void    snes_update_cpu_irq(snes_t *s);
void    snes_map_cpu(snes_t *s);
void    snes_map_cpu_window(snes_t *s);   /* BMAPS changed: $6000-$7FFF only */
int     snes_hcounter_dot(snes_t *s);
void    snes_debug_watch_wram(snes_t *s, int32_t lo, int32_t hi);

/* sa1.c */
void    sa1_init(snes_t *s);
void    sa1_power(snes_t *s);
void    sa1_map(snes_t *s);
void    sa1_run(snes_t *s, int64_t until);
uint8_t sa1_cpu_read(snes_t *s, uint32_t addr);         /* S-CPU $2200-$23FF */
void    sa1_cpu_write(snes_t *s, uint32_t addr, uint8_t v);
uint8_t sa1_cc1_read(snes_t *s, uint32_t addr);         /* S-CPU BW-RAM read during CC1 */
int     sa1_cpu_irq_line(snes_t *s);
int     sa1_cpu_vector(snes_t *s, uint16_t addr, uint16_t *out);
uint32_t sa1_rom_offset(snes_t *s, uint32_t addr);      /* ROM byte offset for a bus address, or ~0 */

#endif
