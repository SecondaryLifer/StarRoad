/* SMRPG runtime -- installing translated SA-1 code, out-of-line cold helpers,
 * dual-tier selector, & exact wake-watch stepper (see native.h & native_gen.h).
 *
 * Notice we intentionally do NOT include cpu65816_impl.h here: delegating
 * single-instruction stepping to cpu_run_slice() in cpu65816.o keeps native.o
 * under ~2 KB instead of duplicating the 268 KB inlined 65c816 opcode switch. */
#include "native_gen.h"

#if !defined(__3DS__) && !defined(_3DS)
#include <stdlib.h>
#endif
#include <string.h>

/* Interpreter hooks defined in cpu65816.c. */
uint8_t cpu_io_read(cpu65816_t *m, int64_t now, uint8_t mdr, uint32_t a);
void    cpu_io_write(cpu65816_t *m, int64_t now, uint32_t a, uint8_t v);
int     cpu_idle_loop(cpu65816_t *m, uint8_t pb, uint16_t d, uint8_t db,
                      uint8_t p, uint16_t target, uint16_t branch_pc);
void    cpu_sync_shared(cpu65816_t *m, int64_t now);

const uint8_t *cpu_native_rom;
cpu_native_fn  cpu_native_fns[256];
const uint8_t *const *cpu_native_bitmaps;
int64_t        cpu_native_until;

static int s_native_tier  = NAT_TIER_FULL;
static int s_native_ready = 0;

/* Weak references: NULL when no generated module is linked. */
extern const cpu_native_bank_t sa1_native_banks[] __attribute__((weak));
extern const uint8_t *const sa1_native_bits[256] __attribute__((weak));
extern const cpu_native_bank_t sa1_native_hot_banks[] __attribute__((weak));
extern const uint8_t *const sa1_native_hot_bits[256] __attribute__((weak));
extern const uint32_t sa1_native_rom_fnv __attribute__((weak));
extern const uint32_t sa1_native_rom_size __attribute__((weak));

static uint32_t fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static int apply_tier(int tier) {
    int n = 0;
    const cpu_native_bank_t *banks = sa1_native_banks;
    const uint8_t *const *bits = sa1_native_bits;
    if (tier == NAT_TIER_HOT && sa1_native_hot_banks && sa1_native_hot_banks[0].fn) {
        banks = sa1_native_hot_banks;
        bits = sa1_native_hot_bits;
    }
    memset(cpu_native_fns, 0, sizeof cpu_native_fns);
    for (const cpu_native_bank_t *b = banks; b->fn; b++) {
        cpu_native_fns[b->bank] = b->fn;
        n++;
    }
    cpu_native_bitmaps = bits;
    return n;
}

int cpu_native_init(const uint8_t *rom, size_t rom_size) {
    s_native_ready = 0;
    cpu_native_bitmaps = NULL;
    memset(cpu_native_fns, 0, sizeof cpu_native_fns);
    if (!sa1_native_banks || !&sa1_native_rom_size || !sa1_native_banks[0].fn ||
        rom_size != sa1_native_rom_size || fnv1a(rom, rom_size) != sa1_native_rom_fnv)
        return 0;
#if !defined(__3DS__) && !defined(_3DS)
    {
        const char *env_tier = getenv("SMRPG_NATIVE_TIER");
        if (env_tier && env_tier[0] == '2') s_native_tier = NAT_TIER_HOT;
        else if (env_tier && env_tier[0] == '1') s_native_tier = NAT_TIER_FULL;
    }
#endif
    cpu_native_rom = rom;
    s_native_ready = 1;
    return apply_tier(s_native_tier);
}

void cpu_native_set_tier(int tier) {
    s_native_tier = (tier == NAT_TIER_HOT) ? NAT_TIER_HOT : NAT_TIER_FULL;
    if (s_native_ready)
        apply_tier(s_native_tier);
}

int cpu_native_get_tier(void) {
    return s_native_tier;
}

/* ---- out-of-line cold/memory/stack helpers for generated blocks -------- */

