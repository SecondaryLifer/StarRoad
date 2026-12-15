/* SMRPG runtime -- support for ahead-of-time translated (native) SA-1 code.
 *
 * tools/nativize.py translates hot SA-1 65c816 ROM routines (banks C0-FF) into
 * optimizing basic-block C code with register-resident scalars, static (M, X)
 * width specialization, backward dead-flag elimination, direct SA-1 I-RAM /
 * BW-RAM / ROM fast paths, and in-native JSR/JSL/RTS/RTL dispatch.
 *
 * Dual-tier layout (assembled ROM-free from third_party/disassembly):
 *   NAT_TIER_FULL (1)  full translation (~96% SA-1 coverage; fits New 3DS L2)
 *   NAT_TIER_HOT  (2)  hot-trace & call-locality packed tier (~87% overall /
 *                      >97% Peach intro & heavy coverage for Old 3DS 16 KB L1i)
 *
 * Contract with the interpreter (cpu65816.c): a bank function is called
 * with the CPU state stored in cpu65816_t (core_store'd) and returns:
 *   NAT_RC_STOP     ran one or more instructions and stopped before the
 *                   next one (budget used up, interrupt/sleep/wake pending,
 *                   or no translation for where execution went); the
 *                   interpreter re-checks and interprets one instruction
 *   NAT_RC_IDLE     an idle loop put the CPU to sleep: leave run_core
 *   NAT_RC_DECLINE  nothing ran (width or ROM mapping differs)
 */
#ifndef SMRPG_CORE_NATIVE_H
#define SMRPG_CORE_NATIVE_H

#include <stddef.h>
#include <stdint.h>
#include "cpu65816.h"

enum { NAT_RC_STOP = 0, NAT_RC_IDLE = 1, NAT_RC_DECLINE = 2 };

enum {
    NAT_TIER_FULL = 1,
    NAT_TIER_HOT  = 2,
};

typedef int (*cpu_native_fn)(cpu65816_t *m, int64_t until, int32_t poll_at);

typedef struct {
    uint8_t       bank;
    cpu_native_fn fn;
} cpu_native_bank_t;

/* The ROM the translation was made from (set by cpu_native_init). */
extern const uint8_t *cpu_native_rom;

/* Interpreter-side tables (filled by cpu_native_init / cpu_native_set_tier). */
extern cpu_native_fn         cpu_native_fns[256];
extern const uint8_t *const *cpu_native_bitmaps;

/* Installs the generated module (if one is linked and was made from this
 * ROM), defaulting to NAT_TIER_FULL. Returns banks installed, 0 = none. */
int cpu_native_init(const uint8_t *rom, size_t rom_size);

/* Selects NAT_TIER_FULL (1) or NAT_TIER_HOT (2). Safe before or after init. */
void cpu_native_set_tier(int tier);
int  cpu_native_get_tier(void);

/* Steps one or more instructions in the interpreter while preserving poll_at,
 * returning NAT_RC_STOP, NAT_RC_IDLE, or 3 (resume native at next leader). */
int cpu_native_step_interp(cpu65816_t *m, int64_t until, int32_t *poll_io);

/* What a generated module provides (weak references in native.c). */
extern const cpu_native_bank_t sa1_native_banks[];
extern const uint8_t *const sa1_native_bits[256];
extern const cpu_native_bank_t sa1_native_hot_banks[];
extern const uint8_t *const sa1_native_hot_bits[256];
extern const uint32_t sa1_native_rom_fnv;
extern const uint32_t sa1_native_rom_size;

#endif
