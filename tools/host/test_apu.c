/* Host unit tests for the APU (SPC700 + S-DSP + timers + IPL).
 *
 * Build + run (from the repo root):
 *   gcc -std=c99 -O2 -Wall -Wextra -Werror -Isource/core tools/host/test_apu.c source/core/apu.c source/core/spc700.c source/core/dsp.c -o .cache/test_apu && .cache/test_apu
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apu.h"

static int g_checks, g_fail;

#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(got, want) do { long g_ = (long)(got), w_ = (long)(want); g_checks++; \
    if (g_ != w_) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s = %ld (0x%lX), want %ld (0x%lX)\n", \
    __FILE__, __LINE__, #got, g_, (unsigned long)g_, w_, (unsigned long)w_); } } while (0)

static apu_t g_apu;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

/* Fresh APU with `code` at $0200 and PC there (IPL still mapped). */
static apu_t *cpu_setup(const uint8_t *code, int n)
{
    apu_t *a = &g_apu;
    apu_init(a);
    memcpy(&a->aram[0x0200], code, (size_t)n);
    a->cpu.pc = 0x0200;
    return a;
}

static void dsp_w(apu_t *a, uint8_t reg, uint8_t v)
{
    apu_io_write(a, 0xF2, reg);
    apu_io_write(a, 0xF3, v);
}

static uint8_t dsp_r(apu_t *a, uint8_t reg)
{
    apu_io_write(a, 0xF2, reg);
    return apu_io_read(a, 0xF3);
}

/* Runs exactly `frames` DSP samples (CPU spinning on BRA *) and appends
 * the produced frames to out (stereo interleaved). Returns frames read. */
static int run_samples(apu_t *a, int frames, int16_t *out)
{
    apu_run(a, frames * 32);
    return apu_read_samples(a, out, frames);
}

/* ------------------------------------------------------------------ */
/* IPL                                                                 */
/* ------------------------------------------------------------------ */

static int wait_port0(apu_t *a, uint8_t v)
{
    int i;
    for (i = 0; i < 200000; i++) {
        if (apu_cpu_read(a, 0) == v)
            return 1;
        apu_run(a, 24);
    }
    return 0;
}

static void test_ipl_handshake(void)
{
    apu_t *a = &g_apu;
    apu_init(a);
    CHECK_EQ(a->cpu.pc, 0xFFC0);
    CHECK_EQ(apu_cpu_read(a, 0), 0x00);
    apu_run(a, 20000);     /* RAM clear loop + port writes */
    CHECK_EQ(apu_cpu_read(a, 0), 0xAA);
    CHECK_EQ(apu_cpu_read(a, 1), 0xBB);
    /* and the IPL is now spinning at $FFCF waiting for $CC */
    CHECK(a->cpu.pc >= 0xFFCF && a->cpu.pc <= 0xFFD3);
}

static void test_ipl_upload(void)
{
    /* $0200: mov a,#$12 ; inc a ; mov $F6,a ; mov $F7,#$99 ; bra * */
    static const uint8_t prog[] = {
        0xE8, 0x12, 0xBC, 0xC4, 0xF6, 0x8F, 0x99, 0xF7, 0x2F, 0xFE
    };
    const int n = (int)sizeof(prog);
    apu_t *a = &g_apu;
    int i, ok;
    uint8_t kick;

    apu_init(a);
    ok = wait_port0(a, 0xAA) && apu_cpu_read(a, 1) == 0xBB;
    CHECK(ok);

    apu_cpu_write(a, 1, 0x01);                 /* nonzero: transfer */
    apu_cpu_write(a, 2, 0x00);
    apu_cpu_write(a, 3, 0x02);                 /* dest $0200 */
    apu_cpu_write(a, 0, 0xCC);
    CHECK(wait_port0(a, 0xCC));

    for (i = 0; i < n; i++) {
        apu_cpu_write(a, 1, prog[i]);
        apu_cpu_write(a, 0, (uint8_t)i);
        ok = wait_port0(a, (uint8_t)i);
        CHECK(ok);
        if (!ok)
            return;
    }
    kick = (uint8_t)(n + 1);                   /* last index + 2 */
    apu_cpu_write(a, 1, 0x00);                 /* zero: execute */
    apu_cpu_write(a, 2, 0x00);
    apu_cpu_write(a, 3, 0x02);
    apu_cpu_write(a, 0, kick);
    CHECK(wait_port0(a, kick));
    apu_run(a, 200);
    /* (checked only now: the IPL echoes each index before storing it) */
    CHECK(memcmp(&a->aram[0x0200], prog, (size_t)n) == 0);
    CHECK_EQ(apu_cpu_read(a, 2), 0x13);
    CHECK_EQ(apu_cpu_read(a, 3), 0x99);
    CHECK(a->cpu.pc >= 0x0208 && a->cpu.pc <= 0x0209);
}

/* ------------------------------------------------------------------ */
/* CPU opcodes                                                         */
/* ------------------------------------------------------------------ */

#define PSW(a) ((a)->cpu.psw)

