/* Bottom screen: party status (live from WRAM), settings, emulator info.
 * Pages are switched with the tab bar along the bottom edge (touch). */
#ifndef SMRPG_BOTTOMSCREEN_UI_H
#define SMRPG_BOTTOMSCREEN_UI_H

#include <stdint.h>
#include <citro2d.h>
#include "bottomscreen/game_state.h"

typedef struct {
    float    fps;
    float    emu_ms;          /* average ms per snes_run_frame, last second */
    uint64_t frame;
    int      lines;
    uint16_t pad;
    int      audio_on;
    unsigned underruns;
    unsigned saves;
    const char *error;        /* non-NULL: shown on every page (e.g. ROM missing) */
} ui_stats_t;

void ui_init(void);
void ui_fini(void);

/* A new touch (KEY_TOUCH went down) at bottom-screen pixel (x, y). */
void ui_tap(int x, int y);

void ui_draw(C3D_RenderTarget *bottom, const game_state_t *gs, const ui_stats_t *st);

#endif
