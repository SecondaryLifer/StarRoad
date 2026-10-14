/* SMRPG runtime -- 65c816 interpreter.
 *
 * One instance per CPU (S-CPU and SA-1). Memory goes through a 4 KB page
 * table: a non-NULL page pointer is plain memory (ROM/RAM), NULL falls back
 * to the io callbacks. Every access adds the page's cost in master clocks
 * to `clock` BEFORE the io callback runs, so handlers see the access time.
 */
#ifndef SMRPG_CORE_CPU65816_H
#define SMRPG_CORE_CPU65816_H

#include <stdint.h>

#define CPU_PAGES 4096   /* 24-bit space / 4 KB */

#define PF_C 0x01
#define PF_Z 0x02
#define PF_I 0x04
#define PF_D 0x08
#define PF_X 0x10
#define PF_M 0x20
#define PF_V 0x40
#define PF_N 0x80

typedef struct cpu65816 {
    uint16_t a, x, y, s, d, pc;
    uint8_t  db, pb, p, e;
    uint8_t  mdr;           /* last bus value (open bus) */
    uint8_t  nmi_pending;   /* edge latched by the machine */
    uint8_t  irq_line;      /* level, set by the machine */
    uint8_t  waiting;       /* WAI */
    uint8_t  stopped;       /* STP */
    uint8_t  io_cost;       /* master clocks per internal operation */
    int64_t  clock;         /* master clocks */

    /* Vector override: returns nonzero and sets *out to use instead of the
     * ROM vector at `addr` (bank 0). Used by the SA-1 (both CPUs). */
    int (*vector_hook)(void *ctx, uint16_t addr, uint16_t *out);

    void    *ctx;
    uint8_t (*read_io)(void *ctx, uint32_t addr);
    void    (*write_io)(void *ctx, uint32_t addr, uint8_t v);

    uint8_t *rpage[CPU_PAGES];  /* base of the 4 KB page, or NULL */
    uint8_t *wpage[CPU_PAGES];
    uint8_t  rcost[CPU_PAGES];  /* master clocks per access */

    uint64_t insns;             /* instructions executed (stats) */
#ifdef SMRPG_DEBUG_HOOKS
    /* Called before each instruction when set (host debugging only). */
    void (*exec_hook)(struct cpu65816 *c);
#endif
} cpu65816_t;

void cpu_init(cpu65816_t *c);
/* Loads PC from the reset vector, enters emulation mode. */
void cpu_reset(cpu65816_t *c);
/* Runs until clock >= until (or the CPU is waiting/stopped, in which case
 * the clock jumps to `until`). */
void cpu_run(cpu65816_t *c, int64_t until);

#endif