static void test_adc_sbc(void)
{
    /* mov a,#$7F ; clrc ; adc a,#$01 */
    static const uint8_t p1[] = { 0xE8, 0x7F, 0x60, 0x88, 0x01 };
    /* mov a,#$FF ; setc ; adc a,#$01 */
    static const uint8_t p2[] = { 0xE8, 0xFF, 0x80, 0x88, 0x01 };
    /* mov a,#$80 ; clrc ; adc a,#$80 */
    static const uint8_t p3[] = { 0xE8, 0x80, 0x60, 0x88, 0x80 };
    /* mov a,#$00 ; setc ; sbc a,#$01 */
    static const uint8_t p4[] = { 0xE8, 0x00, 0x80, 0xA8, 0x01 };
    /* mov a,#$80 ; setc ; sbc a,#$01 */
    static const uint8_t p5[] = { 0xE8, 0x80, 0x80, 0xA8, 0x01 };
    /* mov a,#$15 ; setc ; sbc a,#$01 */
    static const uint8_t p6[] = { 0xE8, 0x15, 0x80, 0xA8, 0x01 };
    apu_t *a;
    int c;

    a = cpu_setup(p1, sizeof p1);
    spc700_step(a); spc700_step(a); c = spc700_step(a);
    CHECK_EQ(c, 2);
    CHECK_EQ(a->cpu.a, 0x80);
    CHECK_EQ(PSW(a) & 0xCB, SPC_N | SPC_V | SPC_H);

    a = cpu_setup(p2, sizeof p2);
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x01);
    CHECK_EQ(PSW(a) & 0xCB, SPC_H | SPC_C);

    a = cpu_setup(p3, sizeof p3);
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x00);
    CHECK_EQ(PSW(a) & 0xCB, SPC_V | SPC_Z | SPC_C);

    a = cpu_setup(p4, sizeof p4);
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0xFF);
    CHECK_EQ(PSW(a) & 0xCB, SPC_N);            /* borrow: C=0, H=0 */

    a = cpu_setup(p5, sizeof p5);
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x7F);
    CHECK_EQ(PSW(a) & 0xCB, SPC_V | SPC_C);

    a = cpu_setup(p6, sizeof p6);
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x14);
    CHECK_EQ(PSW(a) & 0xCB, SPC_H | SPC_C);
}

static void test_cmp_logic(void)
{
    /* mov a,#$40 ; cmp a,#$41 ; mov x,#$41 ; cmp x,#$41 ; mov y,#$05 ;
     * cmp y,#$04 ; mov a,#$F0 ; and a,#$0F ; or a,#$81 ; eor a,#$01 */
    static const uint8_t p[] = {
        0xE8, 0x40, 0x68, 0x41, 0xCD, 0x41, 0xC8, 0x41, 0x8D, 0x05,
        0xAD, 0x04, 0xE8, 0xF0, 0x28, 0x0F, 0x08, 0x81, 0x48, 0x01
    };
    apu_t *a = cpu_setup(p, sizeof p);
    spc700_step(a); spc700_step(a);
    CHECK_EQ(PSW(a) & 0x83, SPC_N);           /* $40-$41: N, no carry */
    spc700_step(a); spc700_step(a);
    CHECK_EQ(PSW(a) & 0x83, SPC_Z | SPC_C);
    spc700_step(a); spc700_step(a);
    CHECK_EQ(PSW(a) & 0x83, SPC_C);
    spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x00);
    CHECK(PSW(a) & SPC_Z);
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x81);
    CHECK(PSW(a) & SPC_N);
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x80);
}

static void test_mul_div(void)
{
    static const uint8_t pm[] = { 0xCF };
    static const uint8_t pd[] = { 0x9E };
    apu_t *a;
    int c;
    unsigned ya, x, mism = 0;

    a = cpu_setup(pm, 1);
    a->cpu.y = 0x12; a->cpu.a = 0x34;
    c = spc700_step(a);
    CHECK_EQ(c, 9);
    CHECK_EQ(a->cpu.y, 0x03);
    CHECK_EQ(a->cpu.a, 0xA8);
    CHECK_EQ(PSW(a) & 0x82, 0);

    a->cpu.pc = 0x200; a->cpu.y = 0x80; a->cpu.a = 0x02;
    spc700_step(a);
    CHECK_EQ(a->cpu.y, 0x01);
    CHECK_EQ(a->cpu.a, 0x00);
    CHECK_EQ(PSW(a) & 0x82, 0);               /* flags from Y only */

    a->cpu.pc = 0x200; a->cpu.y = 0xC0; a->cpu.a = 0x02;
    spc700_step(a);
    CHECK_EQ(a->cpu.y, 0x01);
    CHECK_EQ(a->cpu.a, 0x80);
    CHECK_EQ(PSW(a) & 0x82, 0);

    /* DIV, normal case */
    a = cpu_setup(pd, 1);
    a->cpu.y = 0x12; a->cpu.a = 0x34; a->cpu.x = 0x56;
    c = spc700_step(a);
    CHECK_EQ(c, 12);
    CHECK_EQ(a->cpu.a, 0x36);
    CHECK_EQ(a->cpu.y, 0x10);
    CHECK_EQ(PSW(a) & (SPC_V | SPC_H), 0);

    /* DIV overflow: $FFFF / 1 */
    a->cpu.pc = 0x200; a->cpu.y = 0xFF; a->cpu.a = 0xFF; a->cpu.x = 0x01;
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x01);
    CHECK_EQ(a->cpu.y, 0xFE);
    CHECK_EQ(PSW(a) & (SPC_V | SPC_H), SPC_V | SPC_H);

    /* DIV by zero */
    a->cpu.pc = 0x200; a->cpu.y = 0x12; a->cpu.a = 0x34; a->cpu.x = 0x00;
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0xFF - 0x12);          /* 255 - $1234/256 */
    CHECK_EQ(a->cpu.y, 0x34);
    CHECK(PSW(a) & SPC_V);

    /* Exhaustive check against the bit-serial rotate/subtract model of
     * the hardware divider (independent formulation). */
    for (x = 0; x < 256; x++) {
        for (ya = 0; ya < 0x10000; ya++) {
            unsigned yva = ya, xs = x << 9, i;
            for (i = 0; i < 9; i++) {
                yva <<= 1;
                if (yva & 0x20000)
                    yva = (yva & 0x1FFFF) | 1;
                if (yva >= xs)
                    yva ^= 1;
                if (yva & 1)
                    yva = (yva - xs) & 0x1FFFF;
            }
            a->cpu.pc = 0x200;
            a->cpu.y = (uint8_t)(ya >> 8); a->cpu.a = (uint8_t)ya;
            a->cpu.x = (uint8_t)x;
            spc700_step(a);
            if (a->cpu.a != (yva & 0xFF) || a->cpu.y != (yva >> 9) ||
                !!(PSW(a) & SPC_V) != !!(yva & 0x100)) {
                if (mism < 5)
                    fprintf(stderr, "  DIV mismatch YA=%04X X=%02X: got A=%02X Y=%02X V=%d,"
                            " model A=%02X Y=%02X V=%d\n", ya, x, a->cpu.a, a->cpu.y,
                            !!(PSW(a) & SPC_V), yva & 0xFF, yva >> 9, !!(yva & 0x100));
                mism++;
            }
        }
    }
    CHECK_EQ(mism, 0);
}

