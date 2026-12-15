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
static C3D_Tex  *s_cur_tex[2] = { &s_tex, &s_tex };
static bool      s_tex_ok;
static Tex3DS_SubTexture s_sub;
static int       s_lines = 224;
static int       s_width = 256;

/* Scaled modes go through a 2x nearest-neighbour copy (s_big, 2*width x
 * 2*lines) that is then sampled bilinearly down to the screen rect. Pixels
 * stay sharp and only the seams between SNES pixels get blended, so the
 * uneven columns of a plain 1.25x nearest scale don't show up. 1024 wide
 * so a 320 px widescreen picture fits doubled. Two targets support left and
 * right eyes in stereoscopic 3D without mid-frame GX clear splits. */
#define BIG_W 1024
#define BIG_H 512
static C3D_Tex   s_big[2];
static bool      s_big_ok[2];
static C3D_RenderTarget *s_big_target[2];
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

    for (int e = 0; e < 2; e++) {
        s_big_ok[e] = C3D_TexInitVRAM(&s_big[e], BIG_W, BIG_H, GPU_RGB565);
        if (s_big_ok[e]) {
            C3D_TexSetFilter(&s_big[e], GPU_LINEAR, GPU_LINEAR);
            C3D_TexSetWrap(&s_big[e], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            s_big_target[e] = C3D_RenderTargetCreateFromTex(&s_big[e], GPU_TEXFACE_2D, 0, -1);
            if (!s_big_target[e]) {
                C3D_TexDelete(&s_big[e]);
                s_big_ok[e] = false;
            }
        }
    }
    if (!s_big_target[0]) dbg_log("[video] prescale target failed; scaled modes use 1:1");
    return true;
}

