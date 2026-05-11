/* SMRPG -> 3DS native port -- M1n splash + IO trace.
 *
 * Brings up citro3d + citro2d, shows a splash on the top screen, draws the
 * static party-panel mockup on the bottom screen. Press A to invoke the
 * transpiled boot routine (smrpg_first_generated_function). Press START to
 * exit.
 *
 * Stub IO handlers count writes per (PPU/SA-1/CPU-IO) address so we can
 * see what the boot path is touching. The splash redraws after each boot
 * press to show the most-written IO addresses.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>

#include "bottomscreen/party_panel.h"
#include "smrpg_generated.h"      /* from source/game/generated/ */
#include "cpu/cpu816.h"
#include "cpu/cpu816_bus.h"

static C2D_TextBuf  s_splash_buf;
static C2D_Text     s_splash_title;
static C2D_Text     s_splash_sub;
static C2D_Text     s_splash_hint;
static C2D_Text     s_splash_status;
static C2D_Text     s_splash_io[6];
static char         s_status_buf[128];
static char         s_io_bufs[6][96];
static int          s_boot_runs = 0;

/* Per-IO-slot write counters. Slot indices match smrpg_bus_io_slot:
 *   0x000-0x0FF : $2100-$21FF PPU
 *   0x100-0x1FF : $2200-$22FF SA-1
 *   0x200-0x3FF : $4200-$43FF CPU IO
 */
static uint32_t s_io_write_counts[0x400];

static void io_log_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    int slot = smrpg_bus_io_slot(addr);
    if (slot >= 0 && slot < 0x400) {
        s_io_write_counts[slot]++;
    }
    /* Still write to backing RAM so reads return what was written. */
    bus->ram[addr & (SMRPG_BUS_SIZE - 1)] = v;
}

/* M2a: NMI/vblank stubs.
 * The boot path waits for vblank by polling $4210 (read-clear NMI flag,
 * bit 7) and/or $4212 (HVBlank status, bit 7 = vblank). With no handler
 * those reads return 0x00 from the RAM fallback, and the BPL loops never
 * exit. Returning 0x80 always-pending lets each boot pass complete one
 * iteration and return to the splash. Real frame timing comes later.
 */
static uint8_t io_rdnmi_read(smrpg_bus_t *bus, uint32_t addr) {
    (void)bus; (void)addr;
    return 0x80;
}
static uint8_t io_hvbjoy_read(smrpg_bus_t *bus, uint32_t addr) {
    (void)bus; (void)addr;
    return 0x80;
}

static uint32_t slot_to_addr(int slot) {
    if (slot < 0x100)  return 0x2100 + slot;
    if (slot < 0x200)  return 0x2200 + (slot - 0x100);
    return 0x4200 + (slot - 0x200);
}

static void install_io_handlers(smrpg_bus_t *bus) {
    for (int i = 0; i < 0x400; i++) {
        bus->io_write[i] = io_log_write;
    }
    /* M2a: vblank-poll stubs. Slot indices: $4210 -> 0x210, $4212 -> 0x212. */
    bus->io_read[0x210] = io_rdnmi_read;
    bus->io_read[0x212] = io_hvbjoy_read;
}

static void splash_init(void) {
    s_splash_buf = C2D_TextBufNew(2048);
    C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- M1n");
    C2D_TextOptimize(&s_splash_title);
    C2D_TextParse(&s_splash_sub, s_splash_buf,
        "Boot path transpiled. Press A to run, START to exit.");
    C2D_TextOptimize(&s_splash_sub);
    C2D_TextParse(&s_splash_hint, s_splash_buf,
        "Top IO writes appear below after first run.");
    C2D_TextOptimize(&s_splash_hint);
    s_status_buf[0] = 0;
    C2D_TextParse(&s_splash_status, s_splash_buf, " ");
    C2D_TextOptimize(&s_splash_status);
    for (int i = 0; i < 6; i++) {
        s_io_bufs[i][0] = 0;
        C2D_TextParse(&s_splash_io[i], s_splash_buf, " ");
        C2D_TextOptimize(&s_splash_io[i]);
    }
}

static void splash_fini(void) {
    C2D_TextBufDelete(s_splash_buf);
}