static void test_daa_das(void)
{
    /* mov a,#$15 ; clrc ; adc a,#$27 ; daa */
    static const uint8_t p1[] = { 0xE8, 0x15, 0x60, 0x88, 0x27, 0xDF };
    /* mov a,#$99 ; clrc ; adc a,#$01 ; daa */
    static const uint8_t p2[] = { 0xE8, 0x99, 0x60, 0x88, 0x01, 0xDF };
    /* mov a,#$42 ; setc ; sbc a,#$15 ; das */
    static const uint8_t p3[] = { 0xE8, 0x42, 0x80, 0xA8, 0x15, 0xBE };
    /* mov a,#$10 ; setc ; sbc a,#$20 ; das  -> 90, borrow */
    static const uint8_t p4[] = { 0xE8, 0x10, 0x80, 0xA8, 0x20, 0xBE };
    apu_t *a;
    int c;

    a = cpu_setup(p1, sizeof p1);
    spc700_step(a); spc700_step(a); spc700_step(a); c = spc700_step(a);
    CHECK_EQ(c, 3);
    CHECK_EQ(a->cpu.a, 0x42);
    CHECK_EQ(PSW(a) & SPC_C, 0);

    a = cpu_setup(p2, sizeof p2);
    spc700_step(a); spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x00);
    CHECK_EQ(PSW(a) & (SPC_C | SPC_Z), SPC_C | SPC_Z);

    a = cpu_setup(p3, sizeof p3);
    spc700_step(a); spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x27);
    CHECK_EQ(PSW(a) & SPC_C, SPC_C);

    a = cpu_setup(p4, sizeof p4);
    spc700_step(a); spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x90);
    CHECK_EQ(PSW(a) & (SPC_C | SPC_N), SPC_N);
}

static void test_word_ops(void)
{
    /* addw ya,$10 ; subw ya,$10 ; cmpw ya,$10 */
    static const uint8_t pa[] = { 0x7A, 0x10 };
    static const uint8_t ps[] = { 0x9A, 0x10 };
    static const uint8_t pc[] = { 0x5A, 0x10 };
    /* incw $20 ; decw $20 ; movw ya,$20 ; movw $22,ya */
    static const uint8_t pi[] = { 0x3A, 0x20, 0x1A, 0x20, 0xBA, 0x20, 0xDA, 0x22 };
    apu_t *a;
    int c;

#define WORD_CASE(prog, ya_, w_, res_, flags_) do {                         \
        a = cpu_setup(prog, sizeof prog);                                   \
        a->aram[0x10] = (uint8_t)(w_); a->aram[0x11] = (uint8_t)((w_) >> 8); \
        a->cpu.y = (uint8_t)((ya_) >> 8); a->cpu.a = (uint8_t)(ya_);       \
        a->cpu.psw = SPC_C;  /* carry-in must be ignored */                \
        spc700_step(a);                                                     \
        CHECK_EQ((a->cpu.y << 8) | a->cpu.a, res_);                         \
        CHECK_EQ(PSW(a) & 0xCB, flags_);                                    \
    } while (0)

    WORD_CASE(pa, 0x7FFF, 0x0001, 0x8000, SPC_N | SPC_V | SPC_H);
    WORD_CASE(pa, 0xFFFF, 0x0001, 0x0000, SPC_H | SPC_Z | SPC_C);
    WORD_CASE(pa, 0x1234, 0x0100, 0x1334, 0);
    WORD_CASE(ps, 0x0000, 0x0001, 0xFFFF, SPC_N);
    WORD_CASE(ps, 0x8000, 0x0001, 0x7FFF, SPC_V | SPC_C);
    WORD_CASE(ps, 0x1234, 0x1234, 0x0000, SPC_H | SPC_Z | SPC_C);
    WORD_CASE(ps, 0x1000, 0x0001, 0x0FFF, SPC_C);   /* borrow from bit 12 */

    a = cpu_setup(pc, sizeof pc);
    a->aram[0x10] = 0x00; a->aram[0x11] = 0x20;
    a->cpu.y = 0x10; a->cpu.a = 0x00; a->cpu.psw = SPC_V | SPC_H;
    c = spc700_step(a);
    CHECK_EQ(c, 4);
    CHECK_EQ(PSW(a) & 0xCB, SPC_N | SPC_V | SPC_H);  /* V,H untouched */
    a->cpu.pc = 0x200; a->cpu.y = 0x20; a->cpu.psw = 0;
    spc700_step(a);
    CHECK_EQ(PSW(a) & 0xCB, SPC_Z | SPC_C);

    a = cpu_setup(pi, sizeof pi);
    a->aram[0x20] = 0xFF; a->aram[0x21] = 0x7F;
    c = spc700_step(a);                        /* INCW -> $8000 */
    CHECK_EQ(c, 6);
    CHECK_EQ(a->aram[0x20], 0x00);
    CHECK_EQ(a->aram[0x21], 0x80);
    CHECK_EQ(PSW(a) & 0x82, SPC_N);
    spc700_step(a);                            /* DECW -> $7FFF */
    CHECK_EQ(a->aram[0x21], 0x7F);
    CHECK_EQ(PSW(a) & 0x82, 0);
    c = spc700_step(a);                        /* MOVW YA,$20 */
    CHECK_EQ(c, 5);
    CHECK_EQ(a->cpu.y, 0x7F);
    CHECK_EQ(a->cpu.a, 0xFF);
    spc700_step(a);                            /* MOVW $22,YA */
    CHECK_EQ(a->aram[0x22], 0xFF);
    CHECK_EQ(a->aram[0x23], 0x7F);
#undef WORD_CASE
}

