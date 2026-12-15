/* SMRPG runtime -- 65c816 interpreter. See cpu65816.h.
 *
 * Semantics follow the WDC datasheet and bsnes (decimal mode, flag rules,
 * wrap rules). Cycle counts come from the real bus accesses (each costs the
 * page's rcost) plus explicit IO() internal operations placed where the
 * datasheet has them.
 */
#include "cpu65816_impl.h"
#include "native.h"

#include <stddef.h>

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

#if defined(__GNUC__) && !defined(__clang__)
#define COLD_SIZE __attribute__((noinline, optimize("Os")))
#else
#define COLD_SIZE __attribute__((noinline))
#endif

/* Compact bus/stack helpers for cold functions (avoiding always_inline). */
static COLD_SIZE uint8_t cold_rd8(cpu65816_t *m, int32_t *b, uint32_t a) {
    uint64_t r = cpu_rd8_slow(m, *b, a, m->mdr);
    *b = (int32_t)(r >> 32);
    return (uint8_t)r;
}

static COLD_SIZE void cold_wr8(cpu65816_t *m, int32_t *b, uint32_t a, uint8_t v) {
    *b = cpu_wr8_slow(m, *b, a, v);
}

static COLD_SIZE uint16_t cold_rd16(cpu65816_t *m, int32_t *b, uint32_t a, int wrap) {
    uint64_t r = cpu_rd16_slow(m, *b, a, (uint32_t)m->mdr | ((uint32_t)(wrap != 0) << 8));
    *b = (int32_t)(r >> 32);
    return (uint16_t)r;
}

static COLD_SIZE uint8_t cold_fetch8(cpu65816_t *m, int32_t *b) {
    uint8_t v = cold_rd8(m, b, ((uint32_t)m->pb << 16) | m->pc);
    m->pc++;
    return v;
}

static COLD_SIZE uint16_t cold_fetch16(cpu65816_t *m, int32_t *b) {
    uint16_t lo = cold_fetch8(m, b);
    return (uint16_t)(lo | ((uint16_t)cold_fetch8(m, b) << 8));
}

static COLD_SIZE void cold_push8(cpu65816_t *m, int32_t *b, uint8_t v) {
    cold_wr8(m, b, m->s, v);
    m->s = m->e ? (uint16_t)(0x0100 | ((m->s - 1) & 0xFF)) : (uint16_t)(m->s - 1);
}

static COLD_SIZE uint8_t cold_pull8(cpu65816_t *m, int32_t *b) {
    m->s = m->e ? (uint16_t)(0x0100 | ((m->s + 1) & 0xFF)) : (uint16_t)(m->s + 1);
    return cold_rd8(m, b, m->s);
}

static COLD_SIZE void cold_push16n(cpu65816_t *m, int32_t *b, uint16_t v) {
    uint16_t s = (uint16_t)(m->s - 1);
    m->s = (uint16_t)(m->s - 2);
    *b = cpu_wr16_rmw_slow(m, *b, s, (uint32_t)v | (1u << 16));
    if (m->e) m->s = (uint16_t)(0x0100 | (m->s & 0xFF));
}

static COLD_SIZE void cold_p_changed(cpu65816_t *m) {
    if (m->e) m->p |= PF_M | PF_X;
    if (m->p & PF_X) { m->x &= 0xFF; m->y &= 0xFF; }
}

static COLD_SIZE void cold_interrupt(cpu65816_t *m, int32_t *b, uint16_t vec_native, uint16_t vec_emu, int brk) {
    if (!m->e) cold_push8(m, b, m->pb);
    cold_push8(m, b, (uint8_t)(m->pc >> 8));
    cold_push8(m, b, (uint8_t)m->pc);
    uint8_t p = m->p;
    if (m->e) p = brk ? (uint8_t)(p | 0x10) : (uint8_t)(p & ~0x10);
    cold_push8(m, b, p);
    m->p = (uint8_t)((m->p | PF_I) & ~PF_D);
    m->pb = 0;
    uint16_t vec = m->e ? vec_emu : vec_native;
    uint16_t target;
    if (m->vector_hook && m->vector_hook(m->ctx, vec, &target)) {
        *b -= 2 * (m->rcost[0] & ~CPU_SHARED);
    } else {
        target = cold_rd16(m, b, vec, 0);
    }
    m->pc = target;
}

