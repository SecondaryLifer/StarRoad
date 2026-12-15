#include "video.h"
#include "dbg.h"
#include "settings.h"

#include <3ds.h>
#include <citro3d.h>
#include <stdlib.h>
#include <string.h>

#define TEX_W VIDEO_TEX_W
#define TEX_H VIDEO_TEX_H
#define SCREEN_TOP_W 400
#define SCREEN_TOP_H 240

static C3D_Tex   s_tex;
static C3D_Tex  *s_cur_tex = &s_tex;
static bool      s_tex_ok;
static Tex3DS_SubTexture s_sub;
static int       s_lines = 224;
static int       s_width = 256;

/* Scaled modes go through a 2x nearest-neighbour copy (s_big, 2*width x
 * 2*lines) that is then sampled bilinearly down to the screen rect. Pixels
 * stay sharp and only the seams between SNES pixels get blended, so the
 * uneven columns of a plain 1.25x nearest scale don't show up. 1024 wide
 * so a 320 px widescreen picture fits doubled. */
#define BIG_W 1024
#define BIG_H 512
static C3D_Tex   s_big;
static C3D_RenderTarget *s_big_target;
static Tex3DS_SubTexture s_big_sub;


/* Linear -> tiled. Without FLIP_VERT the transfer engine lands linear row 0
 * at t = 1.0 (top of the texture, since PICA200 samples bottom-up), which
 * is what the sub-texture below expects. Verified in Azahar: FLIP_VERT(1)
 * shows the picture upside down. */
#define TRANSFER_FLAGS                                                  \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(1) |              \
     GX_TRANSFER_RAW_COPY(0) |                                          \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565) |                    \
     GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |                   \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