static void test_branch_timing(void)
{
    /* $10 = %00000100 ; bbs $10.2,+2 */
    static const uint8_t p1[] = { 0x43, 0x10, 0x02 };     /* BBS bit2 */
    static const uint8_t p2[] = { 0x53, 0x10, 0x02 };     /* BBC bit2 */
    static const uint8_t p3[] = { 0x03, 0x10, 0x02 };     /* BBS bit0 */
    static const uint8_t p4[] = { 0x13, 0x10, 0xFD };     /* BBC bit0, -3 */
    static const uint8_t p5[] = { 0xD0, 0x10 };           /* BNE */
    static const uint8_t p6[] = { 0x2E, 0x10, 0x05 };     /* CBNE $10 */
    static const uint8_t p7[] = { 0x6E, 0x10, 0x05 };     /* DBNZ $10 */
    static const uint8_t p8[] = { 0xFE, 0x05 };           /* DBNZ Y */
    apu_t *a;
    int c;

    a = cpu_setup(p1, sizeof p1); a->aram[0x10] = 0x04;
    c = spc700_step(a); CHECK_EQ(c, 7); CHECK_EQ(a->cpu.pc, 0x205);
    a = cpu_setup(p2, sizeof p2); a->aram[0x10] = 0x04;
    c = spc700_step(a); CHECK_EQ(c, 5); CHECK_EQ(a->cpu.pc, 0x203);
    a = cpu_setup(p3, sizeof p3); a->aram[0x10] = 0x04;
    c = spc700_step(a); CHECK_EQ(c, 5); CHECK_EQ(a->cpu.pc, 0x203);
    a = cpu_setup(p4, sizeof p4); a->aram[0x10] = 0x04;
    c = spc700_step(a); CHECK_EQ(c, 7); CHECK_EQ(a->cpu.pc, 0x200);

    a = cpu_setup(p5, sizeof p5); a->cpu.psw = 0;
    c = spc700_step(a); CHECK_EQ(c, 4); CHECK_EQ(a->cpu.pc, 0x212);
    a = cpu_setup(p5, sizeof p5); a->cpu.psw = SPC_Z;
    c = spc700_step(a); CHECK_EQ(c, 2); CHECK_EQ(a->cpu.pc, 0x202);

    a = cpu_setup(p6, sizeof p6); a->aram[0x10] = 0x33; a->cpu.a = 0x33;
    c = spc700_step(a); CHECK_EQ(c, 5);
    a = cpu_setup(p6, sizeof p6); a->aram[0x10] = 0x33; a->cpu.a = 0x34;
    c = spc700_step(a); CHECK_EQ(c, 7); CHECK_EQ(a->cpu.pc, 0x208);

    a = cpu_setup(p7, sizeof p7); a->aram[0x10] = 0x02;
    c = spc700_step(a); CHECK_EQ(c, 7); CHECK_EQ(a->aram[0x10], 0x01);
    a->cpu.pc = 0x200;
    c = spc700_step(a); CHECK_EQ(c, 5); CHECK_EQ(a->aram[0x10], 0x00);

    a = cpu_setup(p8, sizeof p8); a->cpu.y = 1;
    c = spc700_step(a); CHECK_EQ(c, 4); CHECK_EQ(a->cpu.y, 0);
    a->cpu.pc = 0x200;
    c = spc700_step(a); CHECK_EQ(c, 6); CHECK_EQ(a->cpu.y, 0xFF);
}

static void test_bit_ops(void)
{
    /* tset1 $0300 ; tclr1 $0301 */
    static const uint8_t pt[] = { 0x0E, 0x00, 0x03, 0x4E, 0x01, 0x03 };
    /* set1 $10.7 ; clr1 $10.0 ; mov1 c,$0300.3 ; not1 $0300.0 ;
     * and1 c,/$0300.0 ; or1 c,$0300.1 ; eor1 c,$0300.1 ; mov1 $0301.6,c */
    static const uint8_t pb[] = {
        0xE2, 0x10, 0x12, 0x10,
        0xAA, 0x00, 0x63,          /* $0300 bit 3 -> ((3<<13)|$300) = $6300 */
        0xEA, 0x00, 0x03,          /* bit 0 */
        0x6A, 0x00, 0x03,
        0x0A, 0x00, 0x23,          /* bit 1 */
        0x8A, 0x00, 0x23,
        0xCA, 0x01, 0xC3           /* $0301 bit 6 */
    };
    apu_t *a;
    int c;

    a = cpu_setup(pt, sizeof pt);
    a->cpu.a = 0x0F; a->aram[0x300] = 0xF0; a->aram[0x301] = 0xFF;
    c = spc700_step(a);
    CHECK_EQ(c, 6);
    CHECK_EQ(a->aram[0x300], 0xFF);
    CHECK_EQ(PSW(a) & 0x82, 0);                /* $0F - $F0 = $1F */
    spc700_step(a);
    CHECK_EQ(a->aram[0x301], 0xF0);
    CHECK_EQ(PSW(a) & 0x82, 0);                /* $0F - $FF = $10 */

    a = cpu_setup(pt, sizeof pt);
    a->cpu.a = 0x0F; a->aram[0x300] = 0x0F;
    spc700_step(a);
    CHECK_EQ(a->aram[0x300], 0x0F);
    CHECK_EQ(PSW(a) & 0x82, SPC_Z);

    a = cpu_setup(pb, sizeof pb);
    a->aram[0x10] = 0x01; a->aram[0x300] = 0x08; a->aram[0x301] = 0x00;
    a->cpu.psw = 0;
    spc700_step(a); CHECK_EQ(a->aram[0x10], 0x81);
    spc700_step(a); CHECK_EQ(a->aram[0x10], 0x80);
    c = spc700_step(a); CHECK_EQ(c, 4); CHECK_EQ(PSW(a) & SPC_C, SPC_C);  /* MOV1 */
    spc700_step(a); CHECK_EQ(a->aram[0x300], 0x09);                      /* NOT1 */
    spc700_step(a); CHECK_EQ(PSW(a) & SPC_C, 0);       /* AND1 C,/1 -> 0 */
    spc700_step(a); CHECK_EQ(PSW(a) & SPC_C, 0);       /* OR1 C,0 -> 0 */
    a->aram[0x300] |= 0x02;
    a->cpu.pc = 0x20D;
    spc700_step(a); CHECK_EQ(PSW(a) & SPC_C, SPC_C);   /* OR1 C,1 -> 1 */
    spc700_step(a); CHECK_EQ(PSW(a) & SPC_C, 0);       /* EOR1 1^1 -> 0 */
    PSW(a) |= SPC_C;
    c = spc700_step(a); CHECK_EQ(c, 6); CHECK_EQ(a->aram[0x301], 0x40);   /* MOV1 m,C */
}

