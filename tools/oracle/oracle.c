/* Reference oracle: a minimal headless libretro frontend.
 *
 * Runs a SNES libretro core (bsnes) on the user's ROM so the native port's
 * output can be compared against a known-good emulator, frame by frame.
 *
 *   oracle <core.so> <rom.sfc> [-n frames] [-o outdir] [-e every]
 *          [-i inputscript] [-m]
 *
 * -e N   dump frame_NNNNNN.ppm every N frames (and always the last frame)
 * -i F   input script: lines "<frame> <hexmask>", mask in the $4218 layout
 *        (SNES_PAD_* in source/core/snes.h); it holds until the next line
 * -m     also dump wram/vram/sram .bin files next to each dumped frame
 *
 * Only the handful of libretro symbols we need are declared here, so no
 * libretro.h is required.
 */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RETRO_ENVIRONMENT_GET_CAN_DUPE 3
#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY 9
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT 10
#define RETRO_ENVIRONMENT_GET_VARIABLE 15
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE 27
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY 31
#define RETRO_MEMORY_SAVE_RAM 0
#define RETRO_MEMORY_SYSTEM_RAM 2
#define RETRO_MEMORY_VIDEO_RAM 3
#define RETRO_DEVICE_JOYPAD 1

struct retro_game_info { const char *path; const void *data; size_t size; const char *meta; };
struct retro_variable { const char *key; const char *value; };
struct retro_log_callback { void (*log)(int level, const char *fmt, ...); };

typedef bool (*env_cb_t)(unsigned, void *);
typedef void (*video_cb_t)(const void *, unsigned, unsigned, size_t);
typedef void (*audio_cb_t)(int16_t, int16_t);
typedef size_t (*audio_batch_cb_t)(const int16_t *, size_t);
typedef void (*poll_cb_t)(void);
typedef int16_t (*state_cb_t)(unsigned, unsigned, unsigned, unsigned);

static unsigned s_pixfmt = 0; /* 0 = 0RGB1555, 1 = XRGB8888, 2 = RGB565 */
static uint8_t s_frame[512 * 512 * 3];
static unsigned s_fw, s_fh;
static uint16_t s_pad;
static FILE *s_audio_out;

static void log_cb(int level, const char *fmt, ...) {
    if (level < 2) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static bool env(unsigned cmd, void *data) {
    switch (cmd) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        s_pixfmt = *(const unsigned *)data;
        return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = ".";
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool *)data = true;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = log_cb;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE:
        ((struct retro_variable *)data)->value = NULL;
        return false;
    default:
        return false;
    }
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch) {
    if (!data) return; /* dupe: keep previous */
    s_fw = w; s_fh = h;
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *row = (const uint8_t *)data + y * pitch;
        for (unsigned x = 0; x < w; x++) {
            uint8_t *o = &s_frame[(y * w + x) * 3];
            if (s_pixfmt == 1) {
                uint32_t p = ((const uint32_t *)row)[x];
                o[0] = p >> 16; o[1] = p >> 8; o[2] = p;
            } else if (s_pixfmt == 2) {
                uint16_t p = ((const uint16_t *)row)[x];
                o[0] = ((p >> 11) & 31) << 3; o[1] = ((p >> 5) & 63) << 2; o[2] = (p & 31) << 3;
            } else {
                uint16_t p = ((const uint16_t *)row)[x];
                o[0] = ((p >> 10) & 31) << 3; o[1] = ((p >> 5) & 31) << 3; o[2] = (p & 31) << 3;
            }
        }
    }
}

static void audio(int16_t l, int16_t r) {
    if (s_audio_out) { int16_t s[2] = {l, r}; fwrite(s, 2, 2, s_audio_out); }
}
static size_t audio_batch(const int16_t *d, size_t n) {
    if (s_audio_out) fwrite(d, 4, n, s_audio_out);
    return n;
}
static void poll(void) {}
static int16_t state(unsigned port, unsigned dev, unsigned idx, unsigned id) {
    (void)idx;
    if (port != 0 || dev != RETRO_DEVICE_JOYPAD) return 0;
    if (id > 11) return 0;
    return (s_pad >> (15 - id)) & 1;   /* SNES_PAD_* ($4218) layout */
}

static void dump_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", s_fw, s_fh);
    fwrite(s_frame, 3, s_fw * s_fh, f);
    fclose(f);
}

static void dump_bin(const char *path, const void *p, size_t n) {
    if (!p || !n) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(p, 1, n, f);
    fclose(f);
}

