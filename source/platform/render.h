/* PPU render worker and frame skipping.
 *
 * The core always runs in deferred-render mode: snes_run_frame() records
 * the frame's PPU command log, and the log is replayed into the render PPU
 * and converted to RGB565 separately.
 *
 *   New 3DS: a worker thread on core 2 does the replay while core 0
 *            emulates the next frame (one frame of latency).
 *   Old 3DS: the same worker on core 1, after asking APT for a share of
 *            that core (APT_SetAppCpuTimeLimit).
 *   Neither: the replay runs inline on the calling thread.
 *
 * Frames are skipped instead of waited for: while the worker is still busy
 * the log just keeps growing, and the next job renders only its newest
 * frame (snes_render_job_t.render_from). Skipping never changes emulation,
 * only which frames get drawn.
 */
#ifndef SMRPG_PLATFORM_RENDER_H
#define SMRPG_PLATFORM_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include "core/snes.h"

typedef enum {
    RENDER_INLINE,      /* no worker thread */
    RENDER_CORE1,       /* Old 3DS system core share */
    RENDER_CORE2,       /* New 3DS extra core */
    RENDER_CORE2_1,     /* New 3DS: core 2 and core 1 each draw part of the frame */
} render_mode_t;

/* Starts the worker if possible. */
render_mode_t render_init(snes_t *s);
void render_fini(void);
render_mode_t render_mode(void);
/* Core 1 share granted by APT in percent (RENDER_CORE1 only). */
int render_core1_percent(void);

/* Call once after each snes_run_frame() handled by the software renderer.
 * want_picture = false marks a frame that won't be shown anyway
 * (fast-forward), so it is never drawn. max_skip bounds how many frames in
 * a row may go undrawn when the renderer can't keep up (inline: the fixed
 * skip between drawn frames). */
void render_frame_done(snes_t *s, bool want_picture, int max_skip);

/* Call instead of render_frame_done() when the GPU PPU rendered (or skipped
 * during fast-forward) the frame. Doesn't wake the worker: when it is idle,
 * re-syncs the render PPU to the end of this frame and drops the log, so a
 * software fallback frame right after still has its whole log; while a job
 * is running the log is kept (bounded) instead. */
void render_notify_gpu_frame(snes_t *s, bool drawn);

/* Newest finished picture: width (256, or wider in widescreen) x lines
 * RGB565, VIDEO_TEX_W stride, in linear memory (ready for
 * GX_DisplayTransfer). NULL before the first, and NULL while the newest
 * picture is older than the last frame the GPU PPU drew. *seq (optional)
 * changes whenever a new picture is published. */
const uint16_t *render_latest(int *width, int *lines, uint32_t *seq);

/* Widescreen side columns (0 = off); waits for the worker to go idle. */
void render_set_widescreen(snes_t *s, int pad);

/* Wait for the worker to go idle, then re-sync the render PPU with the
 * live one (after loading a save state). */
void render_resync(snes_t *s);

/* Averages since the last call: worker ms per drawn frame (0 inline), and
 * drawn frames per emulated frame (1.0 = no skipping). */
float render_worker_ms(void);
float render_drawn_ratio(void);

#endif
