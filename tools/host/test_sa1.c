/* Regression tests for SA-1 + S-CPU integration:
 *   1. S-CPU configuring & triggering SA-1 Type-1 Character Conversion DMA
 *      via $2231..$2236 (used by the Level-Up Bonus screen).
 *   2. S-CPU/SA-1 I-RAM mutex ($317F) + 2-NOP guard window ordering so an
 *      SA-1 -> S-CPU IRQ ($2209) racing the mutex write always fires inside
 *      the guard window before the non-reentrant sound critical section.
 *   3. Start-of-scanline V-IRQ delivery even when the previous scanline's
 *      final instruction slightly overshoots h = 10..14 master clocks.
 */
#include "snes.h"
#include "snes_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *make_dummy_rom(size_t *out_sz) {
    size_t sz = 0x80000;
    uint8_t *rom = (uint8_t *)calloc(1, sz);
    rom[0x7FD5] = 0x23; /* SA-1 */
    rom[0x7FD8] = 0x05; /* 32 KB BW-RAM */
    /* S-CPU emulation reset -> $8000, native IRQ -> $8100 */
    rom[0x7FFC] = 0x00; rom[0x7FFD] = 0x80;
    rom[0x7FEE] = 0x00; rom[0x7FEF] = 0x81;
    rom[0x7FFE] = 0x00; rom[0x7FFF] = 0x81;
    *out_sz = sz;
    return rom;
}

/* 1. S-CPU writes $2231..$2236 to launch Type-1 CC DMA after SA-1 enables $2230=$B0. */
static int test_scpu_cc1_dma(void) {
    size_t rsz = 0;
    uint8_t *rom = make_dummy_rom(&rsz);
    /* S-CPU at $00:8000:
     *   CLC; XCE; SEP #$30; CLI
     *   LDA #$20; STA $2201          ; enable CHDMA IRQ from SA-1
     *   LDA #$80; STA $2200          ; wake/kick SA-1
     * wait_sa1: LDA $3000; BEQ wait_sa1
     *   LDA #$02; STA $2231          ; 4bpp, width=4 tiles
     *   LDA #$00; STA $2232
     *   LDA #$08; STA $2233
     *   LDA #$40; STA $2234          ; SDA = $400800
     *   LDA #$00; STA $2235
     *   LDA #$34; STA $2236          ; DDA = $3400 -> triggers CC1 DMA + CHDMA IRQ!
     * wait_irq: LDA $0010; BEQ wait_irq
     *   ; GP-DMA 32 bytes from $400800 -> $2118 (VRAM $0000)
     *   STZ $2115; STZ $2116; STZ $2117
     *   LDA #$01; STA $4300; LDA #$18; STA $4301
     *   STZ $4302; LDA #$08; STA $4303; LDA #$40; STA $4304
     *   LDA #$20; STA $4305; STZ $4306
     *   LDA #$01; STA $420B
     *   LDA #$80; STA $2231          ; end CC1
     *   LDA #$AA; STA $0011
     * done: WAI; BRA done
     */
    uint8_t scpu_prog[] = {
        0x18, 0xFB, 0xE2, 0x30,
        0x64, 0x10, 0x64, 0x11, 0x58,
        0xA9, 0x20, 0x8D, 0x01, 0x22,
        0xA9, 0x00, 0x8D, 0x00, 0x22, /* release SA-1 reset */
        0xAD, 0x00, 0x30, 0xF0, 0xFB,
        0xA9, 0x01, 0x8D, 0x31, 0x22, /* 4bpp (bits 1:0 = 01), width=1 tile */
        0xA9, 0x00, 0x8D, 0x32, 0x22,
        0xA9, 0x08, 0x8D, 0x33, 0x22,
        0xA9, 0x40, 0x8D, 0x34, 0x22,
        0xA9, 0x00, 0x8D, 0x35, 0x22,
        0xA9, 0x34, 0x8D, 0x36, 0x22,
        0xA5, 0x10, 0xF0, 0xFC,
        0xA9, 0x80, 0x8D, 0x15, 0x21,
        0x9C, 0x16, 0x21, 0x9C, 0x17, 0x21,
        0xA9, 0x01, 0x8D, 0x00, 0x43,
        0xA9, 0x18, 0x8D, 0x01, 0x43,
        0x9C, 0x02, 0x43,
        0xA9, 0x08, 0x8D, 0x03, 0x43,
        0xA9, 0x40, 0x8D, 0x04, 0x43,
        0xA9, 0x20, 0x8D, 0x05, 0x43,
        0x9C, 0x06, 0x43,
        0xA9, 0x01, 0x8D, 0x0B, 0x42,
        0xA9, 0x80, 0x8D, 0x31, 0x22,
        0xA9, 0xAA, 0x85, 0x11,
        0xCB, 0x80, 0xFD
    };
    /* S-CPU IRQ at $00:8100: PHA; LDA #$20; STA $2202; LDA #$01; STA $10; PLA; RTI */
    uint8_t scpu_irq[] = {
        0x48, 0xA9, 0x20, 0x8D, 0x02, 0x22, 0xA9, 0x01, 0x85, 0x10, 0x68, 0x40
    };
    /* SA-1 reset at $00:8200: SEP #$30; LDA #$B0; STA $2230; LDA #$01; STA $3000; loop: WAI; BRA loop */
    uint8_t sa1_prog[] = {
        0x18, 0xFB, 0xE2, 0x30,
        0xA9, 0xB0, 0x8D, 0x30, 0x22,
        0xA9, 0x01, 0x8D, 0x00, 0x30,
        0xCB, 0x80, 0xFD
    };
    memcpy(rom + 0x0000, scpu_prog, sizeof scpu_prog);
    memcpy(rom + 0x0100, scpu_irq, sizeof scpu_irq);
    memcpy(rom + 0x0200, sa1_prog, sizeof sa1_prog);

    snes_t *s = snes_create();
    snes_load_rom(s, rom, rsz);
    snes_reset(s);
    snes_set_native(s, 0);
    s->r.crv = 0x8200;
    /* Fill 8 pixels of row 0 in packed 4bpp BW-RAM at $400800 with color 0xF (all 4 bitplanes = 0xFF). */
    for (int i = 0; i < 4; i++) s->bwram[0x0800 + i] = 0xFF;

    /* Force blank so VRAM DMA writes land cleanly during active display. */
    s->ppu.inidisp = 0x80;
    snes_run_frame(s);

    int ok = (s->wram[0x10] == 0x01) && (s->wram[0x11] == 0xAA) &&
             (s->ppu.vram[0] == 0xFFFFu) && (s->ppu.vram[8] == 0xFFFFu);
    if (!ok) {
        printf("FAIL test_scpu_cc1_dma: irq_flag=%02X done=%02X vram0=%04X vram8=%04X\n",
               s->wram[0x10], s->wram[0x11], s->ppu.vram[0], s->ppu.vram[8]);
    }
    snes_destroy(s);
    free(rom);
    return ok ? 0 : 1;
}

