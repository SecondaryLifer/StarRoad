/* SMRPG runtime -- 65c816 interpreter internals, shared by the
 * interpreter (cpu65816.c) and translated code (CPU_NATIVE defined).
 *
 * cpu_exec_op() executes one instruction whose opcode byte has already
 * been fetched. The interpreter calls it with the opcode it just read;
 * translated code calls it with a constant, so the compiler keeps only that
 * opcode's case. Both run the same semantics and the same cycle charges.
 * Returns nonzero when the caller must stop (an idle loop put the CPU to
 * sleep). Not a public header.
 */
#ifndef SMRPG_CORE_CPU65816_IMPL_H
#define SMRPG_CORE_CPU65816_IMPL_H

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
    /* Code-page cache for instruction fetches: page index (bank:pc >> 12)
     * whose base and cost are in cptr/ccost, or ~0 = none. Dropped after
     * any IO access or shared-memory sync (mappings may have changed). */
    uint32_t cpg;
    const uint8_t *cptr;
    int32_t  ccost;
#ifdef CPU_NATIVE
    /* Translated code: the current instruction's operand bytes (known
     * when it was translated) and the ROM page's cost per fetch. */
    uint8_t  nq[4];
    uint8_t  nqi;
    int32_t  ncost;
#endif
} core_t;

#define FORCE_INLINE static inline __attribute__((always_inline))


FORCE_INLINE void core_load(core_t *c, cpu65816_t *m, int64_t until) {
    c->a = m->a; c->x = m->x; c->y = m->y; c->s = m->s; c->d = m->d; c->pc = m->pc;
    c->db = m->db; c->pb = m->pb; c->p = m->p; c->e = m->e; c->mdr = m->mdr;
    c->io_cost = m->io_cost;
    c->cpg = ~0u;
    c->cptr = NULL;
    c->ccost = 0;
    c->until = until;
    c->budget = (int32_t)(until - m->clock);
    m->clock = until;
    c->m = m;
}

FORCE_INLINE void core_store(const core_t *c, cpu65816_t *m) {
    m->a = c->a; m->x = c->x; m->y = c->y; m->s = c->s; m->d = c->d; m->pc = c->pc;
    m->db = c->db; m->pb = c->pb; m->p = c->p; m->e = c->e; m->mdr = c->mdr;
    m->clock = c->until - c->budget;
}

#define WAKE_POLL 32

/* Slow paths take <=4 32-bit register args (with active slice `until` held in
 * m->clock while core_t is loaded) so core_t never escapes and call sites emit
 * zero 64-bit arithmetic or stack argument spills on 32-bit ARMv6K. */
__attribute__((noinline)) uint8_t cpu_io_read(cpu65816_t *m, int64_t now, uint8_t mdr, uint32_t a);
__attribute__((noinline)) void cpu_io_write(cpu65816_t *m, int64_t now, uint32_t a, uint8_t v);
int cpu_idle_loop(cpu65816_t *m, uint8_t pb, uint16_t d, uint8_t db, uint8_t p, uint16_t target, uint16_t branch_pc);
__attribute__((noinline)) void cpu_sync_shared(cpu65816_t *m, int64_t now);
int cpu_spin_check(cpu65816_t *m, int64_t now, uint32_t key);

__attribute__((noinline)) uint64_t cpu_rd8_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint8_t mdr);
__attribute__((noinline)) int32_t  cpu_wr8_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint8_t v);
__attribute__((noinline)) uint64_t cpu_rd16_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t mdr_wrap);
__attribute__((noinline)) int32_t  cpu_wr16_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap);
__attribute__((noinline)) int32_t  cpu_wr16_rmw_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap);
__attribute__((noinline)) uint64_t cpu_fetch16_slow(cpu65816_t *m, int32_t budget, uint32_t pb_mdr, uint16_t pc);
__attribute__((noinline)) uint64_t cpu_fetch24_slow(cpu65816_t *m, int32_t budget, uint32_t pb_mdr, uint16_t pc);
__attribute__((noinline)) int32_t  cpu_push16_emu_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint16_t v);
__attribute__((noinline)) uint64_t cpu_pull16_emu_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint8_t mdr);
__attribute__((noinline)) uint32_t cpu_adc8_bcd(uint8_t a, uint8_t data, uint8_t p);
__attribute__((noinline)) uint32_t cpu_adc16_bcd(uint16_t a, uint16_t data, uint8_t p);
__attribute__((noinline)) uint32_t cpu_sbc8_bcd(uint8_t a, uint8_t data, uint8_t p);
__attribute__((noinline)) uint32_t cpu_sbc16_bcd(uint16_t a, uint16_t data, uint8_t p);
__attribute__((noinline)) void     cpu_do_cold_op(cpu65816_t *m, int64_t until, uint8_t op);
__attribute__((noinline)) int      cpu_handle_attn(cpu65816_t *m, int64_t until, int32_t *poll_io, int32_t wake_poll);
__attribute__((noinline)) int      cpu_branch_idle(cpu65816_t *m, int32_t budget, uint16_t npc, uint16_t bpc);

FORCE_INLINE uint8_t rd8(core_t *c, uint32_t a) {
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = c->m->rcost[pg];
    const uint8_t *p = c->m->rpage[pg];
    uint8_t v;
    if (__builtin_expect(p != NULL && !(cost & CPU_SHARED), 1)) {
        c->budget -= cost;
        v = p[a & 0xFFF];
    } else {
        uint64_t r = cpu_rd8_slow(c->m, c->budget, a, c->mdr);
        c->budget = (int32_t)(r >> 32);
        v = (uint8_t)r;
        c->cpg = ~0u;
    }
    c->mdr = v;
    return v;
}

FORCE_INLINE void wr8(core_t *c, uint32_t a, uint8_t v) {
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = c->m->rcost[pg];
    uint8_t *p = c->m->wpage[pg];
    c->mdr = v;
    if (__builtin_expect(p != NULL && !(cost & CPU_SHARED), 1)) {
        c->budget -= cost;
        p[a & 0xFFF] = v;
    } else {
        c->budget = cpu_wr8_slow(c->m, c->budget, a, v);
        c->cpg = ~0u;
    }
}

#define IO() (c->budget -= c->io_cost)

/* 16-bit access. wrap=1: the high byte wraps inside the bank (direct page,
 * stack); wrap=0: plain 24-bit increment. */
FORCE_INLINE uint16_t rd16(core_t *c, uint32_t a, int wrap) {
    uint32_t off = a & 0xFFF;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = c->m->rcost[pg];
    const uint8_t *p = c->m->rpage[pg];
    if (__builtin_expect(off != 0xFFF && p != NULL && !(cost & CPU_SHARED), 1)) {
        uint8_t lo = p[off], hi = p[off + 1];
        c->budget -= 2 * cost;
        c->mdr = hi;
        return (uint16_t)(lo | ((uint16_t)hi << 8));
    }
    {
        uint64_t r = cpu_rd16_slow(c->m, c->budget, a,
                                   (uint32_t)c->mdr | ((uint32_t)(wrap != 0) << 8));
        uint16_t v = (uint16_t)r;
        c->budget = (int32_t)(r >> 32);
        c->mdr = (uint8_t)(v >> 8);
        c->cpg = ~0u;
        return v;
    }
}

FORCE_INLINE void wr16(core_t *c, uint32_t a, uint16_t v, int wrap) {
    uint32_t off = a & 0xFFF;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = c->m->rcost[pg];
    uint8_t *p = c->m->wpage[pg];
    if (__builtin_expect(off != 0xFFF && p != NULL && !(cost & CPU_SHARED), 1)) {
        uint8_t hi = (uint8_t)(v >> 8);
        c->budget -= 2 * cost;
        p[off] = (uint8_t)v;
        p[off + 1] = hi;
        c->mdr = hi;
        return;
    }
    c->budget = cpu_wr16_slow(c->m, c->budget, a,
                              (uint32_t)v | ((uint32_t)(wrap != 0) << 16));
    c->mdr = (uint8_t)(v >> 8);
    c->cpg = ~0u;
}

/* RMW write-back order: high byte first (65816 behaviour). */
FORCE_INLINE void wr16_rmw(core_t *c, uint32_t a, uint16_t v, int wrap) {
    uint32_t off = a & 0xFFF;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = c->m->rcost[pg];
    uint8_t *p = c->m->wpage[pg];
    if (__builtin_expect(off != 0xFFF && p != NULL && !(cost & CPU_SHARED), 1)) {
        uint8_t lo = (uint8_t)v;
        c->budget -= 2 * cost;
        p[off + 1] = (uint8_t)(v >> 8);
        p[off] = lo;
        c->mdr = lo;
        return;
    }
    c->budget = cpu_wr16_rmw_slow(c->m, c->budget, a,
                                  (uint32_t)v | ((uint32_t)(wrap != 0) << 16));
    c->mdr = (uint8_t)v;
    c->cpg = ~0u;
}

#ifndef CPU_NATIVE
/* Opcode fetch: populates the 4 KB code-page cache when entering a new page. */
FORCE_INLINE uint8_t fetch8_op(core_t *c) {
    uint32_t a = ((uint32_t)c->pb << 16) | c->pc;
    uint32_t pg = a >> 12;
    uint8_t v;
    if (__builtin_expect(pg != c->cpg, 0)) {
        uint8_t cost = c->m->rcost[pg];
        const uint8_t *p = c->m->rpage[pg];
        if (__builtin_expect(!p || (cost & CPU_SHARED), 0)) {
            uint64_t r = cpu_rd8_slow(c->m, c->budget, a, c->mdr);
            c->budget = (int32_t)(r >> 32);
            v = (uint8_t)r;
            c->mdr = v;
            c->pc++;
            return v;
        }
        c->cpg = pg;
        c->cptr = p;
        c->ccost = cost;
    }
    c->budget -= c->ccost;
    v = c->cptr[a & 0xFFF];
    c->mdr = v;
    c->pc++;
    return v;
}

/* Operand-stream read: c->cpg is already warm unless the instruction crosses a
 * 4 KB boundary or runs out of IO/shared memory. */
