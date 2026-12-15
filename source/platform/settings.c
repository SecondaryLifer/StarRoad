#include "settings.h"
#include "dbg.h"

#include <stdio.h>
#include <sys/stat.h>

#define CFG_DIR  "sdmc:/3ds/StarRoad"
#define CFG_PATH CFG_DIR "/config.ini"

settings_t g_settings = {
    .scale = 0, .show_fps = false,
    .frameskip = FRAMESKIP_AUTO, .ff_speed = 3, .ff_mode = FF_HOLD_ZR,
    .native = NATIVE_AUTO, .gpu_renderer = GPU_RENDER_AUTO,
};

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void settings_load(void) {
    FILE *f = fopen(CFG_PATH, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "scale=%d", &v) == 1) g_settings.scale = v;
        else if (sscanf(line, "show_fps=%d", &v) == 1) g_settings.show_fps = v != 0;
        else if (sscanf(line, "frameskip=%d", &v) == 1) g_settings.frameskip = clamp(v, FRAMESKIP_AUTO, FRAMESKIP_MAX);
        else if (sscanf(line, "ff_speed=%d", &v) == 1) g_settings.ff_speed = clamp(v, 2, 4);
        else if (sscanf(line, "ff_mode=%d", &v) == 1) g_settings.ff_mode = clamp(v, 0, FF_MODE_COUNT - 1);
        else if (sscanf(line, "widescreen=%d", &v) == 1) g_settings.widescreen = v != 0;
        else if (sscanf(line, "native=%d", &v) == 1) g_settings.native = clamp(v, NATIVE_OFF, NATIVE_AUTO);
        else if (sscanf(line, "gpu=%d", &v) == 1) g_settings.gpu_renderer = clamp(v, GPU_RENDER_OFF, GPU_RENDER_AUTO);
    }
    fclose(f);
    dbg_log("[settings] scale=%d show_fps=%d frameskip=%d ff=%dx mode=%d native=%d gpu=%d",
            g_settings.scale, g_settings.show_fps, g_settings.frameskip,
            g_settings.ff_speed, g_settings.ff_mode, g_settings.native,
            g_settings.gpu_renderer);
}

void settings_save(void) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG_PATH, "w");
    if (!f) { dbg_log("[settings] cannot write " CFG_PATH); return; }
    fprintf(f, "scale=%d\nshow_fps=%d\nframeskip=%d\nff_speed=%d\nff_mode=%d\nwidescreen=%d\nnative=%d\ngpu=%d\n",
            g_settings.scale, g_settings.show_fps ? 1 : 0, g_settings.frameskip,
            g_settings.ff_speed, g_settings.ff_mode, g_settings.widescreen ? 1 : 0,
            g_settings.native, g_settings.gpu_renderer);
    fclose(f);
}
