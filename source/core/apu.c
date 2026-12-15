/* SMRPG runtime -- APU glue: I/O registers, timers, clocking, sample ring.
 *
 * Clocking: apu_run(n) adds n clocks to a debt counter and executes whole
 * SPC700 instructions while the debt is positive; any overshoot stays in
 * the (negative) debt and is repaid on the next call, so long-run timing
 * is exact. After every instruction the timers and the DSP are advanced
 * by the instruction's clock count (one DSP sample per 32 clocks), so DSP
 * register writes take effect at the next sample boundary.
 */
#include <string.h>

#include "apu.h"

/* ------------------------------------------------------------------ */
/* Timers                                                              */
/* ------------------------------------------------------------------ */

static inline void timer_tick(apu_timer_t *t)
{
    /* stage 2 is 8 bits wide, so target 0 compares equal after 256 */
    t->div = (uint8_t)(t->div + 1);
    if (t->div == t->target) {
        t->div = 0;
        t->counter = (uint8_t)((t->counter + 1) & 0x0F);
    }
}

static void push_sample(apu_t *a, int16_t l, int16_t r)
{
    uint32_t w;
    if (a->s_count == APU_SAMPLE_FRAMES) {          /* full: drop oldest */
        a->s_read = (a->s_read + 1) & (APU_SAMPLE_FRAMES - 1);
        a->s_count--;
    }
    w = (a->s_read + a->s_count) & (APU_SAMPLE_FRAMES - 1);
    a->samples[w * 2 + 0] = l;
    a->samples[w * 2 + 1] = r;
    a->s_count++;
}

/* Advances everything except the CPU by c clocks. */
static void apu_advance(apu_t *a, int32_t c)
{
    int32_t p;

    a->total_cycles += (uint64_t)c;

    /* Stage 1: global prescaler. 64 kHz tick every 16 clocks (T2),
     * 8 kHz tick every 8th of those (T0/T1). */
    p = a->prescale + c;
    while (p >= 16) {
        p -= 16;
        if (a->timer_enable & 4)
            timer_tick(&a->timer[2]);
        if (++a->t01_phase == 8) {
            a->t01_phase = 0;
            if (a->timer_enable & 1)
                timer_tick(&a->timer[0]);
            if (a->timer_enable & 2)
                timer_tick(&a->timer[1]);
        }
    }
    a->prescale = (uint8_t)p;

    a->dsp_clock += c;
    while (a->dsp_clock >= 32) {
        int16_t l, r;
        a->dsp_clock -= 32;
        dsp_sample(&a->dsp, a->aram, &l, &r);
        push_sample(a, l, r);
    }
}

/* ------------------------------------------------------------------ */
/* I/O window $00F0-$00FF                                              */
/* ------------------------------------------------------------------ */

uint8_t apu_io_read(apu_t *a, unsigned addr)
{
    switch (addr & 0x0F) {
    case 0x2:
        return a->dspaddr;
    case 0x3:
        return dsp_read(&a->dsp, a->dspaddr & 0x7F);
    case 0x4: case 0x5: case 0x6: case 0x7:
        return a->port_in[addr & 3];
    case 0x8: case 0x9:
        return a->aram[addr];
    case 0xD: case 0xE: case 0xF: {
        apu_timer_t *t = &a->timer[(addr & 0x0F) - 0x0D];
        uint8_t v = t->counter;
        t->counter = 0;
        return v;
    }
    default:   /* TEST, CONTROL, T0-T2 targets: write-only */
        return 0x00;
    }
}

void apu_io_write(apu_t *a, unsigned addr, uint8_t v)
{
    a->aram[addr] = v;   /* writes always reach the RAM underneath */
    switch (addr & 0x0F) {
    case 0x1: {
        int i;
        for (i = 0; i < 3; i++) {
            uint8_t bit = (uint8_t)(1u << i);
            if ((v & bit) && !(a->timer_enable & bit)) {
                a->timer[i].div = 0;
                a->timer[i].counter = 0;
            }
        }
        a->timer_enable = v & 7;
        if (v & 0x10) { a->port_in[0] = 0; a->port_in[1] = 0; }
        if (v & 0x20) { a->port_in[2] = 0; a->port_in[3] = 0; }
        a->ipl_enabled = (uint8_t)(v >> 7);
        a->control = v;
        break;
    }
    case 0x2:
        a->dspaddr = v;
        break;
    case 0x3:
        if (a->dspaddr < 0x80)
            dsp_write(&a->dsp, a->dspaddr, v);
        break;
    case 0x4: case 0x5: case 0x6: case 0x7:
        a->port_out[addr & 3] = v;
        break;
    case 0xA: case 0xB: case 0xC:
        a->timer[(addr & 0x0F) - 0x0A].target = v;
        break;
    default:   /* TEST ignored; $F8/$F9 plain RAM; counters read-only */
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void apu_init(apu_t *a)
{
    memset(a, 0, sizeof(*a));
    apu_reset(a);
}

void apu_reset(apu_t *a)
{
    int i;
    for (i = 0; i < 4; i++) {
        a->port_in[i] = 0;
        a->port_out[i] = 0;
    }
    for (i = 0; i < 3; i++) {
        a->timer[i].target = 0;
        a->timer[i].div = 0;
        a->timer[i].counter = 0;
    }
    a->timer_enable = 0;
    a->control = 0xB0;      /* IPL mapped, both port pairs cleared */
    a->ipl_enabled = 1;
    a->dspaddr = 0;
    a->prescale = 0;
    a->t01_phase = 0;
    a->debt = 0;
    a->dsp_clock = 0;
    a->total_cycles = 0;
    a->s_read = 0;
    a->s_count = 0;
    dsp_reset(&a->dsp);
    spc700_reset(a);
}

void apu_run(apu_t *a, int32_t spc_cycles)
{
    a->debt += spc_cycles;
    while (a->debt > 0) {
        int32_t c;
        if (a->cpu.halted) {
            c = a->debt;           /* clock keeps running, CPU does not */
        } else if (!(c = spc700_idle_skip(a, a->debt))) {
            c = spc700_step(a);
        }
        a->debt -= c;
        apu_advance(a, c);
    }
}

uint8_t apu_cpu_read(apu_t *a, int port)
{
    return a->port_out[port & 3];
}

void apu_cpu_write(apu_t *a, int port, uint8_t v)
{
    a->port_in[port & 3] = v;
}

int apu_read_samples(apu_t *a, int16_t *out, int max_frames)
{
    int n, i;
    if (max_frames <= 0)
        return 0;
    n = (int)a->s_count;
    if (n > max_frames)
        n = max_frames;
    for (i = 0; i < n; i++) {
        uint32_t r = (a->s_read + (uint32_t)i) & (APU_SAMPLE_FRAMES - 1);
        out[i * 2 + 0] = a->samples[r * 2 + 0];
        out[i * 2 + 1] = a->samples[r * 2 + 1];
    }
    a->s_read = (a->s_read + (uint32_t)n) & (APU_SAMPLE_FRAMES - 1);
    a->s_count -= (uint32_t)n;
    return n;
}