static inline uint8_t rd8_step(
    cpu65816_t *m, int64_t until, int32_t *budget_io, uint8_t mdr, uint32_t a)
{
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = m->rcost[pg];
    int32_t b = *budget_io - (cost & (uint8_t)~CPU_SHARED);
    if (__builtin_expect((cost & CPU_SHARED) != 0, 0))
        cpu_sync_shared(m, until - b);
    const uint8_t *rp = m->rpage[pg];
    uint8_t v;
    if (__builtin_expect(rp != NULL, 1)) {
        v = rp[a & 0xFFFu];
    } else {
        v = cpu_io_read(m, until - b, mdr, a);
        b = (int32_t)(until - m->clock);
    }
    *budget_io = b;
    m->mdr = v;
    return v;
}

static inline void wr8_step(
    cpu65816_t *m, int64_t until, int32_t *budget_io, uint32_t a, uint8_t v)
{
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t cost = m->rcost[pg];
    int32_t b = *budget_io - (cost & (uint8_t)~CPU_SHARED);
    if (__builtin_expect((cost & CPU_SHARED) != 0, 0))
        cpu_sync_shared(m, until - b);
    uint8_t *wp = m->wpage[pg];
    m->mdr = v;
    if (__builtin_expect(wp != NULL, 1)) {
        wp[a & 0xFFFu] = v;
    } else {
        cpu_io_write(m, until - b, a, v);
        b = (int32_t)(until - m->clock);
    }
    *budget_io = b;
}

__attribute__((noinline)) int32_t nat_head_slow(
    const cpu65816_t *m, int32_t budget, int32_t poll_at, uint32_t p_lim)
{
    uint8_t p = (uint8_t)p_lim;
    int32_t max_pre = (int32_t)((p_lim >> 8) & 0xFFFu);
    int32_t max_all = (int32_t)(p_lim >> 20);
    if (budget <= 0) return INT32_MAX;
    if (budget <= poll_at) {
        if (!m->wake_watch || !cpu_sleeping(m->wake_watch)) return INT32_MAX;
        poll_at = budget - (m->wake_poll ? m->wake_poll : NAT_WAKE_POLL);
    }
    if (m->attn && (m->nmi_pending || m->waiting || m->stopped ||
                    (m->irq_line && !(p & PF_I))))
        return INT32_MAX;
    if (budget <= max_pre) return INT32_MAX - 1;
    if ((budget - max_all) <= poll_at && m->wake_watch && !cpu_sleeping(m->wake_watch))
        return INT32_MAX - 1;
    return poll_at;
}

__attribute__((noinline)) int32_t nat_poll_slow(
    const cpu65816_t *m, int32_t budget)
{
    if (!m->wake_watch || !cpu_sleeping(m->wake_watch)) return INT32_MAX;
    return budget - (m->wake_poll ? m->wake_poll : NAT_WAKE_POLL);
}

__attribute__((noinline)) uint64_t nat_rd8_slow(
    cpu65816_t *m, int32_t budget, uint32_t a, uint8_t mdr)
{
    uint8_t v = rd8_step(m, cpu_native_until, &budget, mdr, a);
    return ((uint64_t)(uint32_t)budget << 32) | (uint32_t)v;
}

__attribute__((noinline)) int32_t nat_wr8_slow(
    cpu65816_t *m, int32_t budget, uint32_t a, uint8_t v)
{
    wr8_step(m, cpu_native_until, &budget, a, v);
    return budget;
}

__attribute__((noinline)) uint64_t nat_rd16_slow(
    cpu65816_t *m, int32_t budget, uint32_t a, uint32_t mdr_wrap)
{
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    const uint8_t *rp = m->rpage[pg];
    uint8_t cost = m->rcost[pg];
    uint16_t v;
    if (__builtin_expect(rp != NULL && !(cost & CPU_SHARED) && (a & 0xFFFu) < 0xFFFu, 1)) {
        budget -= 2 * cost;
        memcpy(&v, rp + (a & 0xFFFu), 2);
        m->mdr = (uint8_t)(v >> 8);
    } else {
        int wrap = (int)(mdr_wrap >> 8);
        uint32_t a2 = wrap ? ((a & 0xFF0000u) | ((a + 1u) & 0xFFFFu)) : ((a + 1u) & 0xFFFFFFu);
        uint8_t lo = rd8_step(m, cpu_native_until, &budget, (uint8_t)mdr_wrap, a);
        uint8_t hi = rd8_step(m, cpu_native_until, &budget, lo, a2);
        v = (uint16_t)(lo | ((uint16_t)hi << 8));
    }
    return ((uint64_t)(uint32_t)budget << 32) | (uint32_t)v;
}