/* Sort IO slots by write count descending; populate s_splash_io with top-N. */
static void refresh_io_lines(void) {
    int top_idx[6] = {-1,-1,-1,-1,-1,-1};
    uint32_t top_cnt[6] = {0,0,0,0,0,0};
    for (int i = 0; i < 0x400; i++) {
        uint32_t c = s_io_write_counts[i];
        if (c == 0) continue;
        for (int j = 0; j < 6; j++) {
            if (c > top_cnt[j]) {
                for (int k = 5; k > j; k--) {
                    top_cnt[k] = top_cnt[k-1];
                    top_idx[k] = top_idx[k-1];
                }
                top_cnt[j] = c;
                top_idx[j] = i;
                break;
            }
        }
    }
    C2D_TextBufClear(s_splash_buf);
    C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- M1n");
    C2D_TextOptimize(&s_splash_title);
    C2D_TextParse(&s_splash_sub, s_splash_buf,
        "Boot path transpiled. Press A to re-run, START to exit.");
    C2D_TextOptimize(&s_splash_sub);
    C2D_TextParse(&s_splash_hint, s_splash_buf,
        "Top IO writes (cumulative across runs):");
    C2D_TextOptimize(&s_splash_hint);
    snprintf(s_status_buf, sizeof s_status_buf,
        "Boot runs: %d", s_boot_runs);
    C2D_TextParse(&s_splash_status, s_splash_buf, s_status_buf);
    C2D_TextOptimize(&s_splash_status);
    for (int j = 0; j < 6; j++) {
        if (top_idx[j] < 0) {
            s_io_bufs[j][0] = 0;
        } else {
            uint32_t a = slot_to_addr(top_idx[j]);
            const char *bank = "??";
            if (a >= 0x2100 && a <= 0x21FF) bank = "PPU";
            else if (a >= 0x2200 && a <= 0x22FF) bank = "SA1";
            else if (a >= 0x4200 && a <= 0x43FF) bank = "CPU";
            snprintf(s_io_bufs[j], sizeof s_io_bufs[j],
                "$%04lX [%s] x %lu",
                (unsigned long)a, bank, (unsigned long)top_cnt[j]);
        }
        C2D_TextParse(&s_splash_io[j], s_splash_buf,
            s_io_bufs[j][0] ? s_io_bufs[j] : " ");
        C2D_TextOptimize(&s_splash_io[j]);
    }
}

static void splash_draw(C3D_RenderTarget *top) {
    const u32 bg     = C2D_Color32(0x08, 0x08, 0x10, 0xFF);
    const u32 white  = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    const u32 dim    = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);
    const u32 accent = C2D_Color32(0x80, 0xFF, 0x80, 0xFF);

    C2D_TargetClear(top, bg);
    C2D_SceneBegin(top);

    C2D_DrawText(&s_splash_title,  C2D_WithColor,  60.0f, 12.0f, 0.5f, 0.8f, 0.8f, white);
    C2D_DrawText(&s_splash_sub,    C2D_WithColor,  20.0f, 40.0f, 0.5f, 0.45f, 0.45f, white);
    C2D_DrawText(&s_splash_hint,   C2D_WithColor,  20.0f, 70.0f, 0.5f, 0.45f, 0.45f, dim);
    C2D_DrawText(&s_splash_status, C2D_WithColor, 220.0f, 12.0f, 0.5f, 0.45f, 0.45f, accent);

    float y = 92.0f;
    for (int j = 0; j < 6; j++) {
        if (s_io_bufs[j][0]) {
            C2D_DrawText(&s_splash_io[j], C2D_WithColor,
                30.0f, y, 0.5f, 0.5f, 0.5f, white);
            y += 22.0f;
        }
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();

    C3D_RenderTarget *top    = C2D_CreateScreenTarget(GFX_TOP,    GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    splash_init();
    party_panel_init();

    /* Wire IO write counters into the bus the wrapper holds. */
    install_io_handlers(smrpg_first_generated_bus());

    cpu816_t cpu;
    cpu816_reset(&cpu);

    while (aptMainLoop()) {
        hidScanInput();
        u32 kDown = hidKeysDown();
        if (kDown & KEY_START) break;
        if (kDown & KEY_A) {
            cpu816_reset(&cpu);
            smrpg_first_generated_function(&cpu);
            s_boot_runs++;
            refresh_io_lines();
        }

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        splash_draw(top);
        party_panel_draw(bottom);
        C3D_FrameEnd(0);
    }

    party_panel_fini();
    splash_fini();
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