void video_fini(void) {
    for (int e = 0; e < 2; e++) {
        if (s_big_target[e]) {
            C3D_RenderTargetDelete(s_big_target[e]);
            s_big_target[e] = NULL;
        }
        if (s_big_ok[e]) {
            C3D_TexDelete(&s_big[e]);
            s_big_ok[e] = false;
        }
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
    s_cur_tex[0] = &s_tex;
    s_cur_tex[1] = &s_tex;
    GSPGPU_FlushDataCache(src, TEX_W * TEX_H * sizeof(uint16_t));
    C3D_SyncDisplayTransfer((u32 *)src, GX_BUFFER_DIM(TEX_W, TEX_H),
                            (u32 *)s_tex.data, GX_BUFFER_DIM(TEX_W, TEX_H),
                            TRANSFER_FLAGS);
}

void video_use_stereo_tex(C3D_Tex *left_tex, C3D_Tex *right_tex, int width, int lines) {
    if (!left_tex) return;
    if (lines < 1) lines = 1;
    if (lines > SCREEN_TOP_H) lines = SCREEN_TOP_H;
    if (width < 1) width = 1;
    if (width > TEX_W) width = TEX_W;
    s_lines = lines;
    s_width = width;
    s_cur_tex[0] = left_tex;
    s_cur_tex[1] = right_tex ? right_tex : left_tex;
}

void video_use_tex(C3D_Tex *tex, int width, int lines) {
    video_use_stereo_tex(tex, tex, width, lines);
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

void video_clear_targets(C3D_RenderTarget *top_left, C3D_RenderTarget *top_right,
                         bool stereo, bool have_frame) {
    /* RGBA8 opaque black on screen targets; 16-bit RGB565 black (0, NOT
     * 0x000000FF!) on `s_big_target` when a scaled mode will draw through it.
     * Queued at the start of the frame before any P3D commands so citro3d
     * never splits an active P3D command list mid-frame. */
    C3D_RenderTargetClear(top_left, C3D_CLEAR_ALL, 0x000000FFu, 0);
    if (stereo && top_right)
        C3D_RenderTargetClear(top_right, C3D_CLEAR_ALL, 0x000000FFu, 0);
    C3D_Tex *src_tex = s_cur_tex[0] ? s_cur_tex[0] : &s_tex;
    if ((!s_tex_ok && src_tex == &s_tex) || !have_frame) return;
    if (video_scale() != VIDEO_SCALE_1_1) {
        if (s_big_target[0])
            C3D_RenderTargetClear(s_big_target[0], C3D_CLEAR_COLOR, 0, 0);
        if (stereo && top_right && s_big_target[1])
            C3D_RenderTargetClear(s_big_target[1], C3D_CLEAR_COLOR, 0, 0);
    }
}

static void draw_eye(C3D_RenderTarget *screen_target, int eye, float eye_scale,
                     bool mode7_tilt, bool have_frame) {
    C3D_Tex *src_tex = s_cur_tex[eye] ? s_cur_tex[eye] : &s_tex;
    if ((!s_tex_ok && src_tex == &s_tex) || !have_frame) {
        C2D_SceneBegin(screen_target);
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
    C3D_RenderTarget *big_rt = s_big_target[eye];
    C3D_Tex *big_tex = &s_big[eye];
    if (!big_rt && eye == 1 && s_cur_tex[1] == s_cur_tex[0]) {
        /* Reuse eye 0's already-rendered prescale texture without re-drawing it. */
        big_rt = NULL;
        big_tex = s_big_target[0] ? &s_big[0] : NULL;
    }

    if (scale == VIDEO_SCALE_1_1 || (!big_rt && !big_tex)) {
        C2D_SceneBegin(screen_target);
        float base_x = (float)((SCREEN_TOP_W - s_width) / 2);
        float base_y = (float)((SCREEN_TOP_H - s_lines) / 2);
        if (!mode7_tilt || eye_scale == 0.0f) {
            C2D_DrawImageAt(img, base_x + eye_scale * 1.25f, base_y, 0.5f, NULL, 1.0f, 1.0f);
        } else {
            const int strips = 16;
            for (int i = 0; i < strips; i++) {
                int y0 = (i * s_lines) / strips;
                int y1 = ((i + 1) * s_lines) / strips;
                if (y1 <= y0) continue;
                float t = (float)i / (float)(strips - 1);
                float depth_px = 3.0f - 4.0f * t; /* +3 px horizon -> -1 px foreground */
                Tex3DS_SubTexture st = {
                    .width  = (u16)s_width,
                    .height = (u16)(y1 - y0),
                    .left   = 0.0f,
                    .right  = (float)s_width / (float)TEX_W,
                    .top    = 1.0f - (float)y0 / (float)TEX_H,
                    .bottom = 1.0f - (float)y1 / (float)TEX_H,
                };
                C2D_Image simg = { src_tex, &st };
                C2D_DrawImageAt(simg, base_x + eye_scale * depth_px,
                                base_y + (float)y0, 0.5f, NULL, 1.0f, 1.0f);
            }
        }
        return;
    }

    /* Pass 1: 2x nearest into s_big[eye] (skipped if sharing eye 0's prescale). */
    if (big_rt) {
        C2D_SceneBegin(big_rt);
        C2D_DrawImageAt(img, 0.0f, 0.0f, 0.5f, NULL, 2.0f, 2.0f);
    }

    /* Pass 2: bilinear down to the screen rect. */
    int big_w = 2 * s_width, big_h = 2 * s_lines;
    float w = (scale == VIDEO_SCALE_STRETCH) ? (float)SCREEN_TOP_W : (float)s_width * 1.25f;
    if (w > SCREEN_TOP_W) w = SCREEN_TOP_W;
    float base_x = ((float)SCREEN_TOP_W - w) * 0.5f;

    C2D_SceneBegin(screen_target);
    if (!mode7_tilt || eye_scale == 0.0f) {
        s_big_sub.width  = (u16)big_w;
        s_big_sub.height = (u16)big_h;
        s_big_sub.left   = 0.0f;
        s_big_sub.right  = (float)big_w / (float)BIG_W;
        s_big_sub.top    = 1.0f;
        s_big_sub.bottom = 1.0f - (float)big_h / (float)BIG_H;
        C2D_Image big = { big_tex, &s_big_sub };
        C2D_DrawParams p = {
            .pos = { base_x + eye_scale * 1.25f, 0.0f, w, (float)SCREEN_TOP_H },
            .center = { 0.0f, 0.0f },
            .depth = 0.5f,
            .angle = 0.0f,
        };
        C2D_DrawImage(big, &p, NULL);
    } else {
        const int strips = 16;
        for (int i = 0; i < strips; i++) {
            int by0 = (i * big_h) / strips;
            int by1 = ((i + 1) * big_h) / strips;
            float sy0 = ((float)i * (float)SCREEN_TOP_H) / (float)strips;
            float sy1 = ((float)(i + 1) * (float)SCREEN_TOP_H) / (float)strips;
            float t = (float)i / (float)(strips - 1);
            float depth_px = 3.0f - 4.0f * t;
            Tex3DS_SubTexture bst = {
                .width  = (u16)big_w,
                .height = (u16)(by1 - by0),
                .left   = 0.0f,
                .right  = (float)big_w / (float)BIG_W,
                .top    = 1.0f - (float)by0 / (float)BIG_H,
                .bottom = 1.0f - (float)by1 / (float)BIG_H,
            };
            C2D_Image sbig = { big_tex, &bst };
            C2D_DrawParams p = {
                .pos = { base_x + eye_scale * depth_px, sy0, w, sy1 - sy0 },
                .center = { 0.0f, 0.0f },
                .depth = 0.5f,
                .angle = 0.0f,
            };
            C2D_DrawImage(sbig, &p, NULL);
        }
    }
}

void video_draw(C3D_RenderTarget *top_left, C3D_RenderTarget *top_right,
                float slider_3d, bool mode7_tilt, bool have_frame) {
    bool stereo = (top_right != NULL) && (slider_3d > 0.01f);
    draw_eye(top_left, 0, stereo ? -slider_3d : 0.0f, mode7_tilt, have_frame);
    if (stereo)
        draw_eye(top_right, 1, slider_3d, mode7_tilt, have_frame);
}