COLD_SIZE void cpu_reset(cpu65816_t *c) {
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
        int64_t until = c->clock + 1000;
        int32_t b = 1000;
        c->clock = until;
        target = cold_rd16(c, &b, 0xFFFC, 0);
        c->clock = until - b;
        c->pc = target;
    }
}

__attribute__((noinline)) uint8_t cpu_io_read(cpu65816_t *m, int64_t now, uint8_t mdr, uint32_t a) {
    m->clock = now;
    m->mdr = mdr;
    return m->read_io(m->ctx, a & 0xFFFFFF);
}

__attribute__((noinline)) void cpu_io_write(cpu65816_t *m, int64_t now, uint32_t a, uint8_t v) {
    m->clock = now;
    m->mdr = v;
    m->write_io(m->ctx, a & 0xFFFFFF, v);
}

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
/* A poll loop with exit branches was just detected at its backward branch
 * (at time `now`, the start of its next iteration). The first time, keep
 * spinning one more iteration to measure the period; the second time,
 * sleep (4 = watch) with the period recorded. */
COLD_SIZE int cpu_spin_check(cpu65816_t *m, int64_t now, uint32_t key) {
    if (m->spin_armed && m->spin_key == key) {
        int64_t p = now - m->spin_t0;
        if (p > 0 && p < 512) {
            m->spin_period = (int32_t)p;
            m->spin_t0 = now;
            m->spin_armed = 0;
            return 4;
        }
    }
    m->spin_armed = 1;
    m->spin_key = key;
    m->spin_t0 = now;
    m->spin_period = 0;
    return 0;
}

__attribute__((noinline)) void cpu_sync_shared(cpu65816_t *m, int64_t now) {
    if (m->sync_hook) m->sync_hook(m->ctx, now);
}

COLD_SIZE uint64_t cpu_rd8_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint8_t mdr) {
    int64_t until = m->clock;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = m->rcost[pg];
    int64_t now = until - budget + (cost & (uint8_t)~CPU_SHARED);
    m->clock = now;
    if (cost & CPU_SHARED) cpu_sync_shared(m, now);
    const uint8_t *p = m->rpage[pg];
    uint8_t v = (p != NULL) ? p[a & 0xFFF] : cpu_io_read(m, now, mdr, a);
    m->mdr = v;
    int32_t nb = (int32_t)(until - m->clock);
    m->clock = until;
    return ((uint64_t)(uint32_t)nb << 32) | v;
}

COLD_SIZE int32_t cpu_wr8_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint8_t v) {
    int64_t until = m->clock;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = m->rcost[pg];
    int64_t now = until - budget + (cost & (uint8_t)~CPU_SHARED);
    m->clock = now;
    if (cost & CPU_SHARED) cpu_sync_shared(m, now);
    uint8_t *p = m->wpage[pg];
    m->mdr = v;
    if (p != NULL) p[a & 0xFFF] = v;
    else cpu_io_write(m, now, a, v);
    int32_t nb = (int32_t)(until - m->clock);
    m->clock = until;
    return nb;
}

COLD_SIZE uint64_t cpu_rd16_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t mdr_wrap) {
    uint64_t r0 = cpu_rd8_slow(m, budget, a, (uint8_t)mdr_wrap);
    uint32_t a2 = (mdr_wrap >> 8) ? ((a & 0xFF0000u) | ((a + 1u) & 0xFFFFu)) : ((a + 1u) & 0xFFFFFFu);
    uint64_t r1 = cpu_rd8_slow(m, (int32_t)(r0 >> 32), a2, (uint8_t)r0);
    return (r1 & 0xFFFFFFFF00000000ULL) | ((uint16_t)((uint8_t)r0 | ((uint16_t)(uint8_t)r1 << 8)));
}