FORCE_INLINE uint8_t fetch8(core_t *c) {
    uint32_t a = ((uint32_t)c->pb << 16) | c->pc;
    uint8_t v;
    if (__builtin_expect((a >> 12) == c->cpg, 1)) {
        c->budget -= c->ccost;
        v = c->cptr[a & 0xFFF];
    } else {
        uint64_t r = cpu_rd8_slow(c->m, c->budget, a, c->mdr);
        c->budget = (int32_t)(r >> 32);
        v = (uint8_t)r;
    }
    c->mdr = v;
    c->pc++;
    return v;
}

FORCE_INLINE uint16_t fetch16(core_t *c) {
    uint32_t off = c->pc & 0xFFF;
    if (__builtin_expect((((uint32_t)c->pb << 4) | (c->pc >> 12)) == c->cpg && off < 0xFFF, 1)) {
        const uint8_t *p = c->cptr + off;
        uint8_t lo = p[0], hi = p[1];
        c->budget -= 2 * c->ccost;
        c->mdr = hi;
        c->pc = (uint16_t)(c->pc + 2);
        return (uint16_t)(lo | ((uint16_t)hi << 8));
    }
    {
        uint64_t r = cpu_fetch16_slow(c->m, c->budget,
                                      (uint32_t)c->pb | ((uint32_t)c->mdr << 8), c->pc);
        uint16_t v = (uint16_t)r;
        c->budget = (int32_t)(r >> 32);
        c->mdr = (uint8_t)(v >> 8);
        c->pc = (uint16_t)(c->pc + 2);
        return v;
    }
}

FORCE_INLINE uint32_t fetch24(core_t *c) {
    uint32_t off = c->pc & 0xFFF;
    if (__builtin_expect((((uint32_t)c->pb << 4) | (c->pc >> 12)) == c->cpg && off < 0xFFE, 1)) {
        const uint8_t *p = c->cptr + off;
        uint8_t b0 = p[0], b1 = p[1], b2 = p[2];
        c->budget -= 3 * c->ccost;
        c->mdr = b2;
        c->pc = (uint16_t)(c->pc + 3);
        return (uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16);
    }
    {
        uint64_t r = cpu_fetch24_slow(c->m, c->budget,
                                      (uint32_t)c->pb | ((uint32_t)c->mdr << 8), c->pc);
        uint32_t v = (uint32_t)r & 0xFFFFFFu;
        c->budget = (int32_t)(r >> 32);
        c->mdr = (uint8_t)(v >> 16);
        c->pc = (uint16_t)(c->pc + 3);
        return v;
    }
}
#else
/* Instruction-stream read in translated code: the byte is a constant and
 * the page (ROM, checked on entry) costs ncost per access. */
FORCE_INLINE uint8_t fetch8(core_t *c) {
    uint8_t v = c->nq[c->nqi++];
    c->budget -= c->ncost;
    c->mdr = v;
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
#endif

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
FORCE_INLINE void push16n(core_t *c, uint16_t v) {
    uint16_t s = (uint16_t)(c->s - 1);
    c->s = (uint16_t)(c->s - 2);
    wr16_rmw(c, s, v, 1);
}
FORCE_INLINE uint16_t pull16n(core_t *c) {
    uint16_t s = (uint16_t)(c->s + 1);
    c->s = (uint16_t)(c->s + 2);
    return rd16(c, s, 1);
}
FORCE_INLINE void fix_s_e(core_t *c) { if (c->e) c->s = (uint16_t)(0x0100 | (c->s & 0xFF)); }

FORCE_INLINE void push16(core_t *c, uint16_t v) {
    if (__builtin_expect(!c->e, 1)) {
        push16n(c, v);
        return;
    }
    c->budget = cpu_push16_emu_slow(c->m, c->budget, c->s, v);
    c->s = (uint16_t)(0x0100u | ((c->s - 2u) & 0xFFu));
    c->mdr = (uint8_t)v;
    c->cpg = ~0u;
}

FORCE_INLINE uint16_t pull16(core_t *c) {
    if (__builtin_expect(!c->e, 1))
        return pull16n(c);
    {
        uint64_t r = cpu_pull16_emu_slow(c->m, c->budget, c->s, c->mdr);
        uint16_t v = (uint16_t)r;
        c->s = (uint16_t)(0x0100u | ((c->s + 2u) & 0xFFu));
        c->budget = (int32_t)(r >> 32);
        c->mdr = (uint8_t)(v >> 8);
        c->cpg = ~0u;
        return v;
    }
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
    if (__builtin_expect(!(c->p & PF_D), 1)) {
        int a = c->a & 0xFF;
        int r = a + data + (c->p & PF_C);
        uint8_t v = (~(a ^ data) & (a ^ r) & 0x80) ? PF_V : 0;
        c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFF ? PF_C : 0));
        c->a = (uint16_t)((c->a & 0xFF00) | (r & 0xFF));
        nz8(c, (uint8_t)r);
    } else {
        uint32_t rp = cpu_adc8_bcd((uint8_t)c->a, data, c->p);
        c->a = (uint16_t)((c->a & 0xFF00) | (rp & 0xFF));
        c->p = (uint8_t)(rp >> 16);
    }
}

FORCE_INLINE void op_adc16(core_t *c, uint16_t data) {
    if (__builtin_expect(!(c->p & PF_D), 1)) {
        int a = c->a;
        int r = a + data + (c->p & PF_C);
        uint8_t v = (~(a ^ data) & (a ^ r) & 0x8000) ? PF_V : 0;
        c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFFFF ? PF_C : 0));
        c->a = (uint16_t)r;
        nz16(c, c->a);
    } else {
        uint32_t rp = cpu_adc16_bcd(c->a, data, c->p);
        c->a = (uint16_t)rp;
        c->p = (uint8_t)(rp >> 16);
    }
}

FORCE_INLINE void op_sbc8(core_t *c, uint8_t data) {
    if (__builtin_expect(!(c->p & PF_D), 1)) {
        int a = c->a & 0xFF;
        uint8_t nd = (uint8_t)~data;
        int r = a + nd + (c->p & PF_C);
        uint8_t v = (~(a ^ nd) & (a ^ r) & 0x80) ? PF_V : 0;
        c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFF ? PF_C : 0));
        c->a = (uint16_t)((c->a & 0xFF00) | (r & 0xFF));
        nz8(c, (uint8_t)r);
    } else {
        uint32_t rp = cpu_sbc8_bcd((uint8_t)c->a, data, c->p);
        c->a = (uint16_t)((c->a & 0xFF00) | (rp & 0xFF));
        c->p = (uint8_t)(rp >> 16);
    }
}

FORCE_INLINE void op_sbc16(core_t *c, uint16_t data) {
    if (__builtin_expect(!(c->p & PF_D), 1)) {
        int a = c->a;
        uint16_t nd = (uint16_t)~data;
        int r = a + nd + (c->p & PF_C);
        uint8_t v = (~(a ^ nd) & (a ^ r) & 0x8000) ? PF_V : 0;
        c->p = (uint8_t)((c->p & ~(PF_V | PF_C)) | v | (r > 0xFFFF ? PF_C : 0));
        c->a = (uint16_t)r;
        nz16(c, c->a);
    } else {
        uint32_t rp = cpu_sbc16_bcd(c->a, data, c->p);
        c->a = (uint16_t)rp;
        c->p = (uint8_t)(rp >> 16);
    }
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
        c->budget -= 2 * (c->m->rcost[0] & ~CPU_SHARED);
    } else {
        target = rd16(c, vec, 0);
    }
    c->pc = target;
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

#define BRANCH(COND) do { int8_t r_ = (int8_t)fetch8(c); \
    if (COND) { uint16_t npc_ = (uint16_t)(c->pc + r_); IO(); \
        if (c->e && ((npc_ ^ c->pc) & 0xFF00)) { IO(); } \
        if (r_ < 0 && r_ >= -10) { \
            int k_ = cpu_idle_loop(c->m, c->pb, c->d, c->db, c->p, npc_, (uint16_t)(c->pc - 2)); \
            if (k_ == 4 && c->m->idle_exitbr && c->m->is_scpu) k_ = cpu_spin_check(c->m, c->until - c->budget, \
                ((uint32_t)c->pb << 16) | (uint16_t)(c->pc - 2)); \
            if (k_) { \
                c->pc = npc_; c->m->idle_skips++; c->m->idle_hit = 1; \
                if (k_ >= 2) c->m->waiting = (uint8_t)(k_ - 1); \
                if (c->budget > 0) c->budget = 0; \
                return 1; } } \
        c->pc = npc_; } } while (0)


/* --------------------------------------------------------- execution -- */

#ifdef CPU_NATIVE
/* One function per opcode: translated code calls the one it needs directly. */
/* 01 */
FORCE_INLINE int op_01(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_ora);
    return 0;
}

/* 03 */
FORCE_INLINE int op_03(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_ora);
    return 0;
}

/* 05 */
FORCE_INLINE int op_05(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_ora);
    return 0;
}

/* 07 */
FORCE_INLINE int op_07(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_ora);
    return 0;
}

/* 09 */
FORCE_INLINE int op_09(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_ora);
    return 0;
}

/* 0D */
FORCE_INLINE int op_0D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_ora);
    return 0;
}

/* 0F */
FORCE_INLINE int op_0F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_ora);
    return 0;
}

/* 11 */
FORCE_INLINE int op_11(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_ora);
    return 0;
}

/* 12 */
FORCE_INLINE int op_12(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_ora);
    return 0;
}

/* 13 */
FORCE_INLINE int op_13(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_ora);
    return 0;
}

/* 15 */
FORCE_INLINE int op_15(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_ora);
    return 0;
}

/* 17 */
FORCE_INLINE int op_17(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_ora);
    return 0;
}

/* 19 */
FORCE_INLINE int op_19(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_ora);
    return 0;
}

/* 1D */
FORCE_INLINE int op_1D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_ora);
    return 0;
}

/* 1F */
FORCE_INLINE int op_1F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_ora);
    return 0;
}

/* 21 */
FORCE_INLINE int op_21(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_and);
    return 0;
}

/* 23 */
FORCE_INLINE int op_23(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_and);
    return 0;
}

/* 25 */
FORCE_INLINE int op_25(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_and);
    return 0;
}

/* 27 */
FORCE_INLINE int op_27(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_and);
    return 0;
}

