/* Star Road -- frontend.
 *
 * Runs the portable SNES + SA-1 runtime (source/core/, contract in
 * core/snes.h) one NTSC frame per loop iteration (more when fast-
 * forwarding) and presents it:
 *   top screen    : SNES picture, 4:3 / stretched / 1:1 (video.c)
 *   bottom screen : party / items / save states / settings / info (ui.c)
 *   audio         : 32 kHz stereo via NDSP (audio.c)
 *   save          : BW-RAM <-> sdmc:/3ds/StarRoad/save.srm (save.c)
 *
 * The PPU picture is drawn by render.c, on core 2 (New 3DS), core 1 (Old
 * 3DS) or inline, skipping frames when it can't keep up.
 *
 * START+SELECT held exits. Debug output goes to svcOutputDebugString
 * (dbg.c); tools/azahar/run.sh collects it from Azahar's log.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bottomscreen/game_font.h"
#include "bottomscreen/game_state.h"
#include "bottomscreen/portraits.h"
#include "bottomscreen/ui.h"
#include "core/snes.h"
#include "platform/audio.h"
#include "platform/dbg.h"
#include "platform/gpu_ppu.h"
#include "platform/input.h"
#include "platform/save.h"
#include "platform/savestate.h"
#include "platform/render.h"
#include "platform/romload.h"
#include "platform/settings.h"
#include "platform/video.h"

/* The core is an interpreter with shallow call depth; 256 KB is plenty
 * (matches StackSize in cia/StarRoad.rsf). Both heaps MUST be sized
 * explicitly together: if only __ctru_linear_heap_size is set, libctru hands
 * all remaining RAM (~114 MB on New 3DS's 124 MB SystemModeExt) to
 * __ctru_heap_size, overflowing the 96 MB virtual heap window
 * (0x08000000..0x0E000000) and panicking in __system_allocateHeaps at boot.
 * Peak malloc usage is ~6.5 MB and linear allocations use ~4.5 MB, so
 * 16 MB + 8 MB fits comfortably on every console and launcher mode while
 * keeping C3D_FrameEnd(0)'s linear-heap flush down to 8 MB on Old 3DS. */
unsigned int __stacksize__ = 256 * 1024;
u32 __ctru_heap_size = 16 * 1024 * 1024;
u32 __ctru_linear_heap_size = 8 * 1024 * 1024;

/* Widescreen: 32 extra SNES pixels per side, 320x224 shown at 400x240 with
 * the same pixel shape as the 4:3 mode. */
#define WIDESCREEN_PAD 32
#define TICKS_PER_MS ((double)SYSCLOCK_ARM11 / 1000.0)
/* One NTSC SNES frame (60.0988 Hz) in system ticks. The 3DS LCD refreshes
 * at ~59.83 Hz; vsync pacing keeps us on the LCD's clock. */
#define FRAME_TICKS ((u64)(SYSCLOCK_ARM11 / 59.83))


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

static char s_rom_msg[256];

/* Builds before the Star Road name kept their files (ROM, battery save,
 * states, settings) in sdmc:/3ds/SuperMarioRPG/. Move that folder over
 * once, so updating keeps everything. */
static void migrate_old_dir(void) {
    static const char *const old_dir = "sdmc:/3ds/SuperMarioRPG";
    struct stat st;
    if (stat(ROM_DIR, &st) == 0 || stat(old_dir, &st) != 0) return;
    int rc = rename(old_dir, ROM_DIR);
    dbg_log("[main] moved %s -> %s: %s", old_dir, ROM_DIR, rc == 0 ? "ok" : "failed");
}

/* Replay (testing): sdmc:/3ds/StarRoad/replay.txt holds "<frame>
 * <hexmask>" lines like the host's input scripts. When present it drives
 * the pad frame-exactly instead of the buttons, and state checksums are
 * logged every 500 frames to compare with `smrpg_host -T 500`. */
static uint32_t *s_rep_frame;
static uint16_t *s_rep_mask;
static int s_rep_n, s_rep_i;
static uint16_t s_rep_pad;   /* held until the next script line, as on the host */