__attribute__((noinline)) int32_t nat_wr16_slow(
    cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap)
{
    uint16_t v = (uint16_t)v_wrap;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t *wp = m->wpage[pg];
    uint8_t cost = m->rcost[pg];
    if (__builtin_expect(wp != NULL && !(cost & CPU_SHARED) && (a & 0xFFFu) < 0xFFFu, 1)) {
        budget -= 2 * cost;
        memcpy(wp + (a & 0xFFFu), &v, 2);
        m->mdr = (uint8_t)(v >> 8);
    } else {
        int wrap = (int)(v_wrap >> 16);
        uint32_t a2 = wrap ? ((a & 0xFF0000u) | ((a + 1u) & 0xFFFFu)) : ((a + 1u) & 0xFFFFFFu);
        wr8_step(m, cpu_native_until, &budget, a, (uint8_t)v);
        wr8_step(m, cpu_native_until, &budget, a2, (uint8_t)(v >> 8));
    }
    return budget;
}

__attribute__((noinline)) int32_t nat_wr16_rmw_slow(
    cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap)
{
    uint16_t v = (uint16_t)v_wrap;
    uint32_t pg = (a >> 12) & (CPU_PAGES - 1);
    uint8_t *wp = m->wpage[pg];
    uint8_t cost = m->rcost[pg];
    if (__builtin_expect(wp != NULL && !(cost & CPU_SHARED) && (a & 0xFFFu) < 0xFFFu, 1)) {
        budget -= 2 * cost;
        memcpy(wp + (a & 0xFFFu), &v, 2);
        m->mdr = (uint8_t)v;
    } else {
        int wrap = (int)(v_wrap >> 16);
        uint32_t a2 = wrap ? ((a & 0xFF0000u) | ((a + 1u) & 0xFFFFu)) : ((a + 1u) & 0xFFFFFFu);
        wr8_step(m, cpu_native_until, &budget, a2, (uint8_t)(v >> 8));
        wr8_step(m, cpu_native_until, &budget, a, (uint8_t)v);
    }
    return budget;
}

__attribute__((noinline)) int32_t nat_push8_slow(
    cpu65816_t *m, int32_t budget, uint16_t s, uint8_t v)
{
    wr8_step(m, cpu_native_until, &budget, s, v);
    return budget;
}

__attribute__((noinline)) uint64_t nat_pull8_slow(
    cpu65816_t *m, int32_t budget, uint16_t s, uint8_t mdr)
{
    uint8_t v = rd8_step(m, cpu_native_until, &budget, mdr, s);
    return ((uint64_t)(uint32_t)budget << 32) | (uint32_t)v;
}

__attribute__((noinline)) int32_t nat_push16_slow(
    cpu65816_t *m, int32_t budget, uint16_t s, uint16_t v)
{
    wr8_step(m, cpu_native_until, &budget, s, (uint8_t)(v >> 8));
    wr8_step(m, cpu_native_until, &budget, (uint16_t)(s - 1u), (uint8_t)v);
    return budget;
}

__attribute__((noinline)) uint64_t nat_pull16_slow(
    cpu65816_t *m, int32_t budget, uint16_t s1, uint8_t mdr)
{
    uint8_t lo = rd8_step(m, cpu_native_until, &budget, mdr, s1);
    uint8_t hi = rd8_step(m, cpu_native_until, &budget, lo, (uint16_t)(s1 + 1u));
    uint16_t v = (uint16_t)(lo | ((uint16_t)hi << 8));
    return ((uint64_t)(uint32_t)budget << 32) | (uint32_t)v;
}