/* 29 */
FORCE_INLINE int op_29(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_and);
    return 0;
}

/* 2D */
FORCE_INLINE int op_2D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_and);
    return 0;
}

/* 2F */
FORCE_INLINE int op_2F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_and);
    return 0;
}

/* 31 */
FORCE_INLINE int op_31(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_and);
    return 0;
}

/* 32 */
FORCE_INLINE int op_32(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_and);
    return 0;
}

/* 33 */
FORCE_INLINE int op_33(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_and);
    return 0;
}

/* 35 */
FORCE_INLINE int op_35(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_and);
    return 0;
}

/* 37 */
FORCE_INLINE int op_37(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_and);
    return 0;
}

/* 39 */
FORCE_INLINE int op_39(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_and);
    return 0;
}

/* 3D */
FORCE_INLINE int op_3D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_and);
    return 0;
}

/* 3F */
FORCE_INLINE int op_3F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_and);
    return 0;
}

/* 41 */
FORCE_INLINE int op_41(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_eor);
    return 0;
}

/* 43 */
FORCE_INLINE int op_43(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_eor);
    return 0;
}

/* 45 */
FORCE_INLINE int op_45(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_eor);
    return 0;
}

/* 47 */
FORCE_INLINE int op_47(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_eor);
    return 0;
}

/* 49 */
FORCE_INLINE int op_49(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_eor);
    return 0;
}

/* 4D */
FORCE_INLINE int op_4D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_eor);
    return 0;
}

/* 4F */
FORCE_INLINE int op_4F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_eor);
    return 0;
}

/* 51 */
FORCE_INLINE int op_51(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_eor);
    return 0;
}

/* 52 */
FORCE_INLINE int op_52(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_eor);
    return 0;
}

/* 53 */
FORCE_INLINE int op_53(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_eor);
    return 0;
}

/* 55 */
FORCE_INLINE int op_55(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_eor);
    return 0;
}

/* 57 */
FORCE_INLINE int op_57(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_eor);
    return 0;
}

/* 59 */
FORCE_INLINE int op_59(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_eor);
    return 0;
}

/* 5D */
FORCE_INLINE int op_5D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_eor);
    return 0;
}

/* 5F */
FORCE_INLINE int op_5F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_eor);
    return 0;
}

/* 61 */
FORCE_INLINE int op_61(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_adc);
    return 0;
}

/* 63 */
FORCE_INLINE int op_63(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_adc);
    return 0;
}

/* 65 */
FORCE_INLINE int op_65(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_adc);
    return 0;
}

/* 67 */
FORCE_INLINE int op_67(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_adc);
    return 0;
}

/* 69 */
FORCE_INLINE int op_69(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_adc);
    return 0;
}

/* 6D */
FORCE_INLINE int op_6D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_adc);
    return 0;
}

/* 6F */
FORCE_INLINE int op_6F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_adc);
    return 0;
}

/* 71 */
FORCE_INLINE int op_71(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_adc);
    return 0;
}

/* 72 */
FORCE_INLINE int op_72(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_adc);
    return 0;
}

/* 73 */
FORCE_INLINE int op_73(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_adc);
    return 0;
}

/* 75 */
FORCE_INLINE int op_75(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_adc);
    return 0;
}

/* 77 */
FORCE_INLINE int op_77(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_adc);
    return 0;
}

/* 79 */
FORCE_INLINE int op_79(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_adc);
    return 0;
}

/* 7D */
FORCE_INLINE int op_7D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_adc);
    return 0;
}

/* 7F */
FORCE_INLINE int op_7F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_adc);
    return 0;
}

/* 81 */
FORCE_INLINE int op_81(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_indx(c, &w_), c->a);
    return 0;
}

/* 83 */
FORCE_INLINE int op_83(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_sr(c, &w_), c->a);
    return 0;
}

/* 85 */
FORCE_INLINE int op_85(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_dp(c, &w_), c->a);
    return 0;
}

/* 87 */
FORCE_INLINE int op_87(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_indl(c, &w_), c->a);
    return 0;
}

/* 8D */
FORCE_INLINE int op_8D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_abs(c, &w_), c->a);
    return 0;
}

/* 8F */
FORCE_INLINE int op_8F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_long(c, &w_), c->a);
    return 0;
}

/* 91 */
FORCE_INLINE int op_91(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_indy(c, 1, &w_), c->a);
    return 0;
}

/* 92 */
FORCE_INLINE int op_92(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_ind(c, &w_), c->a);
    return 0;
}

/* 93 */
FORCE_INLINE int op_93(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_sriy(c, &w_), c->a);
    return 0;
}

/* 95 */
FORCE_INLINE int op_95(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_dpi(c, c->x, &w_), c->a);
    return 0;
}

/* 97 */
FORCE_INLINE int op_97(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_indly(c, &w_), c->a);
    return 0;
}

/* 99 */
FORCE_INLINE int op_99(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_absi(c, c->y, 1, &w_), c->a);
    return 0;
}

/* 9D */
FORCE_INLINE int op_9D(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_absi(c, c->x, 1, &w_), c->a);
    return 0;
}

/* 9F */
FORCE_INLINE int op_9F(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_longx(c, &w_), c->a);
    return 0;
}

/* A1 */
FORCE_INLINE int op_A1(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_lda);
    return 0;
}

/* A3 */
FORCE_INLINE int op_A3(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_lda);
    return 0;
}

/* A5 */
FORCE_INLINE int op_A5(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_lda);
    return 0;
}

/* A7 */
FORCE_INLINE int op_A7(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_lda);
    return 0;
}

/* A9 */
FORCE_INLINE int op_A9(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_lda);
    return 0;
}

/* AD */
FORCE_INLINE int op_AD(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_lda);
    return 0;
}

/* AF */
FORCE_INLINE int op_AF(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_lda);
    return 0;
}

/* B1 */
FORCE_INLINE int op_B1(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_lda);
    return 0;
}

/* B2 */
FORCE_INLINE int op_B2(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_lda);
    return 0;
}

/* B3 */
FORCE_INLINE int op_B3(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_lda);
    return 0;
}

/* B5 */
FORCE_INLINE int op_B5(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_lda);
    return 0;
}

/* B7 */
FORCE_INLINE int op_B7(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_lda);
    return 0;
}

/* B9 */
FORCE_INLINE int op_B9(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_lda);
    return 0;
}

/* BD */
FORCE_INLINE int op_BD(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_lda);
    return 0;
}

/* BF */
FORCE_INLINE int op_BF(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_lda);
    return 0;
}

/* C1 */
FORCE_INLINE int op_C1(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_cmpa);
    return 0;
}

/* C3 */
FORCE_INLINE int op_C3(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_cmpa);
    return 0;
}

/* C5 */
FORCE_INLINE int op_C5(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_cmpa);
    return 0;
}

/* C7 */
FORCE_INLINE int op_C7(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_cmpa);
    return 0;
}

/* C9 */
FORCE_INLINE int op_C9(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_cmpa);
    return 0;
}

/* CD */
FORCE_INLINE int op_CD(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_cmpa);
    return 0;
}

/* CF */
FORCE_INLINE int op_CF(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_cmpa);
    return 0;
}

/* D1 */
FORCE_INLINE int op_D1(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_cmpa);
    return 0;
}

/* D2 */
FORCE_INLINE int op_D2(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_cmpa);
    return 0;
}

/* D3 */
FORCE_INLINE int op_D3(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_cmpa);
    return 0;
}

/* D5 */
FORCE_INLINE int op_D5(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_cmpa);
    return 0;
}

/* D7 */
FORCE_INLINE int op_D7(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_cmpa);
    return 0;
}

/* D9 */
FORCE_INLINE int op_D9(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_cmpa);
    return 0;
}

/* DD */
FORCE_INLINE int op_DD(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_cmpa);
    return 0;
}

/* DF */
FORCE_INLINE int op_DF(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_cmpa);
    return 0;
}

/* E1 */
FORCE_INLINE int op_E1(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indx(c, &w_), op_sbc);
    return 0;
}

/* E3 */
FORCE_INLINE int op_E3(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sr(c, &w_), op_sbc);
    return 0;
}

/* E5 */
FORCE_INLINE int op_E5(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_sbc);
    return 0;
}

/* E7 */
FORCE_INLINE int op_E7(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indl(c, &w_), op_sbc);
    return 0;
}

/* E9 */
FORCE_INLINE int op_E9(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_M(op_sbc);
    return 0;
}

/* ED */
FORCE_INLINE int op_ED(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_sbc);
    return 0;
}

/* EF */
FORCE_INLINE int op_EF(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_long(c, &w_), op_sbc);
    return 0;
}

/* F1 */
FORCE_INLINE int op_F1(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indy(c, 0, &w_), op_sbc);
    return 0;
}

/* F2 */
FORCE_INLINE int op_F2(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_ind(c, &w_), op_sbc);
    return 0;
}

/* F3 */
FORCE_INLINE int op_F3(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_sriy(c, &w_), op_sbc);
    return 0;
}

/* F5 */
FORCE_INLINE int op_F5(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_sbc);
    return 0;
}

/* F7 */
FORCE_INLINE int op_F7(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_indly(c, &w_), op_sbc);
    return 0;
}

/* F9 */
FORCE_INLINE int op_F9(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->y, 0, &w_), op_sbc);
    return 0;
}

/* FD */
FORCE_INLINE int op_FD(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_sbc);
    return 0;
}

/* FF */
FORCE_INLINE int op_FF(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_longx(c, &w_), op_sbc);
    return 0;
}

/* 24 */
FORCE_INLINE int op_24(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dp(c, &w_), op_bit);
    return 0;
}

/* 2C */
FORCE_INLINE int op_2C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_abs(c, &w_), op_bit);
    return 0;
}

/* 34 */
FORCE_INLINE int op_34(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_dpi(c, c->x, &w_), op_bit);
    return 0;
}

/* 3C */
FORCE_INLINE int op_3C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_M(am_absi(c, c->x, 0, &w_), op_bit);
    return 0;
}

