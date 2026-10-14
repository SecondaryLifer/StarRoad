/* PPU render worker.
 *
 * On a New 3DS the core runs in deferred-render mode: snes_run_frame()
 * records the frame's PPU command log on core 0, and a worker thread on
 * core 2 replays it into the render PPU and converts the picture to RGB565
 * while core 0 already emulates the next frame (one frame of latency).
 * Without core 2 everything runs inline on the calling thread.
 */
#ifndef SMRPG_PLATFORM_RENDER_H
#define SMRPG_PLATFORM_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include "core/snes.h"

/* Starts the worker if possible. Returns true when threaded. */
bool render_init(snes_t *s);
void render_fini(void);

/* Call once after each snes_run_frame(). Afterwards render_latest()
 * returns the newest finished frame (the previous one when threaded). */
void render_frame_done(snes_t *s);

/* Newest finished picture: 256 x lines RGB565, linear, 256 px stride, in
 * linear memory (ready for GX_DisplayTransfer). NULL before the first. */
const uint16_t *render_latest(int *lines);

/* Average worker time per frame in ms since the last call (0 inline). */
float render_worker_ms(void);

#endif
