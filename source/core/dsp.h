/* SMRPG runtime -- S-DSP (internal header).
 *
 * Sample-level model of the S-DSP: dsp_sample() produces one stereo
 * output sample (one 32-SPC-clock DSP period). Within a sample the voice
 * and echo pipeline is evaluated in hardware order (modelled on the
 * per-clock behaviour documented by blargg/anomie), so KON/KOFF latching,
 * the 5-sample KON delay, PMON, ENDX/ENVX/OUTX and the echo/FIR pipeline
 * behave like the chip at sample granularity.
 */
#ifndef SMRPG_CORE_DSP_H
#define SMRPG_CORE_DSP_H

#include <stdint.h>

enum { DSP_ENV_RELEASE = 0, DSP_ENV_ATTACK, DSP_ENV_DECAY, DSP_ENV_SUSTAIN };

/* Global register addresses */
#define DSP_MVOLL 0x0C
#define DSP_MVOLR 0x1C
#define DSP_EVOLL 0x2C
#define DSP_EVOLR 0x3C
#define DSP_KON   0x4C
#define DSP_KOFF  0x5C
#define DSP_FLG   0x6C
#define DSP_ENDX  0x7C
#define DSP_EFB   0x0D
#define DSP_PMON  0x2D
#define DSP_NON   0x3D
#define DSP_EON   0x4D
#define DSP_DIR   0x5D
#define DSP_ESA   0x6D
#define DSP_EDL   0x7D
#define DSP_FIR   0x0F   /* + 0x10 * tap */
/* Per-voice register offsets (voice n at n*0x10) */
#define DSP_V_VOLL   0x0
#define DSP_V_VOLR   0x1
#define DSP_V_PITCHL 0x2
#define DSP_V_PITCHH 0x3
#define DSP_V_SRCN   0x4
#define DSP_V_ADSR1  0x5
#define DSP_V_ADSR2  0x6
#define DSP_V_GAIN   0x7
#define DSP_V_ENVX   0x8
#define DSP_V_OUTX   0x9

#define DSP_BRR_BUF 12

typedef struct dsp_voice {
    int16_t  buf[DSP_BRR_BUF * 2]; /* decoded samples, duplicated for wrap */
    int32_t  buf_pos;              /* where the next 4 samples go: 0,4,8 */
    int32_t  interp_pos;           /* 3.12 fixed-point read position */
    int32_t  brr_offset;           /* 1,3,5,7: byte pair within block */
    int32_t  kon_delay;            /* 5..0 */
    int32_t  env_mode;
    int32_t  env;                  /* 0..0x7FF */
    int32_t  hidden_env;
    uint16_t brr_addr;             /* current block header address */
} dsp_voice_t;

typedef struct dsp {
    uint8_t     regs[128];
    dsp_voice_t voice[8];
    int16_t     echo_hist[16][2];  /* 8-entry FIR history, duplicated */
    int32_t     echo_hist_pos;     /* 0..7 */
    int32_t     echo_offset;
    int32_t     echo_length;
    int32_t     noise;             /* 15-bit LFSR */
    uint16_t    rate_k;            /* samples since reset, mod 0x7800 */
    uint32_t    rate_mask;         /* bit r: rate r fires this sample */
    uint8_t     t_esa;
    uint8_t     every_other;
    uint8_t     kon;
    uint8_t     new_kon;
    uint8_t     t_koff;
} dsp_t;

void    dsp_reset(dsp_t *d);       /* power-on: FLG=$E0, regs cleared */
void    dsp_write(dsp_t *d, unsigned addr, uint8_t v);   /* addr 0..127 */
uint8_t dsp_read(const dsp_t *d, unsigned addr);         /* addr 0..127 */
/* Runs one 32 kHz DSP sample period; ram is the 64 KB ARAM. */
void    dsp_sample(dsp_t *d, uint8_t *ram, int16_t *out_l, int16_t *out_r);

/* Exposed for unit tests: decodes the next 4 BRR samples of a voice
 * (bytes at v->brr_addr + v->brr_offset, +1) into v->buf. */
void    dsp_decode_brr(dsp_voice_t *v, const uint8_t *ram, int header);

#endif