/* 89 */
FORCE_INLINE int op_89(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;

    if (MF) { uint8_t v = fetch8(c);
    c->p = (uint8_t)((c->p & ~PF_Z) | (((c->a & 0xFF) & v) ? 0 : PF_Z)); }
    else { uint16_t v = fetch16(c);
    c->p = (uint8_t)((c->p & ~PF_Z) | ((c->a & v) ? 0 : PF_Z)); }
    return 0;
}

/* A2 */
FORCE_INLINE int op_A2(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_X(op_ldx);
    return 0;
}

/* A6 */
FORCE_INLINE int op_A6(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_dp(c, &w_), op_ldx);
    return 0;
}

/* AE */
FORCE_INLINE int op_AE(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_abs(c, &w_), op_ldx);
    return 0;
}

/* B6 */
FORCE_INLINE int op_B6(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_dpi(c, c->y, &w_), op_ldx);
    return 0;
}

/* BE */
FORCE_INLINE int op_BE(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_absi(c, c->y, 0, &w_), op_ldx);
    return 0;
}

/* A0 */
FORCE_INLINE int op_A0(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_X(op_ldy);
    return 0;
}

/* A4 */
FORCE_INLINE int op_A4(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_dp(c, &w_), op_ldy);
    return 0;
}

/* AC */
FORCE_INLINE int op_AC(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_abs(c, &w_), op_ldy);
    return 0;
}

/* B4 */
FORCE_INLINE int op_B4(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_dpi(c, c->x, &w_), op_ldy);
    return 0;
}

/* BC */
FORCE_INLINE int op_BC(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_absi(c, c->x, 0, &w_), op_ldy);
    return 0;
}

/* 86 */
FORCE_INLINE int op_86(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_X(am_dp(c, &w_), c->x);
    return 0;
}

/* 8E */
FORCE_INLINE int op_8E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_X(am_abs(c, &w_), c->x);
    return 0;
}

/* 96 */
FORCE_INLINE int op_96(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_X(am_dpi(c, c->y, &w_), c->x);
    return 0;
}

/* 84 */
FORCE_INLINE int op_84(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_X(am_dp(c, &w_), c->y);
    return 0;
}

/* 8C */
FORCE_INLINE int op_8C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_X(am_abs(c, &w_), c->y);
    return 0;
}

/* 94 */
FORCE_INLINE int op_94(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_X(am_dpi(c, c->x, &w_), c->y);
    return 0;
}

/* 64 */
FORCE_INLINE int op_64(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_dp(c, &w_), 0);
    return 0;
}

/* 74 */
FORCE_INLINE int op_74(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_dpi(c, c->x, &w_), 0);
    return 0;
}

/* 9C */
FORCE_INLINE int op_9C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_abs(c, &w_), 0);
    return 0;
}

/* 9E */
FORCE_INLINE int op_9E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ST_M(am_absi(c, c->x, 1, &w_), 0);
    return 0;
}

/* E0 */
FORCE_INLINE int op_E0(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_X(op_cpx);
    return 0;
}

/* E4 */
FORCE_INLINE int op_E4(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_dp(c, &w_), op_cpx);
    return 0;
}

/* EC */
FORCE_INLINE int op_EC(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_abs(c, &w_), op_cpx);
    return 0;
}

/* C0 */
FORCE_INLINE int op_C0(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IMM_X(op_cpy);
    return 0;
}

/* C4 */
FORCE_INLINE int op_C4(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_dp(c, &w_), op_cpy);
    return 0;
}

/* CC */
FORCE_INLINE int op_CC(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    MEM_X(am_abs(c, &w_), op_cpy);
    return 0;
}

/* 0A */
FORCE_INLINE int op_0A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ACC_M(op_asl);
    return 0;
}

/* 06 */
FORCE_INLINE int op_06(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_asl);
    return 0;
}

/* 0E */
FORCE_INLINE int op_0E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_asl);
    return 0;
}

/* 16 */
FORCE_INLINE int op_16(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dpi(c, c->x, &w_), op_asl);
    return 0;
}

/* 1E */
FORCE_INLINE int op_1E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_absi(c, c->x, 1, &w_), op_asl);
    return 0;
}

/* 4A */
FORCE_INLINE int op_4A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ACC_M(op_lsr);
    return 0;
}

/* 46 */
FORCE_INLINE int op_46(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_lsr);
    return 0;
}

/* 4E */
FORCE_INLINE int op_4E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_lsr);
    return 0;
}

/* 56 */
FORCE_INLINE int op_56(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dpi(c, c->x, &w_), op_lsr);
    return 0;
}

/* 5E */
FORCE_INLINE int op_5E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_absi(c, c->x, 1, &w_), op_lsr);
    return 0;
}

/* 2A */
FORCE_INLINE int op_2A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ACC_M(op_rol);
    return 0;
}

/* 26 */
FORCE_INLINE int op_26(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_rol);
    return 0;
}

/* 2E */
FORCE_INLINE int op_2E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_rol);
    return 0;
}

/* 36 */
FORCE_INLINE int op_36(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dpi(c, c->x, &w_), op_rol);
    return 0;
}

/* 3E */
FORCE_INLINE int op_3E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_absi(c, c->x, 1, &w_), op_rol);
    return 0;
}

/* 6A */
FORCE_INLINE int op_6A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ACC_M(op_ror);
    return 0;
}

/* 66 */
FORCE_INLINE int op_66(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_ror);
    return 0;
}

/* 6E */
FORCE_INLINE int op_6E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_ror);
    return 0;
}

/* 76 */
FORCE_INLINE int op_76(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dpi(c, c->x, &w_), op_ror);
    return 0;
}

/* 7E */
FORCE_INLINE int op_7E(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_absi(c, c->x, 1, &w_), op_ror);
    return 0;
}

/* 1A */
FORCE_INLINE int op_1A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ACC_M(op_inc);
    return 0;
}

/* E6 */
FORCE_INLINE int op_E6(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_inc);
    return 0;
}

/* EE */
FORCE_INLINE int op_EE(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_inc);
    return 0;
}

/* F6 */
FORCE_INLINE int op_F6(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dpi(c, c->x, &w_), op_inc);
    return 0;
}

/* FE */
FORCE_INLINE int op_FE(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_absi(c, c->x, 1, &w_), op_inc);
    return 0;
}

/* 3A */
FORCE_INLINE int op_3A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    ACC_M(op_dec);
    return 0;
}

/* C6 */
FORCE_INLINE int op_C6(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_dec);
    return 0;
}

/* CE */
FORCE_INLINE int op_CE(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_dec);
    return 0;
}

/* D6 */
FORCE_INLINE int op_D6(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dpi(c, c->x, &w_), op_dec);
    return 0;
}

/* DE */
FORCE_INLINE int op_DE(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_absi(c, c->x, 1, &w_), op_dec);
    return 0;
}

/* 04 */
FORCE_INLINE int op_04(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_tsb);
    return 0;
}

/* 0C */
FORCE_INLINE int op_0C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_tsb);
    return 0;
}

/* 14 */
FORCE_INLINE int op_14(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_dp(c, &w_), op_trb);
    return 0;
}

/* 1C */
FORCE_INLINE int op_1C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    RMW_M(am_abs(c, &w_), op_trb);
    return 0;
}

/* E8 */
FORCE_INLINE int op_E8(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->x = (c->x + 1) & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x++; nz16(c, c->x); }
    return 0;
}

/* C8 */
FORCE_INLINE int op_C8(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->y = (c->y + 1) & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y++; nz16(c, c->y); }
    return 0;
}

/* CA */
FORCE_INLINE int op_CA(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->x = (c->x - 1) & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x--; nz16(c, c->x); }
    return 0;
}

/* 88 */
FORCE_INLINE int op_88(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->y = (c->y - 1) & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y--; nz16(c, c->y); }
    return 0;
}

/* AA */
FORCE_INLINE int op_AA(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->x = c->a & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->a; nz16(c, c->x); }
    return 0;
}

/* A8 */
FORCE_INLINE int op_A8(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->y = c->a & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y = c->a; nz16(c, c->y); }
    return 0;
}

/* 8A */
FORCE_INLINE int op_8A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | (c->x & 0xFF)); nz8(c, (uint8_t)c->a); } else { c->a = c->x; nz16(c, c->a); }
    return 0;
}

/* 98 */
FORCE_INLINE int op_98(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | (c->y & 0xFF)); nz8(c, (uint8_t)c->a); } else { c->a = c->y; nz16(c, c->a); }
    return 0;
}

/* 9B */
FORCE_INLINE int op_9B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->y = c->x & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y = c->x; nz16(c, c->y); }
    return 0;
}

/* BB */
FORCE_INLINE int op_BB(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->x = c->y & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->y; nz16(c, c->x); }
    return 0;
}

/* 9A */
FORCE_INLINE int op_9A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->s = c->e ? (uint16_t)(0x0100 | (c->x & 0xFF)) : c->x;
    return 0;
}

/* BA */
FORCE_INLINE int op_BA(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) { c->x = c->s & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->s; nz16(c, c->x); }
    return 0;
}

/* 1B */
FORCE_INLINE int op_1B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->s = c->e ? (uint16_t)(0x0100 | (c->a & 0xFF)) : c->a;
    return 0;
}

/* 3B */
FORCE_INLINE int op_3B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->a = c->s; nz16(c, c->a);
    return 0;
}

/* 5B */
FORCE_INLINE int op_5B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->d = c->a; nz16(c, c->d);
    return 0;
}

/* 7B */
FORCE_INLINE int op_7B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->a = c->d; nz16(c, c->a);
    return 0;
}

/* EB */
FORCE_INLINE int op_EB(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); c->a = (uint16_t)((c->a >> 8) | (c->a << 8)); nz8(c, (uint8_t)c->a);
    return 0;
}

/* 18 */
FORCE_INLINE int op_18(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p &= (uint8_t)~PF_C;
    return 0;
}

/* 38 */
FORCE_INLINE int op_38(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p |= PF_C;
    return 0;
}

/* 58 */
FORCE_INLINE int op_58(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p &= (uint8_t)~PF_I;
    return 0;
}

/* 78 */
FORCE_INLINE int op_78(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p |= PF_I;
    return 0;
}

/* B8 */
FORCE_INLINE int op_B8(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p &= (uint8_t)~PF_V;
    return 0;
}

/* D8 */
FORCE_INLINE int op_D8(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p &= (uint8_t)~PF_D;
    return 0;
}

