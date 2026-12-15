/* Bottom screen: party status (live from WRAM), items, save states,
 * settings, emulator info. Pages are switched with the tab bar along the
 * bottom edge (touch). */
#ifndef SMRPG_BOTTOMSCREEN_UI_H
#define SMRPG_BOTTOMSCREEN_UI_H

#include <stdbool.h>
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
    bool     new3ds;
    const char *render_mode;  /* where the PPU runs */
    float    worker_ms;       /* render worker ms per drawn frame */
    float    drawn_pct;       /* emulated frames that were drawn, % */
    float    speed_pct;       /* actual emulation speed %, 100 = real time */
    bool     gpu_active;      /* true when PICA200 GPU PPU rendered the picture */
    bool     fast_forward;
    bool     native_available;
    bool     native_active;
} ui_stats_t;

typedef enum { UI_ACT_NONE, UI_ACT_STATE_SAVE, UI_ACT_STATE_LOAD } ui_act_kind_t;
typedef struct {
    ui_act_kind_t kind;
    int slot;                 /* 0-based */
} ui_action_t;

void ui_init(void);
void ui_fini(void);

/* A new touch (KEY_TOUCH went down) at bottom-screen pixel (x, y). Some
 * taps ask the frontend to do something (save states). */
ui_action_t ui_tap(int x, int y);

/* Cycle bottom-screen tabs hands-free (e.g. +1 next, -1 previous). */
void ui_cycle_page(int delta);

/* Top screen when the game can't start (no/wrong ROM): what to do. */
void ui_draw_top_notice(C3D_RenderTarget *top, const char *error);

/* A short message shown at the bottom of the page for a couple of seconds. */
void ui_notify(const char *msg);

/* Queue GX clear for `bottom` at the start of a frame before any P3D draws. */
void ui_clear_target(C3D_RenderTarget *bottom);

void ui_draw(C3D_RenderTarget *bottom, const game_state_t *gs, const ui_stats_t *st);

#endif