#define SYM(name, type) __typeof__(type) name = (__typeof__(type))dlsym(core, #name); \
    if (!name) { fprintf(stderr, "missing %s\n", #name); return 1; }

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s core.so rom.sfc [-n frames] [-o dir] [-e every] [-i script] [-m] [-a audio.raw]\n", argv[0]);
        return 2;
    }
    long frames = 600, every = 0, start = 0;
    const char *outdir = ".", *script = NULL, *audio_path = NULL;
    int dump_mem = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outdir = argv[++i];
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) every = atol(argv[++i]);
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) script = argv[++i];
        else if (!strcmp(argv[i], "-a") && i + 1 < argc) audio_path = argv[++i];
        else if (!strcmp(argv[i], "-m")) dump_mem = 1;
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) start = atol(argv[++i]);
    }

    /* input script: up to 4096 (frame, mask) pairs */
    static long sf[4096]; static unsigned sm[4096]; int sn = 0;
    if (script) {
        FILE *f = fopen(script, "r");
        if (!f) { perror(script); return 1; }
        char line[256];
        while (sn < 4096 && fgets(line, sizeof line, f)) {
            if (line[0] == '#' || line[0] == '\n') continue;
            if (sscanf(line, "%ld %x", &sf[sn], &sm[sn]) == 2) sn++;
        }
        fclose(f);
    }

    void *core = dlopen(argv[1], RTLD_NOW);
    if (!core) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    SYM(retro_set_environment, void (*)(env_cb_t))
    SYM(retro_set_video_refresh, void (*)(video_cb_t))
    SYM(retro_set_audio_sample, void (*)(audio_cb_t))
    SYM(retro_set_audio_sample_batch, void (*)(audio_batch_cb_t))
    SYM(retro_set_input_poll, void (*)(poll_cb_t))
    SYM(retro_set_input_state, void (*)(state_cb_t))
    SYM(retro_init, void (*)(void))
    SYM(retro_load_game, bool (*)(const struct retro_game_info *))
    SYM(retro_run, void (*)(void))
    SYM(retro_get_memory_data, void *(*)(unsigned))
    SYM(retro_get_memory_size, size_t (*)(unsigned))

    retro_set_environment(env);
    retro_init();
    retro_set_video_refresh(video);
    retro_set_audio_sample(audio);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(poll);
    retro_set_input_state(state);

    FILE *rf = fopen(argv[2], "rb");
    if (!rf) { perror(argv[2]); return 1; }
    fseek(rf, 0, SEEK_END);
    long rsz = ftell(rf);
    fseek(rf, 0, SEEK_SET);
    void *rom = malloc(rsz);
    if (fread(rom, 1, rsz, rf) != (size_t)rsz) { fprintf(stderr, "short read\n"); return 1; }
    fclose(rf);
    struct retro_game_info gi = { argv[2], rom, (size_t)rsz, NULL };
    if (!retro_load_game(&gi)) { fprintf(stderr, "load_game failed\n"); return 1; }
    if (audio_path) s_audio_out = fopen(audio_path, "wb");

    int si = 0;
    char path[1024];
    for (long fr = 1; fr <= frames; fr++) {
        while (si < sn && sf[si] <= fr) s_pad = (uint16_t)sm[si++];
        retro_run();
        if (fr >= start && ((every && fr % every == 0) || fr == frames)) {
            snprintf(path, sizeof path, "%s/frame_%06ld.ppm", outdir, fr);
            dump_ppm(path);
            if (dump_mem) {
                snprintf(path, sizeof path, "%s/wram_%06ld.bin", outdir, fr);
                dump_bin(path, retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM),
                         retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM));
                snprintf(path, sizeof path, "%s/vram_%06ld.bin", outdir, fr);
                dump_bin(path, retro_get_memory_data(RETRO_MEMORY_VIDEO_RAM),
                         retro_get_memory_size(RETRO_MEMORY_VIDEO_RAM));
                snprintf(path, sizeof path, "%s/sram_%06ld.bin", outdir, fr);
                dump_bin(path, retro_get_memory_data(RETRO_MEMORY_SAVE_RAM),
                         retro_get_memory_size(RETRO_MEMORY_SAVE_RAM));
            }
        }
    }
    if (s_audio_out) fclose(s_audio_out);
    fprintf(stderr, "ran %ld frames, last %ux%u\n", frames, s_fw, s_fh);
    return 0;
}
