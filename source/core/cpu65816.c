/* SMRPG runtime -- 65c816 interpreter. See cpu65816.h.
 *
 * Semantics follow the WDC datasheet and bsnes (decimal mode, flag rules,
 * wrap rules). Cycle counts come from the real bus accesses (each costs the
 * page's rcost) plus explicit IO() internal operations placed where the
 * datasheet has them.
 */
#include "cpu65816.h"

#include <string.h>

/* ---------------------------------------------------------------- bus -- */

/* Hot CPU state lives in a local core_t inside cpu_run so the compiler can
 * keep it in registers: emulated memory writes go through uint8_t pointers,
 * which may alias any object whose address escapes, so state kept in the
 * public cpu65816_t would be reloaded after every store. Time is a 32-bit
 * budget of master clocks left until `until`. The machine-side struct (`m`)
 * keeps page tables, callbacks and interrupt lines. */
typedef struct {
    uint16_t a, x, y, s, d, pc;
    uint8_t  db, pb, p, e, mdr, io_cost;
    int32_t  budget;
    int64_t  until;
    cpu65816_t *m;
} core_t;

#define FORCE_INLINE static inline __attribute__((always_inline))


FORCE_INLINE void core_load(core_t *c, cpu65816_t *m, int64_t until) {
    c->a = m->a; c->x = m->x; c->y = m->y; c->s = m->s; c->d = m->d; c->pc = m->pc;
    c->db = m->db; c->pb = m->pb; c->p = m->p; c->e = m->e; c->mdr = m->mdr;
    c->io_cost = m->io_cost;
    c->until = until;
    c->budget = (int32_t)(until - m->clock);
    c->m = m;
}

FORCE_INLINE void core_store(const core_t *c, cpu65816_t *m) {
    m->a = c->a; m->x = c->x; m->y = c->y; m->s = c->s; m->d = c->d; m->pc = c->pc;
    m->db = c->db; m->pb = c->pb; m->p = c->p; m->e = c->e; m->mdr = c->mdr;
    m->clock = c->until - c->budget;
}

#define WAKE_POLL 32

/* Slow paths take plain values so the caller's core_t never escapes. */
static __attribute__((noinline)) uint8_t io_read(cpu65816_t *m, int64_t now, uint8_t mdr, uint32_t a) {
    m->clock = now;
    m->mdr = mdr;
    return m->read_io(m->ctx, a & 0xFFFFFF);
}

static __attribute__((noinline)) void io_write(cpu65816_t *m, int64_t now, uint32_t a, uint8_t v) {
    m->clock = now;
    m->mdr = v;
    m->write_io(m->ctx, a & 0xFFFFFF, v);
}

FORCE_INLINE uint8_t rd8(core_t *c, uint32_t a) {
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    const uint8_t *p = c->m->rpage[pg];
    uint8_t v;
    c->budget -= c->m->rcost[pg];
    if (p) {
        v = p[a & 0xFFF];
    } else {
        v = io_read(c->m, c->until - c->budget, c->mdr, a);
        c->budget = (int32_t)(c->until - c->m->clock);   /* IO may take time (DMA) */
    }
    c->mdr = v;
    return v;
}

FORCE_INLINE void wr8(core_t *c, uint32_t a, uint8_t v) {
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t *p = c->m->wpage[pg];
    c->budget -= c->m->rcost[pg];
    c->mdr = v;
    if (p) {
        p[a & 0xFFF] = v;
    } else {
        io_write(c->m, c->until - c->budget, a, v);
        c->budget = (int32_t)(c->until - c->m->clock);
    }
}

#define IO() (c->budget -= c->io_cost)

/* 16-bit access. wrap=1: the high byte wraps inside the bank (direct page,
 * stack); wrap=0: plain 24-bit increment. */
FORCE_INLINE uint16_t rd16(core_t *c, uint32_t a, int wrap) {
    uint8_t lo = rd8(c, a);
    uint32_t a2 = wrap ? ((a & 0xFF0000) | ((a + 1) & 0xFFFF)) : ((a + 1) & 0xFFFFFF);
    return (uint16_t)(lo | (rd8(c, a2) << 8));
}

FORCE_INLINE void wr16(core_t *c, uint32_t a, uint16_t v, int wrap) {
    uint32_t a2 = wrap ? ((a & 0xFF0000) | ((a + 1) & 0xFFFF)) : ((a + 1) & 0xFFFFFF);
    wr8(c, a, (uint8_t)v);
    wr8(c, a2, (uint8_t)(v >> 8));
}

/* RMW write-back order: high byte first (65816 behaviour). */
FORCE_INLINE void wr16_rmw(core_t *c, uint32_t a, uint16_t v, int wrap) {
    uint32_t a2 = wrap ? ((a & 0xFF0000) | ((a + 1) & 0xFFFF)) : ((a + 1) & 0xFFFFFF);
    wr8(c, a2, (uint8_t)(v >> 8));
    wr8(c, a, (uint8_t)v);
}

FORCE_INLINE uint8_t fetch8(core_t *c) {
    uint8_t v = rd8(c, ((uint32_t)c->pb << 16) | c->pc);
    c->pc++;
    return v;
}

FORCE_INLINE uint16_t fetch16(core_t *c) {
    uint16_t lo = fetch8(c);
    return (uint16_t)(lo | (fetch8(c) << 8));
}

FORCE_INLINE uint32_t fetch24(core_t *c) {
    uint32_t lo = fetch16(c);
    return lo | ((uint32_t)fetch8(c) << 16);
}

/* -------------------------------------------------------------- stack -- */

FORCE_INLINE void push8(core_t *c, uint8_t v) {
    wr8(c, c->s, v);
    c->s = c->e ? (uint16_t)(0x0100 | ((c->s - 1) & 0xFF)) : (uint16_t)(c->s - 1);
}

FORCE_INLINE uint8_t pull8(core_t *c) {
    c->s = c->e ? (uint16_t)(0x0100 | ((c->s + 1) & 0xFF)) : (uint16_t)(c->s + 1);
    return rd8(c, c->s);
}

/* The 65816-only stack instructions (PEA/PEI/PER/PHD/PLD/PLB/JSL/RTL,
 * JSR (a,x)) access the stack linearly even in emulation mode; S is put
 * back on page 1 afterwards (fix_s_e). */
FORCE_INLINE void push8n(core_t *c, uint8_t v) { wr8(c, c->s, v); c->s--; }
FORCE_INLINE uint8_t pull8n(core_t *c) { c->s++; return rd8(c, c->s); }
FORCE_INLINE void push16n(core_t *c, uint16_t v) { push8n(c, (uint8_t)(v >> 8)); push8n(c, (uint8_t)v); }
FORCE_INLINE uint16_t pull16n(core_t *c) { uint16_t lo = pull8n(c); return (uint16_t)(lo | (pull8n(c) << 8)); }
FORCE_INLINE void fix_s_e(core_t *c) { if (c->e) c->s = (uint16_t)(0x0100 | (c->s & 0xFF)); }

FORCE_INLINE void push16(core_t *c, uint16_t v) {
    push8(c, (uint8_t)(v >> 8));
    push8(c, (uint8_t)v);
}

FORCE_INLINE uint16_t pull16(core_t *c) {
    uint16_t lo = pull8(c);
    return (uint16_t)(lo | (pull8(c) << 8));
}

/* -------------------------------------------------------------- flags -- */

#define MF (c->p & PF_M)
#define XF (c->p & PF_X)

FORCE_INLINE void nz8(core_t *c, uint8_t v) {
    c->p = (uint8_t)((c->p & ~(PF_N | PF_Z)) | (v & 0x80) | (v ? 0 : PF_Z));
}

