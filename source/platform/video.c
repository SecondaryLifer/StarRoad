#include "video.h"
#include "dbg.h"

#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define TEX_W 256
#define TEX_H 256
#define SCREEN_TOP_W 400
#define SCREEN_TOP_H 240

static uint16_t *s_lut;          /* BGR555 -> RGB565, 32768 entries */
static uint16_t *s_linear;       /* TEX_W x TEX_H RGB565, linear memory */
static C3D_Tex   s_tex;
static bool      s_tex_ok;
static Tex3DS_SubTexture s_sub;
static int       s_lines = 224;

/* Scaled modes go through a 2x nearest-neighbour copy (s_big, 512 x 2*lines)
 * that is then sampled bilinearly down to the screen rect. Pixels stay sharp
 * and only the seams between SNES pixels get blended, so the uneven columns
 * of a plain 1.25x nearest scale don't show up. */
#define BIG_W 512
#define BIG_H 512
static C3D_Tex   s_big;
static C3D_RenderTarget *s_big_target;
static Tex3DS_SubTexture s_big_sub;

static video_scale_t s_scale = VIDEO_SCALE_4_3;

#define CFG_DIR  "sdmc:/3ds/SuperMarioRPG"
#define CFG_PATH CFG_DIR "/video.cfg"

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
    s_lut = (uint16_t *)malloc(32768 * sizeof(uint16_t));
    s_linear = (uint16_t *)linearAlloc(TEX_W * TEX_H * sizeof(uint16_t));
    if (!s_lut || !s_linear) {
        dbg_log("[video] alloc failed (lut=%p linear=%p)", (void *)s_lut, (void *)s_linear);
        return false;
    }
    for (unsigned c = 0; c < 32768; c++) {
        unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        unsigned g6 = (g << 1) | (g >> 4);
        s_lut[c] = (uint16_t)((r << 11) | (g6 << 5) | b);
    }
    memset(s_linear, 0, TEX_W * TEX_H * sizeof(uint16_t));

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

    FILE *f = fopen(CFG_PATH, "rb");
    if (f) {
        int c = fgetc(f);
        fclose(f);
        if (c >= 0 && c < VIDEO_SCALE_COUNT) s_scale = (video_scale_t)c;
    }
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
    if (s_linear) linearFree(s_linear);
    s_linear = NULL;
    free(s_lut);
    s_lut = NULL;
}

void video_upload(const uint16_t *fb, int lines) {
    if (!s_tex_ok || !fb) return;
    if (lines < 1) lines = 1;
    if (lines > SCREEN_TOP_H) lines = SCREEN_TOP_H;
    s_lines = lines;

    const uint16_t *lut = s_lut;
    const int n = TEX_W * lines;
    uint16_t *dst = s_linear;
    for (int i = 0; i < n; i += 4) {
        dst[i + 0] = lut[fb[i + 0] & 0x7FFF];
        dst[i + 1] = lut[fb[i + 1] & 0x7FFF];
        dst[i + 2] = lut[fb[i + 2] & 0x7FFF];
        dst[i + 3] = lut[fb[i + 3] & 0x7FFF];
    }
    GSPGPU_FlushDataCache(s_linear, TEX_W * TEX_H * sizeof(uint16_t));
    C3D_SyncDisplayTransfer((u32 *)s_linear, GX_BUFFER_DIM(TEX_W, TEX_H),
                            (u32 *)s_tex.data, GX_BUFFER_DIM(TEX_W, TEX_H),
                            TRANSFER_FLAGS);
}

void video_upload_rgb565(const uint16_t *src, int lines) {
    if (!s_tex_ok || !src) return;
    if (lines < 1) lines = 1;
    if (lines > SCREEN_TOP_H) lines = SCREEN_TOP_H;
    s_lines = lines;
    GSPGPU_FlushDataCache(src, TEX_W * TEX_H * sizeof(uint16_t));
    C3D_SyncDisplayTransfer((u32 *)src, GX_BUFFER_DIM(TEX_W, TEX_H),
                            (u32 *)s_tex.data, GX_BUFFER_DIM(TEX_W, TEX_H),
                            TRANSFER_FLAGS);
}

video_scale_t video_scale(void) { return s_scale; }

const char *video_scale_name(video_scale_t m) {
    switch (m) {
    case VIDEO_SCALE_4_3:     return "4:3";
    case VIDEO_SCALE_STRETCH: return "stretch";
    case VIDEO_SCALE_1_1:     return "1:1 pixels";
    default:                  return "?";
    }
}

void video_cycle_scale(void) {
    s_scale = (video_scale_t)((s_scale + 1) % VIDEO_SCALE_COUNT);
    mkdir("sdmc:/3ds", 0777);
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG_PATH, "wb");
    if (f) {
        fputc((int)s_scale, f);
        fclose(f);
    }
    dbg_log("[video] scale -> %s", video_scale_name(s_scale));
}

void video_draw(C3D_RenderTarget *top, bool have_frame) {
    if (!s_tex_ok || !have_frame) {
        C2D_TargetClear(top, C2D_Color32(0, 0, 0, 0xFF));
        C2D_SceneBegin(top);
        return;
    }
    s_sub.width  = TEX_W;
    s_sub.height = (u16)s_lines;
    s_sub.left   = 0.0f;
    s_sub.right  = 1.0f;
    s_sub.top    = 1.0f;
    s_sub.bottom = 1.0f - (float)s_lines / (float)TEX_H;
    C2D_Image img = { &s_tex, &s_sub };

    if (s_scale == VIDEO_SCALE_1_1 || !s_big_target) {
        C2D_TargetClear(top, C2D_Color32(0, 0, 0, 0xFF));
        C2D_SceneBegin(top);
        float x = (float)((SCREEN_TOP_W - TEX_W) / 2);       /* 72 */
        float y = (float)((SCREEN_TOP_H - s_lines) / 2);     /* 8 for 224, 0 for 239 */
        C2D_DrawImageAt(img, x, y, 0.5f, NULL, 1.0f, 1.0f);
        return;
    }

    /* Pass 1: 2x nearest into s_big. */
    C2D_TargetClear(s_big_target, C2D_Color32(0, 0, 0, 0xFF));
    C2D_SceneBegin(s_big_target);
    C2D_DrawImageAt(img, 0.0f, 0.0f, 0.5f, NULL, 2.0f, 2.0f);

    /* Pass 2: bilinear down to the screen rect. 224 lines fill the 240
     * line screen; 4:3 is the picture a TV showed (256x224 -> 320x240). */
    int big_h = 2 * s_lines;
    s_big_sub.width  = BIG_W;
    s_big_sub.height = (u16)big_h;
    s_big_sub.left   = 0.0f;
    s_big_sub.right  = 1.0f;
    s_big_sub.top    = 1.0f;
    s_big_sub.bottom = 1.0f - (float)big_h / (float)BIG_H;
    C2D_Image big = { &s_big, &s_big_sub };

    float w = (s_scale == VIDEO_SCALE_STRETCH) ? (float)SCREEN_TOP_W : 320.0f;
    C2D_DrawParams p = {
        .pos = { ((float)SCREEN_TOP_W - w) * 0.5f, 0.0f, w, (float)SCREEN_TOP_H },
        .center = { 0.0f, 0.0f },
        .depth = 0.5f,
        .angle = 0.0f,
    };
    C2D_TargetClear(top, C2D_Color32(0, 0, 0, 0xFF));
    C2D_SceneBegin(top);
    C2D_DrawImage(big, &p, NULL);
}
