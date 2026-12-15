/* SMRPG runtime -- SPC700 CPU core (internal header).
 *
 * The SPC700 executes out of the APU's 64 KB ARAM through the bus helpers
 * in spc700.c; the $00F0-$00FF I/O window is serviced by apu.c.
 */
#ifndef SMRPG_CORE_SPC700_H
#define SMRPG_CORE_SPC700_H

#include <stdint.h>

struct apu;

typedef struct spc700 {
    uint16_t pc;
    uint8_t  a, x, y, sp, psw;
    uint8_t  halted;      /* SLEEP / STOP executed: clock runs, CPU doesn't */
} spc700_t;

/* PSW bits */
#define SPC_N 0x80
#define SPC_V 0x40
#define SPC_P 0x20
#define SPC_B 0x10
#define SPC_H 0x08
#define SPC_I 0x04
#define SPC_Z 0x02
#define SPC_C 0x01

/* Power-on: registers cleared, PC from the reset vector at $FFFE (read
 * through the bus, so from the IPL ROM when it is mapped). */
void spc700_reset(struct apu *a);

/* Executes exactly one instruction and returns its SPC700 clock count
 * (taken-branch penalties included). Does NOT advance timers or the DSP;
 * apu_run() does that. Returns 0 if the CPU is halted. */
int  spc700_step(struct apu *a);
/* If the SPC700 sits in the sound driver's idle loop, applies as many
 * whole idle passes as fit in max_clocks before anything could change and
 * returns the clocks they took (0 = run normally). */
int32_t spc700_idle_skip(struct apu *a, int32_t max_clocks);

/* I/O window $00F0-$00FF, implemented in apu.c. addr is the full address.
 * Reads have side effects ($FD-$FF clear on read); writes also land in
 * ARAM underneath. */
uint8_t apu_io_read(struct apu *a, unsigned addr);
void    apu_io_write(struct apu *a, unsigned addr, uint8_t v);

#endif
