/* SMRPG runtime -- S-DSP, sample-level.
 *
 * One call to dsp_sample() = one 32-clock DSP period. The work done in a
 * period is the same as the chip's per-clock pipeline, serialized:
 *   1. global latches (PMON/NON/EON/DIR), KON/KOFF polling every other
 *      sample, global rate counter, noise LFSR;
 *   2. voices 0..7: sample directory, BRR header, PMON from the previous
 *      voice's output, KON delay, Gaussian interpolation, envelope,
 *      BRR decode + pitch step, L/R/echo mixing, ENDX/ENVX/OUTX;
 *   3. echo: history read, 8-tap FIR, main + echo volume, feedback,
 *      echo buffer write (unless FLG.5).
 * The only thing not modelled is the 1-2 clock latency of register
 * readback within a period (invisible at sample granularity).
 */
#include <string.h>

#include "dsp.h"

#if defined(__ARM_FEATURE_SAT)
static inline int32_t clamp16(int32_t x)
{
    __asm__("ssat %0, #16, %1" : "=r"(x) : "r"(x));
    return x;
}
#define CLAMP16(x) do { (x) = clamp16(x); } while (0)
#else
#define CLAMP16(x) do { if (__builtin_expect((int16_t)(x) != (x), 0)) (x) = ((x) >> 31) ^ 0x7FFF; } while (0)
#endif

/* 512-entry Gaussian interpolation table from the S-DSP ROM. */
static const int16_t gauss[512] = {
       0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
       1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   2,   2,   2,   2,   2,
       2,   2,   3,   3,   3,   3,   3,   4,   4,   4,   4,   4,   5,   5,   5,   5,
       6,   6,   6,   6,   7,   7,   7,   8,   8,   8,   9,   9,   9,  10,  10,  10,
      11,  11,  11,  12,  12,  13,  13,  14,  14,  15,  15,  15,  16,  16,  17,  17,
      18,  19,  19,  20,  20,  21,  21,  22,  23,  23,  24,  24,  25,  26,  27,  27,
      28,  29,  29,  30,  31,  32,  32,  33,  34,  35,  36,  36,  37,  38,  39,  40,
      41,  42,  43,  44,  45,  46,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56,
      58,  59,  60,  61,  62,  64,  65,  66,  67,  69,  70,  71,  73,  74,  76,  77,
      78,  80,  81,  83,  84,  86,  87,  89,  90,  92,  94,  95,  97,  99, 100, 102,
     104, 106, 107, 109, 111, 113, 115, 117, 118, 120, 122, 124, 126, 128, 130, 132,
     134, 137, 139, 141, 143, 145, 147, 150, 152, 154, 156, 159, 161, 163, 166, 168,
     171, 173, 175, 178, 180, 183, 186, 188, 191, 193, 196, 199, 201, 204, 207, 210,
     212, 215, 218, 221, 224, 227, 230, 233, 236, 239, 242, 245, 248, 251, 254, 257,
     260, 263, 267, 270, 273, 276, 280, 283, 286, 290, 293, 297, 300, 304, 307, 311,
     314, 318, 321, 325, 328, 332, 336, 339, 343, 347, 351, 354, 358, 362, 366, 370,
     374, 378, 381, 385, 389, 393, 397, 401, 405, 410, 414, 418, 422, 426, 430, 434,
     439, 443, 447, 451, 456, 460, 464, 469, 473, 477, 482, 486, 491, 495, 499, 504,
     508, 513, 517, 522, 527, 531, 536, 540, 545, 550, 554, 559, 563, 568, 573, 577,
     582, 587, 592, 596, 601, 606, 611, 615, 620, 625, 630, 635, 640, 644, 649, 654,
     659, 664, 669, 674, 678, 683, 688, 693, 698, 703, 708, 713, 718, 723, 728, 732,
     737, 742, 747, 752, 757, 762, 767, 772, 777, 782, 787, 792, 797, 802, 806, 811,
     816, 821, 826, 831, 836, 841, 846, 851, 855, 860, 865, 870, 875, 880, 884, 889,
     894, 899, 904, 908, 913, 918, 923, 927, 932, 937, 941, 946, 951, 955, 960, 965,
     969, 974, 978, 983, 988, 992, 997,1001,1005,1010,1014,1019,1023,1027,1032,1036,
    1040,1045,1049,1053,1057,1061,1066,1070,1074,1078,1082,1086,1090,1094,1098,1102,
    1106,1109,1113,1117,1121,1125,1128,1132,1136,1139,1143,1146,1150,1153,1157,1160,
    1164,1167,1170,1174,1177,1180,1183,1186,1190,1193,1196,1199,1202,1205,1207,1210,
    1213,1216,1219,1221,1224,1227,1229,1232,1234,1237,1239,1241,1244,1246,1248,1251,
    1253,1255,1257,1259,1261,1263,1265,1267,1269,1270,1272,1274,1275,1277,1279,1280,
    1282,1283,1284,1286,1287,1288,1290,1291,1292,1293,1294,1295,1296,1297,1297,1298,
    1299,1300,1300,1301,1302,1302,1303,1303,1303,1304,1304,1304,1304,1304,1305,1305,
};