FORCE_INLINE void nz16(core_t *c, uint16_t v) {
    c->p = (uint8_t)((c->p & ~(PF_N | PF_Z)) | ((v >> 8) & 0x80) | (v ? 0 : PF_Z));
}

/* Enforce the invariants that follow a P change. */
FORCE_INLINE void p_changed(core_t *c) {
    if (c->e) c->p |= PF_M | PF_X;
    if (c->p & PF_X) {
        c->x &= 0xFF;
        c->y &= 0xFF;
    }
}

/* ----------------------------------------------------------- ALU ops -- */

FORCE_INLINE void op_adc8(core_t *c, uint8_t data) {
    int a = c->a & 0xFF, r, cf = c->p & PF_C;
    if (!(c->p & PF_D)) {
        r = a + data + cf;
    } else {
        r = (a & 0x0F) + (data & 0x0F) + cf;
        if (r > 0x09) r += 0x06;
        cf = r > 0x0F;
        r = (a & 0xF0) + (data & 0xF0) + (cf << 4) + (r & 0x0F);
    }
    uint8_t v = (~(a ^ data) & (a ^ r) & 0x80) ? PF_V : 0;
    if ((c->p & PF_D) && r > 0x9F) r += 0x60;
    c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFF ? PF_C : 0));
    c->a = (uint16_t)((c->a & 0xFF00) | (r & 0xFF));
    nz8(c, (uint8_t)r);
}

FORCE_INLINE void op_adc16(core_t *c, uint16_t data) {
    int a = c->a, r, cf = c->p & PF_C;
    if (!(c->p & PF_D)) {
        r = a + data + cf;
    } else {
        r = (a & 0x000F) + (data & 0x000F) + cf;
        if (r > 0x0009) r += 0x0006;
        cf = r > 0x000F;
        r = (a & 0x00F0) + (data & 0x00F0) + (cf << 4) + (r & 0x000F);
        if (r > 0x009F) r += 0x0060;
        cf = r > 0x00FF;
        r = (a & 0x0F00) + (data & 0x0F00) + (cf << 8) + (r & 0x00FF);
        if (r > 0x09FF) r += 0x0600;
        cf = r > 0x0FFF;
        r = (a & 0xF000) + (data & 0xF000) + (cf << 12) + (r & 0x0FFF);
    }
    uint8_t v = (~(a ^ data) & (a ^ r) & 0x8000) ? PF_V : 0;
    if ((c->p & PF_D) && r > 0x9FFF) r += 0x6000;
    c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFFFF ? PF_C : 0));
    c->a = (uint16_t)r;
    nz16(c, c->a);
}

FORCE_INLINE void op_sbc8(core_t *c, uint8_t data) {
    int a = c->a & 0xFF, r, cf = c->p & PF_C;
    data = (uint8_t)~data;
    if (!(c->p & PF_D)) {
        r = a + data + cf;
    } else {
        r = (a & 0x0F) + (data & 0x0F) + cf;
        if (r <= 0x0F) r -= 0x06;
        cf = r > 0x0F;
        r = (a & 0xF0) + (data & 0xF0) + (cf << 4) + (r & 0x0F);
    }
    uint8_t v = (~(a ^ data) & (a ^ r) & 0x80) ? PF_V : 0;
    if ((c->p & PF_D) && r <= 0xFF) r -= 0x60;
    c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFF ? PF_C : 0));
    c->a = (uint16_t)((c->a & 0xFF00) | (r & 0xFF));
    nz8(c, (uint8_t)r);
}

FORCE_INLINE void op_sbc16(core_t *c, uint16_t data) {
    int a = c->a, r, cf = c->p & PF_C;
    data = (uint16_t)~data;
    if (!(c->p & PF_D)) {
        r = a + data + cf;
    } else {
        r = (a & 0x000F) + (data & 0x000F) + cf;
        if (r <= 0x000F) r -= 0x0006;
        cf = r > 0x000F;
        r = (a & 0x00F0) + (data & 0x00F0) + (cf << 4) + (r & 0x000F);
        if (r <= 0x00FF) r -= 0x0060;
        cf = r > 0x00FF;
        r = (a & 0x0F00) + (data & 0x0F00) + (cf << 8) + (r & 0x00FF);
        if (r <= 0x0FFF) r -= 0x0600;
        cf = r > 0x0FFF;
        r = (a & 0xF000) + (data & 0xF000) + (cf << 12) + (r & 0x0FFF);
    }
    uint8_t v = (~(a ^ data) & (a ^ r) & 0x8000) ? PF_V : 0;
    if ((c->p & PF_D) && r <= 0xFFFF) r -= 0x6000;
    c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFFFF ? PF_C : 0));
    c->a = (uint16_t)r;
    nz16(c, c->a);
}

FORCE_INLINE void op_cmp8(core_t *c, uint8_t reg, uint8_t data) {
    int r = reg - data;
    c->p = (uint8_t)((c->p & ~PF_C) | (r >= 0 ? PF_C : 0));
    nz8(c, (uint8_t)r);
}

FORCE_INLINE void op_cmp16(core_t *c, uint16_t reg, uint16_t data) {
    int r = reg - data;
    c->p = (uint8_t)((c->p & ~PF_C) | (r >= 0 ? PF_C : 0));
    nz16(c, (uint16_t)r);
}

FORCE_INLINE void op_bit8(core_t *c, uint8_t data) {
    c->p = (uint8_t)((c->p & ~(PF_N | PF_V | PF_Z)) | (data & 0xC0) |
                     (((c->a & 0xFF) & data) ? 0 : PF_Z));
}

FORCE_INLINE void op_bit16(core_t *c, uint16_t data) {
    c->p = (uint8_t)((c->p & ~(PF_N | PF_V | PF_Z)) | ((data >> 8) & 0xC0) |
                     ((c->a & data) ? 0 : PF_Z));
}