COLD_SIZE int32_t cpu_wr16_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap) {
    uint16_t v = (uint16_t)v_wrap;
    uint32_t a2 = (v_wrap >> 16) ? ((a & 0xFF0000u) | ((a + 1u) & 0xFFFFu)) : ((a + 1u) & 0xFFFFFFu);
    budget = cpu_wr8_slow(m, budget, a, (uint8_t)v);
    return cpu_wr8_slow(m, budget, a2, (uint8_t)(v >> 8));
}

COLD_SIZE int32_t cpu_wr16_rmw_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap) {
    uint16_t v = (uint16_t)v_wrap;
    uint32_t a2 = (v_wrap >> 16) ? ((a & 0xFF0000u) | ((a + 1u) & 0xFFFFu)) : ((a + 1u) & 0xFFFFFFu);
    budget = cpu_wr8_slow(m, budget, a2, (uint8_t)(v >> 8));
    return cpu_wr8_slow(m, budget, a, (uint8_t)v);
}

COLD_SIZE uint64_t cpu_fetch16_slow(cpu65816_t *m, int32_t budget, uint32_t pb_mdr, uint16_t pc) {
    uint32_t bank = (pb_mdr & 0xFFu) << 16;
    uint64_t r0 = cpu_rd8_slow(m, budget, bank | pc, (uint8_t)(pb_mdr >> 8));
    uint64_t r1 = cpu_rd8_slow(m, (int32_t)(r0 >> 32), bank | (uint16_t)(pc + 1u), (uint8_t)r0);
    return (r1 & 0xFFFFFFFF00000000ULL) | ((uint16_t)((uint8_t)r0 | ((uint16_t)(uint8_t)r1 << 8)));
}

COLD_SIZE uint64_t cpu_fetch24_slow(cpu65816_t *m, int32_t budget, uint32_t pb_mdr, uint16_t pc) {
    uint32_t bank = (pb_mdr & 0xFFu) << 16;
    uint64_t r0 = cpu_rd8_slow(m, budget, bank | pc, (uint8_t)(pb_mdr >> 8));
    uint64_t r1 = cpu_rd8_slow(m, (int32_t)(r0 >> 32), bank | (uint16_t)(pc + 1u), (uint8_t)r0);
    uint64_t r2 = cpu_rd8_slow(m, (int32_t)(r1 >> 32), bank | (uint16_t)(pc + 2u), (uint8_t)r1);
    uint32_t v = (uint32_t)(uint8_t)r0 | ((uint32_t)(uint8_t)r1 << 8) | ((uint32_t)(uint8_t)r2 << 16);
    return (r2 & 0xFFFFFFFF00000000ULL) | v;
}

COLD_SIZE int32_t cpu_push16_emu_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint16_t v) {
    budget = cpu_wr8_slow(m, budget, s, (uint8_t)(v >> 8));
    s = (uint16_t)(0x0100u | ((s - 1u) & 0xFFu));
    return cpu_wr8_slow(m, budget, s, (uint8_t)v);
}

COLD_SIZE uint64_t cpu_pull16_emu_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint8_t mdr) {
    s = (uint16_t)(0x0100u | ((s + 1u) & 0xFFu));
    uint64_t r0 = cpu_rd8_slow(m, budget, s, mdr);
    s = (uint16_t)(0x0100u | ((s + 1u) & 0xFFu));
    uint64_t r1 = cpu_rd8_slow(m, (int32_t)(r0 >> 32), s, (uint8_t)r0);
    return (r1 & 0xFFFFFFFF00000000ULL) | ((uint16_t)((uint8_t)r0 | ((uint16_t)(uint8_t)r1 << 8)));
}