/* F8 */
FORCE_INLINE int op_F8(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); c->p |= PF_D;
    return 0;
}

/* C2 */
FORCE_INLINE int op_C2(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint8_t v = fetch8(c); IO(); c->p &= (uint8_t)~v; p_changed(c); }
    return 0;
}

/* E2 */
FORCE_INLINE int op_E2(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint8_t v = fetch8(c); IO(); c->p |= v; p_changed(c); }
    return 0;
}

/* FB */
FORCE_INLINE int op_FB(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { /* XCE */
    IO();
    uint8_t oc = c->p & PF_C;
    c->p = (uint8_t)((c->p & ~PF_C) | (c->e ? PF_C : 0));
    c->e = oc ? 1 : 0;
    if (c->e) {
    c->p |= PF_M | PF_X;
    c->s = (uint16_t)(0x0100 | (c->s & 0xFF));
    }
    p_changed(c);
    }
    return 0;
}

/* 48 */
FORCE_INLINE int op_48(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (MF) push8(c, (uint8_t)c->a); else push16(c, c->a);
    return 0;
}

/* 68 */
FORCE_INLINE int op_68(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | pull8(c)); nz8(c, (uint8_t)c->a); } else { c->a = pull16(c); nz16(c, c->a); }
    return 0;
}

/* DA */
FORCE_INLINE int op_DA(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) push8(c, (uint8_t)c->x); else push16(c, c->x);
    return 0;
}

/* FA */
FORCE_INLINE int op_FA(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); if (XF) { c->x = pull8(c); nz8(c, (uint8_t)c->x); } else { c->x = pull16(c); nz16(c, c->x); }
    return 0;
}

/* 5A */
FORCE_INLINE int op_5A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); if (XF) push8(c, (uint8_t)c->y); else push16(c, c->y);
    return 0;
}

/* 7A */
FORCE_INLINE int op_7A(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); if (XF) { c->y = pull8(c); nz8(c, (uint8_t)c->y); } else { c->y = pull16(c); nz16(c, c->y); }
    return 0;
}

/* 08 */
FORCE_INLINE int op_08(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); push8(c, c->p);
    return 0;
}

/* 28 */
FORCE_INLINE int op_28(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); c->p = pull8(c); p_changed(c);
    return 0;
}

/* 8B */
FORCE_INLINE int op_8B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); push8(c, c->db);
    return 0;
}

/* AB */
FORCE_INLINE int op_AB(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); c->db = pull8n(c); nz8(c, c->db); fix_s_e(c);
    return 0;
}

/* 0B */
FORCE_INLINE int op_0B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); push16n(c, c->d); fix_s_e(c);
    return 0;
}

/* 2B */
FORCE_INLINE int op_2B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); c->d = pull16n(c); nz16(c, c->d); fix_s_e(c);
    return 0;
}

/* 4B */
FORCE_INLINE int op_4B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); push8(c, c->pb);
    return 0;
}

/* F4 */
FORCE_INLINE int op_F4(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    push16n(c, fetch16(c)); fix_s_e(c);
    return 0;
}

/* D4 */
FORCE_INLINE int op_D4(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { int w; uint32_t p = am_dp(c, &w); push16n(c, rd16(c, p, 1)); fix_s_e(c); }
    return 0;
}

/* 62 */
FORCE_INLINE int op_62(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t r = fetch16(c); IO(); push16n(c, (uint16_t)(c->pc + r)); fix_s_e(c); }
    return 0;
}

/* 10 */
FORCE_INLINE int op_10(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(!(c->p & PF_N));
    return 0;
}

/* 30 */
FORCE_INLINE int op_30(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(c->p & PF_N);
    return 0;
}

/* 50 */
FORCE_INLINE int op_50(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(!(c->p & PF_V));
    return 0;
}

/* 70 */
FORCE_INLINE int op_70(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(c->p & PF_V);
    return 0;
}

/* 90 */
FORCE_INLINE int op_90(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(!(c->p & PF_C));
    return 0;
}

/* B0 */
FORCE_INLINE int op_B0(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(c->p & PF_C);
    return 0;
}

/* D0 */
FORCE_INLINE int op_D0(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(!(c->p & PF_Z));
    return 0;
}

/* F0 */
FORCE_INLINE int op_F0(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(c->p & PF_Z);
    return 0;
}

/* 80 */
FORCE_INLINE int op_80(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    BRANCH(1);
    return 0;
}

/* 82 */
FORCE_INLINE int op_82(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t r = fetch16(c); IO(); c->pc = (uint16_t)(c->pc + r); }
    return 0;
}

/* 4C */
FORCE_INLINE int op_4C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    c->pc = fetch16(c);
    return 0;
}

/* 5C */
FORCE_INLINE int op_5C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint32_t t = fetch24(c); c->pc = (uint16_t)t; c->pb = (uint8_t)(t >> 16); }
    return 0;
}

/* 6C */
FORCE_INLINE int op_6C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t p = fetch16(c); c->pc = rd16(c, p, 1); }
    return 0;
}

/* 7C */
FORCE_INLINE int op_7C(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t p = fetch16(c); IO();
    c->pc = rd16(c, ((uint32_t)c->pb << 16) | (uint16_t)(p + c->x), 1); }
    return 0;
}

/* DC */
FORCE_INLINE int op_DC(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t p = fetch16(c);
    uint16_t lo = rd16(c, p, 1); uint8_t bk = rd8(c, (uint16_t)(p + 2));
    c->pc = lo; c->pb = bk; }
    return 0;
}

/* 20 */
FORCE_INLINE int op_20(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t t = fetch16(c); IO(); push16(c, (uint16_t)(c->pc - 1)); c->pc = t; }
    return 0;
}

/* FC */
FORCE_INLINE int op_FC(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t p = fetch16(c); push16n(c, (uint16_t)(c->pc - 1)); IO();
    c->pc = rd16(c, ((uint32_t)c->pb << 16) | (uint16_t)(p + c->x), 1); fix_s_e(c); }
    return 0;
}

/* 22 */
FORCE_INLINE int op_22(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { uint16_t lo = fetch16(c); push8n(c, c->pb); IO(); uint8_t bk = fetch8(c);
    push16n(c, (uint16_t)(c->pc - 1)); c->pc = lo; c->pb = bk; fix_s_e(c); }
    return 0;
}

/* 60 */
FORCE_INLINE int op_60(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); c->pc = (uint16_t)(pull16(c) + 1); IO();
    return 0;
}

/* 6B */
FORCE_INLINE int op_6B(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); c->pc = (uint16_t)(pull16n(c) + 1); c->pb = pull8n(c); fix_s_e(c);
    return 0;
}

/* 40 */
FORCE_INLINE int op_40(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;

    IO(); IO();
    c->p = pull8(c); p_changed(c);
    c->pc = pull16(c);
    if (!c->e) c->pb = pull8(c);
    return 0;
}

/* 00 */
FORCE_INLINE int op_00(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    fetch8(c); interrupt(c, 0xFFE6, 0xFFFE, 1);
    return 0;
}

/* 02 */
FORCE_INLINE int op_02(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    fetch8(c); interrupt(c, 0xFFE4, 0xFFF4, 1);
    return 0;
}

/* 42 */
FORCE_INLINE int op_42(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    fetch8(c);
    return 0;
}

/* EA */
FORCE_INLINE int op_EA(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO();
    return 0;
}

/* CB */
FORCE_INLINE int op_CB(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); IO(); m->waiting = 1;
    return 0;
}

/* DB */
FORCE_INLINE int op_DB(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    IO(); IO(); IO(); m->stopped = 1;
    return 0;
}
#endif /* CPU_NATIVE */

/* 54 44 */
FORCE_INLINE int op_54(core_t *c, uint8_t op) {
    cpu65816_t *m = c->m;
    (void)m; (void)op;
    { /* MVP dst,src */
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
    c->budget -= 3 * (m->rcost[(((uint32_t)c->pb << 16 | c->pc) >> 12) & (CPU_PAGES - 1)] & ~CPU_SHARED);
    }
    }
    return 0;
}