static int blk_move_exec(
    cpu65816_t *m, int64_t until, int32_t budget,
    uint8_t dst, uint8_t src, uint8_t p, int xf, int dir, uint16_t next_pc)
{
    uint16_t a = m->a, x = m->x, y = m->y;
    uint8_t v = src;
    int32_t io2 = 2 * m->io_cost;
    int32_t refetch = 3 * (m->rcost[(((uint32_t)m->pb << 16 | next_pc) >> 12) & (CPU_PAGES - 1)] & (uint8_t)~CPU_SHARED);
    m->mdr = src;
    const uint8_t *sp0 = m->rpage[(uint32_t)src << 4];
    uint8_t       *dp0 = m->wpage[(uint32_t)dst << 4];
    uint8_t        sc  = m->rcost[(uint32_t)src << 4];
    uint8_t        dc  = m->wpage[(uint32_t)dst << 4] ? m->rcost[(uint32_t)dst << 4] : 0;
    if (xf && sp0 && dp0 && !((sc | dc) & CPU_SHARED)) {
        int32_t step_cost = refetch + io2 + sc + dc;
        budget -= io2 + sc + dc;
        for (;;) {
            v = sp0[x];
            dp0[y] = v;
            x = (uint16_t)((x + dir) & 0xFFu);
            y = (uint16_t)((y + dir) & 0xFFu);
            a--;
            if (a == 0xFFFFu) {
                m->a = a; m->x = x; m->y = y; m->mdr = v;
                m->clock = until - budget;
                return 1;
            }
            if (budget <= 0 || m->nmi_pending || (m->irq_line && !(p & PF_I))) {
                m->a = a; m->x = x; m->y = y; m->mdr = v;
                m->clock = until - budget;
                return 0;
            }
            budget -= step_cost;
        }
    }
    for (;;) {
        v = rd8_step(m, until, &budget, m->mdr, ((uint32_t)src << 16) | x);
        wr8_step(m, until, &budget, ((uint32_t)dst << 16) | y, v);
        budget -= io2;
        if (xf) {
            x = (uint16_t)((x + dir) & 0xFFu);
            y = (uint16_t)((y + dir) & 0xFFu);
        } else {
            x = (uint16_t)(x + dir);
            y = (uint16_t)(y + dir);
        }
        a--;
        if (a == 0xFFFFu) {
            m->a = a; m->x = x; m->y = y;
            m->clock = until - budget;
            return 1;
        }
        if (budget <= 0 || m->nmi_pending || (m->irq_line && !(p & PF_I))) {
            m->a = a; m->x = x; m->y = y;
            m->clock = until - budget;
            return 0;
        }
        budget -= refetch;
    }
}

__attribute__((noinline)) int nat_blk_move(
    cpu65816_t *m, int32_t budget, uint32_t dst_src_flags, uint16_t next_pc)
{
    uint8_t dst = (uint8_t)dst_src_flags;
    uint8_t src = (uint8_t)(dst_src_flags >> 8);
    uint8_t p   = (uint8_t)(dst_src_flags >> 16);
    int     xf  = (dst_src_flags >> 24) & 1;
    int     dir = (dst_src_flags & (1u << 25)) ? 1 : -1;
    return blk_move_exec(m, cpu_native_until, budget, dst, src, p, xf, dir, next_pc);
}

__attribute__((noinline)) int nat_idle_check(
    cpu65816_t *m, uint32_t d_db_p, uint32_t bank_target, uint16_t branch_pc)
{
    uint16_t d      = (uint16_t)d_db_p;
    uint8_t  db     = (uint8_t)(d_db_p >> 16);
    uint8_t  p      = (uint8_t)(d_db_p >> 24);
    uint8_t  bank   = (uint8_t)(bank_target >> 16);
    uint16_t target = (uint16_t)bank_target;
    int k = cpu_idle_loop(m, bank, d, db, p, target, branch_pc);
    if (!k) return 0;
    m->idle_skips++;
    m->idle_hit = 1;
    if (k >= 2) m->waiting = (uint8_t)(k - 1);
    return 1;
}

/* ---- exact wake-watch interpreter stepper (batched cpu_run_slice) ------ */

/* Per-opcode metadata for untranslated basic-block scan-ahead:
 *   bits 0..2: base byte length (1..4) at 8-bit M/X
 *   bit 3 (0x08): +1 byte when M=0 (16-bit accumulator immediate)
 *   bit 4 (0x10): +1 byte when X=0 (16-bit index immediate)
 *   bit 5 (0x20): branch/jump/call/return terminator (include as last insn)
 *   bit 6 (0x40): barrier/system op (BRK/COP/RTI/MVN/MVP/WAI/STP/XCE/PLP/CLI)
 *   bit 7 (0x80): REP (0xC2) / SEP (0xE2) */
