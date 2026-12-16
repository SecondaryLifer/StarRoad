/* Regression test for the GPU renderer's memory snapshot (GitHub issue #2).
 *
 * snes_run_frame() returns after the NMI handler has written the next
 * frame's VRAM/CGRAM/OAM. The GPU renderer draws the frame that was just on
 * screen, so it must see the memories as they were at the start of VBlank:
 * snes_gpu_vram/cgram/oam() return those once the snapshot is enabled, and
 * the dirty masks in snes_gpu_frame_t follow the snapshot, not the live
 * memories.
 *
 * The test ROM's NMI handler increments a counter at $10 and stores it into
 * VRAM word 0, CGRAM colour 1 and OAM bytes 0-1, so after frame n the live
 * memories hold n and the snapshot must hold n - 1.
 */
#include "snes.h"
#include "snes_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *make_rom(size_t *out_sz) {
    size_t sz = 0x80000;
    uint8_t *rom = (uint8_t *)calloc(1, sz);
    rom[0x7FD5] = 0x23; /* SA-1 */
    rom[0x7FD8] = 0x05;
    rom[0x7FFC] = 0x00; rom[0x7FFD] = 0x80;   /* reset -> $8000 */
    rom[0x7FEA] = 0x00; rom[0x7FEB] = 0x81;   /* native NMI -> $8100 */
    /* $8000: CLC; XCE; SEP #$30; LDA #$0F; STA $2100; LDA #$80; STA $4200; BRA * */
    static const uint8_t main_prog[] = {
        0x18, 0xFB, 0xE2, 0x30,
        0xA9, 0x0F, 0x8D, 0x00, 0x21,
        0xA9, 0x80, 0x8D, 0x00, 0x42,
        0x80, 0xFE,
    };
    /* $8100 NMI: INC $10
     *   VRAM word 0 = $10:   LDA #$80; STA $2115; STZ $2116; STZ $2117;
     *                        LDA $10; STA $2118; STZ $2119
     *   CGRAM colour 1 = $10: LDA #$01; STA $2121; LDA $10; STA $2122; STZ $2122
     *   OAM bytes 0,1 = $10:  STZ $2102; STZ $2103; LDA $10; STA $2104; STA $2104
     *   RTI */
    static const uint8_t nmi_prog[] = {
        0xE6, 0x10,
        0xA9, 0x80, 0x8D, 0x15, 0x21, 0x9C, 0x16, 0x21, 0x9C, 0x17, 0x21,
        0xA5, 0x10, 0x8D, 0x18, 0x21, 0x9C, 0x19, 0x21,
        0xA9, 0x01, 0x8D, 0x21, 0x21, 0xA5, 0x10, 0x8D, 0x22, 0x21, 0x9C, 0x22, 0x21,
        0x9C, 0x02, 0x21, 0x9C, 0x03, 0x21, 0xA5, 0x10, 0x8D, 0x04, 0x21, 0x8D, 0x04, 0x21,
        0x40,
    };
    memcpy(rom + 0x0000, main_prog, sizeof main_prog);
    memcpy(rom + 0x0100, nmi_prog, sizeof nmi_prog);
    *out_sz = sz;
    return rom;
}

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void) {
    size_t rsz = 0;
    uint8_t *rom = make_rom(&rsz);
    snes_t *s = snes_create();
    snes_t *other = snes_create();
    snes_load_rom(s, rom, rsz);
    snes_reset(s);
    snes_set_native(s, 0);
    snes_load_rom(other, rom, rsz);
    snes_reset(other);
    snes_set_native(other, 0);

    /* Before enabling, the accessors are the live memories. */
    CHECK(snes_gpu_vram(s) == snes_vram(s), "gpu_vram is not live before enable");
    CHECK(snes_gpu_snapshot_enable(s) == 0, "snapshot enable failed");
    /* Another machine keeps the live memories. */
    CHECK(snes_gpu_vram(other) == snes_vram(other), "second machine got the snapshot");

    snes_gpu_frame_t gf;
    snes_run_frame(s);
    snes_take_gpu_frame(s, &gf);
    for (int f = 2; f <= 8; f++) {
        snes_run_frame(s);
        snes_take_gpu_frame(s, &gf);
        unsigned n = s->wram[0x10];
        const uint16_t *lv = (const uint16_t *)snes_vram(s);
        const uint16_t *gv = (const uint16_t *)snes_gpu_vram(s);
        CHECK(n >= 2, "frame %d: NMI counter %u (NMI not running)", f, n);
        CHECK(lv[0] == n, "frame %d: live VRAM[0]=%u, expected %u", f, lv[0], n);
        CHECK(gv[0] == n - 1, "frame %d: snapshot VRAM[0]=%u, expected %u", f, gv[0], n - 1);
        CHECK(snes_cgram(s)[1] == n && snes_gpu_cgram(s)[1] == n - 1,
              "frame %d: CGRAM[1] live %u snap %u, counter %u", f, snes_cgram(s)[1], snes_gpu_cgram(s)[1], n);
        CHECK(snes_oam(s)[0] == n && snes_gpu_oam(s)[0] == n - 1,
              "frame %d: OAM[0] live %u snap %u, counter %u", f, snes_oam(s)[0], snes_gpu_oam(s)[0], n);
        /* Block 0 and palette 0 changed in the snapshot since the last take. */
        CHECK(gf.vram_dirty_blocks & 1, "frame %d: VRAM block 0 not reported dirty", f);
        CHECK(gf.cgram_dirty_pals & 1, "frame %d: palette 0 not reported dirty", f);
        if (gf.can_gpu) {
            snes_take_gpu_frame(s, &gf);
            CHECK(gf.vram_dirty_blocks == 0 && gf.cgram_dirty_pals == 0,
                  "frame %d: dirty masks not cleared by a GPU take", f);
        }
    }

    snes_destroy(s);
    snes_destroy(other);
    free(rom);
    if (!fails) printf("GPU memory snapshot tests: passed\n");
    return fails ? 1 : 0;
}