#ifdef CPU_NATIVE
FORCE_INLINE int cpu_exec_op(core_t *c, uint8_t op) {
    switch (op) {
    case 0x00: return op_00(c, op);
    case 0x01: return op_01(c, op);
    case 0x02: return op_02(c, op);
    case 0x03: return op_03(c, op);
    case 0x04: return op_04(c, op);
    case 0x05: return op_05(c, op);
    case 0x06: return op_06(c, op);
    case 0x07: return op_07(c, op);
    case 0x08: return op_08(c, op);
    case 0x09: return op_09(c, op);
    case 0x0A: return op_0A(c, op);
    case 0x0B: return op_0B(c, op);
    case 0x0C: return op_0C(c, op);
    case 0x0D: return op_0D(c, op);
    case 0x0E: return op_0E(c, op);
    case 0x0F: return op_0F(c, op);
    case 0x10: return op_10(c, op);
    case 0x11: return op_11(c, op);
    case 0x12: return op_12(c, op);
    case 0x13: return op_13(c, op);
    case 0x14: return op_14(c, op);
    case 0x15: return op_15(c, op);
    case 0x16: return op_16(c, op);
    case 0x17: return op_17(c, op);
    case 0x18: return op_18(c, op);
    case 0x19: return op_19(c, op);
    case 0x1A: return op_1A(c, op);
    case 0x1B: return op_1B(c, op);
    case 0x1C: return op_1C(c, op);
    case 0x1D: return op_1D(c, op);
    case 0x1E: return op_1E(c, op);
    case 0x1F: return op_1F(c, op);
    case 0x20: return op_20(c, op);
    case 0x21: return op_21(c, op);
    case 0x22: return op_22(c, op);
    case 0x23: return op_23(c, op);
    case 0x24: return op_24(c, op);
    case 0x25: return op_25(c, op);
    case 0x26: return op_26(c, op);
    case 0x27: return op_27(c, op);
    case 0x28: return op_28(c, op);
    case 0x29: return op_29(c, op);
    case 0x2A: return op_2A(c, op);
    case 0x2B: return op_2B(c, op);
    case 0x2C: return op_2C(c, op);
    case 0x2D: return op_2D(c, op);
    case 0x2E: return op_2E(c, op);
    case 0x2F: return op_2F(c, op);
    case 0x30: return op_30(c, op);
    case 0x31: return op_31(c, op);
    case 0x32: return op_32(c, op);
    case 0x33: return op_33(c, op);
    case 0x34: return op_34(c, op);
    case 0x35: return op_35(c, op);
    case 0x36: return op_36(c, op);
    case 0x37: return op_37(c, op);
    case 0x38: return op_38(c, op);
    case 0x39: return op_39(c, op);
    case 0x3A: return op_3A(c, op);
    case 0x3B: return op_3B(c, op);
    case 0x3C: return op_3C(c, op);
    case 0x3D: return op_3D(c, op);
    case 0x3E: return op_3E(c, op);
    case 0x3F: return op_3F(c, op);
    case 0x40: return op_40(c, op);
    case 0x41: return op_41(c, op);
    case 0x42: return op_42(c, op);
    case 0x43: return op_43(c, op);
    case 0x44: return op_54(c, op);
    case 0x45: return op_45(c, op);
    case 0x46: return op_46(c, op);
    case 0x47: return op_47(c, op);
    case 0x48: return op_48(c, op);
    case 0x49: return op_49(c, op);
    case 0x4A: return op_4A(c, op);
    case 0x4B: return op_4B(c, op);
    case 0x4C: return op_4C(c, op);
    case 0x4D: return op_4D(c, op);
    case 0x4E: return op_4E(c, op);
    case 0x4F: return op_4F(c, op);
    case 0x50: return op_50(c, op);
    case 0x51: return op_51(c, op);
    case 0x52: return op_52(c, op);
    case 0x53: return op_53(c, op);
    case 0x54: return op_54(c, op);
    case 0x55: return op_55(c, op);
    case 0x56: return op_56(c, op);
    case 0x57: return op_57(c, op);
    case 0x58: return op_58(c, op);
    case 0x59: return op_59(c, op);
    case 0x5A: return op_5A(c, op);
    case 0x5B: return op_5B(c, op);
    case 0x5C: return op_5C(c, op);
    case 0x5D: return op_5D(c, op);
    case 0x5E: return op_5E(c, op);
    case 0x5F: return op_5F(c, op);
    case 0x60: return op_60(c, op);
    case 0x61: return op_61(c, op);
    case 0x62: return op_62(c, op);
    case 0x63: return op_63(c, op);
    case 0x64: return op_64(c, op);
    case 0x65: return op_65(c, op);
    case 0x66: return op_66(c, op);
    case 0x67: return op_67(c, op);
    case 0x68: return op_68(c, op);
    case 0x69: return op_69(c, op);
    case 0x6A: return op_6A(c, op);
    case 0x6B: return op_6B(c, op);
    case 0x6C: return op_6C(c, op);
    case 0x6D: return op_6D(c, op);
    case 0x6E: return op_6E(c, op);
    case 0x6F: return op_6F(c, op);
    case 0x70: return op_70(c, op);
    case 0x71: return op_71(c, op);
    case 0x72: return op_72(c, op);
    case 0x73: return op_73(c, op);
    case 0x74: return op_74(c, op);
    case 0x75: return op_75(c, op);
    case 0x76: return op_76(c, op);
    case 0x77: return op_77(c, op);
    case 0x78: return op_78(c, op);
    case 0x79: return op_79(c, op);
    case 0x7A: return op_7A(c, op);
    case 0x7B: return op_7B(c, op);
    case 0x7C: return op_7C(c, op);
    case 0x7D: return op_7D(c, op);
    case 0x7E: return op_7E(c, op);
    case 0x7F: return op_7F(c, op);
    case 0x80: return op_80(c, op);
    case 0x81: return op_81(c, op);
    case 0x82: return op_82(c, op);
    case 0x83: return op_83(c, op);
    case 0x84: return op_84(c, op);
    case 0x85: return op_85(c, op);
    case 0x86: return op_86(c, op);
    case 0x87: return op_87(c, op);
    case 0x88: return op_88(c, op);
    case 0x89: return op_89(c, op);
    case 0x8A: return op_8A(c, op);
    case 0x8B: return op_8B(c, op);
    case 0x8C: return op_8C(c, op);
    case 0x8D: return op_8D(c, op);
    case 0x8E: return op_8E(c, op);
    case 0x8F: return op_8F(c, op);
    case 0x90: return op_90(c, op);
    case 0x91: return op_91(c, op);
    case 0x92: return op_92(c, op);
    case 0x93: return op_93(c, op);
    case 0x94: return op_94(c, op);
    case 0x95: return op_95(c, op);
    case 0x96: return op_96(c, op);
    case 0x97: return op_97(c, op);
    case 0x98: return op_98(c, op);
    case 0x99: return op_99(c, op);
    case 0x9A: return op_9A(c, op);
    case 0x9B: return op_9B(c, op);
    case 0x9C: return op_9C(c, op);
    case 0x9D: return op_9D(c, op);
    case 0x9E: return op_9E(c, op);
    case 0x9F: return op_9F(c, op);
    case 0xA0: return op_A0(c, op);
    case 0xA1: return op_A1(c, op);
    case 0xA2: return op_A2(c, op);
    case 0xA3: return op_A3(c, op);
    case 0xA4: return op_A4(c, op);
    case 0xA5: return op_A5(c, op);
    case 0xA6: return op_A6(c, op);
    case 0xA7: return op_A7(c, op);
    case 0xA8: return op_A8(c, op);
    case 0xA9: return op_A9(c, op);
    case 0xAA: return op_AA(c, op);
    case 0xAB: return op_AB(c, op);
    case 0xAC: return op_AC(c, op);
    case 0xAD: return op_AD(c, op);
    case 0xAE: return op_AE(c, op);
    case 0xAF: return op_AF(c, op);
    case 0xB0: return op_B0(c, op);
    case 0xB1: return op_B1(c, op);
    case 0xB2: return op_B2(c, op);
    case 0xB3: return op_B3(c, op);
    case 0xB4: return op_B4(c, op);
    case 0xB5: return op_B5(c, op);
    case 0xB6: return op_B6(c, op);
    case 0xB7: return op_B7(c, op);
    case 0xB8: return op_B8(c, op);
    case 0xB9: return op_B9(c, op);
    case 0xBA: return op_BA(c, op);
    case 0xBB: return op_BB(c, op);
    case 0xBC: return op_BC(c, op);
    case 0xBD: return op_BD(c, op);
    case 0xBE: return op_BE(c, op);
    case 0xBF: return op_BF(c, op);
    case 0xC0: return op_C0(c, op);
    case 0xC1: return op_C1(c, op);
    case 0xC2: return op_C2(c, op);
    case 0xC3: return op_C3(c, op);
    case 0xC4: return op_C4(c, op);
    case 0xC5: return op_C5(c, op);
    case 0xC6: return op_C6(c, op);
    case 0xC7: return op_C7(c, op);
    case 0xC8: return op_C8(c, op);
    case 0xC9: return op_C9(c, op);
    case 0xCA: return op_CA(c, op);
    case 0xCB: return op_CB(c, op);
    case 0xCC: return op_CC(c, op);
    case 0xCD: return op_CD(c, op);
    case 0xCE: return op_CE(c, op);
    case 0xCF: return op_CF(c, op);
    case 0xD0: return op_D0(c, op);
    case 0xD1: return op_D1(c, op);
    case 0xD2: return op_D2(c, op);
    case 0xD3: return op_D3(c, op);
    case 0xD4: return op_D4(c, op);
    case 0xD5: return op_D5(c, op);
    case 0xD6: return op_D6(c, op);
    case 0xD7: return op_D7(c, op);
    case 0xD8: return op_D8(c, op);
    case 0xD9: return op_D9(c, op);
    case 0xDA: return op_DA(c, op);
    case 0xDB: return op_DB(c, op);
    case 0xDC: return op_DC(c, op);
    case 0xDD: return op_DD(c, op);
    case 0xDE: return op_DE(c, op);
    case 0xDF: return op_DF(c, op);
    case 0xE0: return op_E0(c, op);
    case 0xE1: return op_E1(c, op);
    case 0xE2: return op_E2(c, op);
    case 0xE3: return op_E3(c, op);
    case 0xE4: return op_E4(c, op);
    case 0xE5: return op_E5(c, op);
    case 0xE6: return op_E6(c, op);
    case 0xE7: return op_E7(c, op);
    case 0xE8: return op_E8(c, op);
    case 0xE9: return op_E9(c, op);
    case 0xEA: return op_EA(c, op);
    case 0xEB: return op_EB(c, op);
    case 0xEC: return op_EC(c, op);
    case 0xED: return op_ED(c, op);
    case 0xEE: return op_EE(c, op);
    case 0xEF: return op_EF(c, op);
    case 0xF0: return op_F0(c, op);
    case 0xF1: return op_F1(c, op);
    case 0xF2: return op_F2(c, op);
    case 0xF3: return op_F3(c, op);
    case 0xF4: return op_F4(c, op);
    case 0xF5: return op_F5(c, op);
    case 0xF6: return op_F6(c, op);
    case 0xF7: return op_F7(c, op);
    case 0xF8: return op_F8(c, op);
    case 0xF9: return op_F9(c, op);
    case 0xFA: return op_FA(c, op);
    case 0xFB: return op_FB(c, op);
    case 0xFC: return op_FC(c, op);
    case 0xFD: return op_FD(c, op);
    case 0xFE: return op_FE(c, op);
    case 0xFF: return op_FF(c, op);
    }
    return 0;
}
#else /* !CPU_NATIVE */

FORCE_INLINE uint8_t rmw_op8(core_t *c, unsigned rk, uint8_t v) {
    switch (rk) {
    case 0: return op_asl8(c, v);
    case 1: return op_rol8(c, v);
    case 2: return op_lsr8(c, v);
    case 3: return op_ror8(c, v);
    case 4: return op_tsb8(c, v);
    case 5: return op_trb8(c, v);
    case 6: return op_dec8(c, v);
    default: return op_inc8(c, v);
    }
}