/* 2. S-CPU $317F I-RAM mutex + NOP #2 guard window vs SA-1 $317F poll + $2209=$8D IRQ. */
static int test_scpu_sa1_mutex_guard(void) {
    size_t rsz = 0;
    uint8_t *rom = make_dummy_rom(&rsz);
    int failures = 0;

    for (int delay = 0; delay < 64; delay++) {
        memset(rom + 0x0000, 0, 0x0600);
        /* S-CPU at $00:8000:
         *   CLC; XCE; SEP #$30; CLI
         *   LDA #$80; STA $2201      ; enable SA-1->S-CPU IRQ
         *   LDA #$00; STA $2200      ; release SA-1 reset
         *   ; delay ~200 clocks so SA-1 is awake in its countdown
         *   LDX #$08; dex: DEX; BNE dex
         *   ; SMRPG CODE_C0F50D pattern:
         *   LDA #$01; STA.l $00317F
         *   PLA_equiv: NOP; NOP; NOP ; ~52-clock guard window before critical section
         *   ; Critical section ($0020 = 1 while inside; IRQ handler checks $0020!)
         *   LDA #$01; STA $20
         *   LDX #$10; crit: DEX; BNE crit
         *   STZ $20
         *   LDA #$00; STA.l $00317F
         *   WAI; BRA -3
         */
        uint8_t scpu_prog[] = {
            0x18, 0xFB, 0xE2, 0x30,
            0x64, 0x20, 0x64, 0x21, 0x58,
            0xA9, 0x80, 0x8D, 0x01, 0x22,
            0xA9, 0x00, 0x8D, 0x00, 0x22,
            0xA2, 0x08, 0xCA, 0xD0, 0xFD,
            0xA9, 0x01, 0x8F, 0x7F, 0x31, 0x00,
            0xEA, 0xEA, 0xEA, 0xEA,
            0xA9, 0x01, 0x85, 0x20,
            0xA2, 0x20, 0xCA, 0xD0, 0xFD,
            0x64, 0x20,
            0xA9, 0x00, 0x8F, 0x7F, 0x31, 0x00,
            0xCB, 0x80, 0xFD
        };
        /* S-CPU IRQ at $00:8100: if $20 != 0 -> set $21 = 0xEE (re-entrancy violation!) */
        uint8_t scpu_irq[] = {
            0x48,
            0xA9, 0x80, 0x8D, 0x02, 0x22,
            0xA5, 0x20, 0xF0, 0x04,
            0xA9, 0xEE, 0x85, 0x21,
            0xEE, 0x4B, 0x30,
            0x68, 0x40
        };
        memcpy(rom + 0x0000, scpu_prog, sizeof scpu_prog);
        memcpy(rom + 0x0100, scpu_irq, sizeof scpu_irq);

        /* SA-1 at $00:8200: `delay` NOPs, then SMRPG CODE_C0F5C4:
         *   poll: LDA.l $00317F; BNE poll; LDA #$8D; STA.l $002209; wait: LDA $304B; BEQ wait; WAI */
        int m = 0x0200;
        rom[m++] = 0x18; rom[m++] = 0xFB; rom[m++] = 0xE2; rom[m++] = 0x30;
        for (int i = 0; i < delay; i++) rom[m++] = 0xEA;
        rom[m++] = 0xAF; rom[m++] = 0x7F; rom[m++] = 0x31; rom[m++] = 0x00;
        rom[m++] = 0xD0; rom[m++] = 0xFA;
        rom[m++] = 0xA9; rom[m++] = 0x8D;
        rom[m++] = 0x8F; rom[m++] = 0x09; rom[m++] = 0x22; rom[m++] = 0x00;
        rom[m++] = 0xAD; rom[m++] = 0x4B; rom[m++] = 0x30;
        rom[m++] = 0xF0; rom[m++] = 0xFB;
        rom[m++] = 0xCB; rom[m++] = 0x80; rom[m++] = 0xFD;

        snes_t *s = snes_create();
        snes_load_rom(s, rom, rsz);
        snes_reset(s);
        snes_set_native(s, 0);
        s->r.crv = 0x8200;
        snes_run_frame(s);

        if (s->wram[0x21] == 0xEE || s->iram[0x04B] != 1) {
            printf("FAIL test_scpu_sa1_mutex_guard at delay=%d: reentered=%02X ack=%02X\n",
                   delay, s->wram[0x21], s->iram[0x04B]);
            failures++;
        }
        snes_destroy(s);
    }
    free(rom);
    return failures ? 1 : 0;
}

