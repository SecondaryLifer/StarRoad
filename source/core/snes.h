/* SMRPG runtime -- top-level machine API.
 *
 * Portable C99, no platform headers: the same core builds for the 3DS
 * (devkitARM) and for the host test tools (gcc). Frontends only use this
 * header.
 *
 * Execution model: the S-CPU and the SA-1 run in an interpreter (cpu65816),
 * the PPU renders per scanline into a BGR555 framebuffer, the APU (SPC700 +
 * S-DSP) produces 32 kHz stereo. One snes_run_frame() call emulates one
 * NTSC frame (262 lines).
 */
#ifndef SMRPG_CORE_SNES_H
#define SMRPG_CORE_SNES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SNES joypad bits, in the layout of $4218/$4219 read as a 16-bit word. */
#define SNES_PAD_B      0x8000
#define SNES_PAD_Y      0x4000
#define SNES_PAD_SELECT 0x2000
#define SNES_PAD_START  0x1000
#define SNES_PAD_UP     0x0800
#define SNES_PAD_DOWN   0x0400
#define SNES_PAD_LEFT   0x0200
#define SNES_PAD_RIGHT  0x0100
#define SNES_PAD_A      0x0080
#define SNES_PAD_X      0x0040
#define SNES_PAD_L      0x0020
#define SNES_PAD_R      0x0010

#define SNES_FB_WIDTH  256
#define SNES_FB_HEIGHT 240   /* rows 0..238 used; 224 unless overscan */

typedef struct snes snes_t;

/* Allocates a machine (~0.5 MB plus the ROM copy). NULL on OOM. */
snes_t *snes_create(void);
void    snes_destroy(snes_t *s);

/* Copies the ROM (headerless .sfc). Returns 0 on success. */
int  snes_load_rom(snes_t *s, const uint8_t *rom, size_t size);
void snes_reset(snes_t *s);

/* Emulates one frame. */
void snes_run_frame(snes_t *s);

/* Pad state for port 0/1, SNES_PAD_* bits. Sampled at auto-joypad read. */
void snes_set_pad(snes_t *s, int port, uint16_t buttons);

/* Framebuffer: SNES_FB_WIDTH x SNES_FB_HEIGHT BGR555 pixels (bit 15 = 0),
 * brightness already applied. Valid after snes_run_frame. */
const uint16_t *snes_framebuffer(const snes_t *s);
int snes_visible_lines(const snes_t *s);   /* 224 or 239 */

/* Drains up to max_frames stereo frames (L,R interleaved int16) of 32 kHz
 * audio produced so far. Returns the number of frames written. */
int snes_read_audio(snes_t *s, int16_t *out, int max_frames);

/* Translated SA-1 code (tools/nativize.py): on by default when a module
 * generated from this ROM is linked. Off = pure interpreter. */
void snes_set_native(snes_t *s, int on);
int  snes_native_available(void);

/* Battery-backed BW-RAM (SMRPG's save memory). */
uint8_t *snes_sram(snes_t *s);
size_t   snes_sram_size(const snes_t *s);

/* Save states. snes_state_save() writes snes_state_size() bytes and returns
 * the count (0 if buf is too small). snes_state_load() returns 0 on
 * success, nonzero if the state is not from this build/ROM; on failure the
 * machine is unchanged. States are only portable between machines of the
 * same build (the layout is checked). With deferred rendering on, no
 * render job may be running during a load. */
size_t snes_state_size(void);
size_t snes_state_save(const snes_t *s, uint8_t *buf, size_t size);
int    snes_state_load(snes_t *s, const uint8_t *buf, size_t size);

/* Deferred rendering (to run the PPU on another core).
 *
 * When enabled, snes_run_frame() no longer renders: it records every PPU
 * register access and line boundary into a per-frame command log. After
 * the frame, snes_take_render_job() hands out that log (logs are double
 * buffered) and snes_render_job_run() replays it into a separate render PPU,
 * producing the exact same picture, possibly on another thread while the
 * machine emulates the next frame. Jobs must be run one at a time, in
 * order, and a job's log is reused by the frame after next, so the caller
 * must finish job N before calling snes_take_render_job() for frame N+1.
 *
 * Frame skipping: a caller that doesn't take a job at the end of a frame
 * lets the log grow across frames. The next job then covers all of them,
 * and render_from (set by snes_take_render_job) is the start of the last
 * frame: register traffic before it is replayed without drawing lines, so
 * only the newest frame is rendered. Setting render_from = len replays
 * the whole job without drawing anything. */