/* Envelope/noise rate table: rate r fires when the global counter, offset
 * by rate_offsets[r], is a multiple of rate_periods[r]. Rate 0 never. */
static const uint16_t rate_periods[32] = {
    0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128,
    96, 80, 64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1
};
static const uint16_t rate_offsets[32] = {
    1, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040,
    536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040,
    0, 0
};

/* All periods divide 0x7800 (the global counter's range), so whether rate
 * r fires depends only on the sample count mod 0x7800: after k samples,
 * rate r fires when (offset_r - k) mod period_r == 0. A table holds the
 * 32 answers for every k as a bit mask, so a sample costs one lookup
 * instead of 31 counter updates. Rate 0 never fires. */
#define RATE_RANGE 0x7800
static uint32_t s_rate_masks[RATE_RANGE];
static int s_rate_masks_ok;

static void init_rate_counters(dsp_t *d)
{
    if (!s_rate_masks_ok) {
        unsigned k;
        int r;
        memset(s_rate_masks, 0, sizeof s_rate_masks);
        for (r = 1; r < 32; r++) {
            unsigned p = rate_periods[r];
            for (k = rate_offsets[r] % p; k < RATE_RANGE; k += p)   /* k == offset (mod p) */
                s_rate_masks[k] |= 1u << r;
        }
        s_rate_masks_ok = 1;
    }
    d->rate_k = 0;
    d->rate_mask = 0;
}

static inline uint32_t run_rate_counters(dsp_t *d)
{
    unsigned k = d->rate_k + 1u;
    if (__builtin_expect(k == RATE_RANGE, 0)) k = 0;
    d->rate_k = (uint16_t)k;
    return d->rate_mask = s_rate_masks[k];
}

#define RATE_FIRES_M(mask, r) (((mask) >> (r)) & 1u)

void dsp_reset(dsp_t *d)
{
    int i;
    memset(d, 0, sizeof(*d));
    d->regs[DSP_FLG] = 0xE0;
    d->noise = 0x4000;
    d->every_other = 1;
    d->echo_hist_pos = 0;
    d->echo_offset = 0;
    d->echo_length = 0;
    for (i = 0; i < 8; i++) {
        d->voice[i].brr_offset = 1;
        d->voice[i].env_mode = DSP_ENV_RELEASE;
    }
    init_rate_counters(d);
}

void dsp_write(dsp_t *d, unsigned addr, uint8_t v)
{
    addr &= 0x7F;
    d->regs[addr] = v;
    if (addr == DSP_KON)
        d->new_kon = v;
    else if (addr == DSP_ENDX)
        d->regs[DSP_ENDX] = 0;       /* any write clears ENDX */
}