static const uint8_t k_scan_info[256] = {
    0x42, 0x02, 0x42, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x23, 0x02, 0x24, 0x02, 0x02, 0x02, 0x02, 0x02, 0x41, 0x0A, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x41, 0x02, 0x02, 0x02, 0x43, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x01, 0x23, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x43, 0x02, 0x02, 0x02, 0x41, 0x03, 0x01, 0x01, 0x24, 0x03, 0x03, 0x04,
    0x21, 0x02, 0x03, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x21, 0x23, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x01, 0x23, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x23, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x12, 0x02, 0x12, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x12, 0x02, 0x82, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x41, 0x03, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x41, 0x23, 0x03, 0x03, 0x04,
    0x12, 0x02, 0x82, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x0A, 0x01, 0x01, 0x03, 0x03, 0x03, 0x04,
    0x22, 0x02, 0x02, 0x02, 0x03, 0x02, 0x02, 0x02, 0x01, 0x03, 0x01, 0x41, 0x23, 0x03, 0x03, 0x04,
};

/* Guaranteed lower-bound extra master clocks beyond instruction fetch bytes. */
static const uint8_t k_scan_min_extra[256] = {
     0,  8,  0,  4,  6,  2,  6,  8,  4,  0,  2,  6,  6,  2,  6,  2,
     0,  6,  6, 10,  6,  4,  8,  8,  2,  2,  2,  2,  6,  2,  8,  2,
     6,  8,  8,  4,  2,  2,  6,  8,  0,  0,  2,  8,  2,  2,  6,  2,
     0,  6,  6, 10,  4,  4,  8,  8,  2,  2,  2,  2,  2,  2,  8,  2,
     0,  8,  0,  4,  0,  2,  6,  8,  4,  0,  2,  4,  0,  2,  6,  2,
     0,  6,  6, 10,  0,  4,  8,  8,  0,  2,  4,  2,  0,  2,  8,  2,
    10,  8,  6,  4,  2,  2,  6,  8,  6,  0,  2, 10,  4,  2,  6,  2,
     0,  6,  6, 10,  4,  4,  8,  8,  2,  2,  6,  2,  6,  2,  8,  2,
     2,  8,  2,  4,  2,  2,  2,  8,  2,  0,  2,  4,  2,  2,  2,  2,
     0,  8,  6, 10,  4,  4,  4,  8,  2,  4,  2,  2,  2,  4,  4,  2,
     0,  8,  0,  4,  2,  2,  2,  8,  2,  0,  2,  6,  2,  2,  2,  2,
     0,  6,  6, 10,  4,  4,  4,  8,  2,  2,  2,  2,  2,  2,  2,  2,
     0,  8,  2,  4,  2,  2,  6,  8,  2,  0,  2,  0,  2,  2,  6,  2,
     0,  6,  6, 10,  8,  4,  8,  8,  2,  2,  4,  0,  6,  2,  8,  2,
     0,  8,  2,  4,  2,  2,  6,  8,  2,  0,  2,  4,  2,  2,  6,  2,
     0,  6,  6, 10,  4,  4,  8,  8,  2,  2,  6,  0,  8,  2,  8,  2,
};

/* Scans one untranslated basic block (up to and including its terminating
 * branch/call/return, stopping before any native leader or page boundary)
 * and returns a guaranteed lower-bound clock budget capped to `max_clocks`
 * (or 0 if the very first opcode is MVN/MVP 0x44/0x54). */
static int32_t scan_untranslated_clocks(
    const cpu65816_t *m, const uint8_t *bm, int32_t max_clocks)
{
    uint32_t pg = (((uint32_t)m->pb << 16) | m->pc) >> 12;
    const uint8_t *cpg = m->rpage[pg];
    uint8_t ccost = m->rcost[pg];
    if (!cpg || (ccost & CPU_SHARED)) return 1;

    uint16_t pc = m->pc;
    int mf = m->e || (m->p & PF_M);
    int xf = m->e || (m->p & PF_X);
    int32_t total = 0;

    for (int count = 0; count < 32; count++) {
        if (count > 0 && bm && ((bm[pc >> 3] >> (pc & 7)) & 1u))
            break;
        if ((pc & 0xFFFu) > 0xFFBu)
            return count ? total : 1;

        uint8_t op = cpg[pc & 0xFFFu];
        uint8_t info = k_scan_info[op];

        if (info & 0x40u) {
            if (count == 0 && (op == 0x44u || op == 0x54u)) return 0;
            return count ? total : 1;
        }
        if (info & 0x80u) {
            uint8_t imm = cpg[(pc + 1u) & 0xFFFu];
            if (m->e || (op == 0xC2u && (imm & PF_I)) || (op == 0xE2u && (imm & PF_D)))
                return count ? total : 1;
            int32_t c = 2 * ccost + m->io_cost;
            if (total + c >= max_clocks) return max_clocks;
            total += c;
            pc = (uint16_t)(pc + 2u);
            if (op == 0xC2u) {
                if (imm & PF_M) mf = 0;
                if (imm & PF_X) xf = 0;
            } else {
                if (imm & PF_M) mf = 1;
                if (imm & PF_X) xf = 1;
            }
            continue;
        }

        int n = (info & 7) + (((info & 0x08u) && !mf) ? 1 : 0) + (((info & 0x10u) && !xf) ? 1 : 0);
        int32_t min_c = n * ccost + k_scan_min_extra[op];

        if (info & 0x20u) {
            total += min_c;
            return total < max_clocks ? total : max_clocks;
        }
        if (total + min_c >= max_clocks)
            return max_clocks;
        total += min_c;
        pc = (uint16_t)(pc + n);
    }
    return total > 0 ? total : 1;
}

