/* Top-screen video: RGB565 picture from render.c -> PICA200 texture -> quad.
 *
 * Pipeline per frame:
 *   1. render.c converts the SNES picture (256 or, in widescreen, 320 px
 *      wide) to RGB565 in linear memory, 512 px stride
 *   2. GX_DisplayTransfer (linear -> tiled) into a 512x256 RGB565 texture
 *   3. citro2d draws it on the 400x240 top screen: 4:3 (256 -> 320 px wide),
 *      stretched (400), or 1:1 centred. A widescreen picture (320 px) is
 *      400x240 in the scaled modes. The scaled modes go through a 2x
 *      nearest prescale and a bilinear downscale.
 */
#ifndef SMRPG_PLATFORM_VIDEO_H
#define SMRPG_PLATFORM_VIDEO_H

#include <stdbool.h>
#include <stdint.h>
#include <citro2d.h>

#define VIDEO_TEX_W 512   /* stride of the pictures video_upload_rgb565 takes */
#define VIDEO_TEX_H 256

bool video_init(void);
void video_fini(void);

/* Picture: `width` x `lines` RGB565 in linear memory, VIDEO_TEX_W stride,
 * VIDEO_TEX_W x VIDEO_TEX_H allocated. */
void video_upload_rgb565(const uint16_t *rgb565_linear, int width, int lines);

/* Present an already-rendered VIDEO_TEX_W x VIDEO_TEX_H VRAM texture (e.g.
 * from gpu_ppu) directly without a display-transfer upload. */
void video_use_tex(C3D_Tex *tex, int width, int lines);
void video_use_stereo_tex(C3D_Tex *left_tex, C3D_Tex *right_tex, int width, int lines);

typedef enum {
    VIDEO_SCALE_4_3,
    VIDEO_SCALE_STRETCH,
    VIDEO_SCALE_1_1,
    VIDEO_SCALE_COUNT
} video_scale_t;

video_scale_t video_scale(void);
const char *video_scale_name(video_scale_t m);

/* Queue GX clears for `top_left` (and `top_right` when `stereo` is true, plus
 * offscreen prescale targets in scaled modes) at the start of a frame before
 * any P3D commands are emitted. */
void video_clear_targets(C3D_RenderTarget *top_left, C3D_RenderTarget *top_right,
                         bool stereo, bool have_frame);

void video_draw(C3D_RenderTarget *top_left, C3D_RenderTarget *top_right,
                float slider_3d, bool mode7_tilt, bool have_frame);

#endif
