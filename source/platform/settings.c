#include "settings.h"
#include "dbg.h"

#include <stdio.h>
#include <sys/stat.h>

#define CFG_DIR  "sdmc:/3ds/SuperMarioRPG"
#define CFG_PATH CFG_DIR "/config.ini"

settings_t g_settings = { .scale = 0, .show_fps = false };

void settings_load(void) {
    FILE *f = fopen(CFG_PATH, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "scale=%d", &v) == 1) g_settings.scale = v;
        else if (sscanf(line, "show_fps=%d", &v) == 1) g_settings.show_fps = v != 0;
    }
    fclose(f);
    dbg_log("[settings] scale=%d show_fps=%d", g_settings.scale, g_settings.show_fps);
}

void settings_save(void) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG_PATH, "w");
    if (!f) { dbg_log("[settings] cannot write " CFG_PATH); return; }
    fprintf(f, "scale=%d\nshow_fps=%d\n", g_settings.scale, g_settings.show_fps ? 1 : 0);
    fclose(f);
}