COLD_SIZE uint32_t cpu_adc8_bcd(uint8_t a, uint8_t data, uint8_t p) {
    int cf = p & PF_C;
    int r = (a & 0x0F) + (data & 0x0F) + cf;
    if (r > 0x09) r += 0x06;
    cf = r > 0x0F;
    r = (a & 0xF0) + (data & 0xF0) + (cf << 4) + (r & 0x0F);
    uint8_t v = (~(a ^ data) & (a ^ r) & 0x80) ? PF_V : 0;
    if (r > 0x9F) r += 0x60;
    uint8_t res = (uint8_t)r;
    p = (uint8_t)((p & ~(PF_N | PF_V | PF_Z | PF_C)) | v | (r > 0xFF ? PF_C : 0) |
                  (res & 0x80) | (res ? 0 : PF_Z));
    return ((uint32_t)p << 16) | res;
}

COLD_SIZE uint32_t cpu_adc16_bcd(uint16_t a, uint16_t data, uint8_t p) {
    int cf = p & PF_C;
    int r = (a & 0x000F) + (data & 0x000F) + cf;
    if (r > 0x0009) r += 0x0006;
    cf = r > 0x000F;
    r = (a & 0x00F0) + (data & 0x00F0) + (cf << 4) + (r & 0x000F);
    if (r > 0x009F) r += 0x0060;
    cf = r > 0x00FF;
    r = (a & 0x0F00) + (data & 0x0F00) + (cf << 8) + (r & 0x00FF);
    if (r > 0x09FF) r += 0x0600;
    cf = r > 0x0FFF;
    r = (a & 0xF000) + (data & 0xF000) + (cf << 12) + (r & 0x0FFF);
    uint8_t v = (~(a ^ data) & (a ^ r) & 0x8000) ? PF_V : 0;
    if (r > 0x9FFF) r += 0x6000;
    uint16_t res = (uint16_t)r;
    p = (uint8_t)((p & ~(PF_N | PF_V | PF_Z | PF_C)) | v | (r > 0xFFFF ? PF_C : 0) |
                  ((res >> 8) & 0x80) | (res ? 0 : PF_Z));
    return ((uint32_t)p << 16) | res;
}

COLD_SIZE uint32_t cpu_sbc8_bcd(uint8_t a, uint8_t data, uint8_t p) {
    int cf = p & PF_C;
    uint8_t nd = (uint8_t)~data;
    int r = (a & 0x0F) + (nd & 0x0F) + cf;
    if (r <= 0x0F) r -= 0x06;
    cf = r > 0x0F;
    r = (a & 0xF0) + (nd & 0xF0) + (cf << 4) + (r & 0x0F);
    uint8_t v = (~(a ^ nd) & (a ^ r) & 0x80) ? PF_V : 0;
    if (r <= 0xFF) r -= 0x60;
    uint8_t res = (uint8_t)r;
    p = (uint8_t)((p & ~(PF_N | PF_V | PF_Z | PF_C)) | v | (r > 0xFF ? PF_C : 0) |
                  (res & 0x80) | (res ? 0 : PF_Z));
    return ((uint32_t)p << 16) | res;
}

COLD_SIZE uint32_t cpu_sbc16_bcd(uint16_t a, uint16_t data, uint8_t p) {
    int cf = p & PF_C;
    uint16_t nd = (uint16_t)~data;
    int r = (a & 0x000F) + (nd & 0x000F) + cf;
    if (r <= 0x000F) r -= 0x0006;
    cf = r > 0x000F;
    r = (a & 0x00F0) + (nd & 0x00F0) + (cf << 4) + (r & 0x000F);
    if (r <= 0x00FF) r -= 0x0060;
    cf = r > 0x00FF;
    r = (a & 0x0F00) + (nd & 0x0F00) + (cf << 8) + (r & 0x00FF);
    if (r <= 0x0FFF) r -= 0x0600;
    cf = r > 0x0FFF;
    r = (a & 0xF000) + (nd & 0xF000) + (cf << 12) + (r & 0x0FFF);
    uint8_t v = (~(a ^ nd) & (a ^ r) & 0x8000) ? PF_V : 0;
    if (r <= 0xFFFF) r -= 0x6000;
    uint16_t res = (uint16_t)r;
    p = (uint8_t)((p & ~(PF_N | PF_V | PF_Z | PF_C)) | v | (r > 0xFFFF ? PF_C : 0) |
                  ((res >> 8) & 0x80) | (res ? 0 : PF_Z));
    return ((uint32_t)p << 16) | res;
}