uint8_t dsp_read(const dsp_t *d, unsigned addr)
{
    return d->regs[addr & 0x7F];
}

/* ------------------------------------------------------------------ */
/* BRR                                                                 */
/* ------------------------------------------------------------------ */

#define BRR_NYB(SHIFT_EXPR, FILT_EXPR, UPD_EXPR) do {                        \
    int s_ = (int)((nyb >> 12) & 0x0F);                                      \
    s_ = (s_ ^ 8) - 8;                                                       \
    SHIFT_EXPR;                                                              \
    FILT_EXPR;                                                               \
    CLAMP16(s_);                                                             \
    s_ = (int16_t)(s_ * 2);                                                  \
    pos[DSP_BRR_BUF] = pos[0] = (int16_t)s_;                                 \
    UPD_EXPR;                                                                \
    pos++;                                                                   \
    nyb <<= 4;                                                               \
} while (0)

#define BRR_LOOP4(FILT_EXPR, UPD_EXPR) do {                                  \
    if (__builtin_expect(shift <= 12, 1)) {                                  \
        const int sc_ = 1 << shift;                                          \
        BRR_NYB(s_ = (s_ * sc_) >> 1, FILT_EXPR, UPD_EXPR);                  \
        BRR_NYB(s_ = (s_ * sc_) >> 1, FILT_EXPR, UPD_EXPR);                  \
        BRR_NYB(s_ = (s_ * sc_) >> 1, FILT_EXPR, UPD_EXPR);                  \
        BRR_NYB(s_ = (s_ * sc_) >> 1, FILT_EXPR, UPD_EXPR);                  \
    } else {                                                                 \
        BRR_NYB(s_ = (s_ >> 31) & -2048, FILT_EXPR, UPD_EXPR);               \
        BRR_NYB(s_ = (s_ >> 31) & -2048, FILT_EXPR, UPD_EXPR);               \
        BRR_NYB(s_ = (s_ >> 31) & -2048, FILT_EXPR, UPD_EXPR);               \
        BRR_NYB(s_ = (s_ >> 31) & -2048, FILT_EXPR, UPD_EXPR);               \
    }                                                                        \
} while (0)

void dsp_decode_brr(dsp_voice_t *v, const uint8_t *ram, int header)
{
    int16_t *pos = &v->buf[v->buf_pos];
    int shift = header >> 4;
    int filter = header & 0x0C;
    unsigned a0 = (unsigned)(v->brr_addr + v->brr_offset) & 0xFFFFu;
    unsigned nyb = __builtin_expect(a0 < 0xFFFFu, 1)
                 ? (((unsigned)ram[a0] << 8) | ram[a0 + 1u])
                 : (((unsigned)ram[0xFFFFu] << 8) | ram[0]);

    v->buf_pos += 4;
    if (v->buf_pos >= DSP_BRR_BUF)
        v->buf_pos = 0;

    switch (filter) {
    case 0:
        BRR_LOOP4((void)0, (void)0);
        break;
    case 4: {                                    /* 0.9375 */
        int p1 = pos[DSP_BRR_BUF - 1];
        BRR_LOOP4(s_ += (p1 >> 1) + ((-p1) >> 5), p1 = s_);
        break;
    }
    case 8: {                                    /* 1.90625, -0.9375 */
        int p1 = pos[DSP_BRR_BUF - 1];
        int p2 = pos[DSP_BRR_BUF - 2] >> 1;
        BRR_LOOP4(s_ += p1 - p2 + (p2 >> 4) + ((p1 * -3) >> 6),
                  (p2 = p1 >> 1, p1 = s_));
        break;
    }
    default: {                                   /* 1.796875, -0.8125 */
        int p1 = pos[DSP_BRR_BUF - 1];
        int p2 = pos[DSP_BRR_BUF - 2] >> 1;
        BRR_LOOP4(s_ += p1 - p2 + ((p1 * -13) >> 7) + ((p2 * 3) >> 4),
                  (p2 = p1 >> 1, p1 = s_));
        break;
    }
    }
}

