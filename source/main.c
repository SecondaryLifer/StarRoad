/* SMRPG -> 3DS native port -- M0 splash entry point.
 *
 * Brings up citro3d + citro2d, shows a splash on the top screen, draws the
 * static party-panel mockup on the bottom screen, and exits cleanly when
 * the user presses START. Calls the generated stub function once at boot
 * solely to prove the transpiler output links into the binary.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>

#include "bottomscreen/party_panel.h"
#include "smrpg_generated.h"      /* from source/game/generated/ */
#include "cpu/cpu816.h"

static C2D_TextBuf  s_splash_buf;
static C2D_Text     s_splash_title;
static C2D_Text     s_splash_sub;
static C2D_Text     s_splash_hint;

static void splash_init(void) {
    s_splash_buf = C2D_TextBufNew(256);
    C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- M0");
    C2D_TextOptimize(&s_splash_title);
    C2D_TextParse(&s_splash_sub, s_splash_buf,
        "build pipeline live; nothing playable yet");
    C2D_TextOptimize(&s_splash_sub);
    C2D_TextParse(&s_splash_hint, s_splash_buf, "Press START to exit");
    C2D_TextOptimize(&s_splash_hint);
}

static void splash_fini(void) {
    C2D_TextBufDelete(s_splash_buf);
}

static void splash_draw(C3D_RenderTarget *top) {
    static const u32 bg    = C2D_Color32(0x08, 0x08, 0x10, 0xFF);
    static const u32 white = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    static const u32 dim   = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);

    C2D_TargetClear(top, bg);
    C2D_SceneBegin(top);

    C2D_DrawText(&s_splash_title, C2D_WithColor,  80.0f, 80.0f, 0.5f, 1.0f, 1.0f, white);
    C2D_DrawText(&s_splash_sub,   C2D_WithColor,  60.0f, 120.0f, 0.5f, 0.6f, 0.6f, white);
    C2D_DrawText(&s_splash_hint,  C2D_WithColor, 130.0f, 200.0f, 0.5f, 0.5f, 0.5f, dim);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();

    C3D_RenderTarget *top    = C2D_CreateScreenTarget(GFX_TOP,    GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    splash_init();
    party_panel_init();

    /* Call the generated stub once at boot -- purely a link-time proof. */
    cpu816_t cpu;
    cpu816_reset(&cpu);
    smrpg_first_generated_function(&cpu);

    while (aptMainLoop()) {
        hidScanInput();
        u32 kDown = hidKeysDown();
        if (kDown & KEY_START) break;

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        splash_draw(top);
        party_panel_draw(bottom);
        C3D_FrameEnd(0);
    }

    party_panel_fini();
    splash_fini();
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
