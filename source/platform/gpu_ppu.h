/* Hardware PICA200 GPU SNES renderer (Modes 0 & 1 + OAM + windows + color math).
 *
 * Renders directly into a 512x256 GPU_RGB565 VRAM render target using a
 * cached 512x512 GPU_RGBA5551 Morton-tiled 8x8 character atlas in linear
 * FCRAM and an integer-attribute citro3d VBO quad batcher. Frames using
 * unsupported modes (Mode 7, offset-per-tile, hi-res, or complex sub-screen
 * blending) are declined cleanly before drawing so the frontend falls back
 * to the non-blocking software PPU for those frames.
 */
#ifndef SMRPG_PLATFORM_GPU_PPU_H
#define SMRPG_PLATFORM_GPU_PPU_H

#include <stdbool.h>
#include <stdint.h>
#include <citro3d.h>

#include "core/snes.h"

bool gpu_ppu_init(void);
void gpu_ppu_fini(void);

/* Mark all cached 8x8 atlas tiles stale (e.g. after loading a save state). */
void gpu_ppu_invalidate(void);

/* Accumulate dirty VRAM/CGRAM bitmasks from a snes_take_gpu_frame() call so
 * dirty tracking stays exact even across software-fallback frames. */
void gpu_ppu_note_dirty(uint64_t vram_dirty_blocks, uint16_t cgram_dirty_pals);

/* Read-only check whether `gf` (from snes_take_gpu_frame) can be rendered
 * accurately on PICA200. Safe to call before C3D_FrameBegin(). */
bool gpu_ppu_can_render(const snes_t *s, const snes_gpu_frame_t *gf);

/* Queue GX clear of the offscreen 512x256 RGBA8 + depth/stencil target.
 * Call right after C3D_FrameBegin() before any P3D draw commands so citro3d
 * does not split an active P3D command list mid-frame. */
void gpu_ppu_clear_target(void);

/* Updates dirty tiles in the Morton atlas and renders `gf` into the
 * offscreen 512x256 VRAM target. Must be called between C3D_FrameBegin()
 * (after gpu_ppu_clear_target()) and video_draw(). Restores citro2d GPU
 * state on exit. Returns the drawn picture width in *out_width (256, or
 * 256 + 2*ws_pad in widescreen) and visible height in *out_lines. */
bool gpu_ppu_render(const snes_t *s, const snes_gpu_frame_t *gf,
                    int *out_width, int *out_lines);

/* Offscreen 512x256 RGBA8 VRAM texture holding the last gpu_ppu_render(). */
C3D_Tex *gpu_ppu_tex(void);

#endif
