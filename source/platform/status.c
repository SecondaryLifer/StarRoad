#include "status.h"

#include <3ds.h>
#include <stdio.h>

static C2D_TextBuf s_buf;

void status_init(void) { s_buf = C2D_TextBufNew(1024); }
void status_fini(void) { C2D_TextBufDelete(s_buf); }

static void line(const char *str, float x, float y, float scale, u32 color) {
    C2D_Text t;
    C2D_TextParse(&t, s_buf, str);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.5f, scale, scale, color);
}

void status_draw(C3D_RenderTarget *bottom, const status_info_t *in) {
    const u32 bg    = C2D_Color32(0x10, 0x10, 0x18, 0xFF);
    const u32 white = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    const u32 dim   = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);
    const u32 red   = C2D_Color32(0xFF, 0x50, 0x50, 0xFF);
    char s[96];

    C2D_TextBufClear(s_buf);
    C2D_TargetClear(bottom, bg);
    C2D_SceneBegin(bottom);

    line("SMRPG 3DS", 10.0f, 6.0f, 0.7f, white);
    snprintf(s, sizeof s, "FPS %5.1f", (double)in->fps);
    line(s, 10.0f, 44.0f, 0.6f, white);
    snprintf(s, sizeof s, "emu %6.2f ms/frame", (double)in->emu_ms);
    line(s, 10.0f, 70.0f, 0.6f, white);
    snprintf(s, sizeof s, "frame %llu", (unsigned long long)in->frame);
    line(s, 10.0f, 96.0f, 0.6f, white);
    snprintf(s, sizeof s, "lines %d  pad %04X", in->lines, (unsigned)in->pad);
    line(s, 10.0f, 122.0f, 0.5f, dim);
    snprintf(s, sizeof s, "audio %s  underruns %u", in->audio_on ? "on" : "off",
             in->underruns);
    line(s, 10.0f, 142.0f, 0.5f, dim);
    snprintf(s, sizeof s, "saves written %u", in->saves);
    line(s, 10.0f, 162.0f, 0.5f, dim);
    if (in->error) line(in->error, 10.0f, 178.0f, 0.5f, red);
    snprintf(s, sizeof s, "screen %s  (tap to change)", in->scale ? in->scale : "?");
    line(s, 10.0f, 196.0f, 0.45f, dim);
    line("START+SELECT: exit", 10.0f, 214.0f, 0.45f, dim);
}