static void test_stack_calls(void)
{
    /* $0200: call $0210 ; nop
     * $0210: push a ; pop x ; tcall 0 ... (vector $FFDE -> $0230)
     * $0230: pcall $40 -> $FF40: ret ; ret */
    apu_t *a;
    static const uint8_t p[] = { 0x3F, 0x10, 0x02, 0x00 };
    int c;

    a = cpu_setup(p, sizeof p);
    a->ipl_enabled = 0;                         /* TCALL vectors from RAM */
    a->aram[0x210] = 0x2D;  /* push a */
    a->aram[0x211] = 0xCE;  /* pop x  */
    a->aram[0x212] = 0x01;  /* tcall 0 */
    a->aram[0x213] = 0x6F;  /* ret */
    a->aram[0xFFDE] = 0x30; a->aram[0xFFDF] = 0x02;
    a->aram[0x230] = 0x4F; a->aram[0x231] = 0x40;   /* pcall $40 */
    a->aram[0x232] = 0x6F;                          /* ret */
    a->aram[0xFF40] = 0x6F;                         /* ret */
    a->cpu.a = 0x5A;
    a->cpu.sp = 0xEF;

    c = spc700_step(a); CHECK_EQ(c, 8); CHECK_EQ(a->cpu.pc, 0x210);
    CHECK_EQ(a->cpu.sp, 0xED);
    CHECK_EQ(a->aram[0x1EF], 0x02); CHECK_EQ(a->aram[0x1EE], 0x03);
    spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.x, 0x5A);
    c = spc700_step(a); CHECK_EQ(c, 8); CHECK_EQ(a->cpu.pc, 0x230);
    c = spc700_step(a); CHECK_EQ(c, 6); CHECK_EQ(a->cpu.pc, 0xFF40);
    spc700_step(a); CHECK_EQ(a->cpu.pc, 0x232);
    spc700_step(a); CHECK_EQ(a->cpu.pc, 0x213);
    c = spc700_step(a); CHECK_EQ(c, 5); CHECK_EQ(a->cpu.pc, 0x203);
    CHECK_EQ(a->cpu.sp, 0xEF);

    /* BRK / RETI */
    {
        static const uint8_t pk[] = { 0x0F };
        a = cpu_setup(pk, 1);
        a->ipl_enabled = 0;
        a->aram[0xFFDE] = 0x00; a->aram[0xFFDF] = 0x03;
        a->aram[0x300] = 0x7F;               /* reti */
        a->cpu.psw = SPC_C | SPC_I;
        c = spc700_step(a); CHECK_EQ(c, 8);
        CHECK_EQ(a->cpu.pc, 0x300);
        CHECK_EQ(PSW(a) & (SPC_B | SPC_I | SPC_C), SPC_B | SPC_C);
        c = spc700_step(a); CHECK_EQ(c, 6);
        CHECK_EQ(a->cpu.pc, 0x201);
        CHECK_EQ(PSW(a), SPC_C | SPC_I);
    }
}

static void test_direct_page_and_misc(void)
{
    /* setp ; mov a,#$77 ; mov $10,a ; clrp ; mov $10,a+... */
    static const uint8_t p[] = {
        0x40, 0xE8, 0x77, 0xC4, 0x10,   /* setp ; mov a,#$77 ; mov $10,a */
        0x20, 0xE4, 0x10,               /* clrp ; mov a,$10 */
        0x9F,                           /* xcn a */
        0xCD, 0x30, 0xAF, 0xAF,         /* mov x,#$30 ; mov (x)+,a x2 */
        0xBF                            /* mov a,(x)+  ($32) */
    };
    apu_t *a = cpu_setup(p, sizeof p);
    a->aram[0x10] = 0x11;
    a->aram[0x32] = 0x99;
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->aram[0x110], 0x77);
    CHECK_EQ(a->aram[0x010], 0x11);
    spc700_step(a); spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x11);
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x11);
    a->cpu.a = 0x12;
    a->cpu.pc = 0x208;
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x21);
    spc700_step(a); spc700_step(a); spc700_step(a);
    CHECK_EQ(a->aram[0x30], 0x21);
    CHECK_EQ(a->aram[0x31], 0x21);
    spc700_step(a);
    CHECK_EQ(a->cpu.a, 0x99);
    CHECK_EQ(a->cpu.x, 0x33);
    CHECK(PSW(a) & SPC_N);
}

/* ------------------------------------------------------------------ */
/* Timers / clocking                                                   */
/* ------------------------------------------------------------------ */

