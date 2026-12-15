/* User settings, kept in sdmc:/3ds/StarRoad/config.ini as key=value
 * lines. Changed from the bottom-screen settings page. Unknown keys are
 * ignored, so older and newer builds can share the file. */
#ifndef SMRPG_PLATFORM_SETTINGS_H
#define SMRPG_PLATFORM_SETTINGS_H

#include <stdbool.h>

typedef enum { FF_HOLD_ZR, FF_TOGGLE_ZR, FF_OFF, FF_MODE_COUNT } ff_mode_t;

#define FRAMESKIP_AUTO (-1)
#define FRAMESKIP_MAX  3

enum {
    NATIVE_OFF  = 0,
    NATIVE_FULL = 1,
    NATIVE_HOT  = 2,
    NATIVE_AUTO = 3,
};

enum {
    GPU_RENDER_OFF  = 0,
    GPU_RENDER_AUTO = 1,
};

typedef struct {
    int  scale;        /* video_scale_t */
    bool show_fps;     /* small FPS readout on the bottom screen */
    int  frameskip;    /* FRAMESKIP_AUTO, or 0..FRAMESKIP_MAX frames between drawn ones */
    int  ff_speed;     /* fast-forward: emulated frames per shown frame, 2..4 */
    int  ff_mode;      /* ff_mode_t */
    bool widescreen;   /* field scenes 320 px wide (battles/menus stay 4:3) */
    int  native;       /* NATIVE_OFF / NATIVE_FULL / NATIVE_HOT / NATIVE_AUTO */
    int  gpu_renderer; /* GPU_RENDER_OFF (software) / GPU_RENDER_AUTO (PICA200 GPU) */
} settings_t;

static inline int settings_resolve_native(int mode, bool new3ds) {
    if (mode == NATIVE_AUTO) return new3ds ? NATIVE_FULL : NATIVE_HOT;
    if (mode == NATIVE_FULL || mode == NATIVE_HOT) return mode;
    return NATIVE_OFF;
}

extern settings_t g_settings;

void settings_load(void);
void settings_save(void);

#endif