typedef struct {
    const uint32_t *log;
    uint32_t        len;
    uint32_t        render_from;
    void           *ppu;
    int             line_lo, line_hi;   /* draw only these lines (1..239) */
} snes_render_job_t;
int  snes_set_deferred_render(snes_t *s, int on);   /* 0 = ok */
void snes_take_render_job(snes_t *s, snes_render_job_t *job);
void snes_render_job_run(const snes_render_job_t *job);
const uint16_t *snes_render_framebuffer(const snes_t *s);

/* Split rendering: a second render PPU so two threads can draw one frame,
 * each its own range of lines. snes_render_job_split() turns a job from
 * snes_take_render_job() into two (first lines 1..split, second
 * split+1..239); both replay the whole log, so they may run concurrently.
 * The *_n accessors read PPU 0 or 1 (rows each drew). */
int  snes_set_render_split(snes_t *s, int on);    /* 0 = ok */
void snes_render_job_split(snes_t *s, snes_render_job_t *job, snes_render_job_t *second, int split);
const uint16_t *snes_render_framebuffer_n(const snes_t *s, int n);
const uint16_t *snes_render_wide_n(const snes_t *s, int n, int *pad, int *stride);
/* Drops both logs and copies the live PPU into the render PPU (no job may
 * be running). Used after the machine state was replaced. */
void snes_render_resync(snes_t *s);

/* Widescreen (deferred rendering only): the render PPU draws `pad` extra
 * columns on each side (0 = off, max SNES_WS_MAX). Emulation is not
 * affected. Call between jobs. snes_render_wide() returns the wide picture
 * of the last job (x = -pad at column 0, `*stride` pixels per row), or
 * NULL when widescreen is off or the frame isn't a field scene (no BG
 * layer matches the room map: battles, menus, world map, most cutscenes;
 * those frames are 4:3, use snes_render_framebuffer). Lines the PPU can't
 * widen (hi-res, mode 7, mosaic, offset-per-tile) have black sides. */
#define SNES_WS_MAX 64
int  snes_set_widescreen(snes_t *s, int pad);
const uint16_t *snes_render_wide(const snes_t *s, int *pad, int *stride);

/* Optional profiling: give the core a monotonic tick source and it
 * accumulates time spent in the PPU renderer and the APU (the rest of
 * snes_run_frame is CPU/bus work). snes_profile() returns totals in ticks
 * since the last call and resets them. */
typedef struct {
    uint64_t ppu, apu, frame;
    uint32_t frames;
    uint32_t cpu_insns, sa1_insns;
} snes_profile_t;
void snes_set_profile_clock(snes_t *s, uint64_t (*tick)(void));
void snes_profile(snes_t *s, snes_profile_t *out);

/* FNV-1a over WRAM, VRAM and BW-RAM, for comparing runs across builds
 * (replay traces). */
void snes_state_checksums(const snes_t *s, uint32_t *wram, uint32_t *vram, uint32_t *bwram);

/* Debug/test access. */
uint8_t       *snes_wram(snes_t *s);       /* 128 KB */
const uint8_t *snes_vram(const snes_t *s); /* 64 KB */
/* Read-only views of the CPU-side state, valid between snes_run_frame
 * calls (the deferred renderer works on its own copy). */
const uint8_t  *snes_iram(const snes_t *s);  /* SA-1 I-RAM, 2 KB at $3000 */
const uint16_t *snes_cgram(const snes_t *s); /* 256 BGR555 colours */
const uint8_t  *snes_oam(const snes_t *s);   /* 544 bytes */
uint8_t         snes_obsel(const snes_t *s); /* $2101 */
uint64_t       snes_frame_count(const snes_t *s);

#ifdef __cplusplus
}
#endif
#endif
