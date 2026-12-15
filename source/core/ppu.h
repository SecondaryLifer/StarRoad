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

/* Widescreen: up to PPU_WS_MAX extra columns on each side. The wide
 * picture is written to wfb (stride PPU_WS_STRIDE, screen x = 0 at column
 * PPU_WS_MAX), the normal 256 columns to fb as always. */
#define PPU_WS_MAX    64
#define PPU_WS_STRIDE (256 + 2 * PPU_WS_MAX)
/* Side-column tile table: unwrapped tile columns covering the widest line
 * plus one partial tile on each end. */
#define PPU_WS_COLS   (PPU_WS_STRIDE / 8 + 2)

/* Tiles for a BG layer's side columns, taken from the game's room map by
 * the CPU side (the SNES tilemap is only 256 pixels wide, so VRAM has
 * nothing beyond the screen). Indexed by unwrapped tile column
 * ((x + hofs) >> 3) - tc0 and tilemap row ((y + vofs) >> 3) & 31. */
typedef struct {
    int16_t  tc0;
    uint8_t  ok;                     /* tiles come from the room map */
    uint8_t  wrap;                   /* sides repeat VRAM (flat/parallax layer) */
    uint8_t  fill_col;               /* replay cursor */
    uint8_t  fill_row;
    uint64_t have;                   /* bit k: column k was sent */
    uint32_t clear[PPU_WS_COLS];     /* bit row: tile is outside the room */
    uint16_t e[PPU_WS_COLS][32];
} ppu_ws_ext_t;

typedef struct ppu {
    /* Output: BGR555, brightness applied. Row r = scanline r + 1. */
    uint16_t fb[256 * 240];
    uint16_t wfb[PPU_WS_STRIDE * 240];   /* only written while ws_pad > 0 */

    /* Memories (public for debug dumps / save states). */
    uint16_t vram[0x8000];  /* 64 KB, word addressed */
    uint16_t cgram[256];
    uint8_t  oam[544];

    int overscan;           /* SETINI bit 2: 239 visible lines */

    /* Widescreen side columns (0 = off, else 1..PPU_WS_MAX). A display
     * setting: only ever set on a render-only PPU, never on the one the
     * CPU talks to, so emulation is unaffected. */
    int ws_pad;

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
    /* OBJ line, index x + PPU_WS_MAX (x may be negative in widescreen).
     * [obj_x0, obj_x1) bounds all non-zero entries in line_obj_pri. */
    uint16_t line_obj_col[PPU_WS_STRIDE];
    uint8_t  line_obj_pri[PPU_WS_STRIDE];
    int16_t  obj_x0, obj_x1;
    uint8_t  line_win[256];  /* bit l set: inside window for layer l
                                (0-3 BG, 4 OBJ, 5 color window) */

    /* Per-sprite attributes decoded from OAM (+ OBSEL size), rebuilt only
     * after OAM/OBSEL writes (obj_dirty). */
    uint16_t obj_x[128];
    uint8_t  obj_y[128];
    uint8_t  obj_w[128], obj_h[128];
    uint8_t  obj_dirty;

    /* Window masks as 256-bit sets per layer (0-3 BG, 4 OBJ, 5 color),
     * recomputed only when a window register changes (win_dirty). */
    uint32_t win_mask[6][8];
    uint8_t  win_any;        /* bit l: layer l has a window enabled */
    uint8_t  win_dirty;
    uint8_t  tc_align_pad[2]; /* keep tc2/tc4/tc8 4-byte aligned */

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

    /* Widescreen extras (render PPU only; not part of save states). */
    ppu_ws_ext_t ws_ext[4];
    int      ws_fill_bg;             /* layer the next WSDATA goes to, -1 none */
    int      ws_frame;               /* this frame is drawn wide */
    uint32_t win_mask_ws[6][PPU_WS_STRIDE / 32];   /* x + PPU_WS_MAX */
    uint8_t  win_any_ws;

    /* Delta dirty masks and per-frame GPU tracking (after tc2: skipped by
     * save states and reset to all-dirty on init/reset/resync). */
    uint8_t  frame_mem_mut;          /* mid-frame OAM/VRAM/CGRAM[1..255] write flag */
    uint16_t cgram_dirty_gpu;
    uint64_t vram_dirty_gpu;
    uint64_t vram_dirty_rppu;
    uint16_t gpu_backdrops[240];
} ppu_t;

void    ppu_init(ppu_t *p);
void    ppu_reset(ppu_t *p);
void    ppu_write(ppu_t *p, uint8_t reg, uint8_t val);
uint8_t ppu_read(ppu_t *p, uint8_t reg, uint8_t open_bus);
void    ppu_latch_counters(ppu_t *p, uint16_t h, uint16_t v);
void    ppu_frame_start(ppu_t *p);
void    ppu_vblank_start(ppu_t *p);
void    ppu_render_line(ppu_t *p, int y);
/* A line another PPU copy draws: keep this copy's per-line state in step. */
void    ppu_skip_line(ppu_t *p, int y);

/* Widescreen side tiles (replayed from the render log). */
/* flags: bit 1 = room-map tiles follow, bit 0 = sides repeat VRAM. */
void    ppu_ws_begin(ppu_t *p, int bg, int tc0, int flags);
void    ppu_ws_column(ppu_t *p, int bg, int col);
void    ppu_ws_data(ppu_t *p, uint16_t entry, int clear);
int     ppu_visible_lines(const ppu_t *p);   /* 224 or 239 */

#endif