#undef BRR_LOOP4
#undef BRR_NYB

/* ------------------------------------------------------------------ */
/* Voice helpers                                                       */
/* ------------------------------------------------------------------ */

static inline int interpolate(const dsp_voice_t *v)
{
    int ip = v->interp_pos;
    int offset = (ip >> 4) & 0xFF;
    const int16_t *fwd = gauss + 255 - offset;
    const int16_t *rev = gauss + offset;
    const int16_t *in = &v->buf[(ip >> 12) + v->buf_pos];
    int out;
    out  = (fwd[0]   * in[0]) >> 11;
    out += (fwd[256] * in[1]) >> 11;
    out += (rev[256] * in[2]) >> 11;
    out = (int16_t)out;
    out += (rev[0]   * in[3]) >> 11;
    CLAMP16(out);
    return out & ~1;
}

static inline void run_envelope(dsp_voice_t *v, const uint8_t *vr, uint32_t rate_mask)
{
    int env = v->env;
    int adsr1, env_data, rate;

    if (v->env_mode == DSP_ENV_RELEASE) {
        env -= 8;
        if (env < 0)
            env = 0;
        v->env = env;
        return;
    }

    adsr1 = vr[DSP_V_ADSR1];
    env_data = vr[DSP_V_ADSR2];
    if (adsr1 & 0x80) {                          /* ADSR */
        if (v->env_mode >= DSP_ENV_DECAY) {
            env--;
            env -= env >> 8;
            rate = env_data & 0x1F;
            if (v->env_mode == DSP_ENV_DECAY)
                rate = ((adsr1 >> 3) & 0x0E) + 0x10;
        } else {                                 /* attack */
            rate = (adsr1 & 0x0F) * 2 + 1;
            env += rate < 31 ? 0x20 : 0x400;
        }
    } else {                                     /* GAIN */
        int mode;
        env_data = vr[DSP_V_GAIN];
        mode = env_data >> 5;
        if (mode < 4) {                          /* direct */
            env = env_data * 0x10;
            rate = 31;
        } else {
            rate = env_data & 0x1F;
            if (mode == 4) {                     /* linear decrease */
                env -= 0x20;
            } else if (mode < 6) {               /* exponential decrease */
                env--;
                env -= env >> 8;
            } else {                             /* linear / bent increase */
                env += 0x20;
                if (mode > 6 && (unsigned)v->hidden_env >= 0x600)
                    env += 0x8 - 0x20;
            }
        }
    }

    /* sustain level (compared against whichever register was used) */
    if ((env >> 8) == (env_data >> 5) && v->env_mode == DSP_ENV_DECAY)
        v->env_mode = DSP_ENV_SUSTAIN;

    v->hidden_env = env;

    if ((unsigned)env > 0x7FF) {                 /* also catches < 0 */
        env = env < 0 ? 0 : 0x7FF;
        if (v->env_mode == DSP_ENV_ATTACK)
            v->env_mode = DSP_ENV_DECAY;
    }

    if (RATE_FIRES_M(rate_mask, rate))
        v->env = env;
}

static inline unsigned read_dir_addr(const uint8_t *ram, unsigned dir_base,
                                     unsigned srcn, unsigned off)
{
    unsigned entry = (dir_base + srcn * 4u + off) & 0xFFFFu;
    if (__builtin_expect(entry < 0xFFFFu, 1))
        return (unsigned)ram[entry] | ((unsigned)ram[entry + 1u] << 8);
    return (unsigned)ram[0xFFFFu] | ((unsigned)ram[0] << 8);
}

/* ------------------------------------------------------------------ */
/* One sample                                                          */
/* ------------------------------------------------------------------ */

