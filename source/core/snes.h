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

/* Battery-backed BW-RAM (SMRPG's save memory). */
uint8_t *snes_sram(snes_t *s);
size_t   snes_sram_size(const snes_t *s);

/* Debug/test access. */
uint8_t       *snes_wram(snes_t *s);       /* 128 KB */
const uint8_t *snes_vram(const snes_t *s); /* 64 KB */
uint64_t       snes_frame_count(const snes_t *s);

#ifdef __cplusplus
}
#endif
#endif