static void test_timers(void)
{
    static const uint8_t spin[] = { 0x2F, 0xFE };   /* bra * (4 clocks) */
    apu_t *a = cpu_setup(spin, sizeof spin);

    apu_io_write(a, 0xFC, 4);          /* T2 target 4 -> 16 kHz */
    apu_io_write(a, 0xFA, 1);          /* T0 target 1 -> 8 kHz  */
    apu_io_write(a, 0xF1, 0x85);       /* enable T0,T2; keep IPL */
    apu_run(a, 16 * 4 * 5 + 8);        /* 328 clocks = 82 x BRA */
    CHECK_EQ(a->total_cycles, 328);
    CHECK_EQ(a->timer[2].counter, 5);  /* 20 ticks / 4 */
    CHECK_EQ(a->timer[0].counter, 2);  /* 328 / 128 */
    apu_run(a, 16 * 4 * 20);           /* +20 -> 25 & 15 = 9 */
    CHECK_EQ(apu_io_read(a, 0xFF), 9);
    CHECK_EQ(apu_io_read(a, 0xFF), 0); /* read clears */
    CHECK_EQ(apu_io_read(a, 0xFE), 0); /* T1 disabled */

    /* re-enable 0->1 resets the stage counters */
    apu_io_write(a, 0xF1, 0x81);       /* T2 off */
    apu_io_write(a, 0xF1, 0x85);       /* T2 on: div/counter reset */
    CHECK_EQ(a->timer[2].div, 0);
    CHECK_EQ(a->timer[2].counter, 0);

    /* target 0 means 256 */
    apu_io_write(a, 0xFC, 0);
    apu_io_write(a, 0xF1, 0x81);
    apu_io_write(a, 0xF1, 0x85);
    a->timer[2].counter = 0;
    apu_run(a, 16 * 255);
    CHECK(a->timer[2].counter <= 1);
    apu_run(a, 16 * 256);
    CHECK(a->timer[2].counter >= 1 && a->timer[2].counter <= 2);

    /* a MOV store does a dummy read of $FD: counter cleared */
    {
        /* mov $FD,a ; bra * */
        static const uint8_t p[] = { 0xC4, 0xFD, 0x2F, 0xFE };
        a = cpu_setup(p, sizeof p);
        a->timer[0].counter = 7;
        spc700_step(a);
        CHECK_EQ(a->timer[0].counter, 0);
    }
}

static void test_run_accounting(void)
{
    static const uint8_t spin[] = { 0x00, 0x2F, 0xFD };   /* nop ; bra -3 */
    apu_t *a = cpu_setup(spin, sizeof spin);
    static int16_t buf[APU_SAMPLE_FRAMES * 2];
    int64_t sum = 0;
    int i, got;
    for (i = 0; i < 1000; i++) {
        int32_t n = 1 + (i * 37) % 23;
        apu_run(a, n);
        sum += n;
        /* clocks executed = requested + overshoot (<= one instruction) */
        CHECK((int64_t)a->total_cycles + a->debt == sum);
    }
    CHECK(a->debt <= 0 && a->debt > -12);
    got = apu_read_samples(a, buf, APU_SAMPLE_FRAMES);
    CHECK_EQ(got, (int)(a->total_cycles / 32));

    /* ring overflow keeps the newest APU_SAMPLE_FRAMES frames */
    apu_run(a, (APU_SAMPLE_FRAMES + 100) * 32);
    CHECK_EQ(a->s_count, APU_SAMPLE_FRAMES);
    got = apu_read_samples(a, buf, 10);
    CHECK_EQ(got, 10);
    CHECK_EQ(a->s_count, APU_SAMPLE_FRAMES - 10);

    /* SLEEP halts the CPU but time keeps running */
    {
        static const uint8_t ps[] = { 0xEF };
        a = cpu_setup(ps, 1);
        apu_run(a, 1000);
        CHECK(a->cpu.halted);
        CHECK_EQ(a->total_cycles, 1000);
        CHECK_EQ(a->s_count, 1000 / 32);
    }
}

/* ------------------------------------------------------------------ */
/* DSP                                                                 */
/* ------------------------------------------------------------------ */

/* Reference BRR decoder using the published filter coefficients
 * (fullsnes formulation, operating on 15-bit values). Returns the
 * 15-bit sample. */
static int ref_brr(int nib, int shift, int filter, int old, int older)
{
    long s = nib;
    if (shift <= 12)
        s = (s * (1L << shift)) >> 1;
    else
        s = nib < 0 ? -2048 : 0;
    switch (filter) {
    case 1: s += old + ((-old) >> 4); break;
    case 2: s += 2L * old + ((-3L * old) >> 5) - older + (older >> 4); break;
    case 3: s += 2L * old + ((-13L * old) >> 6) - older + ((3L * older) >> 4); break;
    default: break;
    }
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    return (int16_t)(uint16_t)((unsigned long)s << 1 & 0xFFFF) >> 1;
}

static void test_brr_decode(void)
{
    static uint8_t ram[0x10000];
    dsp_voice_t v;
    int blk, i, mism = 0;
    unsigned rng = 12345;
    int old = 0, older = 0;

    /* hand-computed: shift 12, filter 0, bytes $7F -> 7, -1 */
    memset(&v, 0, sizeof v);
    memset(ram, 0, sizeof ram);
    ram[0x1000] = 0xC0;
    ram[0x1001] = 0x7F; ram[0x1002] = 0x80;
    v.brr_addr = 0x1000; v.brr_offset = 1;
    dsp_decode_brr(&v, ram, 0xC0);
    CHECK_EQ(v.buf[0], 28672);       /* (7<<12)>>1 = 14336, x2 */
    CHECK_EQ(v.buf[1], -4096);       /* (-1<<12)>>1 = -2048, x2 */
    CHECK_EQ(v.buf[2], -32768);      /* (-8<<12)>>1 = -16384, x2 */
    CHECK_EQ(v.buf[3], 0);
    CHECK_EQ(v.buf[12], v.buf[0]);   /* wrap copy */
    CHECK_EQ(v.buf_pos, 4);

    /* hand-computed: filter 1, shift 0: 1 + prev*15/16 */
    memset(&v, 0, sizeof v);
    ram[0x1000] = 0x04;
    ram[0x1001] = 0x11; ram[0x1002] = 0x11;
    v.brr_addr = 0x1000; v.brr_offset = 1;
    v.buf[11] = v.buf[23] = 2 * 1000;          /* previous sample = 1000 */
    dsp_decode_brr(&v, ram, 0x04);
    /* s = (1<<0)>>1 = 0; + 1000 + (-1000>>4 = -63) = 937 */
    CHECK_EQ(v.buf[0], 2 * 937);

    /* random blocks with every filter/range, against the reference */
    memset(&v, 0, sizeof v);
    for (blk = 0; blk < 4000; blk++) {
        int header, filter, shift;
        rng = rng * 1103515245u + 12345u;
        filter = (int)(rng >> 16) & 3;
        shift = (int)(rng >> 20) & 15;
        if (blk < 64)
            shift = blk & 15, filter = (blk >> 4) & 3;
        header = (shift << 4) | (filter << 2);
        ram[0x2000] = (uint8_t)header;
        for (i = 1; i < 9; i++) {
            rng = rng * 1103515245u + 12345u;
            ram[0x2000 + i] = (uint8_t)(rng >> 23);
        }
        v.brr_addr = 0x2000;
        for (v.brr_offset = 1; v.brr_offset < 9; v.brr_offset += 2) {
            int start = v.buf_pos;
            dsp_decode_brr(&v, ram, header);
            for (i = 0; i < 4; i++) {
                int byte = ram[0x2000 + v.brr_offset + (i >> 1)];
                int nib = (i & 1) ? (byte & 15) : (byte >> 4);
                int want;
                nib = (nib ^ 8) - 8;
                want = ref_brr(nib, shift, filter, old, older);
                older = old;
                old = want;
                if (v.buf[start + i] != want * 2) {
                    if (mism < 5)
                        fprintf(stderr, "  BRR mismatch blk %d hdr %02X: got %d want %d\n",
                                blk, header, v.buf[start + i], want * 2);
                    mism++;
                }
            }
        }
    }
    CHECK_EQ(mism, 0);
}

