/* SMRPG 3DS -- frontend.
 *
 * Runs the portable SNES + SA-1 runtime (source/core/, contract in
 * core/snes.h) one NTSC frame per loop iteration and presents it:
 *   top screen    : SNES picture, 4:3 / stretched / 1:1 (video.c)
 *   bottom screen : party status / settings / info pages (bottomscreen/ui.c)
 *   audio         : 32 kHz stereo via NDSP (audio.c)
 *   save          : BW-RAM <-> sdmc:/3ds/SuperMarioRPG/save.srm (save.c)
 *
 * START+SELECT held exits. Debug output goes to svcOutputDebugString
 * (dbg.c); tools/azahar/run.sh collects it from Azahar's log.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>

#include "bottomscreen/game_font.h"
#include "bottomscreen/game_state.h"
#include "bottomscreen/portraits.h"
#include "bottomscreen/ui.h"
#include "core/snes.h"
#include "platform/audio.h"
#include "platform/dbg.h"
#include "platform/input.h"
#include "platform/save.h"
#include "platform/render.h"
#include "platform/settings.h"
#include "platform/video.h"

/* The core is an interpreter with shallow call depth; 256 KB is plenty
 * (matches StackSize in cia/SuperMarioRPG.rsf). */
unsigned int __stacksize__ = 256 * 1024;

#define ROM_PATH "romfs:/smrpg.sfc"
#define TICKS_PER_MS ((double)SYSCLOCK_ARM11 / 1000.0)

static uint8_t *load_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf && fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) *out_size = (size_t)sz;
    return buf;
}

#ifdef SMRPG_CALIBRATE
/* Calibration: how many system ticks does a known number of simple ARM
 * instructions take here? (Azahar charges ticks per emulated instruction;
 * real hardware runs at 804 MHz with caches.) */
static void calibrate(void) {
    static volatile uint32_t sink;
    static uint8_t mem[4096];
    uint32_t x = 1, i;
    u64 t0 = svcGetSystemTick();
    for (i = 0; i < 4000000; i++) {          /* ~4 insns/iter: mla, add, cmp, bne */
        x = x * 3u + i;
        __asm__ volatile("" : "+r"(x));
    }
    u64 t1 = svcGetSystemTick();
    for (i = 0; i < 4000000; i++) {          /* load/store heavy */
        mem[(i * 7) & 4095] = (uint8_t)(mem[i & 4095] + 1);
    }
    u64 t2 = svcGetSystemTick();
    sink = x + mem[5];
    dbg_log("[calib] alu loop: %.2f ticks/iter; mem loop: %.2f ticks/iter",
            (double)(t1 - t0) / 4000000.0, (double)(t2 - t1) / 4000000.0);
}
#endif

static snes_t *boot_core(const char **err) {
    size_t rom_size = 0;
    uint8_t *rom = load_file(ROM_PATH, &rom_size);
    if (!rom) { *err = "ROM missing: " ROM_PATH; return NULL; }
    dbg_log("[main] ROM %u bytes", (unsigned)rom_size);

    snes_t *s = snes_create();
    if (!s) { free(rom); *err = "snes_create: out of memory"; return NULL; }
    if (snes_load_rom(s, rom, rom_size) != 0) {
        free(rom);
        snes_destroy(s);
        *err = "snes_load_rom failed";
        return NULL;
    }
    /* The core keeps its own copy; take the menu font before freeing. */
    if (!game_font_init(rom, rom_size)) dbg_log("[main] game font not decoded");
    game_state_init_rom(rom, rom_size);
    portraits_init(rom, rom_size);
    free(rom);
    snes_reset(s);
    return s;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    osSetSpeedupEnable(true);           /* New 3DS: 804 MHz + L2 */
    gfxInitDefault();
    dbg_install_exception_handler();
    dbg_log("[main] SMRPG 3DS frontend start (built " __DATE__ " " __TIME__ ")");

    Result rfs = romfsInit();
    if (R_FAILED(rfs)) dbg_log("[main] romfsInit failed 0x%08lx", (unsigned long)rfs);

    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS * 2);   /* the bottom-screen frames are many small rects */
    C2D_Prepare();
    C3D_RenderTarget *top    = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    const char *err = NULL;
    if (!video_init()) err = "video init failed";
    audio_init();
    ui_init();
    settings_load();