COLD_SIZE void cpu_do_cold_op(cpu65816_t *m, int64_t until, uint8_t op) {
    int32_t b = (int32_t)(until - m->clock);
    m->clock = until;
    switch (op) {
    case 0x00: (void)cold_fetch8(m, &b); cold_interrupt(m, &b, 0xFFE6, 0xFFFE, 1); break;
    case 0x02: (void)cold_fetch8(m, &b); cold_interrupt(m, &b, 0xFFE4, 0xFFF4, 1); break;
    case 0x40: {
        b -= 2 * m->io_cost;
        m->p = cold_pull8(m, &b);
        cold_p_changed(m);
        uint16_t lo = cold_pull8(m, &b);
        m->pc = (uint16_t)(lo | ((uint16_t)cold_pull8(m, &b) << 8));
        if (!m->e) m->pb = cold_pull8(m, &b);
        break;
    }
    case 0x42: (void)cold_fetch8(m, &b); break;
    case 0x44: case 0x54: {
        uint8_t dst = cold_fetch8(m, &b), src = cold_fetch8(m, &b);
        m->db = dst;
        int dir = (op == 0x54) ? 1 : -1;
        for (;;) {
            uint8_t v = cold_rd8(m, &b, ((uint32_t)src << 16) | m->x);
            cold_wr8(m, &b, ((uint32_t)dst << 16) | m->y, v);
            b -= 2 * m->io_cost;
            if (m->p & PF_X) {
                m->x = (uint16_t)((m->x + dir) & 0xFF);
                m->y = (uint16_t)((m->y + dir) & 0xFF);
            } else {
                m->x = (uint16_t)(m->x + dir);
                m->y = (uint16_t)(m->y + dir);
            }
            m->a--;
            if (m->a == 0xFFFF) break;
            if (b <= 0 || m->nmi_pending || (m->irq_line && !(m->p & PF_I))) {
                m->pc = (uint16_t)(m->pc - 3);
                break;
            }
            b -= 3 * (m->rcost[(((uint32_t)m->pb << 16 | m->pc) >> 12) & (CPU_PAGES - 1)] & ~CPU_SHARED);
        }
        break;
    }
    case 0x62: {
        uint16_t r = cold_fetch16(m, &b);
        b -= m->io_cost;
        cold_push16n(m, &b, (uint16_t)(m->pc + r));
        break;
    }
    case 0x6C: {
        uint16_t p = cold_fetch16(m, &b);
        m->pc = cold_rd16(m, &b, p, 1);
        break;
    }
    case 0x82: {
        uint16_t r = cold_fetch16(m, &b);
        b -= m->io_cost;
        m->pc = (uint16_t)(m->pc + r);
        break;
    }
    case 0xCB: b -= 3 * m->io_cost; m->waiting = 1; break;
    case 0xD4: {
        uint8_t o = cold_fetch8(m, &b);
        if (m->d & 0xFF) b -= m->io_cost;
        uint16_t v = cold_rd16(m, &b, (uint16_t)(m->d + o), 1);
        cold_push16n(m, &b, v);
        break;
    }
    case 0xDB: b -= 3 * m->io_cost; m->stopped = 1; break;
    case 0xDC: {
        uint16_t p = cold_fetch16(m, &b);
        uint16_t lo = cold_rd16(m, &b, p, 1);
        uint8_t bk = cold_rd8(m, &b, (uint16_t)(p + 2));
        m->pc = lo;
        m->pb = bk;
        break;
    }
    case 0xF4: {
        uint16_t v = cold_fetch16(m, &b);
        cold_push16n(m, &b, v);
        break;
    }
    case 0xFB: {
        b -= m->io_cost;
        uint8_t oc = m->p & PF_C;
        m->p = (uint8_t)((m->p & ~PF_C) | (m->e ? PF_C : 0));
        m->e = oc ? 1 : 0;
        if (m->e) {
            m->p |= PF_M | PF_X;
            m->s = (uint16_t)(0x0100 | (m->s & 0xFF));
        }
        cold_p_changed(m);
        break;
    }
    case 0xFC: {
        uint16_t p = cold_fetch16(m, &b);
        uint16_t ret = (uint16_t)(m->pc - 1);
        uint16_t s = (uint16_t)(m->s - 1);
        m->s = (uint16_t)(m->s - 2);
        b = cpu_wr16_rmw_slow(m, b, s, (uint32_t)ret | (1u << 16));
        b -= m->io_cost;
        m->pc = cold_rd16(m, &b, ((uint32_t)m->pb << 16) | (uint16_t)(p + m->x), 1);
        if (m->e) m->s = (uint16_t)(0x0100 | (m->s & 0xFF));
        break;
    }
    default: break;
    }
    m->clock = until - b;
}