bool video_init(void) {
    s_tex_ok = C3D_TexInit(&s_tex, TEX_W, TEX_H, GPU_RGB565);
    if (!s_tex_ok) {
        dbg_log("[video] C3D_TexInit(%d x %d, RGB565) FAILED", TEX_W, TEX_H);
        return false;
    }
    C3D_TexSetFilter(&s_tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    memset(s_tex.data, 0, s_tex.size);
    GSPGPU_FlushDataCache(s_tex.data, s_tex.size);

    if (C3D_TexInitVRAM(&s_big, BIG_W, BIG_H, GPU_RGB565)) {
        C3D_TexSetFilter(&s_big, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&s_big, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        s_big_target = C3D_RenderTargetCreateFromTex(&s_big, GPU_TEXFACE_2D, 0, -1);
    }
    if (!s_big_target) dbg_log("[video] prescale target failed; scaled modes use 1:1");
    return true;
}

void video_fini(void) {
    if (s_big_target) {
        C3D_RenderTargetDelete(s_big_target);
        C3D_TexDelete(&s_big);
        s_big_target = NULL;
    }
    if (s_tex_ok) C3D_TexDelete(&s_tex);
    s_tex_ok = false;
}

void video_upload_rgb565(const uint16_t *src, int width, int lines) {
    if (!s_tex_ok || !src) return;
    if (lines < 1) lines = 1;
    if (lines > SCREEN_TOP_H) lines = SCREEN_TOP_H;
    if (width < 1) width = 1;
    if (width > TEX_W) width = TEX_W;
    s_lines = lines;
    s_width = width;
    s_cur_tex = &s_tex;
    GSPGPU_FlushDataCache(src, TEX_W * TEX_H * sizeof(uint16_t));
    C3D_SyncDisplayTransfer((u32 *)src, GX_BUFFER_DIM(TEX_W, TEX_H),
                            (u32 *)s_tex.data, GX_BUFFER_DIM(TEX_W, TEX_H),
                            TRANSFER_FLAGS);
}

void video_use_tex(C3D_Tex *tex, int width, int lines) {
    if (!tex) return;
    if (lines < 1) lines = 1;
    if (lines > SCREEN_TOP_H) lines = SCREEN_TOP_H;
    if (width < 1) width = 1;
    if (width > TEX_W) width = TEX_W;
    s_lines = lines;
    s_width = width;
    s_cur_tex = tex;
}

video_scale_t video_scale(void) {
    int m = g_settings.scale;
    return (m >= 0 && m < VIDEO_SCALE_COUNT) ? (video_scale_t)m : VIDEO_SCALE_4_3;
}

const char *video_scale_name(video_scale_t m) {
    switch (m) {
    case VIDEO_SCALE_4_3:     return "4:3";
    case VIDEO_SCALE_STRETCH: return "Stretch";
    case VIDEO_SCALE_1_1:     return "Pixel 1:1";
    default:                  return "?";
    }
}

void video_clear_targets(C3D_RenderTarget *top, bool have_frame) {
    /* RGBA8 opaque black on `top`; 16-bit RGB565 black (0, NOT 0x000000FF!)
     * on `s_big_target` when a scaled mode will draw through it. Queued at
     * the start of the frame before any P3D commands so citro3d never splits
     * an active P3D command list mid-frame. */
    C3D_RenderTargetClear(top, C3D_CLEAR_ALL, 0x000000FFu, 0);
    C3D_Tex *src_tex = s_cur_tex ? s_cur_tex : &s_tex;
    if (((!s_tex_ok && src_tex == &s_tex) || !have_frame)) return;
    if (video_scale() != VIDEO_SCALE_1_1 && s_big_target)
        C3D_RenderTargetClear(s_big_target, C3D_CLEAR_COLOR, 0, 0);
}

void video_draw(C3D_RenderTarget *top, bool have_frame) {
    C3D_Tex *src_tex = s_cur_tex ? s_cur_tex : &s_tex;
    if ((!s_tex_ok && src_tex == &s_tex) || !have_frame) {
        C2D_SceneBegin(top);
        return;
    }
    s_sub.width  = (u16)s_width;
    s_sub.height = (u16)s_lines;
    s_sub.left   = 0.0f;
    s_sub.right  = (float)s_width / (float)TEX_W;
    s_sub.top    = 1.0f;
    s_sub.bottom = 1.0f - (float)s_lines / (float)TEX_H;
    C2D_Image img = { src_tex, &s_sub };

    video_scale_t scale = video_scale();
    if (scale == VIDEO_SCALE_1_1 || !s_big_target) {
        C2D_SceneBegin(top);
        float x = (float)((SCREEN_TOP_W - s_width) / 2);      /* 72, or 40 wide */
        float y = (float)((SCREEN_TOP_H - s_lines) / 2);      /* 8 for 224, 0 for 239 */
        C2D_DrawImageAt(img, x, y, 0.5f, NULL, 1.0f, 1.0f);
        return;
    }

    /* Pass 1: 2x nearest into s_big. */
    C2D_SceneBegin(s_big_target);
    C2D_DrawImageAt(img, 0.0f, 0.0f, 0.5f, NULL, 2.0f, 2.0f);

    /* Pass 2: bilinear down to the screen rect. 224 lines fill the 240
     * line screen; 4:3 is the picture a TV showed (256x224 -> 320x240) and
     * a widescreen picture keeps that pixel shape (320x224 -> 400x240). */
    int big_w = 2 * s_width, big_h = 2 * s_lines;
    s_big_sub.width  = (u16)big_w;
    s_big_sub.height = (u16)big_h;
    s_big_sub.left   = 0.0f;
    s_big_sub.right  = (float)big_w / (float)BIG_W;
    s_big_sub.top    = 1.0f;
    s_big_sub.bottom = 1.0f - (float)big_h / (float)BIG_H;
    C2D_Image big = { &s_big, &s_big_sub };

    float w = (scale == VIDEO_SCALE_STRETCH) ? (float)SCREEN_TOP_W : (float)s_width * 1.25f;
    if (w > SCREEN_TOP_W) w = SCREEN_TOP_W;
    C2D_DrawParams p = {
        .pos = { ((float)SCREEN_TOP_W - w) * 0.5f, 0.0f, w, (float)SCREEN_TOP_H },
        .center = { 0.0f, 0.0f },
        .depth = 0.5f,
        .angle = 0.0f,
    };
    C2D_SceneBegin(top);
    C2D_DrawImage(big, &p, NULL);
}
