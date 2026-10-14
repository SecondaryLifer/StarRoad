/* Top-screen video: SNES BGR555 framebuffer -> PICA200 texture -> quad.
 *
 * Pipeline per frame:
 *   1. BGR555 -> RGB565 through a 32K-entry LUT into a linear 256x256 buffer
 *   2. GX_DisplayTransfer (linear -> tiled, vertical flip) into a 256x256
 *      RGB565 texture
 *   3. citro2d draws it on the 400x240 top screen: 4:3 (320x240), stretched
 *      (400x240) or 1:1 centred. The scaled modes go through a 2x nearest
 *      prescale and a bilinear downscale (see video.c).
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

typedef enum {
    VIDEO_SCALE_4_3,
    VIDEO_SCALE_STRETCH,
    VIDEO_SCALE_1_1,
    VIDEO_SCALE_COUNT
} video_scale_t;

video_scale_t video_scale(void);
const char *video_scale_name(video_scale_t m);
/* Next mode; saved to sdmc:/3ds/SuperMarioRPG/video.cfg. */
void video_cycle_scale(void);

/* Clear the top screen and draw the last uploaded frame. Leaves the top
 * screen as the current scene. */
void video_draw(C3D_RenderTarget *top, bool have_frame);

#endif