FORCE_INLINE uint16_t rmw_op16(core_t *c, unsigned rk, uint16_t v) {
    switch (rk) {
    case 0: return op_asl16(c, v);
    case 1: return op_rol16(c, v);
    case 2: return op_lsr16(c, v);
    case 3: return op_ror16(c, v);
    case 4: return op_tsb16(c, v);
    case 5: return op_trb16(c, v);
    case 6: return op_dec16(c, v);
    default: return op_inc16(c, v);
    }
}

/* Compact L1-cache-friendly interpreter dispatch: addressing modes and memory
 * load/store sequences are shared across opcode families while keeping core_t
 * strictly register-resident (never address-escaped). */
FORCE_INLINE int cpu_exec_op(core_t *c, uint8_t op) {
    uint32_t ea = 0;
    int w = 0, wr_pen = 0, cond = 0;
    unsigned k = 0;
    uint16_t idx = 0, xv = 0, v16 = 0;
    uint8_t v8 = 0;

    switch (op) {
    /* ---- Direct Page (dp): 24 opcodes sharing one block ---- */
    case 0x04: case 0x05: case 0x06: case 0x14:
    case 0x24: case 0x25: case 0x26: case 0x45: case 0x46:
    case 0x64: case 0x65: case 0x66: case 0x84: case 0x85: case 0x86:
    case 0xA4: case 0xA5: case 0xA6: case 0xC4: case 0xC5: case 0xC6:
    case 0xE4: case 0xE5: case 0xE6: {
        uint8_t o = fetch8(c);
        if (c->d & 0xFF) IO();
        w = 1;
        ea = (uint16_t)(c->d + o);
        goto dispatch_ea;
    }

    /* ---- Direct Page Indexed (dp,X / dp,Y / (dp,X)): 28 opcodes sharing one block ---- */
    case 0x01: case 0x21: case 0x41: case 0x61:
    case 0x81: case 0xA1: case 0xC1: case 0xE1:
    case 0x15: case 0x35: case 0x55: case 0x75:
    case 0x95: case 0xB5: case 0xD5: case 0xF5:
    case 0x16: case 0x36: case 0x56: case 0x76: case 0xD6: case 0xF6:
    case 0x34: case 0x74: case 0x94: case 0x96: case 0xB4: case 0xB6: {
        uint8_t o = fetch8(c);
        idx = ((op & 0xDF) == 0x96) ? c->y : c->x;
        if (c->d & 0xFF) IO();
        IO();
        w = 1;
        ea = (c->e && !(c->d & 0xFF))
            ? (uint16_t)((c->d & 0xFF00) | ((o + idx) & 0xFF))
            : (uint16_t)(c->d + o + idx);
        goto dispatch_ea;
    }

    /* ---- Absolute (abs): 24 opcodes sharing one block ---- */
    case 0x0C: case 0x0D: case 0x0E: case 0x1C:
    case 0x2C: case 0x2D: case 0x2E: case 0x4D: case 0x4E:
    case 0x6D: case 0x6E: case 0x8C: case 0x8D: case 0x8E: case 0x9C:
    case 0xAC: case 0xAD: case 0xAE: case 0xCC: case 0xCD: case 0xCE:
    case 0xEC: case 0xED: case 0xEE:
        w = 0;
        ea = ((uint32_t)c->db << 16) | fetch16(c);
        goto dispatch_ea;

    /* ---- Absolute Indexed (abs,X / abs,Y): 26 opcodes sharing one block ---- */
    case 0x19: case 0x39: case 0x59: case 0x79:
    case 0x99: case 0xB9: case 0xD9: case 0xF9:
    case 0x1D: case 0x3D: case 0x5D: case 0x7D:
    case 0x9D: case 0xBD: case 0xDD: case 0xFD:
    case 0x1E: case 0x3E: case 0x5E: case 0x7E: case 0xDE: case 0xFE:
    case 0x3C: case 0x9E: case 0xBC: case 0xBE: {
        uint16_t base = fetch16(c);
        idx = ((op & 0x1F) == 0x19 || op == 0xBE) ? c->y : c->x;
        wr_pen = ((op & 0xE3) == 0x81) || ((op & 3) == 2 && op != 0xBE);
        ea = ((((uint32_t)c->db << 16) | base) + idx) & 0xFFFFFF;
        if (wr_pen || !XF || ((base & 0xFF00) != ((base + idx) & 0xFF00))) IO();
        w = 0;
        goto dispatch_ea;
    }

    /* ---- Indirect DP: (dp), (dp),Y, [dp], [dp],Y ---- */
    case 0x12: case 0x32: case 0x52: case 0x72:
    case 0x92: case 0xB2: case 0xD2: case 0xF2:
    case 0x11: case 0x31: case 0x51: case 0x71:
    case 0x91: case 0xB1: case 0xD1: case 0xF1:
    case 0x07: case 0x27: case 0x47: case 0x67:
    case 0x87: case 0xA7: case 0xC7: case 0xE7:
    case 0x17: case 0x37: case 0x57: case 0x77:
    case 0x97: case 0xB7: case 0xD7: case 0xF7: {
        uint8_t o = fetch8(c);
        if (c->d & 0xFF) IO();
        uint16_t dp = (uint16_t)(c->d + o);
        uint16_t base = rd16(c, dp, 1);
        w = 0;
        k = op >> 5;
        if ((op & 7) == 7) {
            uint32_t hi = rd8(c, (uint16_t)(dp + 2));
            ea = base | (hi << 16);
            if (op & 0x10) ea = (ea + c->y) & 0xFFFFFF;
        } else if ((op & 7) == 1) {
            if (op == 0x91 || !XF || ((base & 0xFF00) != ((base + c->y) & 0xFF00))) IO();
            ea = ((((uint32_t)c->db << 16) | base) + c->y) & 0xFFFFFF;
        } else {
            ea = ((uint32_t)c->db << 16) | base;
        }
        goto mem_m;
    }

    /* ---- Long & Long,X ---- */
    case 0x0F: case 0x2F: case 0x4F: case 0x6F:
    case 0x8F: case 0xAF: case 0xCF: case 0xEF:
    case 0x1F: case 0x3F: case 0x5F: case 0x7F:
    case 0x9F: case 0xBF: case 0xDF: case 0xFF:
        w = 0;
        k = op >> 5;
        ea = fetch24(c);
        if (op & 0x10) ea = (ea + c->x) & 0xFFFFFF;
        goto mem_m;

    /* ---- Stack-relative: sr,S and (sr,S),Y ---- */
    case 0x03: case 0x23: case 0x43: case 0x63:
    case 0x83: case 0xA3: case 0xC3: case 0xE3:
    case 0x13: case 0x33: case 0x53: case 0x73:
    case 0x93: case 0xB3: case 0xD3: case 0xF3: {
        uint8_t o = fetch8(c);
        IO();
        uint16_t sp = (uint16_t)(c->s + o);
        k = op >> 5;
        if (!(op & 0x10)) {
            w = 1;
            ea = sp;
        } else {
            uint16_t base = rd16(c, sp, 1);
            IO();
            w = 0;
            ea = ((((uint32_t)c->db << 16) | base) + c->y) & 0xFFFFFF;
        }
        goto mem_m;
    }

    /* ---- Group-1 M-width immediates + BIT #imm ---- */
    case 0x09: case 0x29: case 0x49: case 0x69:
    case 0xA9: case 0xC9: case 0xE9:
        k = op >> 5;
        if (MF) { v8 = fetch8(c); goto alu_m8; }
        v16 = fetch16(c);
        goto alu_m16;
    case 0x89:
        if (MF) {
            uint8_t v = fetch8(c);
            c->p = (uint8_t)((c->p & ~PF_Z) | (((c->a & 0xFF) & v) ? 0 : PF_Z));
        } else {
            uint16_t v = fetch16(c);
            c->p = (uint8_t)((c->p & ~PF_Z) | ((c->a & v) ? 0 : PF_Z));
        }
        return 0;

    /* ---- Accumulator RMW ---- */
    case 0x0A: case 0x2A: case 0x4A: case 0x6A: case 0x1A: case 0x3A:
        k = (op & 0x10) ? (op == 0x1A ? 7u : 6u) : (unsigned)(op >> 5);
        IO();
        if (MF) c->a = (uint16_t)((c->a & 0xFF00) | rmw_op8(c, k, (uint8_t)c->a));
        else c->a = rmw_op16(c, k, c->a);
        return 0;

    /* ---- X-width immediates ---- */
    case 0xA0: case 0xA2: case 0xC0: case 0xE0:
        k = (op == 0xA0) ? 0u : (op == 0xA2) ? 1u : (op == 0xC0) ? 2u : 3u;
        if (XF) { v8 = fetch8(c); goto alu_x8; }
        v16 = fetch16(c);
        goto alu_x16;

    /* ---- Branches ---- */
    case 0x10: cond = !(c->p & PF_N); goto do_branch;
    case 0x30: cond = (c->p & PF_N) != 0; goto do_branch;
    case 0x50: cond = !(c->p & PF_V); goto do_branch;
    case 0x70: cond = (c->p & PF_V) != 0; goto do_branch;
    case 0x90: cond = !(c->p & PF_C); goto do_branch;
    case 0xB0: cond = (c->p & PF_C) != 0; goto do_branch;
    case 0xD0: cond = !(c->p & PF_Z); goto do_branch;
    case 0xF0: cond = (c->p & PF_Z) != 0; goto do_branch;
    case 0x80: cond = 1; goto do_branch;

    /* ---- Jumps / calls / returns ---- */
    case 0x4C: case 0x7C: case 0x20: case 0x22: {
        uint16_t t = fetch16(c);
        if (op == 0x4C) { c->pc = t; return 0; }
        if (op == 0x7C) { IO(); c->pc = rd16(c, ((uint32_t)c->pb << 16) | (uint16_t)(t + c->x), 1); return 0; }
        if (op == 0x20) { IO(); push16(c, (uint16_t)(c->pc - 1)); c->pc = t; return 0; }
        push8n(c, c->pb);
        IO();
        {
            uint8_t bk = fetch8(c);
            v16 = (uint16_t)(c->pc - 1);
            c->pc = t;
            c->pb = bk;
            goto do_push16n;
        }
    }
    case 0x5C: { uint32_t t = fetch24(c); c->pc = (uint16_t)t; c->pb = (uint8_t)(t >> 16); return 0; }
    case 0x60: IO(); IO(); c->pc = (uint16_t)(pull16(c) + 1); IO(); return 0;
    case 0x6B: case 0x2B:
        IO(); IO();
        v16 = pull16n(c);
        if (op == 0x2B) { c->d = v16; nz16(c, v16); }
        else { c->pc = (uint16_t)(v16 + 1); c->pb = pull8n(c); }
        fix_s_e(c);
        return 0;

    /* ---- Stack (shared push/pull tails) ---- */
    case 0x48: if (MF) { v8 = (uint8_t)c->a; goto do_push8; } v16 = c->a; goto do_push16;
    case 0xDA: if (XF) { v8 = (uint8_t)c->x; goto do_push8; } v16 = c->x; goto do_push16;
    case 0x5A: if (XF) { v8 = (uint8_t)c->y; goto do_push8; } v16 = c->y; goto do_push16;
    case 0x08: v8 = c->p;  goto do_push8;
    case 0x8B: v8 = c->db; goto do_push8;
    case 0x4B: v8 = c->pb; goto do_push8;

    case 0x68: case 0xFA: case 0x7A: case 0x28: case 0xAB: {
        IO(); IO();
        if (op == 0xAB) {
            c->db = pull8n(c);
            nz8(c, c->db);
            fix_s_e(c);
            return 0;
        }
        if (op == 0x28 || ((op == 0x68) ? (MF != 0) : (XF != 0))) {
            v8 = pull8(c);
            if (op == 0x28) { c->p = v8; p_changed(c); return 0; }
            nz8(c, v8);
            if (op == 0x68) c->a = (uint16_t)((c->a & 0xFF00) | v8);
            else if (op == 0xFA) c->x = v8;
            else c->y = v8;
        } else {
            v16 = pull16(c);
            nz16(c, v16);
            if (op == 0x68) c->a = v16;
            else if (op == 0xFA) c->x = v16;
            else c->y = v16;
        }
        return 0;
    }
    case 0x0B: IO(); v16 = c->d; goto do_push16n;

    /* ---- Register transfers / inc / dec / XBA ---- */
    case 0xE8: IO(); if (XF) { c->x = (c->x + 1) & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x++; nz16(c, c->x); } return 0;
    case 0xC8: IO(); if (XF) { c->y = (c->y + 1) & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y++; nz16(c, c->y); } return 0;
    case 0xCA: IO(); if (XF) { c->x = (c->x - 1) & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x--; nz16(c, c->x); } return 0;
    case 0x88: IO(); if (XF) { c->y = (c->y - 1) & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y--; nz16(c, c->y); } return 0;
    case 0xAA: IO(); if (XF) { c->x = c->a & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->a; nz16(c, c->x); } return 0;
    case 0xA8: IO(); if (XF) { c->y = c->a & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y = c->a; nz16(c, c->y); } return 0;
    case 0x8A: IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | (c->x & 0xFF)); nz8(c, (uint8_t)c->a); } else { c->a = c->x; nz16(c, c->a); } return 0;
    case 0x98: IO(); if (MF) { c->a = (uint16_t)((c->a & 0xFF00) | (c->y & 0xFF)); nz8(c, (uint8_t)c->a); } else { c->a = c->y; nz16(c, c->a); } return 0;
    case 0x9B: IO(); if (XF) { c->y = c->x & 0xFF; nz8(c, (uint8_t)c->y); } else { c->y = c->x; nz16(c, c->y); } return 0;
    case 0xBB: IO(); if (XF) { c->x = c->y & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->y; nz16(c, c->x); } return 0;
    case 0x9A: IO(); c->s = c->e ? (uint16_t)(0x0100 | (c->x & 0xFF)) : c->x; return 0;
    case 0xBA: IO(); if (XF) { c->x = c->s & 0xFF; nz8(c, (uint8_t)c->x); } else { c->x = c->s; nz16(c, c->x); } return 0;
    case 0x1B: IO(); c->s = c->e ? (uint16_t)(0x0100 | (c->a & 0xFF)) : c->a; return 0;
    case 0x3B: IO(); c->a = c->s; nz16(c, c->a); return 0;
    case 0x5B: IO(); c->d = c->a; nz16(c, c->d); return 0;
    case 0x7B: IO(); c->a = c->d; nz16(c, c->a); return 0;
    case 0xEB: IO(); IO(); c->a = (uint16_t)((c->a >> 8) | (c->a << 8)); nz8(c, (uint8_t)c->a); return 0;

    /* ---- Flags ---- */
    case 0x18: IO(); c->p &= (uint8_t)~PF_C; return 0;
    case 0x38: IO(); c->p |= PF_C; return 0;
    case 0x58: IO(); c->p &= (uint8_t)~PF_I; return 0;
    case 0x78: IO(); c->p |= PF_I; return 0;
    case 0xB8: IO(); c->p &= (uint8_t)~PF_V; return 0;
    case 0xD8: IO(); c->p &= (uint8_t)~PF_D; return 0;
    case 0xF8: IO(); c->p |= PF_D; return 0;
    case 0xC2: { uint8_t v = fetch8(c); IO(); c->p &= (uint8_t)~v; p_changed(c); return 0; }
    case 0xE2: { uint8_t v = fetch8(c); IO(); c->p |= v; p_changed(c); return 0; }

    /* ---- Cold / system / block move opcodes ---- */
    case 0xEA: IO(); return 0;
    case 0x00: case 0x02: case 0x40: case 0x42: case 0x44: case 0x54:
    case 0x62: case 0x6C: case 0x82: case 0xCB: case 0xD4: case 0xDB:
    case 0xDC: case 0xF4: case 0xFB: case 0xFC:
        core_store(c, c->m);
        cpu_do_cold_op(c->m, c->until, op);
        core_load(c, c->m, c->until);
        return 0;
    }
    return 0;

