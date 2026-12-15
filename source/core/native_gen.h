/* SMRPG runtime -- primitives included by generated SA-1 AOT C code only
 * (see native.h, native.c, and tools/nativize.py).
 *
 * Invariants verified on entry to generated bank functions (and re-checked on
 * the few opcodes that can alter them: TCD, PLD, SED, SEP, PLP):
 *   - E == 0 (65c816 native mode)
 *   - (P & PF_D) == 0 (binary arithmetic; BCD falls back cleanly to interp)
 *   - NAT_DP_FAST_OK(D): Direct Page is page-aligned in SA-1 I-RAM ($0000-$0D00
 *     or $3000-$3D00), so dp_fast = iram + (d & 0xFFF) is non-NULL, in-bounds
 *     for all 8/16/24-bit DP & 8-bit-indexed DP accesses, and dp_extra == 0
 *   - bwram != NULL && bwram_mask != 0 (linear $40-$4F BW-RAM)
 *   - m->rpage[0xC00] == cpu_native_rom ($C0-$CF HiROM mapping intact)
 *
 * All cold/slow paths live out-of-line in native.c with <=4 32-bit register
 * arguments (zero ARM stack-passed arguments) so generated basic blocks stay
 * dense inside Old 3DS's 16 KB L1 instruction cache.
 */
#ifndef SMRPG_CORE_NATIVE_GEN_H
#define SMRPG_CORE_NATIVE_GEN_H

#include <limits.h>
#include <stdint.h>
#include <string.h>
#include "cpu65816.h"
#include "native.h"

/* Internal return codes inside sa1_native_entry() loop. */
#define NAT_RC_CROSS 3
#define NAT_RC_STEP  4
#define NAT_RC_COLD  5

#define NAT_WAKE_POLL 32

#define NAT_IS_IRAM_PG(A16) \
    (((0x9u >> ((uint16_t)(A16) >> 12)) & 1u) != 0u)

#define NAT_DP_FAST_OK(D16) \
    (((uint16_t)(D16) & 0xFFu) == 0u && NAT_IS_IRAM_PG(D16) && ((uint16_t)(D16) & 0xFFFu) <= 0xD00u)

/* Active slice end clock set on entry to sa1_native_entry(). */
extern int64_t cpu_native_until;

/* ---- out-of-line helpers defined in native.c (<=4 32-bit args: r0..r3) -- */

int32_t  nat_head_slow(const cpu65816_t *m, int32_t budget, int32_t poll_at, uint32_t p_lim);
int32_t  nat_poll_slow(const cpu65816_t *m, int32_t budget);

/* Read helpers pack ((uint64_t)(uint32_t)new_budget << 32) | val in r0:r1. */
uint64_t nat_rd8_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint8_t mdr);
uint64_t nat_rd16_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t mdr_wrap);
uint64_t nat_pull8_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint8_t mdr);
uint64_t nat_pull16_slow(cpu65816_t *m, int32_t budget, uint16_t s1, uint8_t mdr);

/* Write helpers return new_budget directly in r0. */
int32_t  nat_wr8_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint8_t v);
int32_t  nat_wr16_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap);
int32_t  nat_wr16_rmw_slow(cpu65816_t *m, int32_t budget, uint32_t a, uint32_t v_wrap);
int32_t  nat_push8_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint8_t v);
int32_t  nat_push16_slow(cpu65816_t *m, int32_t budget, uint16_t s, uint16_t v);

int      nat_blk_move(cpu65816_t *m, int32_t budget, uint32_t dst_src_flags, uint16_t next_pc);
int      nat_idle_check(cpu65816_t *m, uint32_t d_db_p, uint32_t bank_target, uint16_t branch_pc);

/* ---- hot inline macros used in generated basic blocks ------------------ */

#define NAT_PLIM(P, PRE, ALL) \
    ((uint32_t)(P) | ((uint32_t)(PRE) << 8) | ((uint32_t)(ALL) << 20))