/* Common DSP scene: CPU spinning at $0200, DIR = $0300, FLG cleared. */
static apu_t *dsp_setup(uint8_t flg)
{
    static const uint8_t spin[] = { 0x2F, 0xFE };
    apu_t *a = cpu_setup(spin, sizeof spin);
    dsp_w(a, DSP_DIR, 0x03);
    dsp_w(a, DSP_MVOLL, 0x7F);
    dsp_w(a, DSP_MVOLR, 0x7F);
    dsp_w(a, DSP_FLG, flg);
    return a;
}

static void put_brr(apu_t *a, unsigned addr, int nblocks, uint8_t last_flags,
                    uint8_t data)
{
    int b, i;
    for (b = 0; b < nblocks; b++) {
        a->aram[addr + b * 9] = (uint8_t)(0x80 | (b == nblocks - 1 ? last_flags : 0));
        for (i = 1; i < 9; i++)
            a->aram[addr + b * 9 + i] = data;
    }
}

static void voice_setup(apu_t *a, int v, int srcn, unsigned start, unsigned loop)
{
    uint8_t base = (uint8_t)(v * 0x10);
    a->aram[0x300 + srcn * 4 + 0] = (uint8_t)start;
    a->aram[0x300 + srcn * 4 + 1] = (uint8_t)(start >> 8);
    a->aram[0x300 + srcn * 4 + 2] = (uint8_t)loop;
    a->aram[0x300 + srcn * 4 + 3] = (uint8_t)(loop >> 8);
    dsp_w(a, base | DSP_V_VOLL, 0x7F);
    dsp_w(a, base | DSP_V_VOLR, 0x7F);
    dsp_w(a, base | DSP_V_PITCHL, 0x00);
    dsp_w(a, base | DSP_V_PITCHH, 0x10);    /* 1.0 */
    dsp_w(a, base | DSP_V_SRCN, (uint8_t)srcn);
    dsp_w(a, base | DSP_V_ADSR1, 0x00);     /* GAIN mode */
    dsp_w(a, base | DSP_V_GAIN, 0x7F);      /* direct, max */
}

static void test_dsp_kon(void)
{
    static int16_t buf[4096 * 2];
    apu_t *a = dsp_setup(0x20);
    int i, first = -1, n;

    put_brr(a, 0x1000, 1, 0x03, 0x77);       /* looping constant +7 */
    voice_setup(a, 0, 0, 0x1000, 0x1000);
    apu_run(a, 32 * 4);                      /* settle */
    apu_read_samples(a, buf, 4096);

    dsp_w(a, DSP_KON, 0x01);
    n = run_samples(a, 40, buf);
    CHECK_EQ(n, 40);
    for (i = 0; i < n; i++)
        if (buf[i * 2] != 0) { first = i; break; }
    /* KON is polled every other sample, then 5 samples of KON delay; the
     * first audible sample is the 7th or 8th after the write */
    CHECK(first == 6 || first == 7);
    CHECK(buf[(n - 1) * 2] > 1500 && buf[(n - 1) * 2] < 1800);
    CHECK_EQ(buf[(n - 1) * 2], buf[(n - 1) * 2 + 1]);
    CHECK_EQ(dsp_r(a, DSP_V_ENVX), 0x7F);
    CHECK(dsp_r(a, DSP_V_OUTX) > 0);

    /* KOFF -> release: env falls by 8 per sample, silent after 254 */
    dsp_w(a, DSP_KOFF, 0x01);
    run_samples(a, 10, buf);
    CHECK(dsp_r(a, DSP_V_ENVX) < 0x7F);
    run_samples(a, 300, buf);
    CHECK_EQ(dsp_r(a, DSP_V_ENVX), 0);
    CHECK_EQ(buf[299 * 2], 0);

    /* FLG mute */
    dsp_w(a, DSP_KOFF, 0x00);
    dsp_w(a, DSP_KON, 0x01);
    run_samples(a, 20, buf);
    CHECK(buf[19 * 2] != 0);
    dsp_w(a, DSP_FLG, 0x60);
    run_samples(a, 2, buf);
    CHECK_EQ(buf[1 * 2], 0);
    /* FLG soft reset silences voices */
    dsp_w(a, DSP_FLG, 0xA0);
    run_samples(a, 2, buf);
    CHECK_EQ(dsp_r(a, DSP_V_ENVX), 0);
}

