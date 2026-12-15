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
#define CPU_SHARED 0x80  /* rcost flag, see cpu65816_t.rcost */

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
    uint8_t  io_cost;       /* master clocks per internal operation */
    /* Everything that can interrupt straight-line execution, readable as
     * one word (attn != 0) so the interpreter checks it with one load. */
    union {
        struct {
            uint8_t nmi_pending;   /* edge latched by the machine */
            uint8_t irq_line;      /* level, set by the machine */
            uint8_t waiting;       /* 1: WAI / sleep until interrupt;
                                      2: sleep until the next scheduler event;
                                      3: sleep until a watched byte changes */
            uint8_t stopped;       /* STP */
        };
        uint32_t attn;
    };
    int64_t  clock;         /* master clocks */

    /* Vector override: returns nonzero and sets *out to use instead of the
     * ROM vector at `addr` (bank 0). Used by the SA-1 (both CPUs). */
    int (*vector_hook)(void *ctx, uint16_t addr, uint16_t *out);

    void    *ctx;
    uint8_t (*read_io)(void *ctx, uint32_t addr);
    void    (*write_io)(void *ctx, uint32_t addr, uint8_t v);

    uint8_t *rpage[CPU_PAGES];  /* base of the 4 KB page, or NULL */
    uint8_t *wpage[CPU_PAGES];
    uint8_t  rcost[CPU_PAGES];  /* master clocks per access; bit 7 (CPU_SHARED):
                                   memory another CPU also uses, call sync_hook
                                   with the access time first */

    uint64_t insns;             /* instructions executed (stats) */
    uint64_t idle_skips;        /* idle-loop slice skips (stats) */
    uint8_t  idle_hit;          /* set when the last run ended in an idle skip */
    /* While set, run() returns early (woke = 1) as soon as this other CPU
     * stops sleeping (checked every 32 master clocks). */
    const struct cpu65816 *wake_watch;
    uint8_t  woke;
    uint8_t  watch_n;           /* bytes polled by the current idle loop */
    const uint8_t *watch_ptr[4];
    uint8_t  watch_val[4];
    uint8_t  is_scpu;           /* $4210/$4212 polls are time-dependent */
    /* "Virtual spinning" for poll loops with exit branches (S-CPU): the
     * loop runs one extra iteration to measure its period, then sleeps;
     * the machine wakes it in phase with where the spinning loop would be
     * (see snes.c run_until). spin_period > 0 while such a sleep is on. */
    uint8_t  idle_exitbr;       /* set by cpu_idle_loop: the loop had exit branches */
    uint8_t  spin_armed;
    uint32_t spin_key;          /* bank:pc of the loop's backward branch */
    int64_t  spin_t0;           /* start of the iteration after the measured one */
    int32_t  spin_period;
    int32_t  wake_poll;         /* clocks between wake_watch checks (0 = 32) */
    uint8_t  native_on;         /* use translated code where there is some (native.h) */
    /* Called before an access to a CPU_SHARED page, with the clock the
     * access happens at (the S-CPU brings the SA-1 up to that time). */
    void   (*sync_hook)(void *ctx, int64_t now);
    /* Memory only this CPU (incl. its interrupt handlers) can write: a poll
     * loop reading only this range can sleep until an interrupt. */
    const uint8_t *excl_lo, *excl_hi;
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
/* cpu_run for a short span (< 2^30 master clocks) and no wake_watch: one
 * pass, no chunking loop. Used for the S-CPU/SA-1 interleave slices. */
void cpu_run_slice(cpu65816_t *c, int64_t until);

/* True when a waiting==3 CPU's watched memory changed (it must run). */
static inline int cpu_watch_fired(const cpu65816_t *c) {
    int i;
    for (i = 0; i < c->watch_n; i++)
        if (*c->watch_ptr[i] != c->watch_val[i]) return 1;
    return 0;
}

/* True while the CPU is asleep and nothing would wake it. */
static inline int cpu_sleeping(const cpu65816_t *c) {
    if (!c->waiting || c->nmi_pending || c->irq_line) return 0;
    return c->waiting != 3 || !cpu_watch_fired(c);
}

#endif