#ifdef SMRPG_CALIBRATE
    calibrate();
#endif
    snes_t *snes = boot_core(&err);
    if (snes) save_load(snes);
    if (snes) snes_set_profile_clock(snes, svcGetSystemTick);
    if (snes) render_init(snes);
    if (err) dbg_log("[main] ERROR: %s", err);

    ui_stats_t st = {0};
    game_state_t gs = {0};
    st.lines = 224;
    st.error = err;

    u64 sec_start = svcGetSystemTick();
    u64 emu_ticks_acc = 0;
    unsigned frames_in_sec = 0;
    uint64_t frame = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 held = hidKeysHeld();
        if ((held & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) {
            dbg_log("[main] START+SELECT: exit");
            break;
        }
        if (hidKeysDown() & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            ui_tap(tp.px, tp.py);
        }

        if (snes) {
            st.pad = input_snes_pad(held);
            snes_set_pad(snes, 0, st.pad);
            u64 t0 = svcGetSystemTick();
            snes_run_frame(snes);
            emu_ticks_acc += svcGetSystemTick() - t0;
            render_frame_done(snes);
            audio_pump(snes);
            st.lines = snes_visible_lines(snes);
            frame = snes_frame_count(snes);
            st.frame = frame;
            save_tick(snes, frame);
            game_state_read(snes, &gs);
            portraits_capture(snes, &gs);
        }

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        if (snes) {
            int lines = 224;
            const uint16_t *pic = render_latest(&lines);
            if (pic) video_upload_rgb565(pic, lines);
        }
        video_draw(top, snes != NULL);
        ui_draw(bottom, &gs, &st);
        C3D_FrameEnd(0);

        frames_in_sec++;
        u64 now = svcGetSystemTick();
        double elapsed_ms = (double)(now - sec_start) / TICKS_PER_MS;
        if (elapsed_ms >= 1000.0) {
            const audio_stats_t *as = audio_stats();
            st.fps = (float)(frames_in_sec * 1000.0 / elapsed_ms);
            st.emu_ms = frames_in_sec
                ? (float)((double)emu_ticks_acc / TICKS_PER_MS / frames_in_sec) : 0.0f;
            st.audio_on = as->enabled;
            st.underruns = as->underruns;
            st.saves = save_write_count();
            dbg_log("[stat] frame=%llu emu_ms=%.2f fps=%.1f lines=%d audio=%s "
                    "queued=%lu dropped=%lu underruns=%lu",
                    (unsigned long long)frame, (double)st.emu_ms, (double)st.fps,
                    st.lines, as->enabled ? "on" : "off",
                    (unsigned long)as->submitted, (unsigned long)as->dropped,
                    (unsigned long)as->underruns);
            if (snes) {
                snes_profile_t pr;
                snes_profile(snes, &pr);
                if (pr.frames) {
                    double fr = (double)pr.frames;
                    dbg_log("[prof] per frame: total=%.2fms ppu=%.2fms apu=%.2fms cpu+bus=%.2fms "
                            "worker=%.2fms insns cpu=%lu sa1=%lu",
                            pr.frame / TICKS_PER_MS / fr, pr.ppu / TICKS_PER_MS / fr,
                            pr.apu / TICKS_PER_MS / fr,
                            (double)(pr.frame - pr.ppu - pr.apu) / TICKS_PER_MS / fr,
                            (double)render_worker_ms(),
                            (unsigned long)(pr.cpu_insns / pr.frames),
                            (unsigned long)(pr.sa1_insns / pr.frames));
                }
            }
            sec_start = now;
            emu_ticks_acc = 0;
            frames_in_sec = 0;
        }
    }

    /* The render worker is joined in render_fini() before the core goes. */
    render_fini();
    if (snes) {
        save_flush(snes);
        snes_destroy(snes);
    }
    ui_fini();
    portraits_fini();
    game_font_fini();
    audio_fini();
    video_fini();
    C2D_Fini();
    C3D_Fini();
    romfsExit();
    dbg_log("[main] clean exit");
    gfxExit();
    return 0;
}
