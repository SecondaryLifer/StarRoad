/* SMRPG runtime -- 65c816 interpreter. See cpu65816.h.
 *
 * Semantics follow the WDC datasheet and bsnes (decimal mode, flag rules,
 * wrap rules). Cycle counts come from the real bus accesses (each costs the
 * page's rcost) plus explicit IO() internal operations placed where the
 * datasheet has them.
 */
#include "cpu65816_impl.h"
#include "native.h"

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
int cpu_spin_check(cpu65816_t *m, int64_t now, uint32_t key) {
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

int cpu_idle_loop(cpu65816_t *m, uint8_t pb, uint16_t d, uint8_t db, uint8_t p, uint16_t target, uint16_t branch_pc) {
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
        if (__builtin_expect(m->attn != 0 || m->wake_watch != NULL, 0)) {
            if (m->wake_watch && c->budget <= poll_at) {
                if (!cpu_sleeping(m->wake_watch)) { m->woke = 1; goto out; }
                poll_at = c->budget - wake_poll;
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
        uint8_t op = fetch8(c);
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
