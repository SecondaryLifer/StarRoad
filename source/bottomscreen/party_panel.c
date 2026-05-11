#include "party_panel.h"

#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>

static C2D_TextBuf s_static_buf;
static C2D_Text    s_title;
static C2D_Text    s_mario_line;
static C2D_Text    s_mallow_line;
static C2D_Text    s_geno_line;
static C2D_Text    s_footer;

static void make_text(C2D_Text *out, const char *str) {
    C2D_TextParse(out, s_static_buf, str);
    C2D_TextOptimize(out);
}

void party_panel_init(void) {
    s_static_buf = C2D_TextBufNew(512);
    make_text(&s_title,       "Party");
    make_text(&s_mario_line,  "Mario   HP 30/30  FP 5  Lv 2");
    make_text(&s_mallow_line, "Mallow  HP 24/24  FP 5  Lv 2");
    make_text(&s_geno_line,   "Geno    HP --     FP -  Lv -");
    make_text(&s_footer,      "M0 mockup -- no live data yet");
}

void party_panel_fini(void) {
    C2D_TextBufDelete(s_static_buf);
}

void party_panel_draw(C3D_RenderTarget *target) {
    static const u32 clear_colour = C2D_Color32(0x10, 0x10, 0x18, 0xFF);
    static const u32 white        = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    static const u32 dim          = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);

    C2D_TargetClear(target, clear_colour);
    C2D_SceneBegin(target);

    /* Title */
    C2D_DrawText(&s_title, C2D_WithColor, 10.0f, 6.0f, 0.5f, 0.7f, 0.7f, white);

    /* Party rows */
    C2D_DrawText(&s_mario_line,  C2D_WithColor, 10.0f, 40.0f,  0.5f, 0.5f, 0.5f, white);
    C2D_DrawText(&s_mallow_line, C2D_WithColor, 10.0f, 70.0f,  0.5f, 0.5f, 0.5f, white);
    C2D_DrawText(&s_geno_line,   C2D_WithColor, 10.0f, 100.0f, 0.5f, 0.5f, 0.5f, dim);

    /* Footer */
    C2D_DrawText(&s_footer, C2D_WithColor, 10.0f, 210.0f, 0.5f, 0.45f, 0.45f, dim);
}