/* Basic-block super-header:
 * Fast path is 3 comparisons; all budget/wake/interrupt resolution lives in
 * out-of-line nat_head_slow() returning new poll_at, INT32_MAX-1 (step), or
 * INT32_MAX (stop). */
#define NAT_HEAD(BANK, PC, MAX_PRE, MAX_ALL) do { \
    if (__builtin_expect(budget <= (MAX_PRE) || (budget - (MAX_ALL)) <= poll_at || m->attn != 0, 0)) { \
        int32_t _nh = nat_head_slow(m, budget, poll_at, NAT_PLIM(p, (MAX_PRE), (MAX_ALL))); \
        if (_nh >= INT32_MAX - 1) { \
            pb = (BANK); pc = (PC); \
            if (_nh == INT32_MAX) goto nat_exit; \
            goto nat_step_exit; \
        } \
        poll_at = _nh; \
    } \
} while (0)

/* Pre-store mid-block poll phase update (predicated on ARM, zero branches). */
#define NAT_POLL_FAST() do { \
    if (__builtin_expect(budget <= poll_at, 0)) poll_at = budget - wake_poll; \
} while (0)

/* Post-store mid-block poll check. */
#define NAT_POLL_STORE(BANK, PC, NREM) do { \
    if (__builtin_expect(budget <= poll_at, 0)) { \
        int32_t _nps_p = nat_poll_slow(m, budget); \
        if (__builtin_expect(_nps_p == INT32_MAX, 0)) { \
            n_ -= (NREM); pb = (BANK); pc = (PC); goto nat_exit; \
        } \
        poll_at = _nps_p; \
    } \
} while (0)

/* Generic 24-bit bus accesses: fast inline page-table hit + cold helper in native.c. */
#define NAT_RD8(DST, ADDR) do { \
    uint32_t _nr8_a = (ADDR); \
    uint32_t _nr8_pg = (_nr8_a >> 12) & (CPU_PAGES - 1); \
    const uint8_t *_nr8_rp = m->rpage[_nr8_pg]; \
    if (__builtin_expect(_nr8_rp != NULL, 1)) { \
        uint8_t _nr8_v = _nr8_rp[_nr8_a & 0xFFFu]; \
        budget -= m->rcost[_nr8_pg]; \
        mdr = _nr8_v; \
        (DST) = _nr8_v; \
    } else { \
        uint64_t _nr8 = nat_rd8_slow(m, budget, _nr8_a, mdr); \
        budget = (int32_t)(_nr8 >> 32); \
        mdr = (uint8_t)_nr8; \
        (DST) = (uint8_t)_nr8; \
    } \
} while (0)

#define NAT_RD16(DST, ADDR, WRAP) do { \
    uint32_t _nr16_a = (ADDR); \
    uint32_t _nr16_pg = (_nr16_a >> 12) & (CPU_PAGES - 1); \
    const uint8_t *_nr16_rp = m->rpage[_nr16_pg]; \
    if (__builtin_expect(_nr16_rp != NULL && (_nr16_a & 0xFFFu) < 0xFFFu, 1)) { \
        uint16_t _nr16_v; \
        budget -= 2 * m->rcost[_nr16_pg]; \
        memcpy(&_nr16_v, _nr16_rp + (_nr16_a & 0xFFFu), 2); \
        mdr = (uint8_t)(_nr16_v >> 8); \
        (DST) = _nr16_v; \
    } else { \
        uint64_t _nr16 = nat_rd16_slow(m, budget, _nr16_a, (uint32_t)mdr | ((uint32_t)(WRAP) << 8)); \
        uint16_t _nr16_v = (uint16_t)_nr16; \
        budget = (int32_t)(_nr16 >> 32); \
        mdr = (uint8_t)(_nr16_v >> 8); \
        (DST) = _nr16_v; \
    } \
} while (0)

