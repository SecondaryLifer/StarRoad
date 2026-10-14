/* SMRPG runtime -- APU: SPC700 + S-DSP + 64 KB ARAM + timers + IPL ROM.
 *
 * CONTRACT (used by snes.c; keep these signatures):
 *
 *   The machine keeps the APU in step with the S-CPU by calling
 *   apu_run(a, n) with a number of SPC700 clock cycles (1.024 MHz) before
 *   every port access and at the end of each frame. Cycle counts are
 *   integers; the machine carries the fractional remainder.
 *
 *   apu_cpu_read/apu_cpu_write are the S-CPU side of $2140-$2143.
 *   The DSP produces one stereo sample every 32 SPC700 cycles (32 kHz)
 *   into an internal ring buffer that apu_read_samples() drains.
 */
#ifndef SMRPG_CORE_APU_H
#define SMRPG_CORE_APU_H

#include <stdint.h>

#include "spc700.h"
#include "dsp.h"

#define APU_SAMPLE_FRAMES 8192   /* ring capacity, stereo frames (pow2) */

typedef struct apu_timer {
    uint8_t target;   /* $FA-$FC; 0 means 256 */
    uint8_t div;      /* stage 2: counts prescaler ticks up to target */
    uint8_t counter;  /* stage 3: 4-bit up-counter, read-clear */
} apu_timer_t;

typedef struct apu {
    uint8_t aram[0x10000];

    /* ---- internal state below: owned by apu.c / spc700.c / dsp.c ---- */
    spc700_t    cpu;
    dsp_t       dsp;

    uint8_t     port_in[4];    /* written by S-CPU, read by SPC at $F4-$F7 */
    uint8_t     port_out[4];   /* written by SPC at $F4-$F7, read by S-CPU */
    uint8_t     control;       /* $F1 */
    uint8_t     dspaddr;       /* $F2 */
    uint8_t     ipl_enabled;   /* CONTROL bit 7 */
    uint8_t     timer_enable;  /* CONTROL bits 0-2 */
    apu_timer_t timer[3];
    uint8_t     prescale;      /* SPC clocks into the current 16-clock tick */
    uint8_t     t01_phase;     /* 64 kHz ticks into the current 8 kHz tick */

    int32_t     debt;          /* clocks owed to the CPU (<=0: overshoot) */
    int32_t     dsp_clock;     /* clocks into the current 32-clock sample */
    uint64_t    total_cycles;  /* SPC clocks elapsed since reset */

    uint32_t    s_read;        /* ring buffer indices (frames) */
    uint32_t    s_count;
    int16_t     samples[APU_SAMPLE_FRAMES * 2];
} apu_t;

void    apu_init(apu_t *a);    /* clears everything incl. ARAM, then reset */
void    apu_reset(apu_t *a);   /* power-on state; ARAM contents kept */
void    apu_run(apu_t *a, int32_t spc_cycles);
uint8_t apu_cpu_read(apu_t *a, int port);            /* port 0..3 */
void    apu_cpu_write(apu_t *a, int port, uint8_t v);
int     apu_read_samples(apu_t *a, int16_t *out, int max_frames);

#endif
