/* SMRPG runtime -- SPC700 interpreter.
 *
 * Instruction-granular: each call to spc700_step() executes one whole
 * instruction and returns its clock count. Bus accesses happen in the
 * hardware order (including the dummy reads that MOV-store instructions
 * perform on their destination, which matter for the read-clear timer
 * counters at $FD-$FF).
 */
#include "apu.h"

/* Standard SNES IPL boot ROM, mapped at $FFC0-$FFFF when CONTROL.7 = 1. */
static const uint8_t ipl_rom[64] = {
    0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0xC6, 0x1D, 0xD0,
    0xFC, 0x8F, 0xAA, 0xF4, 0x8F, 0xBB, 0xF5, 0x78,
    0xCC, 0xF4, 0xD0, 0xFB, 0x2F, 0x19, 0xEB, 0xF4,
    0xD0, 0xFC, 0x7E, 0xF4, 0xD0, 0x0B, 0xE4, 0xF5,
    0xCB, 0xF4, 0xD7, 0x00, 0xFC, 0xD0, 0xF3, 0xAB,
    0x01, 0x10, 0xEF, 0x7E, 0xF4, 0x10, 0xEB, 0xBA,
    0xF6, 0xDA, 0x00, 0xBA, 0xF4, 0xC4, 0xF4, 0xDD,
    0x5D, 0xD0, 0xDB, 0x1F, 0x00, 0x00, 0xC0, 0xFF
};

/* Base clock counts; conditional branches listed as NOT taken (+2 when
 * taken is added at execution time). */
static const uint8_t cycle_table[256] = {
/*  0  1  2  3  4  5  6  7  8  9  A  B  C  D  E  F */
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 6, 8,  /* 0 */
    2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 4, 6,  /* 1 */
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 5, 4,  /* 2 */
    2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 3, 8,  /* 3 */
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 6, 6,  /* 4 */
    2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 4, 5, 2, 2, 4, 3,  /* 5 */
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 5, 5,  /* 6 */
    2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 6,  /* 7 */
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 2, 4, 5,  /* 8 */
    2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2,12, 5,  /* 9 */
    3, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 2, 4, 4,  /* A */
    2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 4,  /* B */
    3, 8, 4, 5, 4, 5, 4, 7, 2, 5, 6, 4, 5, 2, 4, 9,  /* C */
    2, 8, 4, 5, 5, 6, 6, 7, 4, 5, 5, 5, 2, 2, 6, 3,  /* D */
    2, 8, 4, 5, 3, 4, 3, 6, 2, 4, 5, 3, 4, 3, 4, 3,  /* E */
    2, 8, 4, 5, 4, 5, 5, 6, 3, 4, 5, 4, 2, 2, 4, 3   /* F */
};

/* ------------------------------------------------------------------ */
/* Bus                                                                 */
/* ------------------------------------------------------------------ */

static inline uint8_t rd(apu_t *a, unsigned addr)
{
    if ((addr & 0xFFF0) == 0x00F0)
        return apu_io_read(a, addr);
    if (addr >= 0xFFC0 && a->ipl_enabled)
        return ipl_rom[addr & 0x3F];
    return a->aram[addr];
}

static inline void wr(apu_t *a, unsigned addr, uint8_t v)
{
    if ((addr & 0xFFF0) == 0x00F0)
        apu_io_write(a, addr, v);
    else
        a->aram[addr] = v;   /* RAM is written even under the IPL ROM */
}

void spc700_reset(apu_t *a)
{
    spc700_t *c = &a->cpu;
    c->a = 0;
    c->x = 0;
    c->y = 0;
    c->sp = 0xEF;
    c->psw = SPC_Z;
    c->halted = 0;
    c->pc = (uint16_t)(rd(a, 0xFFFE) | (rd(a, 0xFFFF) << 8));
}

/* ------------------------------------------------------------------ */
/* ALU helpers                                                         */
/* ------------------------------------------------------------------ */

#define NZ_OF(p, v) \
    ((uint8_t)(((p) & ~(SPC_N | SPC_Z)) | ((v) & 0x80) | (((v) & 0xFF) ? 0 : SPC_Z)))