COLD_SIZE int cpu_handle_attn(cpu65816_t *m, int64_t until, int32_t *poll_io, int32_t wake_poll) {
    int32_t budget = (int32_t)(until - m->clock);
    if (m->wake_watch && budget <= *poll_io) {
        if (!cpu_sleeping(m->wake_watch)) { m->woke = 1; return 1; }
        *poll_io = budget - wake_poll;
    }
    if (m->stopped) { m->clock = until; return 1; }
    if (m->nmi_pending) {
        m->nmi_pending = 0;
        m->waiting = 0;
        m->spin_period = 0;
        budget -= 2 * m->io_cost;
        m->clock = until;
        cold_interrupt(m, &budget, 0xFFEA, 0xFFFA, 0);
        m->clock = until - budget;
        return 2;
    }
    if (m->irq_line) {
        m->spin_period = 0;
        if (!(m->p & PF_I)) {
            m->waiting = 0;
            budget -= 2 * m->io_cost;
            m->clock = until;
            cold_interrupt(m, &budget, 0xFFEE, 0xFFFE, 0);
            m->clock = until - budget;
            return 2;
        }
        m->waiting = 0;   /* WAI resumes even with I set */
    }
    if (m->waiting == 3 && cpu_watch_fired(m)) { m->waiting = 0; m->spin_period = 0; }
    if (m->waiting) { m->clock = until; m->idle_hit = 1; return 1; }
    return 0;
}

COLD_SIZE int cpu_branch_idle(cpu65816_t *m, int32_t budget, uint16_t npc, uint16_t bpc) {
    int64_t now = m->clock - budget;
    int k = cpu_idle_loop(m, m->pb, m->d, m->db, m->p, npc, bpc);
    if (k == 4 && m->idle_exitbr && m->is_scpu)
        k = cpu_spin_check(m, now, ((uint32_t)m->pb << 16) | bpc);
    else
        m->spin_period = 0;
    if (!k) return 0;
    m->idle_skips++;
    m->idle_hit = 1;
    if (k >= 2) m->waiting = (uint8_t)(k - 1);
    return 1;
}