#define NAT_WR8(ADDR, VAL) do { \
    uint32_t _nw8_a = (ADDR); \
    uint8_t _nw8_v = (uint8_t)(VAL); \
    uint32_t _nw8_pg = (_nw8_a >> 12) & (CPU_PAGES - 1); \
    uint8_t *_nw8_wp = m->wpage[_nw8_pg]; \
    mdr = _nw8_v; \
    if (__builtin_expect(_nw8_wp != NULL, 1)) { \
        budget -= m->rcost[_nw8_pg]; \
        _nw8_wp[_nw8_a & 0xFFFu] = _nw8_v; \
    } else { \
        budget = nat_wr8_slow(m, budget, _nw8_a, _nw8_v); \
    } \
} while (0)

#define NAT_WR16(ADDR, VAL, WRAP) do { \
    uint32_t _nw16_a = (ADDR); \
    uint16_t _nw16_v = (uint16_t)(VAL); \
    uint32_t _nw16_pg = (_nw16_a >> 12) & (CPU_PAGES - 1); \
    uint8_t *_nw16_wp = m->wpage[_nw16_pg]; \
    if (__builtin_expect(_nw16_wp != NULL && (_nw16_a & 0xFFFu) < 0xFFFu, 1)) { \
        budget -= 2 * m->rcost[_nw16_pg]; \
        memcpy(_nw16_wp + (_nw16_a & 0xFFFu), &_nw16_v, 2); \
        mdr = (uint8_t)(_nw16_v >> 8); \
    } else { \
        budget = nat_wr16_slow(m, budget, _nw16_a, (uint32_t)_nw16_v | ((uint32_t)(WRAP) << 16)); \
        mdr = (uint8_t)(_nw16_v >> 8); \
    } \
} while (0)

#define NAT_WR16_RMW(ADDR, VAL, WRAP) do { \
    uint32_t _nwr_a = (ADDR); \
    uint16_t _nwr_v = (uint16_t)(VAL); \
    uint32_t _nwr_pg = (_nwr_a >> 12) & (CPU_PAGES - 1); \
    uint8_t *_nwr_wp = m->wpage[_nwr_pg]; \
    if (__builtin_expect(_nwr_wp != NULL && (_nwr_a & 0xFFFu) < 0xFFFu, 1)) { \
        budget -= 2 * m->rcost[_nwr_pg]; \
        memcpy(_nwr_wp + (_nwr_a & 0xFFFu), &_nwr_v, 2); \
        mdr = (uint8_t)_nwr_v; \
    } else { \
        budget = nat_wr16_rmw_slow(m, budget, _nwr_a, (uint32_t)_nwr_v | ((uint32_t)(WRAP) << 16)); \
        mdr = (uint8_t)_nwr_v; \
    } \
} while (0)

/* Cold fallback macros (for rarely-taken BW-RAM boundary / IRAM DB>=0x40 paths)
 * call native.c directly without duplicating inline page-table code. */
#define NAT_RD8_COLD(DST, ADDR) do { \
    uint64_t _nrc8 = nat_rd8_slow(m, budget, (ADDR), mdr); \
    budget = (int32_t)(_nrc8 >> 32); \
    mdr = (uint8_t)_nrc8; \
    (DST) = (uint8_t)_nrc8; \
} while (0)

#define NAT_RD16_COLD(DST, ADDR, WRAP) do { \
    uint64_t _nrc16 = nat_rd16_slow(m, budget, (ADDR), (uint32_t)mdr | ((uint32_t)(WRAP) << 8)); \
    uint16_t _nrc16_v = (uint16_t)_nrc16; \
    budget = (int32_t)(_nrc16 >> 32); \
    mdr = (uint8_t)(_nrc16_v >> 8); \
    (DST) = _nrc16_v; \
} while (0)

#define NAT_WR8_COLD(ADDR, VAL) do { \
    uint8_t _nwc8_v = (uint8_t)(VAL); \
    mdr = _nwc8_v; \
    budget = nat_wr8_slow(m, budget, (ADDR), _nwc8_v); \
} while (0)

