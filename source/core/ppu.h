/* SMRPG runtime -- software SNES PPU (S-PPU1 + S-PPU2).
 *
 * CONTRACT (used by snes.c; keep these signatures):
 *
 *   The machine calls ppu_write()/ppu_read() for every S-CPU access to
 *   $2100-$213F (reg = address & 0x3F). It calls ppu_render_line(y) for
 *   y = 1 .. visible_lines at the start of each visible scanline, AFTER the
 *   HDMA of the previous line has run, so register state seen by the
 *   renderer is the state for line y. Output row (y - 1) of fb.
 *
 *   ppu_frame_start() is called at V=0 and ppu_vblank_start() at the first
 *   line after the visible area (V=225 or 240).
 *
 *   ppu_latch_counters() is called by the machine when the counters must be
 *   latched (read of $2137, or WRIO $4201 bit 7 1->0); h is the dot (0-339),
 *   v the line (0-261).
 *
 * The struct is public so snes_t can embed it, but only ppu.c touches the
 * fields.
 */
#ifndef SMRPG_CORE_PPU_H
#define SMRPG_CORE_PPU_H

#include <stdint.h>

typedef struct ppu {
    /* Output: BGR555, brightness applied. Row r = scanline r + 1. */
    uint16_t fb[256 * 240];

    /* Memories (public for debug dumps / save states). */
    uint16_t vram[0x8000];  /* 64 KB, word addressed */
    uint16_t cgram[256];
    uint8_t  oam[544];

    int overscan;           /* SETINI bit 2: 239 visible lines */

    /* ---- internal state below: owned by ppu.c ---- */

    /* Display / BG registers */
    uint8_t  inidisp;       /* $2100 */
    uint8_t  obsel;         /* $2101 */
    uint8_t  bgmode;        /* $2105 */
    uint8_t  mosaic;        /* $2106 */
    uint8_t  bgsc[4];       /* $2107-$210A */
    uint8_t  bgnba[2];      /* $210B-$210C */
    uint16_t hofs[4];       /* 10-bit BG scroll */
    uint16_t vofs[4];
    uint8_t  bgofs_latch;   /* shared BGnxOFS write latch */
    uint8_t  m7_latch;      /* shared mode-7 write latch */

    /* VRAM port */
    uint8_t  vmain;         /* $2115 */
    uint16_t vmadd;         /* $2116/7 word address (pre-remap) */
    uint16_t vram_latch;    /* read prefetch buffer */

    /* Mode 7 (raw 16-bit register images; sign handling in ppu.c) */
    uint8_t  m7sel;
    uint16_t m7a, m7b, m7c, m7d, m7x, m7y, m7hofs, m7vofs;

    /* CGRAM port */
    uint8_t  cgadd;
    uint8_t  cg_ff;
    uint8_t  cg_latch;

    /* Windows / screens / color math */
    uint8_t  w12sel, w34sel, wobjsel;
    uint8_t  wh[4];
    uint8_t  wbglog, wobjlog;
    uint8_t  tm, ts, tmw, tsw;
    uint8_t  cgwsel, cgadsub;
    uint16_t fixed_color;   /* BGR555 from COLDATA */
    uint8_t  setini;

    /* OAM port */
    uint16_t oam_base;      /* OAMADD as byte address (word << 1), 10-bit */
    uint16_t oam_addr;      /* internal 10-bit byte address */
    uint8_t  oam_prio;      /* $2103 bit 7 */
    uint8_t  oam_first;     /* first (highest priority) sprite */
    uint8_t  oam_latch;

    /* Status / counters */
    uint8_t  ppu1_mdr, ppu2_mdr;
    uint16_t hcounter, vcounter;
    uint8_t  hc_ff, vc_ff;
    uint8_t  counter_latch;
    uint8_t  field;
    uint8_t  time_over, range_over;
    uint8_t  mos_vcounter;

    /* Static lookup tables (built by ppu_init) */
    uint8_t  bright_lut[16][32];
    uint8_t  ztab[7][5][5];  /* [prio-config][layer][pri] -> depth, 0 = none */

    /* Per-line scratch (BG buffers are 512 wide for hi-res modes 5/6).
     * pri: 0 = transparent, 1 = low, 2 = high (mode 7 BG1 always 1).
     * obj_pri: 0 = transparent, 1..4 = OBJ priority 0..3, | 0x80 if the
     * sprite palette is 4-7 (participates in color math). */
    uint16_t line_bg_col[4][512];
    uint8_t  line_bg_pri[4][512];
    uint16_t line_obj_col[256];
    uint8_t  line_obj_pri[256];
    uint8_t  line_win[256];  /* bit l set: inside window for layer l
                                (0-3 BG, 4 OBJ, 5 color window) */

    /* Per-sprite attributes decoded from OAM (+ OBSEL size), rebuilt only
     * after OAM/OBSEL writes (obj_dirty). */
    uint16_t obj_x[128];
    uint8_t  obj_w[128], obj_h[128];
    uint8_t  obj_dirty;

    /* Window masks as 256-bit sets per layer (0-3 BG, 4 OBJ, 5 color),
     * recomputed only when a window register changes (win_dirty). */
    uint32_t win_mask[6][8];
    uint8_t  win_any;        /* bit l: layer l has a window enabled */
    uint8_t  win_dirty;

    /* Decoded-tile caches: one byte per pixel, 64 bytes per 8x8 tile,
     * row-major, left pixel first. Index = VRAM word address >> 3/4/5.
     * A VRAM write marks the containing tile dirty in all three. */
    uint8_t  tc2[4096 * 64];
    uint8_t  tc4[2048 * 64];
    uint8_t  tc8[1024 * 64];
    uint8_t  dirty2[4096];
    uint8_t  dirty4[2048];
    uint8_t  dirty8[1024];
    /* Per decoded row: bit i set = pixel i (from the left) is opaque. */
    uint8_t  tm2[4096 * 8];
    uint8_t  tm4[2048 * 8];
    uint8_t  tm8[1024 * 8];
} ppu_t;

void    ppu_init(ppu_t *p);
void    ppu_reset(ppu_t *p);
void    ppu_write(ppu_t *p, uint8_t reg, uint8_t val);
uint8_t ppu_read(ppu_t *p, uint8_t reg, uint8_t open_bus);
void    ppu_latch_counters(ppu_t *p, uint16_t h, uint16_t v);
void    ppu_frame_start(ppu_t *p);
void    ppu_vblank_start(ppu_t *p);
void    ppu_render_line(ppu_t *p, int y);
int     ppu_visible_lines(const ppu_t *p);   /* 224 or 239 */

#endif