COLD_SIZE int cpu_idle_loop(cpu65816_t *m, uint8_t pb, uint16_t d, uint8_t db, uint8_t p, uint16_t target, uint16_t branch_pc) {
    uint16_t pc = target;
    int reads = 0, shared = 0, timed = 0;
    m->watch_n = 0;
    m->idle_exitbr = 0;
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
        case 0x10: case 0x30: case 0x50: case 0x70:
        case 0x90: case 0xB0: case 0xD0: case 0xF0: {
            /* A conditional branch leaving the loop: while the polled bytes
             * are unchanged it goes the same way every time, so the loop
             * still can't change anything (e.g. LDA $02 / BNE out /
             * LDA $4D / BEQ loop). A branch back into the loop isn't
             * handled. */
            uint16_t t = (uint16_t)(pc + 2 + (int8_t)pg[(pc + 1) & 0xFFF]);
            uint16_t lo = target, hi = (uint16_t)(branch_pc + 1);
            if (t >= lo && t <= hi) return 0;
            m->idle_exitbr = 1;
            pc = (uint16_t)(pc + 2);
            continue;
        }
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

/* --------------------------------------------------------------- run -- */

#if defined(__arm__) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("Os")))
#endif
static void run_core(cpu65816_t *m, int64_t until) {
    core_t C, *c = &C;
    int32_t poll_at;
    uint32_t insns = 0;
#ifdef SMRPG_NATIVE
    int native = m->native_on && cpu_native_bitmaps != NULL, skip_native = 0;
#endif
    core_load(c, m, until);
#if defined(SMRPG_NATIVE) && defined(SMRPG_DEBUG_HOOKS)
    if (m->exec_hook) native = 0;   /* hooks want every instruction */
#endif
    const int32_t wake_poll = m->wake_poll ? m->wake_poll : WAKE_POLL;
    poll_at = c->budget - wake_poll;
    m->idle_hit = 0;
    while (c->budget > 0) {
        /* Common case: no interrupt, not asleep, nobody to watch. */
        const uint32_t irq_mask = (uint32_t)0xFFu << (8 * (offsetof(cpu65816_t, irq_line) - offsetof(cpu65816_t, attn)));
        if (__builtin_expect((m->attn & ((c->p & PF_I) ? ~irq_mask : ~0u)) != 0 ||
                             (c->budget <= poll_at && m->wake_watch != NULL), 0)) {
            core_store(c, m);
            int rc = cpu_handle_attn(m, until, &poll_at, wake_poll);
            core_load(c, m, until);
            if (rc == 1) goto out;
            if (rc == 2) continue;
        }

#ifdef SMRPG_NATIVE
        /* Translated code for this address? It runs until something needs
         * the interpreter (see native.h), which then interprets at least
         * one instruction before looking again. Only compiled in builds
         * with a generated module: the per-instruction check alone costs
         * ~5% of the interpreter on an Old 3DS. */
        if (native && !skip_native) {
            const uint8_t *bm = cpu_native_bitmaps[c->pb];
            if (bm && ((bm[c->pc >> 3] >> (c->pc & 7)) & 1)) {
                int rc;
                core_store(c, m);
                rc = cpu_native_fns[c->pb](m, until, poll_at);
                core_load(c, m, until);
                if (rc == NAT_RC_IDLE) { m->idle_hit = 1; c->budget = c->budget > 0 ? 0 : c->budget; goto out; }
                if (rc == NAT_RC_STOP) { skip_native = 1; continue; }
            }
        }
        skip_native = 0;
#endif
        insns++;
#ifdef SMRPG_DEBUG_HOOKS
        if (m->exec_hook) { core_store(c, m); m->exec_hook(m); }
#endif
        uint8_t op = fetch8_op(c);
        if (cpu_exec_op(c, op)) goto out;
    }
out:
    m->insns += insns;
    core_store(c, m);
}

void cpu_run_slice(cpu65816_t *m, int64_t until) {
    /* run_core only returns early on a wake_watch hit; otherwise it runs
     * to `until` or ends asleep (idle_hit), exactly like one cpu_run pass. */
    m->idle_hit = 0;
    m->woke = 0;
    if (m->clock >= until) return;
    run_core(m, until);
    if (m->idle_hit && m->clock < until) m->clock = until;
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
