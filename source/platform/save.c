#include "save.h"
#include "dbg.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define SAVE_DIR  "sdmc:/3ds/SuperMarioRPG"
#define SAVE_PATH SAVE_DIR "/save.srm"
#define SAVE_TMP  SAVE_DIR "/save.srm.tmp"

static uint32_t s_written_sum;     /* checksum of the data on disk */
static uint32_t s_last_seen;       /* checksum seen at the previous check */
static int      s_stable;          /* consecutive checks with same sum */
static unsigned s_writes;

/* SMRPG keeps its four save slots in BW-RAM $0000-$1FFF; everything above
 * is scratch memory that changes every frame (measured over a full intro +
 * gameplay run: $0000-$1FFF never changed). Only changes in the slot area
 * trigger a write, so the SD card is touched when the player saves. The
 * whole BW-RAM is still written, like a normal emulator .srm. */
#define SAVE_SLOTS_SIZE 0x2000

static size_t watched_size(size_t size) {
    return size < SAVE_SLOTS_SIZE ? size : SAVE_SLOTS_SIZE;
}

static uint32_t fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

void save_load(snes_t *s) {
    uint8_t *sram = snes_sram(s);
    size_t size = snes_sram_size(s);
    if (!sram || size == 0) { dbg_log("[save] core has no SRAM"); return; }

    FILE *f = fopen(SAVE_PATH, "rb");
    if (f) {
        size_t got = fread(sram, 1, size, f);
        fclose(f);
        dbg_log("[save] loaded %u/%u bytes from " SAVE_PATH, (unsigned)got, (unsigned)size);
    } else {
        dbg_log("[save] no " SAVE_PATH " (fresh start)");
    }
    s_written_sum = s_last_seen = fnv1a(sram, watched_size(size));
    s_stable = 0;
}

static void write_now(snes_t *s, uint32_t sum) {
    const uint8_t *sram = snes_sram(s);
    size_t size = snes_sram_size(s);
    mkdir("sdmc:/3ds", 0777);
    mkdir(SAVE_DIR, 0777);
    FILE *f = fopen(SAVE_TMP, "wb");
    if (!f) { dbg_log("[save] fopen " SAVE_TMP " failed errno=%d", errno); return; }
    size_t put = fwrite(sram, 1, size, f);
    int cerr = fclose(f);
    if (put != size || cerr != 0) {
        dbg_log("[save] short write %u/%u", (unsigned)put, (unsigned)size);
        remove(SAVE_TMP);
        return;
    }
    remove(SAVE_PATH);                 /* FS rename won't overwrite */
    if (rename(SAVE_TMP, SAVE_PATH) != 0) {
        dbg_log("[save] rename failed errno=%d", errno);
        return;
    }
    s_written_sum = sum;
    s_writes++;
    dbg_log("[save] wrote %u bytes to " SAVE_PATH " (sum %08lx)", (unsigned)size,
            (unsigned long)sum);
}

void save_tick(snes_t *s, uint64_t frame) {
    if (frame % 60 != 0) return;
    uint8_t *sram = snes_sram(s);
    size_t size = snes_sram_size(s);
    if (!sram || size == 0) return;
    uint32_t sum = fnv1a(sram, watched_size(size));
    if (sum == s_last_seen) s_stable++;
    else s_stable = 0;
    s_last_seen = sum;
    if (sum != s_written_sum && s_stable >= 1) {   /* same sum on 2 checks */
        write_now(s, sum);
    }
}

void save_flush(snes_t *s) {
    uint8_t *sram = snes_sram(s);
    size_t size = snes_sram_size(s);
    if (!sram || size == 0) return;
    uint32_t sum = fnv1a(sram, watched_size(size));
    if (sum != s_written_sum) write_now(s, sum);
}

unsigned save_write_count(void) { return s_writes; }
