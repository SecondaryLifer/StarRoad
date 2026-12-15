#include "savestate.h"
#include "dbg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define STATE_DIR "sdmc:/3ds/SuperMarioRPG"
#define SRAM_SLOTS_SIZE 0x2000   /* the game's own save slots, see save.c */

/* Frontend header in front of the core state: the SD card's file times
 * aren't reliable, so the save time is kept here. */
#define FILE_MAGIC 0x31535453u   /* "STS1" */
typedef struct {
    uint32_t magic;
    uint32_t reserved;
    int64_t  saved_at;           /* time(NULL) */
} file_header_t;

static state_info_t s_info[STATE_SLOTS];

static void slot_path(char *buf, size_t n, int slot, const char *ext) {
    snprintf(buf, n, STATE_DIR "/state%d.%s", slot + 1, ext);
}

void savestate_scan(void) {
    char path[64];
    for (int i = 0; i < STATE_SLOTS; i++) {
        file_header_t h;
        slot_path(path, sizeof path, i, "sav");
        FILE *f = fopen(path, "rb");
        s_info[i].exists = f && fread(&h, sizeof h, 1, f) == 1 && h.magic == FILE_MAGIC;
        s_info[i].when = s_info[i].exists ? (time_t)h.saved_at : 0;
        if (f) fclose(f);
    }
}

const state_info_t *savestate_info(int slot) {
    return (slot >= 0 && slot < STATE_SLOTS) ? &s_info[slot] : NULL;
}

bool savestate_save(snes_t *s, int slot) {
    if (slot < 0 || slot >= STATE_SLOTS) return false;
    size_t size = snes_state_size();
    uint8_t *buf = (uint8_t *)malloc(size);
    if (!buf) { dbg_log("[state] out of memory (%u bytes)", (unsigned)size); return false; }
    size_t n = snes_state_save(s, buf, size);

    char path[64], tmp[64];
    slot_path(path, sizeof path, slot, "sav");
    slot_path(tmp, sizeof tmp, slot, "tmp");
    mkdir("sdmc:/3ds", 0777);
    mkdir(STATE_DIR, 0777);
    bool ok = false;
    FILE *f = fopen(tmp, "wb");
    if (f) {
        file_header_t h = { FILE_MAGIC, 0, (int64_t)time(NULL) };
        ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(buf, 1, n, f) == n;
        if (fclose(f) != 0) ok = false;
    }
    free(buf);
    if (ok) {
        remove(path);                /* FS rename won't overwrite */
        ok = rename(tmp, path) == 0;
    } else {
        remove(tmp);
    }
    dbg_log("[state] save slot %d: %s (%u bytes, errno %d)", slot + 1, ok ? "ok" : "FAILED",
            (unsigned)n, ok ? 0 : errno);
    savestate_scan();
    return ok;
}

bool savestate_load(snes_t *s, int slot) {
    if (slot < 0 || slot >= STATE_SLOTS) return false;
    char path[64];
    slot_path(path, sizeof path, slot, "sav");
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t size = snes_state_size();
    uint8_t *buf = (uint8_t *)malloc(size);
    bool ok = false;
    file_header_t h;
    if (fread(&h, sizeof h, 1, f) != 1 || h.magic != FILE_MAGIC) {
        dbg_log("[state] load slot %d: not a state file", slot + 1);
    } else if (buf && fread(buf, 1, size, f) == size) {
        /* Keep the in-game save slots as they are now. */
        uint8_t *sram = snes_sram(s);
        size_t keep = snes_sram_size(s) < SRAM_SLOTS_SIZE ? snes_sram_size(s) : SRAM_SLOTS_SIZE;
        uint8_t *slots = (uint8_t *)malloc(keep);
        if (slots) memcpy(slots, sram, keep);
        int rc = snes_state_load(s, buf, size);
        if (slots) {
            memcpy(snes_sram(s), slots, keep);
            free(slots);
        }
        ok = rc == 0;
        dbg_log("[state] load slot %d: rc=%d", slot + 1, rc);
    } else {
        dbg_log("[state] load slot %d: short file or out of memory", slot + 1);
    }
    fclose(f);
    free(buf);
    return ok;
}