/* Shift/rotate/inc/dec on a value, returning the result and setting flags. */
FORCE_INLINE uint8_t op_asl8(core_t *c, uint8_t v) {
    c->p = (uint8_t)((c->p & ~PF_C) | (v >> 7));
    v = (uint8_t)(v << 1); nz8(c, v); return v;
}
FORCE_INLINE uint16_t op_asl16(core_t *c, uint16_t v) {
    c->p = (uint8_t)((c->p & ~PF_C) | (v >> 15));
    v = (uint16_t)(v << 1); nz16(c, v); return v;
}
FORCE_INLINE uint8_t op_lsr8(core_t *c, uint8_t v) {
    c->p = (uint8_t)((c->p & ~PF_C) | (v & 1));
    v >>= 1; nz8(c, v); return v;
}
FORCE_INLINE uint16_t op_lsr16(core_t *c, uint16_t v) {
    c->p = (uint8_t)((c->p & ~PF_C) | (v & 1));
    v >>= 1; nz16(c, v); return v;
}
FORCE_INLINE uint8_t op_rol8(core_t *c, uint8_t v) {
    uint8_t cin = c->p & PF_C;
    c->p = (uint8_t)((c->p & ~PF_C) | (v >> 7));
    v = (uint8_t)((v << 1) | cin); nz8(c, v); return v;
}
FORCE_INLINE uint16_t op_rol16(core_t *c, uint16_t v) {
    uint16_t cin = c->p & PF_C;
    c->p = (uint8_t)((c->p & ~PF_C) | (v >> 15));
    v = (uint16_t)((v << 1) | cin); nz16(c, v); return v;
}
FORCE_INLINE uint8_t op_ror8(core_t *c, uint8_t v) {
    uint8_t cin = (uint8_t)((c->p & PF_C) << 7);
    c->p = (uint8_t)((c->p & ~PF_C) | (v & 1));
    v = (uint8_t)((v >> 1) | cin); nz8(c, v); return v;
}
FORCE_INLINE uint16_t op_ror16(core_t *c, uint16_t v) {
    uint16_t cin = (uint16_t)((c->p & PF_C) << 15);
    c->p = (uint8_t)((c->p & ~PF_C) | (v & 1));
    v = (uint16_t)((v >> 1) | cin); nz16(c, v); return v;
}
FORCE_INLINE uint8_t op_inc8(core_t *c, uint8_t v) { v++; nz8(c, v); return v; }
FORCE_INLINE uint16_t op_inc16(core_t *c, uint16_t v) { v++; nz16(c, v); return v; }
FORCE_INLINE uint8_t op_dec8(core_t *c, uint8_t v) { v--; nz8(c, v); return v; }
FORCE_INLINE uint16_t op_dec16(core_t *c, uint16_t v) { v--; nz16(c, v); return v; }
FORCE_INLINE uint8_t op_tsb8(core_t *c, uint8_t v) {
    c->p = (uint8_t)((c->p & ~PF_Z) | ((v & c->a & 0xFF) ? 0 : PF_Z));
    return (uint8_t)(v | c->a);
}
FORCE_INLINE uint16_t op_tsb16(core_t *c, uint16_t v) {
    c->p = (uint8_t)((c->p & ~PF_Z) | ((v & c->a) ? 0 : PF_Z));
    return (uint16_t)(v | c->a);
}
FORCE_INLINE uint8_t op_trb8(core_t *c, uint8_t v) {
    c->p = (uint8_t)((c->p & ~PF_Z) | ((v & c->a & 0xFF) ? 0 : PF_Z));
    return (uint8_t)(v & ~c->a);
}
FORCE_INLINE uint16_t op_trb16(core_t *c, uint16_t v) {
    c->p = (uint8_t)((c->p & ~PF_Z) | ((v & c->a) ? 0 : PF_Z));
    return (uint16_t)(v & ~c->a);
}

/* ---------------------------------------------------- address modes -- */

/* Each returns a 24-bit effective address; *w is set to 1 when 16-bit
 * accesses wrap inside bank 0 (direct page / stack relative). */

FORCE_INLINE uint32_t am_dp(core_t *c, int *w) {
    uint8_t o = fetch8(c);
    if (c->d & 0xFF) IO();
    *w = 1;
    return (uint16_t)(c->d + o);
}

FORCE_INLINE uint32_t am_dpi(core_t *c, uint16_t idx, int *w) {
    uint8_t o = fetch8(c);
    if (c->d & 0xFF) IO();
    IO();
    *w = 1;
    if (c->e && !(c->d & 0xFF))
        return (uint16_t)((c->d & 0xFF00) | ((o + idx) & 0xFF));
    return (uint16_t)(c->d + o + idx);
}

FORCE_INLINE uint32_t am_abs(core_t *c, int *w) {
    *w = 0;
    return ((uint32_t)c->db << 16) | fetch16(c);
}

/* Indexed absolute. write=1: the extra cycle is unconditional. */
FORCE_INLINE uint32_t am_absi(core_t *c, uint16_t idx, int write, int *w) {
    uint16_t base = fetch16(c);
    uint32_t ea = ((((uint32_t)c->db << 16) | base) + idx) & 0xFFFFFF;
    if (write || !XF || ((base & 0xFF00) != ((base + idx) & 0xFF00))) IO();
    *w = 0;
    return ea;
}

FORCE_INLINE uint32_t am_long(core_t *c, int *w) {
    *w = 0;
    return fetch24(c);
}

FORCE_INLINE uint32_t am_longx(core_t *c, int *w) {
    *w = 0;
    return (fetch24(c) + c->x) & 0xFFFFFF;
}

/* (dp) */
FORCE_INLINE uint32_t am_ind(core_t *c, int *w) {
    int dw;
    uint32_t p = am_dp(c, &dw);
    *w = 0;
    return ((uint32_t)c->db << 16) | rd16(c, p, 1);
}

/* (dp,X) */
FORCE_INLINE uint32_t am_indx(core_t *c, int *w) {
    int dw;
    uint32_t p = am_dpi(c, c->x, &dw);
    *w = 0;
    return ((uint32_t)c->db << 16) | rd16(c, p, 1);
}

/* (dp),Y */
FORCE_INLINE uint32_t am_indy(core_t *c, int write, int *w) {
    int dw;
    uint32_t p = am_dp(c, &dw);
    uint16_t base = rd16(c, p, 1);
    if (write || !XF || ((base & 0xFF00) != ((base + c->y) & 0xFF00))) IO();
    *w = 0;
    return ((((uint32_t)c->db << 16) | base) + c->y) & 0xFFFFFF;
}

/* [dp] */
FORCE_INLINE uint32_t am_indl(core_t *c, int *w) {
    int dw;
    uint32_t p = am_dp(c, &dw);
    uint32_t lo = rd16(c, p, 1);
    uint32_t hi = rd8(c, (uint16_t)(p + 2));
    *w = 0;
    return lo | (hi << 16);
}

/* [dp],Y */
FORCE_INLINE uint32_t am_indly(core_t *c, int *w) {
    int dw;
    uint32_t p = am_dp(c, &dw);
    uint32_t lo = rd16(c, p, 1);
    uint32_t hi = rd8(c, (uint16_t)(p + 2));
    *w = 0;
    return ((lo | (hi << 16)) + c->y) & 0xFFFFFF;
}

/* sr,S */
FORCE_INLINE uint32_t am_sr(core_t *c, int *w) {
    uint8_t o = fetch8(c);
    IO();
    *w = 1;
    return (uint16_t)(c->s + o);
}

/* (sr,S),Y */
FORCE_INLINE uint32_t am_sriy(core_t *c, int *w) {
    uint8_t o = fetch8(c);
    IO();
    uint16_t base = rd16(c, (uint16_t)(c->s + o), 1);
    IO();
    *w = 0;
    return ((((uint32_t)c->db << 16) | base) + c->y) & 0xFFFFFF;
}

/* --------------------------------------------------------- interrupts -- */

FORCE_INLINE void interrupt(core_t *c, uint16_t vec_native, uint16_t vec_emu, int brk) {
    if (!c->e) push8(c, c->pb);
    push16(c, c->pc);
    uint8_t p = c->p;
    if (c->e) p = brk ? (uint8_t)(p | 0x10) : (uint8_t)(p & ~0x10);
    push8(c, p);
    c->p = (uint8_t)((c->p | PF_I) & ~PF_D);
    c->pb = 0;
    uint16_t vec = c->e ? vec_emu : vec_native;
    uint16_t target;
    if (c->m->vector_hook && c->m->vector_hook(c->m->ctx, vec, &target)) {
        c->budget -= 2 * c->m->rcost[0];
    } else {
        target = rd16(c, vec, 0);
    }
    c->pc = target;
}

void cpu_init(cpu65816_t *c) {
    void *ctx = c->ctx;
    uint8_t (*r)(void *, uint32_t) = c->read_io;
    void (*w)(void *, uint32_t, uint8_t) = c->write_io;
    int (*vh)(void *, uint16_t, uint16_t *) = c->vector_hook;
    const uint8_t *xl = c->excl_lo, *xh = c->excl_hi;
    uint8_t scpu = c->is_scpu;
    memset(c, 0, sizeof *c);
    c->excl_lo = xl;
    c->excl_hi = xh;
    c->is_scpu = scpu;
    c->ctx = ctx;
    c->read_io = r;
    c->write_io = w;
    c->vector_hook = vh;
    c->io_cost = 6;
}

