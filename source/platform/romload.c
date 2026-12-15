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

enum {
    CAND_MISSING = 0,
    CAND_NON_ROM,
    CAND_BAD_READ,
    CAND_BAD_SIZE,
    CAND_OTHER_GAME,
    CAND_OTHER_REGION,
    CAND_JP_REGION,
    CAND_MODIFIED,
    CAND_OK
};

static void format_size(long sz, char *out, size_t n) {
    if (sz < 1024 || (sz >= 4000000L && sz <= 4300000L))
        snprintf(out, n, "%ld bytes", sz);
    else if (sz < 1048576L)
        snprintf(out, n, "%ld KB", sz / 1024L);
    else
        snprintf(out, n, "%.1f MB", (double)sz / 1048576.0);
}

/* Reads one file; strips a 512-byte copier header; checks size, header and CRC. */
static int try_file(const char *path, uint8_t **out, uint32_t *crc_out, long *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return CAND_MISSING;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return CAND_BAD_READ; }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return CAND_BAD_READ; }
    *size_out = sz;
    *crc_out = 0;
    if (sz == 0 || (sz % 1024 != 0 && sz % 1024 != 512)) {
        fclose(f);
        return CAND_NON_ROM;
    }
    long skip = (sz % 1024 == 512) ? 512 : 0;
    if (sz - skip != (long)ROM_SIZE) {
        fclose(f);
        return CAND_BAD_SIZE;
    }
    uint8_t *buf = (uint8_t *)malloc(ROM_SIZE);
    if (!buf) { fclose(f); return CAND_MISSING; }
    if (skip && fseek(f, skip, SEEK_SET) != 0) {
        free(buf);
        fclose(f);
        return CAND_BAD_READ;
    }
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
    if (got != ROM_SIZE) { free(buf); return CAND_BAD_READ; }
    *crc_out = crc32(buf, ROM_SIZE);
    if (*crc_out == ROM_CRC32) {
        *out = buf;
        return CAND_OK;
    }
    /* Headerless SA-1 internal header at 0x7FC0: title + region byte. */
    int is_smrpg = memcmp(buf + 0x7FC0, "SUPER MARIO RPG", 15) == 0;
    uint8_t region = buf[0x7FD9];
    free(buf);
    if (!is_smrpg) return CAND_OTHER_GAME;
    if (region == 0x00) return CAND_JP_REGION;
    if (region != 0x01) return CAND_OTHER_REGION;
    return CAND_MODIFIED;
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
    int wrong_kind = CAND_MISSING;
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
            if (e->d_name[0] == '.' || !has_rom_ext(e->d_name)) continue;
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
            if (r > wrong_kind) {
                wrong_kind = r;
                snprintf(wrong, sizeof wrong, "%s", e->d_name);
                wrong_crc = crc;
                wrong_size = fsize;
            }
        }
        closedir(d);
    }

    if (wrong_kind != CAND_MISSING) {
        char sz_str[24];
        char detail[80];
        const char *reason;
        format_size(wrong_size, sz_str, sizeof sz_str);
        switch (wrong_kind) {
        case CAND_NON_ROM:
            reason = "Not a SNES ROM";
            snprintf(detail, sizeof detail, "\"%.24s\" (%s)", wrong, sz_str);
            break;
        case CAND_BAD_SIZE:
            reason = "Wrong file size";
            snprintf(detail, sizeof detail, "\"%.20s\" (%s, needs 4 MB)", wrong, sz_str);
            break;
        case CAND_BAD_READ:
            reason = "Could not read ROM file";
            snprintf(detail, sizeof detail, "\"%.28s\"", wrong);
            break;
        case CAND_OTHER_GAME:
            reason = "This is not Super Mario RPG";
            snprintf(detail, sizeof detail, "\"%.20s\" (CRC32 %08lX)", wrong, (unsigned long)wrong_crc);
            break;
        case CAND_JP_REGION:
            reason = "Japanese ROM is not supported";
            snprintf(detail, sizeof detail, "\"%.20s\" (needs USA version)", wrong);
            break;
        case CAND_OTHER_REGION:
            reason = "Only the USA ROM is supported";
            snprintf(detail, sizeof detail, "\"%.20s\" (CRC32 %08lX)", wrong, (unsigned long)wrong_crc);
            break;
        default:
            reason = "ROM is modified or damaged";
            snprintf(detail, sizeof detail, "CRC32 %08lX (needs %08X)", (unsigned long)wrong_crc, ROM_CRC32);
            break;
        }
        snprintf(msg, msg_len,
                 "%s\n"
                 "%s\n"
                 "\n"
                 "Put Super Mario RPG (USA) in:\n"
                 "/3ds/StarRoad/\n"
                 "Any file name (.sfc or .smc, 4 MB)\n"
                 "USA version (CRC32 %08X)",
                 reason, detail, ROM_CRC32);
        dbg_log("[rom] rejected %s (kind %d size %ld crc %08lX)",
                wrong, wrong_kind, wrong_size, (unsigned long)wrong_crc);
    } else {
        snprintf(msg, msg_len,
                 "No ROM found\n"
                 "\n"
                 "Put your own Super Mario RPG (USA)\n"
                 "ROM on the SD card in:\n"
                 "/3ds/StarRoad/\n"
                 "Any file name (.sfc or .smc, 4 MB)\n"
                 "USA version (CRC32 %08X)",
                 ROM_CRC32);
        dbg_log("[rom] none in " ROM_DIR);
    }
    return NULL;
}
