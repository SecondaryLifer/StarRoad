/* User settings, kept in sdmc:/3ds/SuperMarioRPG/config.ini as key=value
 * lines. Changed from the bottom-screen settings page. */
#ifndef SMRPG_PLATFORM_SETTINGS_H
#define SMRPG_PLATFORM_SETTINGS_H

#include <stdbool.h>

typedef struct {
    int  scale;        /* video_scale_t */
    bool show_fps;     /* small FPS readout on the bottom screen */
} settings_t;

extern settings_t g_settings;

void settings_load(void);
void settings_save(void);

#endif