void cpu_reset(cpu65816_t *c) {
    c->e = 1;
    c->p = PF_M | PF_X | PF_I;
    c->d = 0;
    c->db = 0;
    c->pb = 0;
    c->s = 0x01FF;
    c->x &= 0xFF;
    c->y &= 0xFF;
    c->waiting = 0;
    c->stopped = 0;
    c->nmi_pending = 0;
    uint16_t target;
    if (c->vector_hook && c->vector_hook(c->ctx, 0xFFFC, &target)) {
        c->pc = target;
    } else {
        core_t k;
        core_load(&k, c, c->clock + 1000);
        target = rd16(&k, 0xFFFC, 0);
        core_store(&k, c);
        c->pc = target;
    }
}

/* ------------------------------------------------------- op templates -- */

/* Read-type op on memory: OP(c, value) at width M. */
#define MEM_M(EA, OP) do { int w_; uint32_t ea_ = (EA); \
    if (MF) OP##8(c, rd8(c, ea_)); else OP##16(c, rd16(c, ea_, w_)); } while (0)
#define IMM_M(OP) do { if (MF) OP##8(c, fetch8(c)); else OP##16(c, fetch16(c)); } while (0)

/* The address-mode functions take `&w_`; MEM_M declares w_ before EA is
 * evaluated, so EA expressions can reference it. */

FORCE_INLINE void op_ora8(core_t *c, uint8_t v) { c->a = (uint16_t)(c->a | v); nz8(c, (uint8_t)c->a); }
FORCE_INLINE void op_ora16(core_t *c, uint16_t v) { c->a |= v; nz16(c, c->a); }
FORCE_INLINE void op_and8(core_t *c, uint8_t v) { c->a = (uint16_t)(c->a & (0xFF00 | v)); nz8(c, (uint8_t)c->a); }
FORCE_INLINE void op_and16(core_t *c, uint16_t v) { c->a &= v; nz16(c, c->a); }
FORCE_INLINE void op_eor8(core_t *c, uint8_t v) { c->a = (uint16_t)(c->a ^ v); nz8(c, (uint8_t)c->a); }
FORCE_INLINE void op_eor16(core_t *c, uint16_t v) { c->a ^= v; nz16(c, c->a); }
FORCE_INLINE void op_lda8(core_t *c, uint8_t v) { c->a = (uint16_t)((c->a & 0xFF00) | v); nz8(c, v); }
FORCE_INLINE void op_lda16(core_t *c, uint16_t v) { c->a = v; nz16(c, v); }
FORCE_INLINE void op_cmpa8(core_t *c, uint8_t v) { op_cmp8(c, (uint8_t)c->a, v); }
FORCE_INLINE void op_cmpa16(core_t *c, uint16_t v) { op_cmp16(c, c->a, v); }

/* X-width loads/compares. */
#define MEM_X(EA, OP) do { int w_; uint32_t ea_ = (EA); \
    if (XF) OP##8(c, rd8(c, ea_)); else OP##16(c, rd16(c, ea_, w_)); } while (0)
#define IMM_X(OP) do { if (XF) OP##8(c, fetch8(c)); else OP##16(c, fetch16(c)); } while (0)

FORCE_INLINE void op_ldx8(core_t *c, uint8_t v) { c->x = v; nz8(c, v); }
FORCE_INLINE void op_ldx16(core_t *c, uint16_t v) { c->x = v; nz16(c, v); }
FORCE_INLINE void op_ldy8(core_t *c, uint8_t v) { c->y = v; nz8(c, v); }
FORCE_INLINE void op_ldy16(core_t *c, uint16_t v) { c->y = v; nz16(c, v); }
FORCE_INLINE void op_cpx8(core_t *c, uint8_t v) { op_cmp8(c, (uint8_t)c->x, v); }
FORCE_INLINE void op_cpx16(core_t *c, uint16_t v) { op_cmp16(c, c->x, v); }
FORCE_INLINE void op_cpy8(core_t *c, uint8_t v) { op_cmp8(c, (uint8_t)c->y, v); }
FORCE_INLINE void op_cpy16(core_t *c, uint16_t v) { op_cmp16(c, c->y, v); }

/* Stores. */
#define ST_M(EA, REG) do { int w_; uint32_t ea_ = (EA); \
    if (MF) wr8(c, ea_, (uint8_t)(REG)); else wr16(c, ea_, (uint16_t)(REG), w_); } while (0)
#define ST_X(EA, REG) do { int w_; uint32_t ea_ = (EA); \
    if (XF) wr8(c, ea_, (uint8_t)(REG)); else wr16(c, ea_, (uint16_t)(REG), w_); } while (0)

