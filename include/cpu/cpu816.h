/* 65c816 CPU state shared by the runtime and transpiled game code.
 *
 * The same struct represents both the SNES main CPU and the SA-1
 * coprocessor; each runs with its own instance.
 */
#ifndef SMRPG_CPU_CPU816_H
#define SMRPG_CPU_CPU816_H

#include <stdint.h>

typedef struct {
    uint16_t a;    /* accumulator */
    uint16_t x;    /* index X */
    uint16_t y;    /* index Y */
    uint16_t sp;   /* stack pointer */
    uint16_t dp;   /* direct page */
    uint8_t  db;   /* data bank */
    uint8_t  pb;   /* program bank */
    uint8_t  p;    /* status flags: N V M X D I Z C */
    uint8_t  e;    /* emulation mode flag */
} cpu816_t;

/* Initialise a fresh CPU state (e=1, all regs zero). */
static inline void cpu816_reset(cpu816_t *cpu) {
    cpu->a = cpu->x = cpu->y = 0;
    cpu->sp = 0x01FF;
    cpu->dp = 0;
    cpu->db = cpu->pb = 0;
    cpu->p = 0x34;   /* I=1, M=1, X=1 */
    cpu->e = 1;
}

#endif /* SMRPG_CPU_CPU816_H */