/* 3. Start-of-line V-IRQ fires reliably even when an instruction crosses scanline boundary. */
static int test_virq_line_boundary(void) {
    size_t rsz = 0;
    uint8_t *rom = make_dummy_rom(&rsz);
    /* Enable V-IRQ at V=10 ($4209=10, $420A=0, $4200=$20) and run continuous 36-clock instructions
     * across scanline 9->10 boundary so s->cpu.clock overshoots line_base + 10. */
    int k = 0;
    uint8_t init[] = {
        0x18, 0xFB, 0xE2, 0x30,
        0x64, 0x32, 0x58,
        0xA9, 10, 0x8D, 0x09, 0x42,
        0x9C, 0x0A, 0x42,
        0xA9, 0x20, 0x8D, 0x00, 0x42
    };
    memcpy(rom + k, init, sizeof init);
    k += (int)sizeof init;
    /* Loop of 6-byte INC.w $0030 instructions (46 master clocks each -> guaranteed overshoot > 10) */
    rom[k++] = 0xEE; rom[k++] = 0x30; rom[k++] = 0x00;
    rom[k++] = 0x80; rom[k++] = 0xFB;

    /* IRQ handler at $00:8100: PHA; LDA $4211; INC $0032; PLA; RTI */
    uint8_t irq[] = { 0x48, 0xAD, 0x11, 0x42, 0xE6, 0x32, 0x68, 0x40 };
    memcpy(rom + 0x0100, irq, sizeof irq);

    snes_t *s = snes_create();
    snes_load_rom(s, rom, rsz);
    snes_reset(s);
    snes_set_native(s, 0);
    for (int f = 0; f < 5; f++) snes_run_frame(s);

    int ok = (s->wram[0x32] == 5);
    if (!ok) printf("FAIL test_virq_line_boundary: virq_count=%u want 5\n", s->wram[0x32]);
    snes_destroy(s);
    free(rom);
    return ok ? 0 : 1;
}

int main(void) {
    int rc = 0;
    rc |= test_scpu_cc1_dma();
    rc |= test_scpu_sa1_mutex_guard();
    rc |= test_virq_line_boundary();
    if (!rc) printf("SA-1 / S-CPU integration tests: 3/3 passed\n");
    return rc;
}