/* Read-modify-write on memory at width M. */
#define RMW_M(EA, OP) do { int w_; uint32_t ea_ = (EA); \
    if (MF) { uint8_t v_ = rd8(c, ea_); IO(); wr8(c, ea_, OP##8(c, v_)); } \
    else { uint16_t v_ = rd16(c, ea_, w_); IO(); wr16_rmw(c, ea_, OP##16(c, v_), w_); } } while (0)

/* Accumulator RMW. */
#define ACC_M(OP) do { IO(); \
    if (MF) c->a = (uint16_t)((c->a & 0xFF00) | OP##8(c, (uint8_t)c->a)); \
    else c->a = OP##16(c, c->a); } while (0)

/* Idle-loop detection. A taken short backward branch whose body only reads
 * memory and tests it cannot change CPU state until something else writes
 * that memory. Returns the idle class of [target, branch):
 *   0  not an idle loop
 *   1  polls a timed register and shared memory: skip to the end of the
 *      slice
 *   4  polls memory another agent may write: sleep until one of the polled
 *      bytes (cpu->watch_*) changes or an interrupt arrives
 *   2  polls only memory this CPU owns (WRAM for the S-CPU): only an
 *      interrupt handler can change it, so sleep until an interrupt
 *   3  polls $4210/$4212 (plus owned memory): sleep until the next
 *      scheduler event (line start / HDMA point) or an interrupt */
static int idle_loop(cpu65816_t *m, uint8_t pb, uint16_t d, uint8_t db, uint8_t p, uint16_t target, uint16_t branch_pc) {
    uint16_t pc = target;
    int reads = 0, shared = 0, timed = 0;
    m->watch_n = 0;
    while (pc != branch_pc) {
        uint32_t a = ((uint32_t)pb << 16) | pc;
        const uint8_t *pg = m->rpage[(a >> 12) & (CPU_PAGES - 1)];
        const uint8_t *mp;
        uint8_t op, n;
        uint32_t ea;
        if (!pg || (pc & 0xFFF) > 0xFFC) return 0;
        op = pg[pc & 0xFFF];
        switch (op) {
        case 0xA5: case 0xA6: case 0xA4: case 0x24: case 0xC5: case 0xE4: case 0xC4:
            ea = (uint16_t)(d + pg[(pc + 1) & 0xFFF]); n = 2; break;
        case 0xAD: case 0xAE: case 0xAC: case 0x2C: case 0xCD: case 0xEC: case 0xCC:
            ea = ((uint32_t)db << 16) | pg[(pc + 1) & 0xFFF] | (pg[(pc + 2) & 0xFFF] << 8);
            n = 3; break;
        case 0xAF: case 0xCF:
            ea = pg[(pc + 1) & 0xFFF] | (pg[(pc + 2) & 0xFFF] << 8) | ((uint32_t)pg[(pc + 3) & 0xFFF] << 16);
            n = 4; break;
        case 0x29: case 0x89: case 0xC9:   /* AND/BIT/CMP #imm (M width) */
            pc = (uint16_t)(pc + ((p & PF_M) ? 2 : 3));
            continue;
        default:
            return 0;
        }
        mp = m->rpage[(ea >> 12) & (CPU_PAGES - 1)];
        if (!mp) {
            uint16_t off = (uint16_t)ea;
            if (m->is_scpu && !(ea & 0x400000) && (off == 0x4210 || off == 0x4212)) timed = 1;
            else return 0;   /* other IO or open bus */
        } else {
            int wide = (op == 0xA6 || op == 0xAE || op == 0xA4 || op == 0xAC ||
                        op == 0xE4 || op == 0xEC || op == 0xC4 || op == 0xCC)
                       ? !(p & PF_X) : !(p & PF_M);
            mp += ea & 0xFFF;
            if (!(m->excl_lo && mp >= m->excl_lo && mp < m->excl_hi)) shared = 1;
            /* Remember the polled bytes (a 16-bit read that crosses a 4 KB
             * page is rare; just don't watch-sleep on it). */
            if (m->watch_n + 1 + wide > 4 || (wide && (ea & 0xFFF) == 0xFFF)) return 0;
            m->watch_ptr[m->watch_n] = mp;
            m->watch_val[m->watch_n++] = *mp;
            if (wide) {
                m->watch_ptr[m->watch_n] = mp + 1;
                m->watch_val[m->watch_n++] = mp[1];
            }
        }
        reads++;
        pc = (uint16_t)(pc + n);
    }
    if (!reads) return 0;
    if (shared) return timed ? 1 : 4;
    return timed ? 3 : 2;
}

#define BRANCH(COND) do { int8_t r_ = (int8_t)fetch8(c); \
    if (COND) { uint16_t npc_ = (uint16_t)(c->pc + r_); IO(); \
        if (c->e && ((npc_ ^ c->pc) & 0xFF00)) { IO(); } \
        if (r_ < 0 && r_ >= -10) { \
            int k_ = idle_loop(c->m, c->pb, c->d, c->db, c->p, npc_, (uint16_t)(c->pc - 2)); \
            if (k_) { \
                c->pc = npc_; c->m->idle_skips++; c->m->idle_hit = 1; \
                if (k_ >= 2) c->m->waiting = (uint8_t)(k_ - 1); \
                if (c->budget > 0) c->budget = 0; \
                goto out; } } \
        c->pc = npc_; } } while (0)

/* --------------------------------------------------------------- run -- */

static void run_core(cpu65816_t *m, int64_t until) {
    core_t C, *c = &C;
    int32_t poll_at;
    uint32_t insns = 0;
    core_load(c, m, until);
    poll_at = c->budget - WAKE_POLL;
    m->idle_hit = 0;
    while (c->budget > 0) {
        if (m->wake_watch && c->budget <= poll_at) {
            if (!cpu_sleeping(m->wake_watch)) { m->woke = 1; goto out; }
            poll_at = c->budget - WAKE_POLL;
        }
        if (m->stopped) { c->budget = 0; goto out; }
        if (m->nmi_pending) {
            m->nmi_pending = 0;
            m->waiting = 0;
            IO(); IO();
            interrupt(c, 0xFFEA, 0xFFFA, 0);
            continue;
        }
        if (m->irq_line) {
            if (!(c->p & PF_I)) {
                m->waiting = 0;
                IO(); IO();
                interrupt(c, 0xFFEE, 0xFFFE, 0);
                continue;
            }
            m->waiting = 0;   /* WAI resumes even with I set */
        }
        if (m->waiting == 3 && cpu_watch_fired(m)) m->waiting = 0;
        if (m->waiting) { c->budget = 0; m->idle_hit = 1; goto out; }

        insns++;
#ifdef SMRPG_DEBUG_HOOKS
        if (m->exec_hook) { core_store(c, m); m->exec_hook(m); }
#endif
        uint8_t op = fetch8(c);
        switch (op) {
        /* ---- ORA ---- */
        case 0x01: MEM_M(am_indx(c, &w_), op_ora); break;
        case 0x03: MEM_M(am_sr(c, &w_), op_ora); break;
        case 0x05: MEM_M(am_dp(c, &w_), op_ora); break;
        case 0x07: MEM_M(am_indl(c, &w_), op_ora); break;
        case 0x09: IMM_M(op_ora); break;
        case 0x0D: MEM_M(am_abs(c, &w_), op_ora); break;
        case 0x0F: MEM_M(am_long(c, &w_), op_ora); break;
        case 0x11: MEM_M(am_indy(c, 0, &w_), op_ora); break;
        case 0x12: MEM_M(am_ind(c, &w_), op_ora); break;
        case 0x13: MEM_M(am_sriy(c, &w_), op_ora); break;
        case 0x15: MEM_M(am_dpi(c, c->x, &w_), op_ora); break;
        case 0x17: MEM_M(am_indly(c, &w_), op_ora); break;
        case 0x19: MEM_M(am_absi(c, c->y, 0, &w_), op_ora); break;
        case 0x1D: MEM_M(am_absi(c, c->x, 0, &w_), op_ora); break;
        case 0x1F: MEM_M(am_longx(c, &w_), op_ora); break;
        /* ---- AND ---- */
        case 0x21: MEM_M(am_indx(c, &w_), op_and); break;
        case 0x23: MEM_M(am_sr(c, &w_), op_and); break;
        case 0x25: MEM_M(am_dp(c, &w_), op_and); break;
        case 0x27: MEM_M(am_indl(c, &w_), op_and); break;
        case 0x29: IMM_M(op_and); break;
        case 0x2D: MEM_M(am_abs(c, &w_), op_and); break;
        case 0x2F: MEM_M(am_long(c, &w_), op_and); break;
        case 0x31: MEM_M(am_indy(c, 0, &w_), op_and); break;
        case 0x32: MEM_M(am_ind(c, &w_), op_and); break;
        case 0x33: MEM_M(am_sriy(c, &w_), op_and); break;
        case 0x35: MEM_M(am_dpi(c, c->x, &w_), op_and); break;
        case 0x37: MEM_M(am_indly(c, &w_), op_and); break;
        case 0x39: MEM_M(am_absi(c, c->y, 0, &w_), op_and); break;
        case 0x3D: MEM_M(am_absi(c, c->x, 0, &w_), op_and); break;
        case 0x3F: MEM_M(am_longx(c, &w_), op_and); break;
        /* ---- EOR ---- */
        case 0x41: MEM_M(am_indx(c, &w_), op_eor); break;
        case 0x43: MEM_M(am_sr(c, &w_), op_eor); break;
        case 0x45: MEM_M(am_dp(c, &w_), op_eor); break;
        case 0x47: MEM_M(am_indl(c, &w_), op_eor); break;
        case 0x49: IMM_M(op_eor); break;
        case 0x4D: MEM_M(am_abs(c, &w_), op_eor); break;
        case 0x4F: MEM_M(am_long(c, &w_), op_eor); break;
        case 0x51: MEM_M(am_indy(c, 0, &w_), op_eor); break;
        case 0x52: MEM_M(am_ind(c, &w_), op_eor); break;
        case 0x53: MEM_M(am_sriy(c, &w_), op_eor); break;
        case 0x55: MEM_M(am_dpi(c, c->x, &w_), op_eor); break;
        case 0x57: MEM_M(am_indly(c, &w_), op_eor); break;
        case 0x59: MEM_M(am_absi(c, c->y, 0, &w_), op_eor); break;
        case 0x5D: MEM_M(am_absi(c, c->x, 0, &w_), op_eor); break;
        case 0x5F: MEM_M(am_longx(c, &w_), op_eor); break;
        /* ---- ADC ---- */
        case 0x61: MEM_M(am_indx(c, &w_), op_adc); break;
        case 0x63: MEM_M(am_sr(c, &w_), op_adc); break;
        case 0x65: MEM_M(am_dp(c, &w_), op_adc); break;
        case 0x67: MEM_M(am_indl(c, &w_), op_adc); break;
        case 0x69: IMM_M(op_adc); break;
        case 0x6D: MEM_M(am_abs(c, &w_), op_adc); break;
        case 0x6F: MEM_M(am_long(c, &w_), op_adc); break;
        case 0x71: MEM_M(am_indy(c, 0, &w_), op_adc); break;
        case 0x72: MEM_M(am_ind(c, &w_), op_adc); break;
        case 0x73: MEM_M(am_sriy(c, &w_), op_adc); break;
        case 0x75: MEM_M(am_dpi(c, c->x, &w_), op_adc); break;
        case 0x77: MEM_M(am_indly(c, &w_), op_adc); break;
        case 0x79: MEM_M(am_absi(c, c->y, 0, &w_), op_adc); break;
        case 0x7D: MEM_M(am_absi(c, c->x, 0, &w_), op_adc); break;
        case 0x7F: MEM_M(am_longx(c, &w_), op_adc); break;
        /* ---- STA ---- */
        case 0x81: ST_M(am_indx(c, &w_), c->a); break;
        case 0x83: ST_M(am_sr(c, &w_), c->a); break;
        case 0x85: ST_M(am_dp(c, &w_), c->a); break;
        case 0x87: ST_M(am_indl(c, &w_), c->a); break;
        case 0x8D: ST_M(am_abs(c, &w_), c->a); break;
        case 0x8F: ST_M(am_long(c, &w_), c->a); break;
        case 0x91: ST_M(am_indy(c, 1, &w_), c->a); break;
        case 0x92: ST_M(am_ind(c, &w_), c->a); break;
        case 0x93: ST_M(am_sriy(c, &w_), c->a); break;
        case 0x95: ST_M(am_dpi(c, c->x, &w_), c->a); break;
        case 0x97: ST_M(am_indly(c, &w_), c->a); break;
        case 0x99: ST_M(am_absi(c, c->y, 1, &w_), c->a); break;
        case 0x9D: ST_M(am_absi(c, c->x, 1, &w_), c->a); break;
        case 0x9F: ST_M(am_longx(c, &w_), c->a); break;
        /* ---- LDA ---- */
        case 0xA1: MEM_M(am_indx(c, &w_), op_lda); break;
        case 0xA3: MEM_M(am_sr(c, &w_), op_lda); break;
        case 0xA5: MEM_M(am_dp(c, &w_), op_lda); break;
        case 0xA7: MEM_M(am_indl(c, &w_), op_lda); break;
        case 0xA9: IMM_M(op_lda); break;
        case 0xAD: MEM_M(am_abs(c, &w_), op_lda); break;
        case 0xAF: MEM_M(am_long(c, &w_), op_lda); break;
        case 0xB1: MEM_M(am_indy(c, 0, &w_), op_lda); break;
        case 0xB2: MEM_M(am_ind(c, &w_), op_lda); break;
        case 0xB3: MEM_M(am_sriy(c, &w_), op_lda); break;
        case 0xB5: MEM_M(am_dpi(c, c->x, &w_), op_lda); break;
        case 0xB7: MEM_M(am_indly(c, &w_), op_lda); break;
        case 0xB9: MEM_M(am_absi(c, c->y, 0, &w_), op_lda); break;
        case 0xBD: MEM_M(am_absi(c, c->x, 0, &w_), op_lda); break;
        case 0xBF: MEM_M(am_longx(c, &w_), op_lda); break;
        /* ---- CMP ---- */
        case 0xC1: MEM_M(am_indx(c, &w_), op_cmpa); break;
        case 0xC3: MEM_M(am_sr(c, &w_), op_cmpa); break;
        case 0xC5: MEM_M(am_dp(c, &w_), op_cmpa); break;
        case 0xC7: MEM_M(am_indl(c, &w_), op_cmpa); break;
        case 0xC9: IMM_M(op_cmpa); break;
        case 0xCD: MEM_M(am_abs(c, &w_), op_cmpa); break;
        case 0xCF: MEM_M(am_long(c, &w_), op_cmpa); break;
        case 0xD1: MEM_M(am_indy(c, 0, &w_), op_cmpa); break;
        case 0xD2: MEM_M(am_ind(c, &w_), op_cmpa); break;
        case 0xD3: MEM_M(am_sriy(c, &w_), op_cmpa); break;
        case 0xD5: MEM_M(am_dpi(c, c->x, &w_), op_cmpa); break;
        case 0xD7: MEM_M(am_indly(c, &w_), op_cmpa); break;
        case 0xD9: MEM_M(am_absi(c, c->y, 0, &w_), op_cmpa); break;
        case 0xDD: MEM_M(am_absi(c, c->x, 0, &w_), op_cmpa); break;
        case 0xDF: MEM_M(am_longx(c, &w_), op_cmpa); break;
        /* ---- SBC ---- */
        case 0xE1: MEM_M(am_indx(c, &w_), op_sbc); break;
        case 0xE3: MEM_M(am_sr(c, &w_), op_sbc); break;
        case 0xE5: MEM_M(am_dp(c, &w_), op_sbc); break;
        case 0xE7: MEM_M(am_indl(c, &w_), op_sbc); break;
        case 0xE9: IMM_M(op_sbc); break;
        case 0xED: MEM_M(am_abs(c, &w_), op_sbc); break;
        case 0xEF: MEM_M(am_long(c, &w_), op_sbc); break;
        case 0xF1: MEM_M(am_indy(c, 0, &w_), op_sbc); break;
        case 0xF2: MEM_M(am_ind(c, &w_), op_sbc); break;
        case 0xF3: MEM_M(am_sriy(c, &w_), op_sbc); break;
        case 0xF5: MEM_M(am_dpi(c, c->x, &w_), op_sbc); break;
        case 0xF7: MEM_M(am_indly(c, &w_), op_sbc); break;
        case 0xF9: MEM_M(am_absi(c, c->y, 0, &w_), op_sbc); break;
        case 0xFD: MEM_M(am_absi(c, c->x, 0, &w_), op_sbc); break;
        case 0xFF: MEM_M(am_longx(c, &w_), op_sbc); break;

        /* ---- BIT ---- */
        case 0x24: MEM_M(am_dp(c, &w_), op_bit); break;
        case 0x2C: MEM_M(am_abs(c, &w_), op_bit); break;
        case 0x34: MEM_M(am_dpi(c, c->x, &w_), op_bit); break;
        case 0x3C: MEM_M(am_absi(c, c->x, 0, &w_), op_bit); break;
        case 0x89: /* BIT #imm: only Z */
            if (MF) { uint8_t v = fetch8(c);
                c->p = (uint8_t)((c->p & ~PF_Z) | (((c->a & 0xFF) & v) ? 0 : PF_Z)); }
            else { uint16_t v = fetch16(c);
                c->p = (uint8_t)((c->p & ~PF_Z) | ((c->a & v) ? 0 : PF_Z)); }
            break;

        /* ---- LDX/LDY/STX/STY/STZ ---- */
        case 0xA2: IMM_X(op_ldx); break;
        case 0xA6: MEM_X(am_dp(c, &w_), op_ldx); break;
        case 0xAE: MEM_X(am_abs(c, &w_), op_ldx); break;
        case 0xB6: MEM_X(am_dpi(c, c->y, &w_), op_ldx); break;
        case 0xBE: MEM_X(am_absi(c, c->y, 0, &w_), op_ldx); break;
        case 0xA0: IMM_X(op_ldy); break;
        case 0xA4: MEM_X(am_dp(c, &w_), op_ldy); break;
        case 0xAC: MEM_X(am_abs(c, &w_), op_ldy); break;
        case 0xB4: MEM_X(am_dpi(c, c->x, &w_), op_ldy); break;
        case 0xBC: MEM_X(am_absi(c, c->x, 0, &w_), op_ldy); break;
        case 0x86: ST_X(am_dp(c, &w_), c->x); break;
        case 0x8E: ST_X(am_abs(c, &w_), c->x); break;
        case 0x96: ST_X(am_dpi(c, c->y, &w_), c->x); break;
        case 0x84: ST_X(am_dp(c, &w_), c->y); break;
        case 0x8C: ST_X(am_abs(c, &w_), c->y); break;
        case 0x94: ST_X(am_dpi(c, c->x, &w_), c->y); break;
        case 0x64: ST_M(am_dp(c, &w_), 0); break;
        case 0x74: ST_M(am_dpi(c, c->x, &w_), 0); break;
        case 0x9C: ST_M(am_abs(c, &w_), 0); break;
        case 0x9E: ST_M(am_absi(c, c->x, 1, &w_), 0); break;

        /* ---- CPX/CPY ---- */
        case 0xE0: IMM_X(op_cpx); break;
        case 0xE4: MEM_X(am_dp(c, &w_), op_cpx); break;
        case 0xEC: MEM_X(am_abs(c, &w_), op_cpx); break;
        case 0xC0: IMM_X(op_cpy); break;
        case 0xC4: MEM_X(am_dp(c, &w_), op_cpy); break;
        case 0xCC: MEM_X(am_abs(c, &w_), op_cpy); break;

        /* ---- shifts / inc / dec ---- */
        case 0x0A: ACC_M(op_asl); break;
        case 0x06: RMW_M(am_dp(c, &w_), op_asl); break;
        case 0x0E: RMW_M(am_abs(c, &w_), op_asl); break;
        case 0x16: RMW_M(am_dpi(c, c->x, &w_), op_asl); break;
        case 0x1E: RMW_M(am_absi(c, c->x, 1, &w_), op_asl); break;
        case 0x4A: ACC_M(op_lsr); break;
        case 0x46: RMW_M(am_dp(c, &w_), op_lsr); break;
        case 0x4E: RMW_M(am_abs(c, &w_), op_lsr); break;
        case 0x56: RMW_M(am_dpi(c, c->x, &w_), op_lsr); break;
        case 0x5E: RMW_M(am_absi(c, c->x, 1, &w_), op_lsr); break;
        case 0x2A: ACC_M(op_rol); break;
        case 0x26: RMW_M(am_dp(c, &w_), op_rol); break;
        case 0x2E: RMW_M(am_abs(c, &w_), op_rol); break;
        case 0x36: RMW_M(am_dpi(c, c->x, &w_), op_rol); break;
        case 0x3E: RMW_M(am_absi(c, c->x, 1, &w_), op_rol); break;
        case 0x6A: ACC_M(op_ror); break;
        case 0x66: RMW_M(am_dp(c, &w_), op_ror); break;
        case 0x6E: RMW_M(am_abs(c, &w_), op_ror); break;
        case 0x76: RMW_M(am_dpi(c, c->x, &w_), op_ror); break;
        case 0x7E: RMW_M(am_absi(c, c->x, 1, &w_), op_ror); break;
        case 0x1A: ACC_M(op_inc); break;
        case 0xE6: RMW_M(am_dp(c, &w_), op_inc); break;
        case 0xEE: RMW_M(am_abs(c, &w_), op_inc); break;
        case 0xF6: RMW_M(am_dpi(c, c->x, &w_), op_inc); break;
        case 0xFE: RMW_M(am_absi(c, c->x, 1, &w_), op_inc); break;
        case 0x3A: ACC_M(op_dec); break;
        case 0xC6: RMW_M(am_dp(c, &w_), op_dec); break;
        case 0xCE: RMW_M(am_abs(c, &w_), op_dec); break;
        case 0xD6: RMW_M(am_dpi(c, c->x, &w_), op_dec); break;
        case 0xDE: RMW_M(am_absi(c, c->x, 1, &w_), op_dec); break;
        case 0x04: RMW_M(am_dp(c, &w_), op_tsb); break;
        case 0x0C: RMW_M(am_abs(c, &w_), op_tsb); break;
        case 0x14: RMW_M(am_dp(c, &w_), op_trb); break;
        case 0x1C: RMW_M(am_abs(c, &w_), op_trb); break;

        /* ---- index inc/dec ---- */
        case 0xE8: IO(); if (XF) { c->x = (c->x + 1) & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x++; nz16(c, c->x); } break;
        case 0xC8: IO(); if (XF) { c->y = (c->y + 1) & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y++; nz16(c, c->y); } break;
        case 0xCA: IO(); if (XF) { c->x = (c->x - 1) & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x--; nz16(c, c->x); } break;
        case 0x88: IO(); if (XF) { c->y = (c->y - 1) & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y--; nz16(c, c->y); } break;

        /* ---- transfers ---- */
        case 0xAA: IO(); if (XF) { c->x = c->a & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->a; nz16(c, c->x); } break;
        case 0xA8: IO(); if (XF) { c->y = c->a & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y = c->a; nz16(c, c->y); } break;
        case 0x8A: IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | (c->x & 0xFF)); nz8(c, (uint8_t)c->a); } else { c->a = c->x; nz16(c, c->a); } break;
        case 0x98: IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | (c->y & 0xFF)); nz8(c, (uint8_t)c->a); } else { c->a = c->y; nz16(c, c->a); } break;
        case 0x9B: IO(); if (XF) { c->y = c->x & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y = c->x; nz16(c, c->y); } break;
        case 0xBB: IO(); if (XF) { c->x = c->y & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->y; nz16(c, c->x); } break;
        case 0x9A: IO(); c->s = c->e ? (uint16_t)(0x0100 | (c->x & 0xFF)) : c->x; break;
        case 0xBA: IO(); if (XF) { c->x = c->s & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->s; nz16(c, c->x); } break;
        case 0x1B: IO(); c->s = c->e ? (uint16_t)(0x0100 | (c->a & 0xFF)) : c->a; break;
        case 0x3B: IO(); c->a = c->s; nz16(c, c->a); break;
        case 0x5B: IO(); c->d = c->a; nz16(c, c->d); break;
        case 0x7B: IO(); c->a = c->d; nz16(c, c->a); break;
        case 0xEB: IO(); IO(); c->a = (uint16_t)((c->a >> 8) | (c->a << 8)); nz8(c, (uint8_t)c->a); break;

        /* ---- flags ---- */
        case 0x18: IO(); c->p &= (uint8_t)~PF_C; break;
        case 0x38: IO(); c->p |= PF_C; break;
        case 0x58: IO(); c->p &= (uint8_t)~PF_I; break;
        case 0x78: IO(); c->p |= PF_I; break;
        case 0xB8: IO(); c->p &= (uint8_t)~PF_V; break;
        case 0xD8: IO(); c->p &= (uint8_t)~PF_D; break;
        case 0xF8: IO(); c->p |= PF_D; break;
        case 0xC2: { uint8_t v = fetch8(c); IO(); c->p &= (uint8_t)~v; p_changed(c); } break;
        case 0xE2: { uint8_t v = fetch8(c); IO(); c->p |= v; p_changed(c); } break;
        case 0xFB: { /* XCE */
            IO();
            uint8_t oc = c->p & PF_C;
            c->p = (uint8_t)((c->p & ~PF_C) | (c->e ? PF_C : 0));
            c->e = oc ? 1 : 0;
            if (c->e) {
                c->p |= PF_M | PF_X;
                c->s = (uint16_t)(0x0100 | (c->s & 0xFF));
            }
            p_changed(c);
        } break;

        /* ---- stack ---- */
        case 0x48: IO(); if (MF) push8(c, (uint8_t)c->a); else push16(c, c->a); break;
        case 0x68: IO(); IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | pull8(c)); nz8(c, (uint8_t)c->a); } else { c->a = pull16(c); nz16(c, c->a); } break;
        case 0xDA: IO(); if (XF) push8(c, (uint8_t)c->x); else push16(c, c->x); break;
        case 0xFA: IO(); IO(); if (XF) { c->x = pull8(c); nz8(c, (uint8_t)c->x); } else { c->x = pull16(c); nz16(c, c->x); } break;
        case 0x5A: IO(); if (XF) push8(c, (uint8_t)c->y); else push16(c, c->y); break;
        case 0x7A: IO(); IO(); if (XF) { c->y = pull8(c); nz8(c, (uint8_t)c->y); } else { c->y = pull16(c); nz16(c, c->y); } break;
        case 0x08: IO(); push8(c, c->p); break;
        case 0x28: IO(); IO(); c->p = pull8(c); p_changed(c); break;
        case 0x8B: IO(); push8(c, c->db); break;
        case 0xAB: IO(); IO(); c->db = pull8n(c); nz8(c, c->db); fix_s_e(c); break;
        case 0x0B: IO(); push16n(c, c->d); fix_s_e(c); break;
        case 0x2B: IO(); IO(); c->d = pull16n(c); nz16(c, c->d); fix_s_e(c); break;
        case 0x4B: IO(); push8(c, c->pb); break;
        case 0xF4: push16n(c, fetch16(c)); fix_s_e(c); break;                     /* PEA */
        case 0xD4: { int w; uint32_t p = am_dp(c, &w); push16n(c, rd16(c, p, 1)); fix_s_e(c); } break; /* PEI */
        case 0x62: { uint16_t r = fetch16(c); IO(); push16n(c, (uint16_t)(c->pc + r)); fix_s_e(c); } break; /* PER */

        /* ---- branches ---- */
        case 0x10: BRANCH(!(c->p & PF_N)); break;
        case 0x30: BRANCH(c->p & PF_N); break;
        case 0x50: BRANCH(!(c->p & PF_V)); break;
        case 0x70: BRANCH(c->p & PF_V); break;
        case 0x90: BRANCH(!(c->p & PF_C)); break;
        case 0xB0: BRANCH(c->p & PF_C); break;
        case 0xD0: BRANCH(!(c->p & PF_Z)); break;
        case 0xF0: BRANCH(c->p & PF_Z); break;
        case 0x80: BRANCH(1); break;
        case 0x82: { uint16_t r = fetch16(c); IO(); c->pc = (uint16_t)(c->pc + r); } break; /* BRL */

        /* ---- jumps / calls ---- */
        case 0x4C: c->pc = fetch16(c); break;
        case 0x5C: { uint32_t t = fetch24(c); c->pc = (uint16_t)t; c->pb = (uint8_t)(t >> 16); } break;
        case 0x6C: { uint16_t p = fetch16(c); c->pc = rd16(c, p, 1); } break;
        case 0x7C: { uint16_t p = fetch16(c); IO();
            c->pc = rd16(c, ((uint32_t)c->pb << 16) | (uint16_t)(p + c->x), 1); } break;
        case 0xDC: { uint16_t p = fetch16(c);
            uint16_t lo = rd16(c, p, 1); uint8_t bk = rd8(c, (uint16_t)(p + 2));
            c->pc = lo; c->pb = bk; } break;
        case 0x20: { uint16_t t = fetch16(c); IO(); push16(c, (uint16_t)(c->pc - 1)); c->pc = t; } break;
        case 0xFC: { uint16_t p = fetch16(c); push16n(c, (uint16_t)(c->pc - 1)); IO();
            c->pc = rd16(c, ((uint32_t)c->pb << 16) | (uint16_t)(p + c->x), 1); fix_s_e(c); } break;
        case 0x22: { uint16_t lo = fetch16(c); push8n(c, c->pb); IO(); uint8_t bk = fetch8(c);
            push16n(c, (uint16_t)(c->pc - 1)); c->pc = lo; c->pb = bk; fix_s_e(c); } break;
        case 0x60: IO(); IO(); c->pc = (uint16_t)(pull16(c) + 1); IO(); break;
        case 0x6B: IO(); IO(); c->pc = (uint16_t)(pull16n(c) + 1); c->pb = pull8n(c); fix_s_e(c); break;
        case 0x40: /* RTI */
            IO(); IO();
            c->p = pull8(c); p_changed(c);
            c->pc = pull16(c);
            if (!c->e) c->pb = pull8(c);
            break;

        /* ---- interrupts / misc ---- */
        case 0x00: fetch8(c); interrupt(c, 0xFFE6, 0xFFFE, 1); break;  /* BRK */
        case 0x02: fetch8(c); interrupt(c, 0xFFE4, 0xFFF4, 1); break;  /* COP */
        case 0x42: fetch8(c); break;                                    /* WDM */
        case 0xEA: IO(); break;                                         /* NOP */
        case 0xCB: IO(); IO(); IO(); m->waiting = 1; break;             /* WAI */
        case 0xDB: IO(); IO(); IO(); m->stopped = 1; break;             /* STP */

        /* ---- block moves ---- */
        case 0x54:   /* MVN dst,src */
        case 0x44: { /* MVP dst,src */
            uint8_t dst = fetch8(c), src = fetch8(c);
            c->db = dst;
            int dir = (op == 0x54) ? 1 : -1;
            for (;;) {
                uint8_t v = rd8(c, ((uint32_t)src << 16) | c->x);
                wr8(c, ((uint32_t)dst << 16) | c->y, v);
                IO(); IO();
                if (XF) {
                    c->x = (c->x + dir) & 0xFF;
                    c->y = (c->y + dir) & 0xFF;
                } else {
                    c->x = (uint16_t)(c->x + dir);
                    c->y = (uint16_t)(c->y + dir);
                }
                c->a--;
                if (c->a == 0xFFFF) break;
                /* Stay interruptible and bounded: re-execute the opcode. */
                if (c->budget <= 0 || m->nmi_pending ||
                    (m->irq_line && !(c->p & PF_I))) {
                    c->pc = (uint16_t)(c->pc - 3);
                    break;
                }
                c->budget -= 3 * m->rcost[(((uint32_t)c->pb << 16 | c->pc) >> 12) & (CPU_PAGES - 1)];
            }
        } break;

        default: /* every opcode is covered above */
            break;
        }
    }
out:
    m->insns += insns;
    core_store(c, m);
}

void cpu_run(cpu65816_t *m, int64_t until) {
    m->idle_hit = 0;
    m->woke = 0;
    while (m->clock < until && !m->woke) {
        /* The budget is 32-bit: run very long spans in pieces. */
        int64_t end = until - m->clock > 0x40000000 ? m->clock + 0x40000000 : until;
        run_core(m, end);
        if (m->idle_hit) {
            if (m->clock < until) m->clock = until;
            break;
        }
    }
}