int cpu_native_step_interp(cpu65816_t *m, int64_t until, int32_t *poll_io) {
    int32_t poll_at = *poll_io;
    const int32_t wake_poll = m->wake_poll ? m->wake_poll : NAT_WAKE_POLL;
    int stepped = 0;

    while (m->clock < until) {
        int32_t budget = (int32_t)(until - m->clock);
        if (__builtin_expect(m->attn != 0 || m->wake_watch != NULL, 0)) {
            if (m->wake_watch && budget <= poll_at) {
                if (!cpu_sleeping(m->wake_watch)) {
                    *poll_io = poll_at;
                    return NAT_RC_STOP;
                }
                poll_at = budget - wake_poll;
            }
            if (m->stopped || m->nmi_pending ||
                (m->irq_line && !(m->p & PF_I))) {
                *poll_io = poll_at;
                return NAT_RC_STOP;
            }
            if (m->irq_line) m->waiting = 0;
            if (m->waiting == 3 && cpu_watch_fired(m)) m->waiting = 0;
            if (m->waiting) {
                *poll_io = poll_at;
                return NAT_RC_STOP;
            }
        }
        const uint8_t *bm = cpu_native_bitmaps ? cpu_native_bitmaps[m->pb] : NULL;
        if (stepped && bm && !m->e && !(m->p & PF_D) && NAT_DP_FAST_OK(m->d) &&
            (!m->wake_watch || cpu_sleeping(m->wake_watch))) {
            if ((bm[m->pc >> 3] >> (m->pc & 7)) & 1u) {
                *poll_io = poll_at;
                return NAT_RC_CROSS;
            }
        }
        stepped = 1;

        int32_t max_clocks = budget;
        if (m->wake_watch) {
            int32_t to_poll = budget - poll_at;
            if (to_poll < max_clocks) max_clocks = to_poll;
        }
        int32_t slice_clocks = scan_untranslated_clocks(m, bm, max_clocks > 0 ? max_clocks : 1);

        if (__builtin_expect(slice_clocks == 0, 0)) {
            int32_t b = budget;
            uint8_t op  = rd8_step(m, until, &b, m->mdr, ((uint32_t)m->pb << 16) | m->pc);
            m->pc++;
            uint8_t dst = rd8_step(m, until, &b, op,     ((uint32_t)m->pb << 16) | m->pc);
            m->pc++;
            uint8_t src = rd8_step(m, until, &b, dst,    ((uint32_t)m->pb << 16) | m->pc);
            m->pc++;
            m->db = dst;
            m->insns++;
            int xf = m->e || (m->p & PF_X);
            if (!blk_move_exec(m, until, b, dst, src, m->p, xf, (op == 0x54u) ? 1 : -1, m->pc))
                m->pc = (uint16_t)(m->pc - 3u);
            continue;
        }

        const cpu65816_t *saved_watch = m->wake_watch;
        uint8_t saved_nat = m->native_on;
        m->wake_watch = NULL;
        m->native_on = 0;
        cpu_run_slice(m, m->clock + slice_clocks);
        m->wake_watch = saved_watch;
        m->native_on = saved_nat;
        if (m->idle_hit) {
            if (m->clock < until) m->clock = until;
            *poll_io = poll_at;
            return NAT_RC_IDLE;
        }
    }
    *poll_io = poll_at;
    return NAT_RC_STOP;
}