#define NAT_WR16_COLD(ADDR, VAL, WRAP) do { \
    uint16_t _nwc16_v = (uint16_t)(VAL); \
    budget = nat_wr16_slow(m, budget, (ADDR), (uint32_t)_nwc16_v | ((uint32_t)(WRAP) << 16)); \
    mdr = (uint8_t)(_nwc16_v >> 8); \
} while (0)

#define NAT_WR16_RMW_COLD(ADDR, VAL, WRAP) do { \
    uint16_t _nwcr_v = (uint16_t)(VAL); \
    budget = nat_wr16_rmw_slow(m, budget, (ADDR), (uint32_t)_nwcr_v | ((uint32_t)(WRAP) << 16)); \
    mdr = (uint8_t)_nwcr_v; \
} while (0)

/* Direct Page (dp) and 8-bit indexed Direct Page (dp,X / dp,Y with XF=1).
 * NAT_DP_FAST_OK(d) is invariant inside native blocks: zero branches! */
#define NAT_DP_RD8(DST, OFF) do { \
    uint8_t _ndpr8_v = dp_fast[(OFF)]; \
    budget -= 2; \
    mdr = _ndpr8_v; \
    (DST) = _ndpr8_v; \
} while (0)

#define NAT_DP_RD16(DST, OFF) do { \
    uint16_t _ndpr16_v; \
    memcpy(&_ndpr16_v, dp_fast + (OFF), 2); \
    budget -= 4; \
    mdr = (uint8_t)(_ndpr16_v >> 8); \
    (DST) = _ndpr16_v; \
} while (0)

#define NAT_DP_WR8(OFF, VAL) do { \
    uint8_t _ndpw8_v = (uint8_t)(VAL); \
    dp_fast[(OFF)] = _ndpw8_v; \
    budget -= 2; \
    mdr = _ndpw8_v; \
} while (0)

#define NAT_DP_WR16(OFF, VAL) do { \
    uint16_t _ndpw16_v = (uint16_t)(VAL); \
    memcpy(dp_fast + (OFF), &_ndpw16_v, 2); \
    budget -= 4; \
    mdr = (uint8_t)(_ndpw16_v >> 8); \
} while (0)

#define NAT_DP_WR16_RMW(OFF, VAL) do { \
    uint16_t _ndpwr_v = (uint16_t)(VAL); \
    memcpy(dp_fast + (OFF), &_ndpwr_v, 2); \
    budget -= 4; \
    mdr = (uint8_t)_ndpwr_v; \
} while (0)

#define NAT_DP_PTR24(DST, OFF) do { \
    uint32_t _ndpp_o = (OFF); \
    uint16_t _ndpp_lo; \
    uint8_t _ndpp_hi = dp_fast[_ndpp_o + 2u]; \
    memcpy(&_ndpp_lo, dp_fast + _ndpp_o, 2); \
    budget -= 6; \
    mdr = _ndpp_hi; \
    (DST) = (uint32_t)_ndpp_lo | ((uint32_t)_ndpp_hi << 16); \
} while (0)

/* Linear BW-RAM ($40-$4F) fast paths (bwram_mask != 0 verified at entry). */
#define NAT_BW_RD8(DST, ADDR) do { \
    uint8_t _nbwr8_v = bwram[(ADDR) & bwram_mask]; \
    budget -= 4; \
    mdr = _nbwr8_v; \
    (DST) = _nbwr8_v; \
} while (0)

#define NAT_BW_RD16(DST, ADDR) do { \
    uint32_t _nbwr16_a = (ADDR); \
    uint32_t _nbwr16_o = _nbwr16_a & bwram_mask; \
    if (__builtin_expect(_nbwr16_o < bwram_mask, 1)) { \
        uint16_t _nbwr16_v; \
        memcpy(&_nbwr16_v, bwram + _nbwr16_o, 2); \
        budget -= 8; \
        mdr = (uint8_t)(_nbwr16_v >> 8); \
        (DST) = _nbwr16_v; \
    } else { \
        NAT_RD16_COLD((DST), _nbwr16_a, 0); \
    } \
} while (0)