static void test_dsp_gain_linear(void)
{
    static int16_t buf[64 * 2];
    apu_t *a = dsp_setup(0x20);
    int i, prev, ups = 0;
    put_brr(a, 0x1000, 1, 0x03, 0x77);
    voice_setup(a, 0, 0, 0x1000, 0x1000);
    dsp_w(a, DSP_V_GAIN, 0xDF);              /* linear increase, rate 31 */
    dsp_w(a, DSP_KON, 0x01);
    run_samples(a, 10, buf);
    prev = dsp_r(a, DSP_V_ENVX);
    for (i = 0; i < 20; i++) {
        int e;
        run_samples(a, 1, buf);
        e = dsp_r(a, DSP_V_ENVX);
        if (e == prev + 2)                   /* +0x20 per sample = +2 ENVX */
            ups++;
        prev = e;
    }
    CHECK_EQ(ups, 20);
}

static void test_dsp_endx(void)
{
    static int16_t buf[256 * 2];
    apu_t *a = dsp_setup(0x20);
    int i, set_at = -1;

    put_brr(a, 0x1100, 2, 0x03, 0x22);       /* 2 blocks, loop */
    put_brr(a, 0x1200, 2, 0x01, 0x22);       /* 2 blocks, end no loop */
    voice_setup(a, 1, 1, 0x1100, 0x1100);
    voice_setup(a, 2, 2, 0x1200, 0x1200);
    a->dsp.regs[DSP_ENDX] = 0xFF;            /* stale bits */
    dsp_w(a, DSP_ENDX, 0x55);                /* any write clears */
    CHECK_EQ(dsp_r(a, DSP_ENDX), 0);
    a->dsp.regs[DSP_ENDX] = 0x06;            /* KON must clear these */
    dsp_w(a, DSP_KON, 0x06);
    for (i = 0; i < 80; i++) {
        run_samples(a, 1, buf);
        if (i == 3)
            CHECK_EQ(dsp_r(a, DSP_ENDX) & 0x06, 0);
        if (i == 9) {
            CHECK_EQ(dsp_r(a, 0x18), 0x7F);  /* voice 1 ENVX */
            CHECK_EQ(dsp_r(a, 0x28), 0x7F);  /* voice 2 ENVX */
        }
        if (i > 3 && set_at < 0 && (dsp_r(a, DSP_ENDX) & 0x02))
            set_at = i;
    }
    /* KON polled at sample 1; delay samples 3-5 pre-decode 12 samples
     * (3 of block 0's 4 groups); at pitch 1.0 the remaining 5 groups are
     * decoded every 4th sample from sample 11 on: last one at sample 27,
     * which sets ENDX. */
    CHECK_EQ(set_at, 27);
    CHECK(dsp_r(a, DSP_ENDX) & 0x04);        /* voice 2 ended too */
    CHECK_EQ(dsp_r(a, 0x28), 0);             /* ...and went silent */
    CHECK_EQ(a->dsp.voice[2].env_mode, DSP_ENV_RELEASE);
    CHECK_EQ(dsp_r(a, 0x18), 0x7F);          /* looping voice still on */
}

static void test_dsp_echo(void)
{
    static int16_t buf[2048 * 2];
    apu_t *a = dsp_setup(0x00);              /* echo writes enabled */
    int i, n, d0 = -1, d1 = -1, e0 = -1, peak_d = 0, peak_e = 0;

    put_brr(a, 0x1000, 4, 0x01, 0x77);       /* ~70 samples one-shot */
    voice_setup(a, 0, 0, 0x1000, 0x1000);
    dsp_w(a, DSP_ESA, 0x80);                 /* echo buffer at $8000 */
    dsp_w(a, DSP_EDL, 0x01);                 /* 16 ms = 512 samples */
    dsp_w(a, DSP_EFB, 0x00);
    dsp_w(a, DSP_FIR + 0x70, 0x7F);          /* tap 7 (newest) only */
    dsp_w(a, DSP_EVOLL, 0x7F);
    dsp_w(a, DSP_EVOLR, 0x7F);
    dsp_w(a, DSP_EON, 0x01);
    run_samples(a, 4, buf);                  /* let EDL latch */
    dsp_w(a, DSP_KON, 0x01);
    n = run_samples(a, 1500, buf);
    CHECK_EQ(n, 1500);
    for (i = 0; i < n; i++) {
        int s = buf[i * 2];
        if (d0 < 0) { if (s) d0 = i; }
        else if (d1 < 0) { if (!s) d1 = i; }
        else if (e0 < 0) { if (s) e0 = i; }
    }
    CHECK(d0 > 0 && d1 > d0 && e0 > d1);
    CHECK_EQ(e0 - d0, 512);
    for (i = d0; i < d1; i++) {
        if (buf[i * 2] > peak_d) peak_d = buf[i * 2];
        if (buf[(i + 512) * 2] > peak_e) peak_e = buf[(i + 512) * 2];
    }
    CHECK(peak_d > 1000);
    CHECK(peak_e * 100 > peak_d * 95 && peak_e * 100 < peak_d * 105);
    /* only one repeat with EFB = 0 */
    for (i = d1 + 512 + 2; i < n; i++)
        if (buf[i * 2] != 0) break;
    CHECK_EQ(i, n);

    /* FLG.5 set: nothing written to the echo buffer */
    a = dsp_setup(0x20);
    put_brr(a, 0x1000, 4, 0x01, 0x77);
    voice_setup(a, 0, 0, 0x1000, 0x1000);
    dsp_w(a, DSP_ESA, 0x80);
    dsp_w(a, DSP_EDL, 0x01);
    dsp_w(a, DSP_EON, 0x01);
    dsp_w(a, DSP_KON, 0x01);
    run_samples(a, 200, buf);
    for (i = 0; i < 0x800; i++)
        if (a->aram[0x8000 + i]) break;
    CHECK_EQ(i, 0x800);
}

int main(void)
{
    test_ipl_handshake();
    test_ipl_upload();
    test_adc_sbc();
    test_cmp_logic();
    test_mul_div();
    test_daa_das();
    test_word_ops();
    test_branch_timing();
    test_bit_ops();
    test_stack_calls();
    test_direct_page_and_misc();
    test_timers();
    test_run_accounting();
    test_brr_decode();
    test_dsp_kon();
    test_dsp_gain_linear();
    test_dsp_endx();
    test_dsp_echo();

    printf("test_apu: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
