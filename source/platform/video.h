/* Top-screen video: SNES BGR555 framebuffer -> PICA200 texture -> quad.
 *
 * Pipeline per frame:
 *   1. BGR555 -> RGB565 through a 32K-entry LUT into a linear 256x256 buffer
 *   2. GX_DisplayTransfer (linear -> tiled, vertical flip) into a 256x256
 *      RGB565 texture
 *   3. citro2d draws the 256 x visible_lines sub-texture 1:1, centred on the
 *      400x240 top screen (224 lines -> x=72, y=8).
 */
#ifndef SMRPG_PLATFORM_VIDEO_H
#define SMRPG_PLATFORM_VIDEO_H

#include <stdbool.h>
#include <stdint.h>
#include <citro2d.h>

bool video_init(void);
void video_fini(void);

/* Convert + transfer. Call between C3D_FrameBegin and C3D_FrameEnd (the
 * transfer is then queued after the previous frame's draws). */
void video_upload(const uint16_t *fb_bgr555, int lines);

/* Transfer an already converted 256-wide RGB565 picture in linear memory
 * (see render.c). Same timing rules as video_upload. */
void video_upload_rgb565(const uint16_t *rgb565_linear, int lines);

/* Draw the last uploaded frame onto the (already begun) top-screen scene. */
void video_draw(void);

#endif