static void replay_load(void) {
    FILE *f = fopen(ROM_DIR "/replay.txt", "r");
    if (!f) return;
    int cap = 4096;
    s_rep_frame = malloc(cap * sizeof *s_rep_frame);
    s_rep_mask = malloc(cap * sizeof *s_rep_mask);
    unsigned long fr;
    unsigned m;
    while (s_rep_frame && s_rep_mask && fscanf(f, "%lu %x", &fr, &m) == 2) {
        if (s_rep_n == cap) {
            cap *= 2;
            s_rep_frame = realloc(s_rep_frame, cap * sizeof *s_rep_frame);
            s_rep_mask = realloc(s_rep_mask, cap * sizeof *s_rep_mask);
            if (!s_rep_frame || !s_rep_mask) break;
        }
        s_rep_frame[s_rep_n] = (uint32_t)fr;
        s_rep_mask[s_rep_n++] = (uint16_t)m;
    }
    fclose(f);
    dbg_log("[replay] %d input lines", s_rep_n);
}

static snes_t *boot_core(const char **err) {
    size_t rom_size = 0;
    uint8_t *rom = rom_load(&rom_size, s_rom_msg, sizeof s_rom_msg);
    if (!rom) { *err = s_rom_msg; return NULL; }
    dbg_log("[main] ROM %u bytes (%s)", (unsigned)rom_size, rom_source());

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

/* HOME menu, sleep (lid closed) and power-off can all end in the process
 * being killed without returning from main, so write the battery save
 * whenever the app leaves the foreground. */
static snes_t *s_snes_for_hook;
static aptHookCookie s_apt_cookie;
static void apt_hook(APT_HookType type, void *param) {
    (void)param;
    switch (type) {
    case APTHOOK_ONSUSPEND:
    case APTHOOK_ONSLEEP:
    case APTHOOK_ONEXIT:
        if (s_snes_for_hook) save_flush(s_snes_for_hook);
        break;
    default:
        break;
    }
}

static const char *render_mode_name(render_mode_t m) {
    static char buf[24];
    switch (m) {
    case RENDER_CORE2: return "Core 2";
    case RENDER_CORE2_1: return "Cores 2+1";
    case RENDER_CORE1:
        snprintf(buf, sizeof buf, "Core 1 %d%%", render_core1_percent());
        return buf;
    default:           return "Inline";
    }
}

/* Inline renderer with "Auto" frame skip: draw fewer frames while a frame
 * (emulation + drawing) takes longer than the LCD period. */
static int auto_skip_inline(int skip, double busy_ms) {
    static double avg = 0.0;
    static int settle = 0;
    avg = avg * 0.9 + busy_ms * 0.1;
    if (++settle < 30) return skip;
    if (avg > 16.0 && skip < FRAMESKIP_MAX) { skip++; settle = 0; }
    else if (avg < 11.0 && skip > 0) { skip--; settle = 0; }
    return skip;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    osSetSpeedupEnable(true);           /* New 3DS: 804 MHz + L2 */
    gfxInitDefault();
    dbg_install_exception_handler();
    dbg_log("[main] Star Road frontend start (built " __DATE__ " " __TIME__ ")");

    bool new3ds = false;
    APT_CheckNew3DS(&new3ds);

    Result rfs = romfsInit();
    if (R_FAILED(rfs)) dbg_log("[main] romfsInit failed 0x%08lx", (unsigned long)rfs);
    migrate_old_dir();

    /* 1 MB GPU command buffer: busy Mode 1 + 128-sprite + UI frames emit
     * several dozen batches, and citro3d answers a 256 KB overflow with
     * svcBreak. */
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS * 2);   /* the bottom-screen frames are many small rects */
    C2D_Prepare();
    C3D_RenderTarget *top       = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget *top_right = C2D_CreateScreenTarget(GFX_TOP, GFX_RIGHT);
    C3D_RenderTarget *bottom    = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    const char *err = NULL;
    if (!video_init()) err = "video init failed";
    bool gpu_ready = gpu_ppu_init();
    audio_init();
    ui_init();
    settings_load();
    savestate_scan();

#ifdef SMRPG_CALIBRATE
    calibrate();
#endif
    snes_t *snes = boot_core(&err);
    if (snes) save_load(snes);
    replay_load();
    if (snes) snes_set_profile_clock(snes, svcGetSystemTick);
    int nat_tier = settings_resolve_native(g_settings.native, new3ds);
    if (snes) {
        snes_set_native(snes, nat_tier);
        dbg_log("[main] native SA-1 code: %s (tier %d, module %s)",
                nat_tier && snes_native_available() ? "on" : "off", nat_tier,
                snes_native_available() ? "loaded" : "absent");
    }
    render_mode_t rmode = snes ? render_init(snes) : RENDER_INLINE;
    /* The GPU renderer draws from VRAM/CGRAM/OAM as they were when the
     * frame was on screen, not after the NMI uploaded the next frame's. */
    if (snes && gpu_ready && snes_gpu_snapshot_enable(snes) != 0)
        dbg_log("[main] GPU memory snapshot unavailable (out of memory)");
    bool ws_on = g_settings.widescreen;
    if (snes && ws_on) render_set_widescreen(snes, WIDESCREEN_PAD);
    if (err) dbg_log("[main] ERROR: %s", err);
    s_snes_for_hook = snes;
    aptHook(&s_apt_cookie, apt_hook, NULL);
    dbg_log("[main] %s 3DS, renderer %s (GPU PPU %s)",
            new3ds ? "New" : "Old", render_mode_name(rmode),
            (gpu_ready && g_settings.gpu_renderer) ? "Auto" : "Off");

    ui_stats_t st = {0};
    game_state_t gs = {0}, prev_gs = {0};
    st.lines = 224;
    st.speed_pct = 100.0f;
    st.error = err;
    st.new3ds = new3ds;
    st.render_mode = render_mode_name(rmode);
    st.gpu_active = gpu_ready && g_settings.gpu_renderer != GPU_RENDER_OFF;
    st.native_available = snes_native_available() != 0;
    st.native_active = st.native_available && nat_tier != NATIVE_OFF;

    u64 sec_start = svcGetSystemTick();
    u64 emu_ticks_acc = 0;
    unsigned frames_in_sec = 0, emulated_in_sec = 0;
    uint64_t frame = 0;
    uint32_t shown_seq = ~0u;
    unsigned loop = 0, touch_boost = 0, skip_phase = 0;
    int inline_skip = 0;
    int prev_gpu_cfg = g_settings.gpu_renderer;
    int bottom_dirty = 2;
    u64 ui_anim_until = 0;
    bool ff_toggled = false, prev_ff = false, have_video_pic = false;
    bool stereo_on = false;
    u64 next_due = svcGetSystemTick();
    /* The bottom screen is ~1-2 ms of CPU per redraw (many small rects);
     * without core 2 it is only redrawn when dirty, throttled to every 4th
     * frame unless being touched (drawn twice to keep both buffers in sync). */
    const bool slow_bottom = rmode != RENDER_CORE2 && rmode != RENDER_CORE2_1;

    while (aptMainLoop()) {
        hidScanInput();
        u32 held = hidKeysHeld(), down = hidKeysDown();
        if ((held & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) {
            dbg_log("[main] START+SELECT: exit");
            break;
        }
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            ui_action_t act = ui_tap(tp.px, tp.py);
            touch_boost = 30;
            bottom_dirty = 2;
            ui_anim_until = osGetTime() + 2700;
            if (snes && act.kind != UI_ACT_NONE) {
                char msg[40];
                render_resync(snes);   /* worker idle; needed after a load */
                bool ok = act.kind == UI_ACT_STATE_SAVE ? savestate_save(snes, act.slot)
                                                        : savestate_load(snes, act.slot);
                if (ok && act.kind == UI_ACT_STATE_LOAD) {
                    render_resync(snes);
                    gpu_ppu_invalidate();
                }
                bool save = act.kind == UI_ACT_STATE_SAVE;
                if (ok) snprintf(msg, sizeof msg, "%s slot %d", save ? "Saved to" : "Loaded", act.slot + 1);
                else    snprintf(msg, sizeof msg, "%s slot %d failed", save ? "Save to" : "Load from", act.slot + 1);
                ui_notify(msg);
                ui_anim_until = osGetTime() + 2700;
                next_due = svcGetSystemTick();   /* SD time doesn't count as lag */
            }
        }
        if (down & KEY_ZL) {
            ui_cycle_page(1);
            touch_boost = 30;
            bottom_dirty = 2;
        }
        unsigned cs = input_cstick_down();
        if (cs & CSTICK_LEFT) {
            ui_cycle_page(-1);
            touch_boost = 30;
            bottom_dirty = 2;
        } else if (cs & CSTICK_RIGHT) {
            ui_cycle_page(1);
            touch_boost = 30;
            bottom_dirty = 2;
        }
        if (cs & CSTICK_UP) {
            char msg[40];
            g_settings.scale = (video_scale() + 1) % VIDEO_SCALE_COUNT;
            settings_save();
            snprintf(msg, sizeof msg, "Screen: %s", video_scale_name(video_scale()));
            ui_notify(msg);
            touch_boost = 30;
            bottom_dirty = 2;
            ui_anim_until = osGetTime() + 2700;
        } else if (cs & CSTICK_DOWN) {
            g_settings.widescreen = !g_settings.widescreen;
            settings_save();
            ui_notify(g_settings.widescreen ? "Widescreen: On" : "Widescreen: Off");
            touch_boost = 30;
            bottom_dirty = 2;
            ui_anim_until = osGetTime() + 2700;
        }
        if (snes && g_settings.widescreen != ws_on) {
            ws_on = g_settings.widescreen;
            render_set_widescreen(snes, ws_on ? WIDESCREEN_PAD : 0);
        }
        if (g_settings.gpu_renderer != prev_gpu_cfg) {
            prev_gpu_cfg = g_settings.gpu_renderer;
            if (prev_gpu_cfg != GPU_RENDER_OFF) gpu_ppu_invalidate();
            bottom_dirty = 2;
        }
        int want_tier = settings_resolve_native(g_settings.native, new3ds);
        if (snes && want_tier != nat_tier) {
            nat_tier = want_tier;
            snes_set_native(snes, nat_tier);
            dbg_log("[main] native SA-1 code: %s (tier %d)",
                    nat_tier && st.native_available ? "on" : "off", nat_tier);
            bottom_dirty = 2;
        }
        st.native_active = st.native_available && nat_tier != NATIVE_OFF;
        bool ff = false;
        if (g_settings.ff_mode == FF_HOLD_ZR) ff = (held & KEY_ZR) != 0;
        else if (g_settings.ff_mode == FF_TOGGLE_ZR) {
            if (down & KEY_ZR) ff_toggled = !ff_toggled;
            ff = ff_toggled;
        }
        st.fast_forward = ff;
        if (ff != prev_ff) {
            prev_ff = ff;
            bottom_dirty = 2;
        }

        snes_gpu_frame_t gpu_frame;
        bool use_gpu_frame = false;
        bool skipped_gpu_frame = false;
        bool gpu_enabled = gpu_ready && g_settings.gpu_renderer != GPU_RENDER_OFF;

        u64 emu_t0 = svcGetSystemTick();
        if (snes) {
            int steps = ff ? g_settings.ff_speed : 1;
            st.pad = input_snes_pad(held);
            snes_set_pad(snes, 0, st.pad);
            for (int i = 0; i < steps; i++) {
                bool last = i == steps - 1;
                if (s_rep_n) {
                    uint64_t fr = snes_frame_count(snes) + 1;   /* host numbering */
                    while (s_rep_i < s_rep_n && s_rep_frame[s_rep_i] <= fr)
                        s_rep_pad = s_rep_mask[s_rep_i++];
                    st.pad = s_rep_pad;
                    snes_set_pad(snes, 0, st.pad);
                }
                bool want = last;
                int max_skip;
                if (gpu_enabled) {
                    max_skip = g_settings.frameskip == FRAMESKIP_AUTO ? 0 : g_settings.frameskip;
                    if (max_skip > 0)
                        want = want && (skip_phase++ % (unsigned)(max_skip + 1)) == 0;
                } else if (rmode == RENDER_INLINE) {
                    max_skip = g_settings.frameskip == FRAMESKIP_AUTO ? inline_skip : g_settings.frameskip;
                } else if (g_settings.frameskip == FRAMESKIP_AUTO) {
                    max_skip = 3;   /* the worker draws whenever it is free */
                } else {
                    max_skip = g_settings.frameskip;
                    want = want && (skip_phase++ % (unsigned)(max_skip + 1)) == 0;
                }
                u64 t0 = svcGetSystemTick();
                snes_run_frame(snes);
                emu_ticks_acc += svcGetSystemTick() - t0;
                emulated_in_sec++;
                if (gpu_enabled) {
                    if (want) {
                        snes_take_gpu_frame(snes, &gpu_frame);
                        gpu_ppu_note_dirty(gpu_frame.vram_dirty_blocks, gpu_frame.cgram_dirty_pals);
                        if (gpu_ppu_can_render(snes, &gpu_frame)) {
                            use_gpu_frame = true;
                            render_notify_gpu_frame(snes, true);
                        } else {
                            render_frame_done(snes, true, max_skip);
                        }
                    } else if (st.gpu_active) {
                        render_notify_gpu_frame(snes, false);
                        if (last) skipped_gpu_frame = true;
                    } else {
                        render_frame_done(snes, false, max_skip);
                    }
                } else {
                    render_frame_done(snes, want, max_skip);
                }
                audio_pump(snes, ff ? g_settings.ff_speed : 1);
                save_tick(snes, snes_frame_count(snes));
                if (s_rep_n && snes_frame_count(snes) % 500 == 0) {
                    uint32_t w, v, b;
                    snes_state_checksums(snes, &w, &v, &b);
                    dbg_log("[trace] %llu %08lX %08lX %08lX", (unsigned long long)snes_frame_count(snes),
                            (unsigned long)w, (unsigned long)v, (unsigned long)b);
                }
            }
            st.lines = snes_visible_lines(snes);
            frame = snes_frame_count(snes);
            st.frame = frame;
            memset(&gs, 0, sizeof gs);
            game_state_read(snes, &gs);
            if (!gs.valid) memset(&gs, 0, sizeof gs);
            portraits_capture(snes, &gs);
            if (memcmp(&gs, &prev_gs, sizeof gs) != 0) {
                prev_gs = gs;
                bottom_dirty = 2;
            }
        }
        double busy_ms = (double)(svcGetSystemTick() - emu_t0) / TICKS_PER_MS;
        if (!gpu_enabled && rmode == RENDER_INLINE && g_settings.frameskip == FRAMESKIP_AUTO && !ff)
            inline_skip = auto_skip_inline(inline_skip, busy_ms);

        /* Software-fallback texture upload runs outside C3D_FrameBegin so
         * C3D_SyncDisplayTransfer executes synchronously instead of splitting
         * an un-flushed P3D command list mid-frame. */
        if (snes && !use_gpu_frame && !skipped_gpu_frame) {
            uint32_t seq = 0;
            int lines = 224, width = 256;
            const uint16_t *pic = render_latest(&width, &lines, &seq);
            if (pic && seq != shown_seq) {
                video_upload_rgb565(pic, width, lines);
                shown_seq = seq;
                have_video_pic = true;
                frames_in_sec++;
            }
            if (st.gpu_active) {
                st.gpu_active = false;
                bottom_dirty = 2;
            }
        }

        if (touch_boost) bottom_dirty = 2;
        if (ui_anim_until) {
            if (osGetTime() <= ui_anim_until) bottom_dirty = 2;
            else { ui_anim_until = 0; bottom_dirty = 2; }
        }
        bool draw_bottom = !slow_bottom || (bottom_dirty > 0 && (touch_boost || (loop & 3) == 0));

        float slider_3d = osGet3DSliderState();
        bool want_stereo = (top_right != NULL) && (slider_3d > 0.01f);
        if (want_stereo != stereo_on) {
            gfxSet3D(want_stereo);
            stereo_on = want_stereo;
        }
        float active_3d = stereo_on ? slider_3d : 0.0f;
        bool mode7_tilt = snes && !st.gpu_active && !use_gpu_frame &&
                          ((snes_bgmode(snes) & 7u) == 7u);

        /* Pacing: wait for vsync when on time; when late, start drawing
         * right away instead of losing a whole extra LCD frame. */
        u64 now = svcGetSystemTick();
        bool late = now > next_due + FRAME_TICKS / 8;
        next_due += FRAME_TICKS;
        if (now > next_due + 2 * FRAME_TICKS) next_due = now;   /* far behind: re-sync */
        if (C3D_FrameBegin(late ? 0 : C3D_FRAME_SYNCDRAW)) {
            /* Queue all GX_MemoryFill target clears at the head of the GX
             * queue before any P3D command is buffered, avoiding mid-frame
             * C3D_FrameSplit calls across offscreen and screen targets. */
            if (snes && use_gpu_frame) gpu_ppu_clear_targets(stereo_on);
            video_clear_targets(top, top_right, stereo_on,
                                have_video_pic || (snes && use_gpu_frame));
            if (draw_bottom) ui_clear_target(bottom);

            if (snes && use_gpu_frame) {
                int gw = 256, gl = 224;
                if (gpu_ppu_render(snes, &gpu_frame, active_3d, &gw, &gl)) {
                    if (stereo_on && gpu_ppu_stereo_ready())
                        video_use_stereo_tex(gpu_ppu_tex_eye(0), gpu_ppu_tex_eye(1), gw, gl);
                    else
                        video_use_tex(gpu_ppu_tex(), gw, gl);
                    have_video_pic = true;
                    if (!st.gpu_active) {
                        st.gpu_active = true;
                        bottom_dirty = 2;
                    }
                    frames_in_sec++;
                }
            }
            video_draw(top, stereo_on ? top_right : NULL, active_3d, mode7_tilt, have_video_pic);
            if (!snes) {
                ui_draw_top_notice(top, err);
                if (stereo_on && top_right) ui_draw_top_notice(top_right, err);
            }
            if (draw_bottom) {
                ui_draw(bottom, &gs, &st);
                if (slow_bottom) bottom_dirty--;
            }
            C3D_FrameEnd(0);
        }
        if (touch_boost) touch_boost--;
        loop++;

        now = svcGetSystemTick();
        double elapsed_ms = (double)(now - sec_start) / TICKS_PER_MS;
        if (elapsed_ms >= 1000.0) {
            const audio_stats_t *as = audio_stats();
            st.fps = (float)(frames_in_sec * 1000.0 / elapsed_ms);
            st.speed_pct = (float)(emulated_in_sec * 1000.0 / elapsed_ms / 59.83 * 100.0);
            st.emu_ms = emulated_in_sec
                ? (float)((double)emu_ticks_acc / TICKS_PER_MS / emulated_in_sec) : 0.0f;
            st.audio_on = as->enabled;
            st.underruns = as->underruns;
            st.saves = save_write_count();
            st.worker_ms = render_worker_ms();
            st.drawn_pct = render_drawn_ratio() * 100.0f;
            bottom_dirty = 2;
            dbg_log("[stat] frame=%llu emu_ms=%.2f fps=%.1f speed=%.0f%% drawn=%.0f%% worker=%.2fms "
                    "skip=%d lines=%d audio=%s queued=%lu dropped=%lu underruns=%lu gpu=%s",
                    (unsigned long long)frame, (double)st.emu_ms, (double)st.fps,
                    (double)st.speed_pct,
                    (double)st.drawn_pct, (double)st.worker_ms, inline_skip, st.lines,
                    as->enabled ? "on" : "off",
                    (unsigned long)as->submitted, (unsigned long)as->dropped,
                    (unsigned long)as->underruns,
                    st.gpu_active ? "on" : "off");
            if (snes) {
                snes_profile_t pr;
                snes_profile(snes, &pr);
                if (pr.frames) {
                    double fr = (double)pr.frames;
                    dbg_log("[prof] per frame: total=%.2fms ppu=%.2fms apu=%.2fms cpu+bus=%.2fms "
                            "insns cpu=%lu sa1=%lu",
                            pr.frame / TICKS_PER_MS / fr, pr.ppu / TICKS_PER_MS / fr,
                            pr.apu / TICKS_PER_MS / fr,
                            (double)(pr.frame - pr.ppu - pr.apu) / TICKS_PER_MS / fr,
                            (unsigned long)(pr.cpu_insns / pr.frames),
                            (unsigned long)(pr.sa1_insns / pr.frames));
                }
            }
            sec_start = now;
            emu_ticks_acc = 0;
            frames_in_sec = 0;
            emulated_in_sec = 0;
        }
    }

    aptUnhook(&s_apt_cookie);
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
    gpu_ppu_fini();
    video_fini();
    C2D_Fini();
    C3D_Fini();
    romfsExit();
    dbg_log("[main] clean exit");
    gfxExit();
    return 0;
}