#define NAT_BW_WR8(ADDR, VAL) do { \
    uint8_t _nbww8_v = (uint8_t)(VAL); \
    bwram[(ADDR) & bwram_mask] = _nbww8_v; \
    budget -= 4; \
    mdr = _nbww8_v; \
} while (0)

#define NAT_BW_WR16(ADDR, VAL) do { \
    uint32_t _nbww16_a = (ADDR); \
    uint16_t _nbww16_v = (uint16_t)(VAL); \
    uint32_t _nbww16_o = _nbww16_a & bwram_mask; \
    if (__builtin_expect(_nbww16_o < bwram_mask, 1)) { \
        memcpy(bwram + _nbww16_o, &_nbww16_v, 2); \
        budget -= 8; \
        mdr = (uint8_t)(_nbww16_v >> 8); \
    } else { \
        NAT_WR16_COLD(_nbww16_a, _nbww16_v, 0); \
    } \
} while (0)

/* I-RAM abs ($0000-$0FFE / $3000-$3FFE when !(db & 0x40)) fast paths. */
#define NAT_IRAM_ABS_RD8(DST, OFF16) do { \
    uint16_t _nir8_o = (uint16_t)(OFF16); \
    if (__builtin_expect(!(db & 0x40u), 1)) { \
        uint8_t _nir8_v = iram[_nir8_o & 0xFFFu]; \
        budget -= 2; \
        mdr = _nir8_v; \
        (DST) = _nir8_v; \
    } else { \
        NAT_RD8_COLD((DST), ((uint32_t)db << 16) | _nir8_o); \
    } \
} while (0)

#define NAT_IRAM_ABS_RD16(DST, OFF16) do { \
    uint16_t _nir16_o = (uint16_t)(OFF16); \
    if (__builtin_expect(!(db & 0x40u), 1)) { \
        uint16_t _nir16_v; \
        memcpy(&_nir16_v, iram + (_nir16_o & 0xFFFu), 2); \
        budget -= 4; \
        mdr = (uint8_t)(_nir16_v >> 8); \
        (DST) = _nir16_v; \
    } else { \
        NAT_RD16_COLD((DST), ((uint32_t)db << 16) | _nir16_o, 0); \
    } \
} while (0)

#define NAT_IRAM_ABS_WR8(OFF16, VAL) do { \
    uint16_t _niw8_o = (uint16_t)(OFF16); \
    uint8_t _niw8_v = (uint8_t)(VAL); \
    if (__builtin_expect(!(db & 0x40u), 1)) { \
        iram[_niw8_o & 0xFFFu] = _niw8_v; \
        budget -= 2; \
        mdr = _niw8_v; \
    } else { \
        NAT_WR8_COLD(((uint32_t)db << 16) | _niw8_o, _niw8_v); \
    } \
} while (0)

#define NAT_IRAM_ABS_WR16(OFF16, VAL) do { \
    uint16_t _niw16_o = (uint16_t)(OFF16); \
    uint16_t _niw16_v = (uint16_t)(VAL); \
    if (__builtin_expect(!(db & 0x40u), 1)) { \
        memcpy(iram + (_niw16_o & 0xFFFu), &_niw16_v, 2); \
        budget -= 4; \
        mdr = (uint8_t)(_niw16_v >> 8); \
    } else { \
        NAT_WR16_COLD(((uint32_t)db << 16) | _niw16_o, _niw16_v, 0); \
    } \
} while (0)