static inline uint8_t op_adc(uint8_t x, uint8_t y, uint8_t *pp)
{
    unsigned r = (unsigned)x + y + (*pp & SPC_C);
    uint8_t p = (uint8_t)(*pp & ~(SPC_N | SPC_V | SPC_H | SPC_Z | SPC_C));
    if (r > 0xFF) p |= SPC_C;
    if (~(x ^ y) & (x ^ r) & 0x80) p |= SPC_V;
    if ((x ^ y ^ r) & 0x10) p |= SPC_H;
    r &= 0xFF;
    *pp = NZ_OF(p, r);
    return (uint8_t)r;
}

/* op: 0 OR, 1 AND, 2 EOR, 3 CMP (returns x), 4 ADC, 5 SBC */
static inline uint8_t op_alu(unsigned op, uint8_t x, uint8_t y, uint8_t *pp)
{
    unsigned r;
    switch (op) {
    case 0: r = x | y; break;
    case 1: r = x & y; break;
    case 2: r = x ^ y; break;
    case 3:
        r = (unsigned)x - y;
        *pp = (uint8_t)((*pp & ~SPC_C) | (x >= y ? SPC_C : 0));
        *pp = NZ_OF(*pp, r);
        return x;
    case 4: return op_adc(x, y, pp);
    default: return op_adc(x, (uint8_t)~y, pp);
    }
    *pp = NZ_OF(*pp, r);
    return (uint8_t)r;
}

/* op: 0 ASL, 1 ROL, 2 LSR, 3 ROR, 4 DEC, 5 INC */
static inline uint8_t op_shift(unsigned op, uint8_t v, uint8_t *pp)
{
    unsigned r;
    uint8_t p = *pp;
    unsigned cin = p & SPC_C;
    switch (op) {
    case 0: p = (uint8_t)((p & ~SPC_C) | (v >> 7)); r = (unsigned)v << 1; break;
    case 1: p = (uint8_t)((p & ~SPC_C) | (v >> 7)); r = ((unsigned)v << 1) | cin; break;
    case 2: p = (uint8_t)((p & ~SPC_C) | (v & 1)); r = v >> 1; break;
    case 3: p = (uint8_t)((p & ~SPC_C) | (v & 1)); r = (v >> 1) | (cin << 7); break;
    case 4: r = (unsigned)v - 1; break;
    default: r = (unsigned)v + 1; break;
    }
    r &= 0xFF;
    *pp = NZ_OF(p, r);
    return (uint8_t)r;
}

/* 16-bit add/sub built from two byte ops, as the chip does: H/V/N/C come
 * from the high byte, Z from the whole word. */
static inline uint16_t op_addw(uint16_t x, uint16_t y, uint8_t *pp)
{
    uint8_t lo, hi;
    *pp &= (uint8_t)~SPC_C;
    lo = op_adc((uint8_t)x, (uint8_t)y, pp);
    hi = op_adc((uint8_t)(x >> 8), (uint8_t)(y >> 8), pp);
    {
        uint16_t r = (uint16_t)(lo | (hi << 8));
        *pp = (uint8_t)((*pp & ~SPC_Z) | (r ? 0 : SPC_Z));
        return r;
    }
}

static inline uint16_t op_subw(uint16_t x, uint16_t y, uint8_t *pp)
{
    uint8_t lo, hi;
    *pp |= SPC_C;
    lo = op_adc((uint8_t)x, (uint8_t)~y, pp);
    hi = op_adc((uint8_t)(x >> 8), (uint8_t)~(y >> 8), pp);
    {
        uint16_t r = (uint16_t)(lo | (hi << 8));
        *pp = (uint8_t)((*pp & ~SPC_Z) | (r ? 0 : SPC_Z));
        return r;
    }
}

/* ------------------------------------------------------------------ */
/* Interpreter                                                         */
/* ------------------------------------------------------------------ */

#define FETCH()      (t8 = rd(a, pc), pc = (pc + 1) & 0xFFFF, t8)
#define DPA(d)       ((((unsigned)P & SPC_P) << 3) | ((unsigned)(d) & 0xFF))
#define RD(addr)     rd(a, (unsigned)(addr) & 0xFFFF)
#define WR(addr, v)  wr(a, (unsigned)(addr) & 0xFFFF, (uint8_t)(v))
#define SET_NZ(v)    (P = NZ_OF(P, (unsigned)(v)))
#define PUSH(v)      (a->aram[0x100 | SP] = (uint8_t)(v), SP = (uint8_t)(SP - 1))
#define POP()        (SP = (uint8_t)(SP + 1), a->aram[0x100 | SP])
#define BRANCH(cond) do { int8_t rel_ = (int8_t)FETCH();                     \
                          if (cond) { pc = (pc + (unsigned)(int)rel_) & 0xFFFF; \
                                      cyc += 2; } } while (0)