dispatch_ea:
    if ((op & 3) == 1) {
        if ((op & 0x1F) == 0x01) {
            ea = ((uint32_t)c->db << 16) | rd16(c, ea, 1);
            w = 0;
        }
        k = op >> 5;
        goto mem_m;
    }
    if ((op & 3) == 2) {
        if (op == 0x9E) { k = 9; goto mem_m; }
        if ((op & 0xE0) == 0x80) { xv = c->x; goto st_x; }
        if ((op & 0xE0) == 0xA0) { k = 1; goto mem_x; }
        goto rmw_m;
    }
    if (op < 0x20) goto rmw_m;
    if (op < 0x40) { k = 8; goto mem_m; }
    if (op < 0x80 || op == 0x9C) { k = 9; goto mem_m; }
    if (op < 0xA0) { xv = c->y; goto st_x; }
    k = (op < 0xC0) ? 0u : (op < 0xE0) ? 2u : 3u;
    goto mem_x;

do_push8:
    IO();
    push8(c, v8);
    return 0;

do_push16:
    IO();
    push16(c, v16);
    return 0;

do_push16n:
    push16n(c, v16);
    fix_s_e(c);
    return 0;

mem_m:
    if (k == 4) {
        if (MF) wr8(c, ea, (uint8_t)c->a);
        else wr16(c, ea, c->a, w);
        return 0;
    }
    if (k == 9) {
        if (MF) wr8(c, ea, 0);
        else wr16(c, ea, 0, w);
        return 0;
    }
    if (MF) {
        v8 = rd8(c, ea);
alu_m8:
        switch (k) {
        case 0: op_ora8(c, v8); break;
        case 1: op_and8(c, v8); break;
        case 2: op_eor8(c, v8); break;
        case 3: op_adc8(c, v8); break;
        case 5: op_lda8(c, v8); break;
        case 6: op_cmpa8(c, v8); break;
        case 7: op_sbc8(c, v8); break;
        default: op_bit8(c, v8); break;
        }
        return 0;
    } else {
        v16 = rd16(c, ea, w);
alu_m16:
        switch (k) {
        case 0: op_ora16(c, v16); break;
        case 1: op_and16(c, v16); break;
        case 2: op_eor16(c, v16); break;
        case 3: op_adc16(c, v16); break;
        case 5: op_lda16(c, v16); break;
        case 6: op_cmpa16(c, v16); break;
        case 7: op_sbc16(c, v16); break;
        default: op_bit16(c, v16); break;
        }
        return 0;
    }

rmw_m:
    k = (op & 2) ? (unsigned)(op >> 5) : ((op & 0x10) ? 5u : 4u);
    if (MF) {
        uint8_t rv = rd8(c, ea);
        IO();
        wr8(c, ea, rmw_op8(c, k, rv));
    } else {
        uint16_t rv = rd16(c, ea, w);
        IO();
        wr16_rmw(c, ea, rmw_op16(c, k, rv), w);
    }
    return 0;

mem_x:
    if (XF) {
        v8 = rd8(c, ea);
alu_x8:
        switch (k) {
        case 0: op_ldy8(c, v8); break;
        case 1: op_ldx8(c, v8); break;
        case 2: op_cpy8(c, v8); break;
        default: op_cpx8(c, v8); break;
        }
    } else {
        v16 = rd16(c, ea, w);
alu_x16:
        switch (k) {
        case 0: op_ldy16(c, v16); break;
        case 1: op_ldx16(c, v16); break;
        case 2: op_cpy16(c, v16); break;
        default: op_cpx16(c, v16); break;
        }
    }
    return 0;

st_x:
    if (XF) wr8(c, ea, (uint8_t)xv);
    else wr16(c, ea, xv, w);
    return 0;

do_branch: {
    int8_t r = (int8_t)fetch8(c);
    if (cond) {
        uint16_t npc = (uint16_t)(c->pc + r);
        IO();
        if (__builtin_expect(c->e && ((npc ^ c->pc) & 0xFF00), 0)) IO();
        if (r < 0 && r >= -10) {
            cpu65816_t *m = c->m;
            m->pb = c->pb; m->d = c->d; m->db = c->db; m->p = c->p;
            if (cpu_branch_idle(m, c->budget, npc, (uint16_t)(c->pc - 2))) {
                c->pc = npc;
                if (c->budget > 0) c->budget = 0;
                return 1;
            }
        }
        c->pc = npc;
    }
    return 0;
}
}
#endif /* !CPU_NATIVE */

#endif