#define NAT_IRAM_ABS_WR16_RMW(OFF16, VAL) do { \
    uint16_t _niwr_o = (uint16_t)(OFF16); \
    uint16_t _niwr_v = (uint16_t)(VAL); \
    if (__builtin_expect(!(db & 0x40u), 1)) { \
        memcpy(iram + (_niwr_o & 0xFFFu), &_niwr_v, 2); \
        budget -= 4; \
        mdr = (uint8_t)_niwr_v; \
    } else { \
        NAT_WR16_RMW_COLD(((uint32_t)db << 16) | _niwr_o, _niwr_v, 0); \
    } \
} while (0)

/* Stack fast paths (E == 0 guaranteed in native mode). */
#define NAT_PUSH8(VAL) do { \
    uint8_t _nps8_v = (uint8_t)(VAL); \
    mdr = _nps8_v; \
    if (__builtin_expect(NAT_IS_IRAM_PG(s), 1)) { \
        iram[s & 0xFFFu] = _nps8_v; \
        budget -= 2; \
    } else { \
        budget = nat_push8_slow(m, budget, s, _nps8_v); \
    } \
    s--; \
} while (0)

#define NAT_PULL8(DST) do { \
    s++; \
    if (__builtin_expect(NAT_IS_IRAM_PG(s), 1)) { \
        uint8_t _npl8_v = iram[s & 0xFFFu]; \
        budget -= 2; \
        mdr = _npl8_v; \
        (DST) = _npl8_v; \
    } else { \
        uint64_t _npl8 = nat_pull8_slow(m, budget, s, mdr); \
        budget = (int32_t)(_npl8 >> 32); \
        mdr = (uint8_t)_npl8; \
        (DST) = (uint8_t)_npl8; \
    } \
} while (0)

#define NAT_PUSH16(VAL) do { \
    uint16_t _nps16_v = (uint16_t)(VAL); \
    uint16_t _nps16_s1 = (uint16_t)(s - 1u); \
    mdr = (uint8_t)_nps16_v; \
    if (__builtin_expect(NAT_IS_IRAM_PG(_nps16_s1) && (_nps16_s1 & 0xFFFu) < 0xFFFu, 1)) { \
        memcpy(iram + (_nps16_s1 & 0xFFFu), &_nps16_v, 2); \
        budget -= 4; \
    } else { \
        budget = nat_push16_slow(m, budget, s, _nps16_v); \
    } \
    s = (uint16_t)(s - 2u); \
} while (0)

#define NAT_PULL16(DST) do { \
    uint16_t _npl16_s1 = (uint16_t)(s + 1u); \
    if (__builtin_expect(NAT_IS_IRAM_PG(_npl16_s1) && (_npl16_s1 & 0xFFFu) < 0xFFFu, 1)) { \
        uint16_t _npl16_v; \
        memcpy(&_npl16_v, iram + (_npl16_s1 & 0xFFFu), 2); \
        budget -= 4; \
        mdr = (uint8_t)(_npl16_v >> 8); \
        (DST) = _npl16_v; \
    } else { \
        uint64_t _npl16 = nat_pull16_slow(m, budget, _npl16_s1, mdr); \
        uint16_t _npl16_v = (uint16_t)_npl16; \
        budget = (int32_t)(_npl16 >> 32); \
        mdr = (uint8_t)(_npl16_v >> 8); \
        (DST) = _npl16_v; \
    } \
    s = (uint16_t)(s + 2u); \
} while (0)

/* Short backward branch idle-loop check (SA-1 only: is_scpu == 0). */
#define NAT_IDLE_CHECK(BANK, TARGET, BRANCH_PC) do { \
    if (__builtin_expect(nat_idle_check(m, (uint32_t)d | ((uint32_t)db << 16) | ((uint32_t)p << 24), \
                                        ((uint32_t)(BANK) << 16) | (uint32_t)(TARGET), (BRANCH_PC)), 0)) { \
        pb = (BANK); pc = (TARGET); \
        if (budget > 0) budget = 0; \
        goto nat_idle_exit; \
    } \
} while (0)

#endif /* SMRPG_CORE_NATIVE_GEN_H */