#define ABS()        (lo_ = FETCH(), hi_ = FETCH(), (unsigned)(lo_ | (hi_ << 8)))

#define ROWS6(col) \
    case 0x00 | (col): case 0x20 | (col): case 0x40 | (col): \
    case 0x60 | (col): case 0x80 | (col): case 0xA0 | (col)
#define EVEN8(col) \
    case 0x00 | (col): case 0x20 | (col): case 0x40 | (col): case 0x60 | (col): \
    case 0x80 | (col): case 0xA0 | (col): case 0xC0 | (col): case 0xE0 | (col)
#define ODD8(col) \
    case 0x10 | (col): case 0x30 | (col): case 0x50 | (col): case 0x70 | (col): \
    case 0x90 | (col): case 0xB0 | (col): case 0xD0 | (col): case 0xF0 | (col)

int spc700_step(apu_t *a)
{
    spc700_t *c = &a->cpu;
    unsigned pc = c->pc;
    uint8_t A = c->a, X = c->x, Y = c->y, SP = c->sp, P = c->psw;
    uint8_t t8, lo_, hi_;
    unsigned op, addr, d;
    uint8_t m;
    int cyc;

    if (c->halted)
        return 0;

    op = FETCH();
    cyc = cycle_table[op];

    switch (op) {
    /* ---------------- 8-bit ALU: OR AND EOR CMP ADC SBC ------------- */
    ROWS6(0x04):                                   /* A, dp */
        m = RD(DPA(FETCH()));
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x05):                                   /* A, abs */
        addr = ABS();
        m = RD(addr);
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x06):                                   /* A, (X) */
        m = RD(DPA(X));
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x07):                                   /* A, [dp+X] */
        d = FETCH() + X;
        addr = RD(DPA(d)) | (RD(DPA(d + 1)) << 8);
        m = RD(addr);
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x08):                                   /* A, #imm */
        m = FETCH();
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x09): {                                 /* dp(d), dp(s) */
        uint8_t s, r;
        s = RD(DPA(FETCH()));
        addr = DPA(FETCH());
        m = RD(addr);
        r = op_alu(op >> 5, m, s, &P);
        if ((op & 0xE0) != 0x60)
            WR(addr, r);
        break;
    }
    ROWS6(0x14):                                   /* A, dp+X */
        m = RD(DPA(FETCH() + X));
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x15):                                   /* A, abs+X */
        addr = ABS() + X;
        m = RD(addr);
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x16):                                   /* A, abs+Y */
        addr = ABS() + Y;
        m = RD(addr);
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x17):                                   /* A, [dp]+Y */
        d = FETCH();
        addr = (RD(DPA(d)) | (RD(DPA(d + 1)) << 8)) + Y;
        m = RD(addr);
        A = op_alu(op >> 5, A, m, &P);
        break;
    ROWS6(0x18): {                                 /* dp, #imm */
        uint8_t imm, r;
        imm = FETCH();
        addr = DPA(FETCH());
        m = RD(addr);
        r = op_alu(op >> 5, m, imm, &P);
        if ((op & 0xE0) != 0x60)
            WR(addr, r);
        break;
    }
    ROWS6(0x19): {                                 /* (X), (Y) */
        uint8_t s, r;
        s = RD(DPA(Y));
        addr = DPA(X);
        m = RD(addr);
        r = op_alu(op >> 5, m, s, &P);
        if ((op & 0xE0) != 0x60)
            WR(addr, r);
        break;
    }

    /* ---------------- shifts / INC / DEC on memory and A ------------- */
    ROWS6(0x0B):                                   /* dp */
        addr = DPA(FETCH());
        m = RD(addr);
        WR(addr, op_shift(op >> 5, m, &P));
        break;
    ROWS6(0x0C):                                   /* abs */
        addr = ABS();
        m = RD(addr);
        WR(addr, op_shift(op >> 5, m, &P));
        break;
    ROWS6(0x1B):                                   /* dp+X */
        addr = DPA(FETCH() + X);
        m = RD(addr);
        WR(addr, op_shift(op >> 5, m, &P));
        break;
    ROWS6(0x1C):                                   /* A */
        A = op_shift(op >> 5, A, &P);
        break;
    case 0x1D: X--; SET_NZ(X); break;              /* DEC X */
    case 0x3D: X++; SET_NZ(X); break;              /* INC X */
    case 0xDC: Y--; SET_NZ(Y); break;              /* DEC Y */
    case 0xFC: Y++; SET_NZ(Y); break;              /* INC Y */

    /* ---------------- bit ops ---------------------------------------- */
    EVEN8(0x02):                                   /* SET1 dp.b */
        addr = DPA(FETCH());
        m = RD(addr);
        WR(addr, m | (1u << (op >> 5)));
        break;
    ODD8(0x02):                                    /* CLR1 dp.b */
        addr = DPA(FETCH());
        m = RD(addr);
        WR(addr, m & ~(1u << (op >> 5)));
        break;
    EVEN8(0x03):                                   /* BBS dp.b, rel */
        m = RD(DPA(FETCH()));
        BRANCH(m & (1u << (op >> 5)));
        break;
    ODD8(0x03):                                    /* BBC dp.b, rel */
        m = RD(DPA(FETCH()));
        BRANCH(!(m & (1u << (op >> 5))));
        break;

    case 0x0A: case 0x2A: case 0x4A: case 0x6A:    /* OR1/AND1 C,(/)m.b */
    case 0x8A: case 0xAA: {                        /* EOR1, MOV1 C,m.b */
        unsigned bit;
        addr = ABS();
        bit = (RD(addr & 0x1FFF) >> (addr >> 13)) & 1;
        switch (op) {
        case 0x0A: P |= (uint8_t)bit; break;
        case 0x2A: P |= (uint8_t)(bit ^ 1); break;
        case 0x4A: if (!bit) P &= (uint8_t)~SPC_C; break;
        case 0x6A: if (bit) P &= (uint8_t)~SPC_C; break;
        case 0x8A: P ^= (uint8_t)bit; break;
        default:   P = (uint8_t)((P & ~SPC_C) | bit); break;
        }
        break;
    }
    case 0xCA: {                                   /* MOV1 m.b, C */
        unsigned bit;
        addr = ABS();
        bit = addr >> 13;
        addr &= 0x1FFF;
        m = RD(addr);
        m = (uint8_t)((m & ~(1u << bit)) | ((P & SPC_C) << bit));
        WR(addr, m);
        break;
    }
    case 0xEA: {                                   /* NOT1 m.b */
        unsigned bit;
        addr = ABS();
        bit = addr >> 13;
        addr &= 0x1FFF;
        m = RD(addr);
        WR(addr, m ^ (1u << bit));
        break;
    }
    case 0x0E: case 0x4E: {                        /* TSET1 / TCLR1 abs */
        addr = ABS();
        m = RD(addr);
        SET_NZ((unsigned)A - m);
        (void)RD(addr);
        WR(addr, op == 0x0E ? (m | A) : (m & ~A));
        break;
    }

    /* ---------------- 16-bit ----------------------------------------- */
    case 0x1A: case 0x3A: {                        /* DECW / INCW dp */
        unsigned w;
        d = FETCH();
        w = RD(DPA(d));
        w |= (unsigned)RD(DPA(d + 1)) << 8;   /* read order: lo,hi */
        w = (op == 0x3A ? w + 1 : w - 1) & 0xFFFF;
        WR(DPA(d), w & 0xFF);
        WR(DPA(d + 1), w >> 8);
        P = (uint8_t)((P & ~(SPC_N | SPC_Z)) | ((w >> 8) & 0x80) | (w ? 0 : SPC_Z));
        break;
    }
    case 0x5A: {                                   /* CMPW YA, dp */
        unsigned w, ya;
        int r;
        d = FETCH();
        w = RD(DPA(d));
        w |= (unsigned)RD(DPA(d + 1)) << 8;
        ya = ((unsigned)Y << 8) | A;
        r = (int)ya - (int)w;
        P = (uint8_t)(P & ~(SPC_N | SPC_Z | SPC_C));
        if (r >= 0) P |= SPC_C;
        if ((r & 0xFFFF) == 0) P |= SPC_Z;
        if (r & 0x8000) P |= SPC_N;
        break;
    }
    case 0x7A: case 0x9A: {                        /* ADDW / SUBW YA, dp */
        unsigned w, ya, r;
        d = FETCH();
        w = RD(DPA(d));
        w |= (unsigned)RD(DPA(d + 1)) << 8;
        ya = ((unsigned)Y << 8) | A;
        r = (op == 0x7A) ? op_addw((uint16_t)ya, (uint16_t)w, &P)
                         : op_subw((uint16_t)ya, (uint16_t)w, &P);
        A = (uint8_t)r;
        Y = (uint8_t)(r >> 8);
        break;
    }
    case 0xBA: {                                   /* MOVW YA, dp */
        d = FETCH();
        A = RD(DPA(d));
        Y = RD(DPA(d + 1));
        P = (uint8_t)((P & ~(SPC_N | SPC_Z)) | (Y & 0x80) | ((A | Y) ? 0 : SPC_Z));
        break;
    }
    case 0xDA:                                     /* MOVW dp, YA */
        d = FETCH();
        (void)RD(DPA(d));                          /* dummy read, low only */
        WR(DPA(d), A);
        WR(DPA(d + 1), Y);
        break;

    /* ---------------- compare X/Y ------------------------------------ */
    case 0xC8: m = FETCH();        (void)op_alu(3, X, m, &P); break;
    case 0x3E: m = RD(DPA(FETCH())); (void)op_alu(3, X, m, &P); break;
    case 0x1E: addr = ABS(); m = RD(addr); (void)op_alu(3, X, m, &P); break;
    case 0xAD: m = FETCH();        (void)op_alu(3, Y, m, &P); break;
    case 0x7E: m = RD(DPA(FETCH())); (void)op_alu(3, Y, m, &P); break;
    case 0x5E: addr = ABS(); m = RD(addr); (void)op_alu(3, Y, m, &P); break;

    /* ---------------- loads ------------------------------------------ */
    case 0xE8: A = FETCH(); SET_NZ(A); break;
    case 0xE4: A = RD(DPA(FETCH())); SET_NZ(A); break;
    case 0xE5: addr = ABS(); A = RD(addr); SET_NZ(A); break;
    case 0xE6: A = RD(DPA(X)); SET_NZ(A); break;
    case 0xE7:
        d = FETCH() + X;
        addr = RD(DPA(d)) | (RD(DPA(d + 1)) << 8);
        A = RD(addr); SET_NZ(A);
        break;
    case 0xF4: A = RD(DPA(FETCH() + X)); SET_NZ(A); break;
    case 0xF5: addr = ABS() + X; A = RD(addr); SET_NZ(A); break;
    case 0xF6: addr = ABS() + Y; A = RD(addr); SET_NZ(A); break;
    case 0xF7:
        d = FETCH();
        addr = (RD(DPA(d)) | (RD(DPA(d + 1)) << 8)) + Y;
        A = RD(addr); SET_NZ(A);
        break;
    case 0xBF: A = RD(DPA(X)); X++; SET_NZ(A); break;   /* MOV A,(X)+ */
    case 0xCD: X = FETCH(); SET_NZ(X); break;
    case 0xF8: X = RD(DPA(FETCH())); SET_NZ(X); break;
    case 0xF9: X = RD(DPA(FETCH() + Y)); SET_NZ(X); break;
    case 0xE9: addr = ABS(); X = RD(addr); SET_NZ(X); break;
    case 0x8D: Y = FETCH(); SET_NZ(Y); break;
    case 0xEB: Y = RD(DPA(FETCH())); SET_NZ(Y); break;
    case 0xFB: Y = RD(DPA(FETCH() + X)); SET_NZ(Y); break;
    case 0xEC: addr = ABS(); Y = RD(addr); SET_NZ(Y); break;

    /* ---------------- stores (dummy read of destination) -------------- */
    case 0xC4: addr = DPA(FETCH()); (void)RD(addr); WR(addr, A); break;
    case 0xC5: addr = ABS(); (void)RD(addr); WR(addr, A); break;
    case 0xC6: addr = DPA(X); (void)RD(addr); WR(addr, A); break;
    case 0xC7:
        d = FETCH() + X;
        addr = RD(DPA(d)) | (RD(DPA(d + 1)) << 8);
        (void)RD(addr); WR(addr, A);
        break;
    case 0xD4: addr = DPA(FETCH() + X); (void)RD(addr); WR(addr, A); break;
    case 0xD5: addr = (ABS() + X) & 0xFFFF; (void)RD(addr); WR(addr, A); break;
    case 0xD6: addr = (ABS() + Y) & 0xFFFF; (void)RD(addr); WR(addr, A); break;
    case 0xD7:
        d = FETCH();
        addr = ((RD(DPA(d)) | (RD(DPA(d + 1)) << 8)) + Y) & 0xFFFF;
        (void)RD(addr); WR(addr, A);
        break;
    case 0xAF: WR(DPA(X), A); X++; break;          /* MOV (X)+,A: no read */
    case 0xD8: addr = DPA(FETCH()); (void)RD(addr); WR(addr, X); break;
    case 0xD9: addr = DPA(FETCH() + Y); (void)RD(addr); WR(addr, X); break;
    case 0xC9: addr = ABS(); (void)RD(addr); WR(addr, X); break;
    case 0xCB: addr = DPA(FETCH()); (void)RD(addr); WR(addr, Y); break;
    case 0xDB: addr = DPA(FETCH() + X); (void)RD(addr); WR(addr, Y); break;
    case 0xCC: addr = ABS(); (void)RD(addr); WR(addr, Y); break;
    case 0x8F: {                                   /* MOV dp,#imm */
        uint8_t imm = FETCH();
        addr = DPA(FETCH());
        (void)RD(addr);
        WR(addr, imm);
        break;
    }
    case 0xFA: {                                   /* MOV dp,dp: no dummy */
        uint8_t s = RD(DPA(FETCH()));
        WR(DPA(FETCH()), s);
        break;
    }

    /* ---------------- register transfers ----------------------------- */
    case 0x5D: X = A; SET_NZ(X); break;
    case 0x7D: A = X; SET_NZ(A); break;
    case 0xDD: A = Y; SET_NZ(A); break;
    case 0xFD: Y = A; SET_NZ(Y); break;
    case 0x9D: X = SP; SET_NZ(X); break;
    case 0xBD: SP = X; break;

    /* ---------------- stack ------------------------------------------ */
    case 0x0D: PUSH(P); break;
    case 0x2D: PUSH(A); break;
    case 0x4D: PUSH(X); break;
    case 0x6D: PUSH(Y); break;
    case 0x8E: P = POP(); break;
    case 0xAE: A = POP(); break;
    case 0xCE: X = POP(); break;
    case 0xEE: Y = POP(); break;

    /* ---------------- branches / jumps ------------------------------- */
    case 0x10: BRANCH(!(P & SPC_N)); break;
    case 0x30: BRANCH(P & SPC_N); break;
    case 0x50: BRANCH(!(P & SPC_V)); break;
    case 0x70: BRANCH(P & SPC_V); break;
    case 0x90: BRANCH(!(P & SPC_C)); break;
    case 0xB0: BRANCH(P & SPC_C); break;
    case 0xD0: BRANCH(!(P & SPC_Z)); break;
    case 0xF0: BRANCH(P & SPC_Z); break;
    case 0x2F: {                                   /* BRA (4 clocks) */
        int8_t rel = (int8_t)FETCH();
        pc = (pc + (unsigned)(int)rel) & 0xFFFF;
        break;
    }
    case 0x2E:                                     /* CBNE dp, rel */
        m = RD(DPA(FETCH()));
        BRANCH(A != m);
        break;
    case 0xDE:                                     /* CBNE dp+X, rel */
        m = RD(DPA(FETCH() + X));
        BRANCH(A != m);
        break;
    case 0x6E:                                     /* DBNZ dp, rel */
        addr = DPA(FETCH());
        m = (uint8_t)(RD(addr) - 1);
        WR(addr, m);
        BRANCH(m != 0);
        break;
    case 0xFE:                                     /* DBNZ Y, rel */
        Y--;
        BRANCH(Y != 0);
        break;
    case 0x5F: pc = ABS(); break;                  /* JMP abs */
    case 0x1F:                                     /* JMP [abs+X] */
        addr = (ABS() + X) & 0xFFFF;
        pc = RD(addr) | (RD(addr + 1) << 8);
        break;
    case 0x3F:                                     /* CALL abs */
        addr = ABS();
        PUSH(pc >> 8);
        PUSH(pc & 0xFF);
        pc = addr;
        break;
    case 0x4F:                                     /* PCALL u */
        addr = 0xFF00 | FETCH();
        PUSH(pc >> 8);
        PUSH(pc & 0xFF);
        pc = addr;
        break;
    EVEN8(0x01): ODD8(0x01): {                     /* TCALL n */
        unsigned vec = 0xFFDE - ((op >> 4) << 1);
        PUSH(pc >> 8);
        PUSH(pc & 0xFF);
        pc = RD(vec) | (RD(vec + 1) << 8);
        break;
    }
    case 0x0F:                                     /* BRK */
        PUSH(pc >> 8);
        PUSH(pc & 0xFF);
        PUSH(P);
        pc = RD(0xFFDE) | (RD(0xFFDF) << 8);
        P = (uint8_t)((P | SPC_B) & ~SPC_I);
        break;
    case 0x6F:                                     /* RET */
        lo_ = POP();
        hi_ = POP();
        pc = (unsigned)(lo_ | (hi_ << 8));
        break;
    case 0x7F:                                     /* RETI */
        P = POP();
        lo_ = POP();
        hi_ = POP();
        pc = (unsigned)(lo_ | (hi_ << 8));
        break;

    /* ---------------- flags ------------------------------------------ */
    case 0x20: P &= (uint8_t)~SPC_P; break;        /* CLRP */
    case 0x40: P |= SPC_P; break;                  /* SETP */
    case 0x60: P &= (uint8_t)~SPC_C; break;        /* CLRC */
    case 0x80: P |= SPC_C; break;                  /* SETC */
    case 0xA0: P |= SPC_I; break;                  /* EI */
    case 0xC0: P &= (uint8_t)~SPC_I; break;        /* DI */
    case 0xE0: P &= (uint8_t)~(SPC_V | SPC_H); break; /* CLRV */
    case 0xED: P ^= SPC_C; break;                  /* NOTC */

    /* ---------------- arithmetic specials ----------------------------- */
    case 0xCF: {                                   /* MUL YA */
        unsigned r = (unsigned)Y * A;
        A = (uint8_t)r;
        Y = (uint8_t)(r >> 8);
        SET_NZ(Y);
        break;
    }
    case 0x9E: {                                   /* DIV YA, X */
        unsigned ya = ((unsigned)Y << 8) | A;
        P = (uint8_t)(P & ~(SPC_H | SPC_V));
        if ((Y & 15) >= (X & 15)) P |= SPC_H;
        if (Y >= X) P |= SPC_V;
        if ((unsigned)Y < ((unsigned)X << 1)) {
            A = (uint8_t)(ya / X);
            Y = (uint8_t)(ya % X);
        } else {
            /* quotient doesn't fit in 9 bits: the hardware's iterative
             * divider produces these values */
            A = (uint8_t)(255 - (ya - ((unsigned)X << 9)) / (256 - X));
            Y = (uint8_t)(X + (ya - ((unsigned)X << 9)) % (256 - X));
        }
        SET_NZ(A);
        break;
    }
    case 0x9F:                                     /* XCN A */
        A = (uint8_t)((A >> 4) | (A << 4));
        SET_NZ(A);
        break;
    case 0xDF:                                     /* DAA */
        if ((P & SPC_C) || A > 0x99) { A = (uint8_t)(A + 0x60); P |= SPC_C; }
        if ((P & SPC_H) || (A & 15) > 9) A = (uint8_t)(A + 0x06);
        SET_NZ(A);
        break;
    case 0xBE:                                     /* DAS */
        if (!(P & SPC_C) || A > 0x99) { A = (uint8_t)(A - 0x60); P &= (uint8_t)~SPC_C; }
        if (!(P & SPC_H) || (A & 15) > 9) A = (uint8_t)(A - 0x06);
        SET_NZ(A);
        break;

    /* ---------------- misc ------------------------------------------- */
    case 0x00: break;                              /* NOP */
    case 0xEF:                                     /* SLEEP */
    case 0xFF:                                     /* STOP */
        c->halted = 1;
        break;
    default:
        break;   /* unreachable: every opcode is handled above */
    }

    c->pc = (uint16_t)pc;
    c->a = A; c->x = X; c->y = Y; c->sp = SP; c->psw = P;
    return cyc;
}
