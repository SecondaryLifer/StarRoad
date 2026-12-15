#include "romload.h"
#include "dbg.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* No-Intro "Super Mario RPG - Legend of the Seven Stars (USA)": 4 MB,
 * CRC32 1B8A0625 (headerless). Other versions differ in code and RAM
 * layout, which the bottom screen and widescreen rely on. */
#define ROM_SIZE  0x400000u
#define ROM_CRC32 0x1B8A0625u

static char s_source[300];

const char *rom_source(void) { return s_source; }

static uint32_t crc32(const uint8_t *p, size_t n) {
    static uint32_t table[256];
    if (!table[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

enum { CAND_MISSING, CAND_OK, CAND_WRONG };

/* Reads one file; strips a 512-byte copier header; checks size and CRC. */
static int try_file(const char *path, uint8_t **out, uint32_t *crc_out, long *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return CAND_MISSING;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    *size_out = sz;
    long skip = (sz % 1024 == 512) ? 512 : 0;
    if (sz - skip != (long)ROM_SIZE) {
        fclose(f);
        *crc_out = 0;
        return CAND_WRONG;
    }
    uint8_t *buf = (uint8_t *)malloc(ROM_SIZE);
    if (!buf) { fclose(f); return CAND_MISSING; }
    fseek(f, skip, SEEK_SET);
    /* Read in pieces: one huge FS request is slow and has upset real
     * hardware in other ports. */
    size_t got = 0;
    while (got < ROM_SIZE) {
        size_t n = ROM_SIZE - got > 0x40000 ? 0x40000 : ROM_SIZE - got;
        size_t r = fread(buf + got, 1, n, f);
        if (r == 0) break;
        got += r;
    }
    fclose(f);
    if (got != ROM_SIZE) { free(buf); return CAND_WRONG; }
    *crc_out = crc32(buf, ROM_SIZE);
    if (*crc_out != ROM_CRC32) { free(buf); return CAND_WRONG; }
    *out = buf;
    return CAND_OK;
}

static int has_rom_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".sfc") || !strcasecmp(dot, ".smc"));
}

uint8_t *rom_load(size_t *size, char *msg, size_t msg_len) {
    uint8_t *rom = NULL;
    uint32_t crc = 0;
    long fsize = 0;
    char wrong[300] = "";
    uint32_t wrong_crc = 0;
    long wrong_size = 0;

    /* Personal builds: the ROM inside the app. */
    if (try_file("romfs:/smrpg.sfc", &rom, &crc, &fsize) == CAND_OK) {
        snprintf(s_source, sizeof s_source, "built in");
        *size = ROM_SIZE;
        return rom;
    }

    /* Public builds: any .sfc/.smc in our SD folder (made here on first run
     * so players can find it). */
    mkdir("sdmc:/3ds", 0777);
    mkdir(ROM_DIR, 0777);
    DIR *d = opendir(ROM_DIR);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!has_rom_ext(e->d_name)) continue;
            char path[300];
            snprintf(path, sizeof path, ROM_DIR "/%s", e->d_name);
            int r = try_file(path, &rom, &crc, &fsize);
            if (r == CAND_OK) {
                closedir(d);
                snprintf(s_source, sizeof s_source, "%s", path);
                dbg_log("[rom] %s (crc %08lX)", path, (unsigned long)crc);
                *size = ROM_SIZE;
                return rom;
            }
            if (r == CAND_WRONG && !wrong[0]) {
                snprintf(wrong, sizeof wrong, "%s", e->d_name);
                wrong_crc = crc;
                wrong_size = fsize;
            }
        }
        closedir(d);
    }

    if (wrong[0]) {
        if (wrong_size % 1024 != 0 && wrong_size % 1024 != 512)
            snprintf(msg, msg_len, "\"%.40s\" is not a SNES ROM\n(%ld bytes).\nNeeded: Super Mario RPG (USA),\n4 MB .sfc or .smc.", wrong, wrong_size);
        else if (wrong_crc == 0)
            snprintf(msg, msg_len, "\"%.40s\" has the wrong size\n(%ld bytes, needs 4 MB).\nNeeded: Super Mario RPG (USA).", wrong, wrong_size);
        else
            snprintf(msg, msg_len, "\"%.40s\" is a different version\n(CRC32 %08lX).\nNeeded: Super Mario RPG (USA),\nCRC32 %08X.", wrong, (unsigned long)wrong_crc, ROM_CRC32);
        dbg_log("[rom] rejected %s (size %ld crc %08lX)", wrong, wrong_size, (unsigned long)wrong_crc);
    } else {
        snprintf(msg, msg_len, "No ROM found.\nCopy your Super Mario RPG (USA)\ndump (.sfc or .smc) to the SD card:\n/3ds/SuperMarioRPG/");
        dbg_log("[rom] none in " ROM_DIR);
    }
    return NULL;
}