void dsp_sample(dsp_t *d, uint8_t *ram, int16_t *out_l, int16_t *out_r)
{
    uint8_t *R = d->regs;
    const int pmon = R[DSP_PMON] & 0xFE;         /* voice 0 can't PMON */
    const int non = R[DSP_NON];
    const int eon = R[DSP_EON];
    const unsigned dir_base = (unsigned)R[DSP_DIR] << 8;
    const int flg = R[DSP_FLG];
    const int eo = d->every_other ^ 1;
    int kon = d->kon;
    int koff = d->t_koff;
    uint32_t rate_mask;
    int main_l = 0, main_r = 0, echo_l = 0, echo_r = 0;
    int prev_output = 0;
    int endx = R[DSP_ENDX];
    int vi;

    /* ---- globals ---- */
    d->every_other = (uint8_t)eo;
    if (eo) {
        kon = d->new_kon & ~kon;                 /* KON acted on: clear */
        d->new_kon = (uint8_t)kon;
        d->kon = (uint8_t)kon;
        koff = R[DSP_KOFF];
        d->t_koff = (uint8_t)koff;
    }
    rate_mask = run_rate_counters(d);
    if (RATE_FIRES_M(rate_mask, flg & 0x1F)) {
        int fb = (d->noise << 13) ^ (d->noise << 14);
        d->noise = (fb & 0x4000) ^ (d->noise >> 1);
    }

    /* ---- voices ---- */
    for (vi = 0; vi < 8; vi++) {
        dsp_voice_t *v = &d->voice[vi];
        uint8_t *vr = R + vi * 0x10;
        const int vbit = 1 << vi;
        const int was_kon = v->kon_delay;
        int pitch = vr[DSP_V_PITCHL] | ((vr[DSP_V_PITCHH] & 0x3F) << 8);
        int header = ram[v->brr_addr];
        int output, envx_out, ip;

        if (__builtin_expect(pmon & vbit, 0))
            pitch += ((prev_output >> 5) * pitch) >> 10;

        /* Fast path for silent voices already in RELEASE with no pending KON:
         * envelope stays 0 and output is 0, while BRR phase and ENDX still
         * advance bit-identically to hardware. */
        if (__builtin_expect(!was_kon, 1)) {
            int env = v->env;
            if (!env && v->env_mode == DSP_ENV_RELEASE && !(eo && (kon & vbit))) {
                ip = v->interp_pos;
                if (__builtin_expect(ip >= 0x4000, 0)) {
                    dsp_decode_brr(v, ram, header);
                    if ((v->brr_offset += 2) >= 9) {
                        v->brr_offset = 1;
                        if (header & 1) {
                            v->brr_addr = (uint16_t)read_dir_addr(ram, dir_base, vr[DSP_V_SRCN], 2u);
                            endx |= vbit;
                        } else {
                            v->brr_addr = (uint16_t)(v->brr_addr + 9);
                        }
                    }
                }
                ip = (ip & 0x3FFF) + pitch;
                v->interp_pos = ip > 0x7FFF ? 0x7FFF : ip;
                vr[DSP_V_OUTX] = 0;
                vr[DSP_V_ENVX] = 0;
                prev_output = 0;
                continue;
            }
        } else {
            if (was_kon == 5) {
                v->brr_addr = (uint16_t)read_dir_addr(ram, dir_base, vr[DSP_V_SRCN], 0u);
                v->brr_offset = 1;
                v->buf_pos = 0;
                header = 0;                      /* ignored this sample */
            }
            v->env = 0;
            v->hidden_env = 0;
            /* BRR decoding only on the last three delay samples */
            v->interp_pos = (--v->kon_delay & 3) ? 0x4000 : 0;
            pitch = 0;
        }

        /* interpolation, noise, envelope (exactly 0 when env == 0) */
        output = 0;
        {
            int env = v->env;
            if (env) {
                int s = __builtin_expect(non & vbit, 0)
                      ? (int16_t)(d->noise * 2)
                      : interpolate(v);
                output = ((s * env) >> 11) & ~1;
            }
            envx_out = env >> 4;
        }

        /* soft reset, or end block without loop: immediate silence */
        if (__builtin_expect((flg & 0x80) || (header & 3) == 1, 0)) {
            v->env_mode = DSP_ENV_RELEASE;
            v->env = 0;
        }

        if (eo) {
            if (koff & vbit)
                v->env_mode = DSP_ENV_RELEASE;
            if (kon & vbit) {
                v->kon_delay = 5;
                v->env_mode = DSP_ENV_ATTACK;
            }
        }

        if (__builtin_expect(!v->kon_delay, 1))
            run_envelope(v, vr, rate_mask);

        /* V4: BRR decode and pitch step */
        ip = v->interp_pos;
        if (__builtin_expect(ip >= 0x4000, 0)) {
            dsp_decode_brr(v, ram, header);
            if ((v->brr_offset += 2) >= 9) {
                v->brr_offset = 1;
                if (header & 1) {
                    v->brr_addr = (uint16_t)read_dir_addr(ram, dir_base, vr[DSP_V_SRCN],
                                                          was_kon ? 0u : 2u);
                    endx |= vbit;
                } else {
                    v->brr_addr = (uint16_t)(v->brr_addr + 9);
                }
            }
        }
        ip = (ip & 0x3FFF) + pitch;
        v->interp_pos = ip > 0x7FFF ? 0x7FFF : ip;

        /* V4/V5: mix */
        if (output) {
            int amp_l = (output * (int8_t)vr[DSP_V_VOLL]) >> 7;
            int amp_r = (output * (int8_t)vr[DSP_V_VOLR]) >> 7;
            main_l += amp_l; CLAMP16(main_l);
            main_r += amp_r; CLAMP16(main_r);
            if (eon & vbit) {
                echo_l += amp_l; CLAMP16(echo_l);
                echo_r += amp_r; CLAMP16(echo_r);
            }
        }

        /* V5-V9: status readback */
        if (__builtin_expect(v->kon_delay == 5, 0))
            endx &= ~vbit;
        vr[DSP_V_OUTX] = (uint8_t)(output >> 8);
        vr[DSP_V_ENVX] = (uint8_t)envx_out;

        prev_output = output;
    }
    R[DSP_ENDX] = (uint8_t)endx;

    /* ---- echo ---- */
    {
        unsigned ptr = ((unsigned)d->t_esa << 8) + (unsigned)d->echo_offset;
        int16_t (*h)[2];
        int h8_l, h8_r, in_l, in_r, out_l_, out_r_, fb_l, fb_r;
        const int efb = (int8_t)R[DSP_EFB];
        int c0, c1, c2, c3, c4, c5, c6, c7;

        ptr &= 0xFFFFu;
        d->echo_hist_pos = (d->echo_hist_pos + 1) & 7;
        h = &d->echo_hist[d->echo_hist_pos];
        if (__builtin_expect(ptr <= 0xFFFCu, 1)) {
            const uint8_t *ep = ram + ptr;
            int sl = (int16_t)((unsigned)ep[0] | ((unsigned)ep[1] << 8));
            int sr = (int16_t)((unsigned)ep[2] | ((unsigned)ep[3] << 8));
            h8_l = sl >> 1;
            h8_r = sr >> 1;
        } else {
            int sl = (int16_t)((unsigned)ram[ptr] | ((unsigned)ram[(ptr + 1u) & 0xFFFFu] << 8));
            int sr = (int16_t)((unsigned)ram[(ptr + 2u) & 0xFFFFu] | ((unsigned)ram[(ptr + 3u) & 0xFFFFu] << 8));
            h8_l = sl >> 1;
            h8_r = sr >> 1;
        }
        h[0][0] = h[8][0] = (int16_t)h8_l;
        h[0][1] = h[8][1] = (int16_t)h8_r;

        /* Unrolled 8-tap FIR: tap 0 = oldest (h[1]) ... tap 7 = newest (h8) */
        c0 = (int8_t)R[DSP_FIR + 0x00];
        c1 = (int8_t)R[DSP_FIR + 0x10];
        c2 = (int8_t)R[DSP_FIR + 0x20];
        c3 = (int8_t)R[DSP_FIR + 0x30];
        c4 = (int8_t)R[DSP_FIR + 0x40];
        c5 = (int8_t)R[DSP_FIR + 0x50];
        c6 = (int8_t)R[DSP_FIR + 0x60];
        c7 = (int8_t)R[DSP_FIR + 0x70];

        in_l = ((h[1][0] * c0) >> 6) + ((h[2][0] * c1) >> 6)
             + ((h[3][0] * c2) >> 6) + ((h[4][0] * c3) >> 6)
             + ((h[5][0] * c4) >> 6) + ((h[6][0] * c5) >> 6)
             + ((h[7][0] * c6) >> 6);
        in_r = ((h[1][1] * c0) >> 6) + ((h[2][1] * c1) >> 6)
             + ((h[3][1] * c2) >> 6) + ((h[4][1] * c3) >> 6)
             + ((h[5][1] * c4) >> 6) + ((h[6][1] * c5) >> 6)
             + ((h[7][1] * c6) >> 6);
        in_l = (int16_t)in_l + (int16_t)((h8_l * c7) >> 6);
        in_r = (int16_t)in_r + (int16_t)((h8_r * c7) >> 6);
        CLAMP16(in_l);
        CLAMP16(in_r);
        in_l &= ~1;
        in_r &= ~1;

        /* main output */
        if (__builtin_expect(flg & 0x40, 0)) {   /* mute */
            *out_l = 0;
            *out_r = 0;
        } else {
            out_l_ = (int16_t)((main_l * (int8_t)R[DSP_MVOLL]) >> 7)
                   + (int16_t)((in_l * (int8_t)R[DSP_EVOLL]) >> 7);
            out_r_ = (int16_t)((main_r * (int8_t)R[DSP_MVOLR]) >> 7)
                   + (int16_t)((in_r * (int8_t)R[DSP_EVOLR]) >> 7);
            CLAMP16(out_l_);
            CLAMP16(out_r_);
            *out_l = (int16_t)out_l_;
            *out_r = (int16_t)out_r_;
        }

        /* feedback */
        fb_l = echo_l + (int16_t)((in_l * efb) >> 7);
        fb_r = echo_r + (int16_t)((in_r * efb) >> 7);
        CLAMP16(fb_l);
        CLAMP16(fb_r);
        fb_l &= ~1;
        fb_r &= ~1;

        /* buffer position for the next sample */
        d->t_esa = R[DSP_ESA];
        if (!d->echo_offset)
            d->echo_length = (R[DSP_EDL] & 0x0F) * 0x800;
        d->echo_offset += 4;
        if (d->echo_offset >= d->echo_length)
            d->echo_offset = 0;

        if (!(flg & 0x20)) {
            if (__builtin_expect(ptr <= 0xFFFCu, 1)) {
                uint8_t *ep = ram + ptr;
                ep[0] = (uint8_t)fb_l;
                ep[1] = (uint8_t)(fb_l >> 8);
                ep[2] = (uint8_t)fb_r;
                ep[3] = (uint8_t)(fb_r >> 8);
            } else {
                ram[ptr] = (uint8_t)fb_l;
                ram[(ptr + 1u) & 0xFFFFu] = (uint8_t)(fb_l >> 8);
                ram[(ptr + 2u) & 0xFFFFu] = (uint8_t)fb_r;
                ram[(ptr + 3u) & 0xFFFFu] = (uint8_t)(fb_r >> 8);
            }
        }
    }
}
