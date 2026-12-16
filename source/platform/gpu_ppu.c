/* Old 3DS has a 16 KB L1 instruction cache and no NEON SIMD; -O2 keeps the
 * entire GPU PPU hot path well inside L1 I-cache without -O3 loop bloat. */
#pragma GCC optimize("O2")

#include "gpu_ppu.h"
#include "dbg.h"
#include "video.h"

#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define FB_W VIDEO_TEX_W   /* 512 */
#define FB_H VIDEO_TEX_H   /* 256 */

/* 512x512 GPU_RGBA5551 Morton-tiled 8x8 tile atlas: 64x64 = 4,096 slots,
 * 128 bytes per 8x8 Morton block (512 KB in linear FCRAM). */
#define ATLAS_W     512
#define ATLAS_H     512
#define ATLAS_COLS  (ATLAS_W / 8)
#define ATLAS_ROWS  (ATLAS_H / 8)
#define ATLAS_SLOTS (ATLAS_COLS * ATLAS_ROWS)

/* Open-addressed hash table (50% max load, tombstoneless backward-shift delete). */
#define HT_SIZE 8192u
#define HT_MASK (HT_SIZE - 1u)

/* VBO capacity: 16,000 quads = 64,000 vertices (fits in uint16_t indices,
 * holds both left-eye and right-eye geometry in stereoscopic 3D mode). */
#define MAX_QUADS 16000
#define MAX_VERTS (MAX_QUADS * 4)

typedef struct {
    int16_t  x, y, z, w;    /* v0: GPU_SHORT x 4 (8 B, offset 0) */
    int16_t  u, v;          /* v1: GPU_SHORT x 2 (4 B, offset 8) */
    uint8_t  r, g, b, a;    /* v2: GPU_UNSIGNED_BYTE x 4 (4 B, offset 12) */
} gpu_vtx_t;

typedef char gpu_vtx_layout_check[
    (sizeof(gpu_vtx_t) == 16 &&
     offsetof(gpu_vtx_t, x) == 0 &&
     offsetof(gpu_vtx_t, u) == 8 &&
     offsetof(gpu_vtx_t, r) == 12) ? 1 : -1];

/* 5-instruction PICA200 vertex shader assembled with picasso:
 *   mul r0, pos_scale, in_pos
 *   add outpos, pos_bias, r0
 *   mul outtc0, tc_clr_scale, in_tc
 *   mul outclr, tc_clr_scale.zzzz, in_clr
 *   end
 */
#define VSH_FVEC_POS_SCALE    0x00
#define VSH_FVEC_POS_BIAS     0x01
#define VSH_FVEC_TC_CLR_SCALE 0x02

static const uint32_t k_gpu_ppu_shbin[] = {
    0x424C5644u, 0x00000001u, 0x00000058u, 0x504C5644u, 0x00000000u, 0x00000028u,
    0x00000005u, 0x0000003Cu, 0x00000002u, 0x0000004Cu, 0x00000000u, 0x00000000u,
    0x00000000u, 0x22020000u, 0x00021800u, 0x20222080u, 0x20422101u, 0x88000000u,
    0x0006C36Fu, 0x00000000u, 0x0006D54Fu, 0x00000000u, 0x454C5644u, 0x00001002u,
    0x00000000u, 0x00000005u, 0x00070000u, 0x00000000u, 0x00000040u, 0x00000000u,
    0x00000040u, 0x00000000u, 0x00000040u, 0x00000003u, 0x00000058u, 0x00000003u,
    0x00000070u, 0x00000020u, 0x00000000u, 0x0000000Fu, 0x00010003u, 0x0000000Fu,
    0x00020002u, 0x0000000Fu, 0x00000000u, 0x00100010u, 0x0000000Au, 0x00110011u,
    0x00000013u, 0x00120012u, 0x5F736F70u, 0x6C616373u, 0x6F700065u, 0x69625F73u,
    0x74007361u, 0x6C635F63u, 0x63735F72u, 0x00656C61u,
};

/* Layer priority depth tables matching ppu.c build_tables() (cfg 0..2). */
#define PE(l, p) (uint8_t)(((l) << 4) | (p))
static const uint8_t k_prio_lists[3][13] = {
    /* 0: Mode 0 */
    { PE(4,4), PE(0,2), PE(1,2), PE(4,3), PE(0,1), PE(1,1), PE(4,2),
      PE(2,2), PE(3,2), PE(4,1), PE(2,1), PE(3,1), 0xFF },
    /* 1: Mode 1, BG3 priority bit clear */
    { PE(4,4), PE(0,2), PE(1,2), PE(4,3), PE(0,1), PE(1,1), PE(4,2),
      PE(2,2), PE(4,1), PE(2,1), 0xFF },
    /* 2: Mode 1, BG3 priority bit set */
    { PE(2,2), PE(4,4), PE(0,2), PE(1,2), PE(4,3), PE(0,1), PE(1,1),
      PE(4,2), PE(4,1), PE(2,1), 0xFF },
};
#undef PE

static const uint8_t k_mode_bpp[2][4] = {
    { 2, 2, 2, 2 },
    { 4, 4, 2, 0 },
};

static const uint8_t k_obj_w[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32}, {16, 64}, {32, 64}, {16, 32}, {16, 32}
};
static const uint8_t k_obj_h[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32}, {16, 64}, {32, 64}, {32, 64}, {32, 32}
};

static uint8_t  s_ztab[3][5][5];
static uint32_t s_p2_nibble[256]; /* bit 7..0 -> nibble 0..7 for planar->chunky */

static bool              s_ready;
static C3D_Tex           s_fb_tex[2];
static bool              s_fb_tex_ok[2];
static C3D_RenderTarget *s_fb_target[2];
static C3D_Tex           s_atlas;
static bool              s_atlas_ok;

static DVLB_s           *s_dvlb;
static shaderProgram_s   s_prog;
static C3D_AttrInfo      s_attr;
static C3D_BufInfo       s_buf[2];
static gpu_vtx_t        *s_vbo[2];
static unsigned          s_vbo_cur;
static uint16_t         *s_ibo;

/* Tile cache state */
static uint32_t s_ht_key[HT_SIZE];
static uint16_t s_ht_slot[HT_SIZE];
static uint32_t s_slot_key[ATLAS_SLOTS];
static uint32_t s_slot_gen[ATLAS_SLOTS];
static uint32_t s_slot_frame[ATLAS_SLOTS];
static uint8_t  s_slot_opaque[ATLAS_SLOTS];
static uint16_t s_vram_gen[64];
static uint16_t s_cgram_gen[16];
static uint64_t s_pend_vram_dirty;
static uint16_t s_pend_cgram_dirty;
static uint32_t s_frame_id = 1;
static unsigned s_clock_hand;

/* Current VBO batch state */
static int s_quad_pos;
static int s_batch_q0;

typedef enum {
    TEV_NONE = 0,
    TEV_SOLID,
    TEV_TEX_PLAIN,
    TEV_TEX_ADD,
    TEV_TEX_ADD_HALF,
    TEV_TEX_SUB,
    TEV_TEX_SUB_HALF,
} tev_mode_t;

typedef enum {
    BLEND_NONE = 0,
    BLEND_OPAQUE,
    BLEND_ALPHA,
    BLEND_ADD_DST,
    BLEND_SUB_DST,
} blend_mode_t;

static tev_mode_t   s_cur_tev;
static blend_mode_t s_cur_blend;

/* ------------------------------------------------------------------ */
/* Color helpers (matching ppu.c BGR555 color math)                    */
/* ------------------------------------------------------------------ */

#define SPREAD(c) (((c) & 0x1Fu) | (((c) & 0x3E0u) << 5) | (((c) & 0x7C00u) << 10))
#define UNSPREAD(v) (uint16_t)(((v) & 0x1Fu) | (((v) >> 5) & 0x3E0u) | (((v) >> 10) & 0x7C00u))
#define FIELDS 0x01F07C1Fu
#define GUARD  0x02008020u

static inline uint16_t bgr555_blend(unsigned a, unsigned b, int sub, int half) {
    uint32_t A = SPREAD(a), B = SPREAD(b), r;
    if (!sub) {
        r = A + B;
        if (half) {
            r = (r >> 1) & FIELDS;
        } else {
            uint32_t ov = r & GUARD;
            r = (r | (ov - (ov >> 5))) & FIELDS;
        }
    } else {
        r = (A | GUARD) - B;
        uint32_t keep = r & GUARD;
        r &= keep - (keep >> 5);
        r &= FIELDS;
        if (half) r = (r >> 1) & FIELDS;
    }
    return UNSPREAD(r);
}

static inline uint8_t expand5to8(unsigned v5) {
    v5 &= 31u;
    return (uint8_t)((v5 << 3) | (v5 >> 2));
}

static inline uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static inline uint32_t bgr555_to_rgba8(unsigned c, uint8_t a) {
    return pack_rgba(expand5to8(c), expand5to8(c >> 5), expand5to8(c >> 10), a);
}

/* ------------------------------------------------------------------ */
/* Tile cache & Morton GPU_RGBA5551 decoder                            */
/* ------------------------------------------------------------------ */

static inline uint32_t key_hash(uint32_t k) {
    k ^= k >> 16;
    k *= 0x7FEB352Du;
    k ^= k >> 15;
    return k;
}

static inline uint32_t make_tile_key(unsigned vram_word_addr, int bpp, unsigned pal_base) {
    return 0x80000000u |
           ((uint32_t)(bpp == 4 ? 1u : 0u) << 22) |
           (((uint32_t)(pal_base >> 2) & 0x3Fu) << 16) |
           (uint32_t)(vram_word_addr & 0x7FFFu);
}

void gpu_ppu_invalidate(void) {
    memset(s_ht_slot, 0xFF, sizeof s_ht_slot);
    memset(s_slot_key, 0, sizeof s_slot_key);
    memset(s_slot_gen, 0, sizeof s_slot_gen);
    memset(s_slot_frame, 0, sizeof s_slot_frame);
    memset(s_slot_opaque, 0, sizeof s_slot_opaque);
    for (int i = 0; i < 64; i++) s_vram_gen[i] = 1;
    for (int i = 0; i < 16; i++) s_cgram_gen[i] = 1;
    s_pend_vram_dirty = 0;
    s_pend_cgram_dirty = 0;
    s_clock_hand = 0;
}

void gpu_ppu_note_dirty(uint64_t vram_dirty_blocks, uint16_t cgram_dirty_pals) {
    s_pend_vram_dirty |= vram_dirty_blocks;
    s_pend_cgram_dirty |= cgram_dirty_pals;
}

static void ht_remove(uint32_t key) {
    unsigned idx = key_hash(key) & HT_MASK;
    for (unsigned probe = 0; probe < HT_SIZE && s_ht_slot[idx] != 0xFFFFu; probe++) {
        if (s_ht_key[idx] == key) {
            unsigned hole = idx;
            for (unsigned step = 0; step < HT_SIZE; step++) {
                idx = (idx + 1u) & HT_MASK;
                if (s_ht_slot[idx] == 0xFFFFu) break;
                unsigned nat = key_hash(s_ht_key[idx]) & HT_MASK;
                if (((idx - hole) & HT_MASK) >= ((idx - nat) & HT_MASK)) {
                    s_ht_key[hole] = s_ht_key[idx];
                    s_ht_slot[hole] = s_ht_slot[idx];
                    hole = idx;
                }
            }
            s_ht_slot[hole] = 0xFFFFu;
            return;
        }
        idx = (idx + 1u) & HT_MASK;
    }
}

static void bump_dirty_gens(uint64_t vram_dirty, uint16_t cgram_dirty) {
    bool wrapped = false;
    while (vram_dirty) {
        unsigned b = (unsigned)__builtin_ctzll(vram_dirty);
        vram_dirty &= vram_dirty - 1u;
        if (++s_vram_gen[b] == 0) wrapped = true;
    }
    while (cgram_dirty) {
        unsigned p = (unsigned)__builtin_ctz(cgram_dirty);
        cgram_dirty &= (uint16_t)(cgram_dirty - 1u);
        if (++s_cgram_gen[p] == 0) wrapped = true;
    }
    if (wrapped) gpu_ppu_invalidate();
}

/* Decodes one 8x8 2bpp/4bpp SNES character into its 128-byte Morton-ordered
 * GPU_RGBA5551 block in linear FCRAM and flushes that 128-byte cache range. */
static void decode_atlas_tile(unsigned slot, const uint16_t *vram16, unsigned base,
                              int bpp, const uint16_t *cgram, unsigned pal_base) {
    static const uint8_t k_my32[8] = { 0, 1, 4, 5, 16, 17, 20, 21 };
    unsigned or_all = 0;

    if (bpp == 4) {
        for (unsigned r = 0; r < 8; r++)
            or_all |= vram16[(base + r) & 0x7FFFu] | vram16[(base + r + 8u) & 0x7FFFu];
        if (!or_all) {
            s_slot_opaque[slot] = 0;
            return;
        }
        uint16_t pal[16];
        pal[0] = 0;
        for (unsigned i = 1; i < 16; i++) {
            unsigned c = cgram[(pal_base + i) & 0xFFu];
            pal[i] = (uint16_t)(((c & 0x001Fu) << 11) |
                                ((c & 0x03E0u) << 1)  |
                                ((c & 0x7C00u) >> 9)  | 1u);
        }
        uint32_t *blk32 = (uint32_t *)s_atlas.data + (size_t)slot * 32u;
        for (unsigned r = 0; r < 8; r++) {
            unsigned w0 = vram16[(base + r) & 0x7FFFu];
            unsigned w1 = vram16[(base + r + 8u) & 0x7FFFu];
            uint32_t row = s_p2_nibble[w0 & 0xFFu] |
                           (s_p2_nibble[w0 >> 8] << 1) |
                           (s_p2_nibble[w1 & 0xFFu] << 2) |
                           (s_p2_nibble[w1 >> 8] << 3);
            unsigned my = k_my32[r];
            blk32[my +  0] = (uint32_t)pal[(row >>  0) & 15u] | ((uint32_t)pal[(row >>  4) & 15u] << 16);
            blk32[my +  2] = (uint32_t)pal[(row >>  8) & 15u] | ((uint32_t)pal[(row >> 12) & 15u] << 16);
            blk32[my +  8] = (uint32_t)pal[(row >> 16) & 15u] | ((uint32_t)pal[(row >> 20) & 15u] << 16);
            blk32[my + 10] = (uint32_t)pal[(row >> 24) & 15u] | ((uint32_t)pal[(row >> 28) & 15u] << 16);
        }
        s_slot_opaque[slot] = 1;
    } else {
        for (unsigned r = 0; r < 8; r++)
            or_all |= vram16[(base + r) & 0x7FFFu];
        if (!or_all) {
            s_slot_opaque[slot] = 0;
            return;
        }
        uint16_t pal[4];
        pal[0] = 0;
        for (unsigned i = 1; i < 4; i++) {
            unsigned c = cgram[(pal_base + i) & 0xFFu];
            pal[i] = (uint16_t)(((c & 0x001Fu) << 11) |
                                ((c & 0x03E0u) << 1)  |
                                ((c & 0x7C00u) >> 9)  | 1u);
        }
        uint32_t *blk32 = (uint32_t *)s_atlas.data + (size_t)slot * 32u;
        for (unsigned r = 0; r < 8; r++) {
            unsigned w0 = vram16[(base + r) & 0x7FFFu];
            uint32_t row = s_p2_nibble[w0 & 0xFFu] | (s_p2_nibble[w0 >> 8] << 1);
            unsigned my = k_my32[r];
            blk32[my +  0] = (uint32_t)pal[(row >>  0) & 3u] | ((uint32_t)pal[(row >>  4) & 3u] << 16);
            blk32[my +  2] = (uint32_t)pal[(row >>  8) & 3u] | ((uint32_t)pal[(row >> 12) & 3u] << 16);
            blk32[my +  8] = (uint32_t)pal[(row >> 16) & 3u] | ((uint32_t)pal[(row >> 20) & 3u] << 16);
            blk32[my + 10] = (uint32_t)pal[(row >> 24) & 3u] | ((uint32_t)pal[(row >> 28) & 3u] << 16);
        }
        s_slot_opaque[slot] = 1;
    }
}

/* Returns atlas slot 0..4095, or -1 if the 8x8 tile is 100% transparent. */
static int get_cached_tile(const uint16_t *vram16, unsigned vram_word_addr, int bpp,
                           const uint16_t *cgram, unsigned pal_base) {
    vram_word_addr &= 0x7FFFu;
    uint32_t key = make_tile_key(vram_word_addr, bpp, pal_base);
    uint32_t cur_gen = ((uint32_t)s_vram_gen[vram_word_addr >> 9] << 16) |
                       (uint32_t)s_cgram_gen[(pal_base >> 4) & 15u];

    unsigned idx = key_hash(key) & HT_MASK;
    for (unsigned probe = 0; probe < HT_SIZE && s_ht_slot[idx] != 0xFFFFu; probe++) {
        if (s_ht_key[idx] == key) {
            unsigned slot = s_ht_slot[idx];
            if (s_slot_gen[slot] != cur_gen) {
                if (s_slot_frame[slot] != s_frame_id) {
                    decode_atlas_tile(slot, vram16, vram_word_addr, bpp, cgram, pal_base);
                    s_slot_gen[slot] = cur_gen;
                }
            }
            s_slot_frame[slot] = s_frame_id;
            return s_slot_opaque[slot] ? (int)slot : -1;
        }
        idx = (idx + 1u) & HT_MASK;
    }

    /* Allocate a slot not referenced earlier in this frame. */
    unsigned slot = ATLAS_SLOTS;
    for (unsigned step = 0; step < ATLAS_SLOTS; step++) {
        unsigned cand = (s_clock_hand + step) & (ATLAS_SLOTS - 1u);
        if (s_slot_frame[cand] != s_frame_id) {
            slot = cand;
            s_clock_hand = (cand + 1u) & (ATLAS_SLOTS - 1u);
            break;
        }
    }
    if (slot == ATLAS_SLOTS) return -1;

    if (s_slot_key[slot] != 0) ht_remove(s_slot_key[slot]);

    unsigned ins = key_hash(key) & HT_MASK;
    unsigned probes = 0;
    while (s_ht_slot[ins] != 0xFFFFu && probes < HT_SIZE) {
        ins = (ins + 1u) & HT_MASK;
        probes++;
    }
    if (probes >= HT_SIZE) return -1;
    s_ht_key[ins] = key;
    s_ht_slot[ins] = (uint16_t)slot;

    s_slot_key[slot] = key;
    s_slot_gen[slot] = cur_gen;
    s_slot_frame[slot] = s_frame_id;
    decode_atlas_tile(slot, vram16, vram_word_addr, bpp, cgram, pal_base);
    return s_slot_opaque[slot] ? (int)slot : -1;
}

/* ------------------------------------------------------------------ */
/* VBO quad batcher & GPU state                                        */
/* ------------------------------------------------------------------ */

static void flush_batch(void) {
    int n = s_quad_pos - s_batch_q0;
    if (n <= 0) return;
    if (__builtin_expect(C3D_GetCmdBufUsage() > 0.90f, 0)) {
        s_batch_q0 = s_quad_pos;
        return;
    }
    C3D_DrawElements(GPU_TRIANGLES, n * 6, C3D_UNSIGNED_SHORT, s_ibo + s_batch_q0 * 6);
    s_batch_q0 = s_quad_pos;
}

static void set_tev_mode(tev_mode_t mode) {
    if (s_cur_tev == mode) return;
    flush_batch();
    s_cur_tev = mode;

    C3D_TexEnv *e0 = C3D_GetTexEnv(0);
    C3D_TexEnv *e1 = C3D_GetTexEnv(1);
    C3D_TexEnvInit(e0);
    C3D_TexEnvInit(e1);

    if (mode == TEV_SOLID) {
        C3D_TexEnvSrc(e0, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
        C3D_TexEnvFunc(e0, C3D_Both, GPU_REPLACE);
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        return;
    }

    C3D_AlphaTest(true, GPU_GREATER, 0);
    if (mode == TEV_TEX_PLAIN) {
        C3D_TexEnvSrc(e0, C3D_Both, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(e0, C3D_Both, GPU_REPLACE);
        return;
    }

    bool sub = (mode == TEV_TEX_SUB || mode == TEV_TEX_SUB_HALF);
    bool half = (mode == TEV_TEX_ADD_HALF || mode == TEV_TEX_SUB_HALF);
    C3D_TexEnvSrc(e0, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
    C3D_TexEnvFunc(e0, C3D_RGB, sub ? GPU_SUBTRACT : GPU_ADD);
    C3D_TexEnvSrc(e0, C3D_Alpha, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(e0, C3D_Alpha, GPU_REPLACE);

    if (half) {
        C3D_TexEnvSrc(e1, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, 0);
        C3D_TexEnvFunc(e1, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvColor(e1, 0xFF808080u);
        C3D_TexEnvSrc(e1, C3D_Alpha, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(e1, C3D_Alpha, GPU_REPLACE);
    }
}

static void set_blend_mode(blend_mode_t mode) {
    if (s_cur_blend == mode) return;
    flush_batch();
    s_cur_blend = mode;
    switch (mode) {
    case BLEND_OPAQUE:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        break;
    case BLEND_ALPHA:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case BLEND_ADD_DST:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_ONE, GPU_ONE, GPU_ONE, GPU_ZERO);
        break;
    case BLEND_SUB_DST:
        C3D_AlphaBlend(GPU_BLEND_SUBTRACT, GPU_BLEND_ADD,
                       GPU_ONE, GPU_ONE, GPU_ONE, GPU_ZERO);
        break;
    default:
        break;
    }
}

static bool set_band_scissor(int x0, int x1, int r0, int r1) {
    flush_batch();
    if (x0 < 0) x0 = 0;
    if (x1 > FB_W) x1 = FB_W;
    if (r0 < 0) r0 = 0;
    if (r1 > FB_H) r1 = FB_H;
    if (x0 >= x1 || r0 >= r1)
        return false;
    /* Offscreen 512x256 target: scene y in [r0, r1) maps to hardware
     * viewport y in [FB_H - r1, FB_H - r0). Never pass 0,0,0,0 to
     * C3D_SetScissor (citro3d writes right-1 / bottom-1, underflowing 0). */
    C3D_SetScissor(GPU_SCISSOR_NORMAL,
                   (u32)x0, (u32)(FB_H - r1),
                   (u32)x1, (u32)(FB_H - r0));
    return true;
}

static inline void emit_quad(int x0, int y0, int x1, int y1, int z,
                             int u0, int v0, int u1, int v1, uint32_t rgba) {
    if (__builtin_expect(s_quad_pos >= MAX_QUADS, 0)) return;
    gpu_vtx_t *v = s_vbo[s_vbo_cur] + s_quad_pos * 4;
    s_quad_pos++;

    uint8_t r = (uint8_t)rgba;
    uint8_t g = (uint8_t)(rgba >> 8);
    uint8_t b = (uint8_t)(rgba >> 16);
    uint8_t a = (uint8_t)(rgba >> 24);

    v[0].x = (int16_t)x0; v[0].y = (int16_t)y0; v[0].z = (int16_t)z; v[0].w = 1;
    v[0].u = (int16_t)u0; v[0].v = (int16_t)v0;
    v[0].r = r; v[0].g = g; v[0].b = b; v[0].a = a;

    v[1].x = (int16_t)x1; v[1].y = (int16_t)y0; v[1].z = (int16_t)z; v[1].w = 1;
    v[1].u = (int16_t)u1; v[1].v = (int16_t)v0;
    v[1].r = r; v[1].g = g; v[1].b = b; v[1].a = a;

    v[2].x = (int16_t)x0; v[2].y = (int16_t)y1; v[2].z = (int16_t)z; v[2].w = 1;
    v[2].u = (int16_t)u0; v[2].v = (int16_t)v1;
    v[2].r = r; v[2].g = g; v[2].b = b; v[2].a = a;

    v[3].x = (int16_t)x1; v[3].y = (int16_t)y1; v[3].z = (int16_t)z; v[3].w = 1;
    v[3].u = (int16_t)u1; v[3].v = (int16_t)v1;
    v[3].r = r; v[3].g = g; v[3].b = b; v[3].a = a;
}

static inline void emit_tile8(int x, int y, int z, int slot, int hflip, int vflip, uint32_t rgba) {
    int px = (slot & (ATLAS_COLS - 1)) << 3;
    int py = (slot >> 6) << 3;
    int u0 = hflip ? (px + 8) : px;
    int u1 = hflip ? px : (px + 8);
    int vt = ATLAS_H - py;
    int vb = ATLAS_H - py - 8;
    int v0 = vflip ? vb : vt;
    int v1 = vflip ? vt : vb;
    emit_quad(x, y, x + 8, y + 8, z, u0, v0, u1, v1, rgba);
}

/* ------------------------------------------------------------------ */
/* Window mask evaluation (exact match with ppu.c, normal + widescreen)*/
/* ------------------------------------------------------------------ */

#define WIN_MAX_W   (256 + 2 * SNES_WS_MAX)   /* 384 */
#define WIN_WORDS   (WIN_MAX_W / 32)          /* 12 */

typedef struct {
    int n;
    int x0[4], x1[4];   /* screen coords [0..width) on s_fb_target */
} hspan_list_t;

static void fill_bits(uint32_t *m, int nwords, int b0, int b1) {
    memset(m, 0, (size_t)nwords * sizeof *m);
    if (b0 > b1) return;
    int w0 = b0 >> 5, w1 = b1 >> 5;
    if (w0 == w1) {
        m[w0] = (~0u << (b0 & 31)) & (~0u >> (31 - (b1 & 31)));
        return;
    }
    m[w0] = ~0u << (b0 & 31);
    for (int i = w0 + 1; i < w1; i++) m[i] = ~0u;
    m[w1] = ~0u >> (31 - (b1 & 31));
}

static void win_range_fb(uint32_t m[WIN_WORDS], unsigned lo, unsigned hi, int pad, int extend) {
    if (lo > hi) {
        memset(m, 0, WIN_WORDS * sizeof *m);
        return;
    }
    int xlo, xhi, width = 256 + 2 * pad;
    if (pad > 0) {
        xlo = (extend && lo <= 8u) ? -pad : (int)lo;
        xhi = (extend && hi >= 247u) ? (255 + pad) : (int)hi;
    } else {
        if (lo >= 256u) {
            memset(m, 0, WIN_WORDS * sizeof *m);
            return;
        }
        xlo = (int)lo;
        xhi = hi >= 256u ? 255 : (int)hi;
    }
    int b0 = xlo + pad, b1 = xhi + pad;
    if (b0 < 0) b0 = 0;
    if (b1 >= width) b1 = width - 1;
    if (b0 > b1) {
        memset(m, 0, WIN_WORDS * sizeof *m);
        return;
    }
    fill_bits(m, WIN_WORDS, b0, b1);
}

/* Computes the 6 per-layer window disable bitmasks (1 = disabled/inside)
 * over framebuffer x in [0, 256 + 2*pad). */
static uint8_t compute_band_win_masks(const snes_gpu_band_t *b, int pad,
                                      uint32_t out_mask[6][WIN_WORDS]) {
    uint32_t w1[2][WIN_WORDS], w2[2][WIN_WORDS];
    unsigned sel[6], logic[6];
    uint8_t any = 0;

    sel[0] = b->w12sel & 15u;   sel[1] = b->w12sel >> 4;
    sel[2] = b->w34sel & 15u;   sel[3] = b->w34sel >> 4;
    sel[4] = b->wobjsel & 15u;  sel[5] = b->wobjsel >> 4;
    for (int l = 0; l < 4; l++) logic[l] = (b->wbglog >> (2 * l)) & 3u;
    logic[4] = b->wobjlog & 3u;
    logic[5] = (b->wobjlog >> 2) & 3u;

    win_range_fb(w1[0], b->wh[0], b->wh[1], pad, 0);
    win_range_fb(w1[1], b->wh[0], b->wh[1], pad, pad > 0 ? 1 : 0);
    win_range_fb(w2[0], b->wh[2], b->wh[3], pad, 0);
    win_range_fb(w2[1], b->wh[2], b->wh[3], pad, pad > 0 ? 1 : 0);

    for (int l = 0; l < 6; l++) {
        unsigned s = sel[l];
        if (!(s & 0x0Au)) {
            memset(out_mask[l], 0, WIN_WORDS * sizeof(uint32_t));
            continue;
        }
        uint32_t ia = (s & 1u) ? ~0u : 0u;
        uint32_t ib = (s & 4u) ? ~0u : 0u;
        const uint32_t *a = w1[(s & 1u) != 0];
        const uint32_t *bb = w2[(s & 4u) != 0];
        uint32_t acc = 0;
        for (int i = 0; i < WIN_WORDS; i++) {
            uint32_t va = a[i] ^ ia, vb = bb[i] ^ ib, r;
            if (!(s & 2u)) r = vb;
            else if (!(s & 8u)) r = va;
            else switch (logic[l]) {
                case 0:  r = va | vb; break;
                case 1:  r = va & vb; break;
                case 2:  r = va ^ vb; break;
                default: r = ~(va ^ vb); break;
            }
            out_mask[l][i] = r;
            acc |= r;
        }
        if (acc) any |= (uint8_t)(1u << l);
    }
    return any;
}

static inline int mask_bit(const uint32_t *m, int x) {
    return (int)((m[x >> 5] >> (x & 31)) & 1u);
}

/* Extracts contiguous intervals in [x_lo, x_hi) where mask bit == want_bit. */
static void extract_spans(const uint32_t *mask, int x_lo, int x_hi, int want_bit,
                          hspan_list_t *out) {
    out->n = 0;
    if (!mask) {
        if (want_bit == 0 && x_lo < x_hi) {
            out->x0[0] = x_lo;
            out->x1[0] = x_hi;
            out->n = 1;
        }
        return;
    }
    int x = x_lo;
    while (x < x_hi && out->n < 4) {
        while (x < x_hi && mask_bit(mask, x) != want_bit) x++;
        if (x >= x_hi) break;
        int start = x;
        while (x < x_hi && mask_bit(mask, x) == want_bit) x++;
        out->x0[out->n] = start;
        out->x1[out->n] = x;
        out->n++;
    }
}

/* ------------------------------------------------------------------ */
/* Init / Fini                                                         */
/* ------------------------------------------------------------------ */

static void build_static_tables(void) {
    static bool built = false;
    if (built) return;
    for (int c = 0; c < 3; c++) {
        int n = 0;
        while (k_prio_lists[c][n] != 0xFF) n++;
        for (int i = 0; i < n; i++) {
            uint8_t e = k_prio_lists[c][i];
            s_ztab[c][e >> 4][e & 15] = (uint8_t)(n - i);
        }
    }
    for (unsigned b = 0; b < 256; b++) {
        uint32_t v = 0;
        for (unsigned tx = 0; tx < 8; tx++) {
            if (b & (0x80u >> tx)) v |= 1u << (tx * 4u);
        }
        s_p2_nibble[b] = v;
    }
    built = true;
}

bool gpu_ppu_init(void) {
    build_static_tables();
    gpu_ppu_invalidate();

    /* 32-bit GPU_RGBA8 pairs natively with 32-bit GPU_RB_DEPTH24_STENCIL8 on
     * real PICA200 hardware (matching C2D_CreateScreenTarget) and avoids
     * 16-bit GX_MemoryFill clear-color truncation on forced-blank frames.
     * Target 0 is left/2D; target 1 is right-eye for stereoscopic 3D. */
    for (int e = 0; e < 2; e++) {
        s_fb_tex_ok[e] = C3D_TexInitVRAM(&s_fb_tex[e], FB_W, FB_H, GPU_RGBA8);
        if (!s_fb_tex_ok[e]) {
            if (e == 0) {
                dbg_log("[gpu_ppu] VRAM target tex alloc failed");
                return false;
            }
            dbg_log("[gpu_ppu] right-eye VRAM tex unavailable; GPU 3D disabled");
            break;
        }
        C3D_TexSetFilter(&s_fb_tex[e], GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&s_fb_tex[e], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        s_fb_target[e] = C3D_RenderTargetCreateFromTex(&s_fb_tex[e], GPU_TEXFACE_2D, 0,
                                                       GPU_RB_DEPTH24_STENCIL8);
        if (!s_fb_target[e]) {
            if (e == 0) {
                dbg_log("[gpu_ppu] render target create failed");
                gpu_ppu_fini();
                return false;
            }
            C3D_TexDelete(&s_fb_tex[e]);
            s_fb_tex_ok[e] = false;
            dbg_log("[gpu_ppu] right-eye target unavailable; GPU 3D disabled");
            break;
        }
    }

    s_atlas_ok = C3D_TexInit(&s_atlas, ATLAS_W, ATLAS_H, GPU_RGBA5551);
    if (!s_atlas_ok) {
        dbg_log("[gpu_ppu] atlas alloc failed");
        gpu_ppu_fini();
        return false;
    }
    C3D_TexSetFilter(&s_atlas, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_atlas, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    memset(s_atlas.data, 0, s_atlas.size);
    GSPGPU_FlushDataCache(s_atlas.data, s_atlas.size);

    s_vbo[0] = (gpu_vtx_t *)linearAlloc(MAX_VERTS * sizeof(gpu_vtx_t));
    s_vbo[1] = (gpu_vtx_t *)linearAlloc(MAX_VERTS * sizeof(gpu_vtx_t));
    s_ibo = (uint16_t *)linearAlloc(MAX_QUADS * 6 * sizeof(uint16_t));
    if (!s_vbo[0] || !s_vbo[1] || !s_ibo) {
        dbg_log("[gpu_ppu] VBO/IBO alloc failed");
        gpu_ppu_fini();
        return false;
    }
    s_vbo_cur = 0;
    for (int q = 0; q < MAX_QUADS; q++) {
        uint16_t b = (uint16_t)(q * 4);
        s_ibo[q * 6 + 0] = (uint16_t)(b + 0);
        s_ibo[q * 6 + 1] = (uint16_t)(b + 1);
        s_ibo[q * 6 + 2] = (uint16_t)(b + 2);
        s_ibo[q * 6 + 3] = (uint16_t)(b + 2);
        s_ibo[q * 6 + 4] = (uint16_t)(b + 1);
        s_ibo[q * 6 + 5] = (uint16_t)(b + 3);
    }
    GSPGPU_FlushDataCache(s_ibo, MAX_QUADS * 6 * sizeof(uint16_t));

    s_dvlb = DVLB_ParseFile((u32 *)k_gpu_ppu_shbin, sizeof k_gpu_ppu_shbin);
    if (!s_dvlb) {
        dbg_log("[gpu_ppu] DVLB_ParseFile failed");
        gpu_ppu_fini();
        return false;
    }
    shaderProgramInit(&s_prog);
    shaderProgramSetVsh(&s_prog, &s_dvlb->DVLE[0]);

    /* Exact 8 + 4 + 4 = 16-byte vertex layout matching sizeof(gpu_vtx_t)
     * with 4-byte aligned attributes and zero implicit padding bytes. */
    AttrInfo_Init(&s_attr);
    AttrInfo_AddLoader(&s_attr, 0, GPU_SHORT, 4);
    AttrInfo_AddLoader(&s_attr, 1, GPU_SHORT, 2);
    AttrInfo_AddLoader(&s_attr, 2, GPU_UNSIGNED_BYTE, 4);

    for (int i = 0; i < 2; i++) {
        BufInfo_Init(&s_buf[i]);
        BufInfo_Add(&s_buf[i], s_vbo[i], sizeof(gpu_vtx_t), 3, 0x210);
    }

    s_ready = true;
    dbg_log("[gpu_ppu] PICA200 hardware renderer ready (atlas %dx%d RGBA5551)", ATLAS_W, ATLAS_H);
    return true;
}

void gpu_ppu_fini(void) {
    s_ready = false;
    if (s_dvlb) {
        shaderProgramFree(&s_prog);
        DVLB_Free(s_dvlb);
        s_dvlb = NULL;
    }
    if (s_ibo) { linearFree(s_ibo); s_ibo = NULL; }
    for (int i = 0; i < 2; i++) {
        if (s_vbo[i]) { linearFree(s_vbo[i]); s_vbo[i] = NULL; }
    }
    if (s_atlas_ok) { C3D_TexDelete(&s_atlas); s_atlas_ok = false; }
    for (int e = 0; e < 2; e++) {
        if (s_fb_target[e]) { C3D_RenderTargetDelete(s_fb_target[e]); s_fb_target[e] = NULL; }
        if (s_fb_tex_ok[e]) { C3D_TexDelete(&s_fb_tex[e]); s_fb_tex_ok[e] = false; }
    }
}

bool gpu_ppu_stereo_ready(void) {
    return s_ready && s_fb_target[1] != NULL;
}

C3D_Tex *gpu_ppu_tex_eye(int eye) {
    if (!s_ready) return NULL;
    if (eye == 1 && s_fb_target[1]) return &s_fb_tex[1];
    return &s_fb_tex[0];
}

C3D_Tex *gpu_ppu_tex(void) {
    return gpu_ppu_tex_eye(0);
}

/* ------------------------------------------------------------------ */
/* Capability check                                                    */
/* ------------------------------------------------------------------ */

static bool band_can_gpu(const snes_gpu_band_t *b) {
    if ((b->inidisp & 0x80u) || (b->inidisp & 0x0Fu) == 0) return true;
    unsigned mode = b->bgmode & 7u;
    if (mode != 0u && mode != 1u) return false;
    if (b->cgwsel & 1u) return false;

    unsigned clip_sel = (b->cgwsel >> 6) & 3u;
    unsigned math_sel = (b->cgwsel >> 4) & 3u;
    unsigned math_layers = b->cgadsub & 0x3Fu;
    bool do_math = (math_layers != 0u) && (math_sel != 3u);
    bool use_sub = ((b->cgwsel >> 1) & 1u) != 0;
    bool half = ((b->cgadsub >> 6) & 1u) != 0;

    if ((clip_sel == 1u || clip_sel == 2u) && do_math && math_sel != clip_sel)
        return false;
    if (!do_math) return true;
    if ((math_sel == 1u || math_sel == 2u) && clip_sel != math_sel)
        return false;
    if (!use_sub) return true;

    /* Sub-screen color math cases that compose identically in a single pass: */
    unsigned present = (mode == 0u) ? 0x1Fu : 0x17u;
    unsigned tm = b->tm & present;
    unsigned ts = b->ts & present;
    if (ts == 0u) return true; /* empty sub-screen falls back to fixed_color with half=0 */
    if (half) return false;

    /* Case 1 (In-game X menu / sprite glows): OBJ pal 4..7 blends over the
     * exact same BG stack already drawn to the main screen. */
    if ((math_layers & 0x1Fu) == 0x10u && ts == (tm & 0x0Fu) &&
        (b->tsw & ts) == (b->tmw & ts))
        return true;

    /* Case 2 (File select): Mode 1 BG2 blends over sub-screen BG3 while BG3
     * is also enabled as the back-most layer on the main screen. */
    if (mode == 1u && ts == 0x04u && (tm & 0x04u) != 0u && math_layers == 0x02u &&
        (((b->tsw ^ b->tmw) & 0x04u) == 0u || (b->w34sel & 0x0Au) == 0u))
        return true;

    return false;
}

bool gpu_ppu_can_render(const snes_t *s, const snes_gpu_frame_t *gf) {
    (void)s;
    if (!s_ready || !gf || !gf->can_gpu) return false;
    if (gf->vis_lines < 1 || gf->vis_lines > 240) return false;
    if (gf->nbands < 1 || gf->nbands > SNES_GPU_MAX_BANDS) return false;
    if (gf->ws_pad < 0 || gf->ws_pad > SNES_WS_MAX) return false;
    for (int i = 0; i < gf->nbands; i++) {
        if (!band_can_gpu(&gf->bands[i])) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Layer & Band Drawing                                                */
/* ------------------------------------------------------------------ */

static void draw_backdrop_strips(const uint16_t *backdrops, int r0, int r1, int width,
                                 bool math_back, uint16_t fixed_color, int sub_mode, int half) {
    set_tev_mode(TEV_SOLID);
    set_blend_mode(BLEND_OPAQUE);

    int r = r0;
    while (r < r1) {
        uint16_t raw = backdrops ? backdrops[r] : 0;
        int end = r + 1;
        while (end < r1 && (backdrops ? backdrops[end] : 0) == raw) end++;
        uint16_t col = math_back ? bgr555_blend(raw, fixed_color, sub_mode, half) : raw;
        emit_quad(0, r, width, end, 0, 0, 0, 0, 0, bgr555_to_rgba8(col, 255));
        r = end;
    }
}

static void draw_bg_layer(const snes_t *s, const snes_gpu_band_t *b, int bg, int bpp,
                          int cfg, int r0, int r1, int pad, const hspan_list_t *spans,
                          tev_mode_t tev, blend_mode_t blend, uint32_t tint_rgba,
                          int dx_prio1, int dx_prio2) {
    if (spans->n == 0) return;

    const uint16_t *vram16 = (const uint16_t *)snes_gpu_vram(s);
    const uint16_t *cgram  = snes_gpu_cgram(s);
    const unsigned mode    = b->bgmode & 7u;
    const int tile16       = (b->bgmode >> (4 + bg)) & 1;
    const int tsh          = tile16 ? 4 : 3;
    const int tsz          = 1 << tsh;
    const unsigned tmask   = (unsigned)tsz - 1u;
    const unsigned chr_base = ((unsigned)(b->bgnba[bg >> 1] >> ((bg & 1) * 4)) & 0x0Fu) << 12;
    const unsigned wpc     = (unsigned)bpp * 4u;
    const unsigned pal_mode_base = (mode == 0u) ? (unsigned)bg * 32u : 0u;
    const unsigned sc      = b->bgsc[bg];
    const unsigned sc_x_mask = (sc & 1u) ? 32u : 0u;
    const unsigned hs      = b->hofs[bg];
    const unsigned vs      = b->vofs[bg];
    const uint8_t *zt      = s_ztab[cfg][bg];
    const int dx_min       = dx_prio1 < dx_prio2 ? dx_prio1 : dx_prio2;
    const int dx_max       = dx_prio1 > dx_prio2 ? dx_prio1 : dx_prio2;
    const int full_w       = 256 + 2 * pad;

    int16_t ws_tc0 = 0;
    uint64_t ws_have = 0;
    const uint32_t *ws_clear = NULL;
    const uint16_t (*ws_entries)[32] = NULL;
    int ws_mode = (pad > 0 && bg < 3)
        ? snes_gpu_ws_layer(s, bg, &ws_tc0, &ws_have, &ws_clear, &ws_entries)
        : 0;

    set_tev_mode(tev);
    set_blend_mode(blend);

    /* Visible SNES x range for this BG layer: non-extended layers (e.g. HUD
     * or dialog BG3 during widescreen field scenes) stay within [0, 256),
     * shifted cleanly by stereo offset when 3D is active. */
    int layer_x0_fb = (pad > 0 && ws_mode == 0) ? (pad + dx_min) : 0;
    int layer_x1_fb = (pad > 0 && ws_mode == 0) ? (pad + 256 + dx_max) : full_w;
    if (layer_x0_fb < 0) layer_x0_fb = 0;
    if (layer_x1_fb > full_w) layer_x1_fb = full_w;

    for (int sp = 0; sp < spans->n; sp++) {
        int sx0_fb = spans->x0[sp] > layer_x0_fb ? spans->x0[sp] : layer_x0_fb;
        int sx1_fb = spans->x1[sp] < layer_x1_fb ? spans->x1[sp] : layer_x1_fb;
        if (sx0_fb >= sx1_fb) continue;

        if (!set_band_scissor(sx0_fb, sx1_fb, r0, r1)) continue;

        int x_snes_lo = sx0_fb - pad - dx_max;
        int x_snes_hi = sx1_fb - pad - dx_min;

        /* Framebuffer row r corresponds to SNES visible line y = r + 1,
         * which samples BG vertical coordinate sy = (r + 1) + vs. */
        unsigned sy0 = (unsigned)(r0 + 1) + vs;
        int y_fb_first = r0 - (int)(sy0 & tmask);
        unsigned ty_first = sy0 >> tsh;

        unsigned bx0 = (unsigned)(x_snes_lo + (int)(hs & 0x3FFu));
        int x_snes_first = x_snes_lo - (int)(bx0 & tmask);

        for (int y_fb = y_fb_first, ty_step = 0; y_fb < r1; y_fb += tsz, ty_step++) {
            unsigned ty = ty_first + (unsigned)ty_step;
            unsigned map_row_base = ((sc & 0xFCu) << 8) + ((ty & 31u) << 5) +
                                    (((ty & 32u) && (sc & 2u)) ? ((sc & 1u) ? 0x800u : 0x400u) : 0u);

            for (int x_snes = x_snes_first; x_snes < x_snes_hi; x_snes += tsz) {
                if (pad > 0 && ws_mode == 0 && (x_snes + tsz <= 0 || x_snes >= 256))
                    continue;
                uint16_t e;
                if (pad > 0 && !tile16 && ws_mode == 1 && (x_snes < 8 || x_snes >= 248)) {
                    int tcol = (x_snes + (int)(hs & 0x3FFu)) >> 3;
                    int kk = tcol - (int)ws_tc0;
                    if (ws_entries && kk >= 0 && kk < 64 && ((ws_have >> kk) & 1u)) {
                        unsigned row_idx = ty & 31u;
                        if (ws_clear && ((ws_clear[kk] >> row_idx) & 1u)) continue;
                        e = ws_entries[kk][row_idx];
                    } else if (x_snes + 8 <= 0 || x_snes >= 256) {
                        continue;
                    } else {
                        unsigned tx = ((unsigned)x_snes + hs) >> tsh;
                        e = vram16[(map_row_base + ((tx & 31u) | ((tx & sc_x_mask) << 5))) & 0x7FFFu];
                    }
                } else {
                    unsigned tx = ((unsigned)x_snes + hs) >> tsh;
                    e = vram16[(map_row_base + ((tx & 31u) | ((tx & sc_x_mask) << 5))) & 0x7FFFu];
                }

                unsigned ch    = e & 0x3FFu;
                unsigned ppp   = (e >> 10) & 7u;
                unsigned prv   = (e & 0x2000u) ? 2u : 1u;
                int      hflip = (e >> 14) & 1;
                int      vflip = (e >> 15) & 1;
                int      z     = (int)zt[prv];
                int      dx    = (prv == 2u) ? dx_prio2 : dx_prio1;
                unsigned pal_base = (bpp == 2) ? (pal_mode_base + ppp * 4u) : (ppp * 16u);
                int      xfb   = x_snes + pad + dx;

                if (!tile16) {
                    unsigned addr = (chr_base + ch * wpc) & 0x7FFFu;
                    int slot = get_cached_tile(vram16, addr, bpp, cgram, pal_base);
                    if (slot >= 0)
                        emit_tile8(xfb, y_fb, z, slot, hflip, vflip, tint_rgba);
                } else {
                    for (int sy_sub = 0; sy_sub < 2; sy_sub++) {
                        int sub_y = y_fb + sy_sub * 8;
                        if (sub_y + 8 <= r0 || sub_y >= r1) continue;
                        unsigned cy = (unsigned)(sy_sub ^ vflip);
                        for (int sx_sub = 0; sx_sub < 2; sx_sub++) {
                            int sub_x = xfb + sx_sub * 8;
                            if (sub_x + 8 <= sx0_fb || sub_x >= sx1_fb) continue;
                            unsigned cx = (unsigned)(sx_sub ^ hflip);
                            unsigned c = (ch + cx + (cy << 4)) & 0x3FFu;
                            unsigned addr = (chr_base + c * wpc) & 0x7FFFu;
                            int slot = get_cached_tile(vram16, addr, bpp, cgram, pal_base);
                            if (slot >= 0)
                                emit_tile8(sub_x, sub_y, z, slot, hflip, vflip, tint_rgba);
                        }
                    }
                }
            }
        }
    }
}

static void emit_sprite_instance(const uint16_t *vram16, const uint16_t *cgram,
                                 const uint8_t *e, int x_fb, int y_fb,
                                 unsigned w, unsigned h, unsigned name_base, unsigned ns_off,
                                 int z, int sx0_fb, int sx1_fb, int r0, int r1,
                                 tev_mode_t tev, blend_mode_t blend, uint32_t tint_rgba) {
    unsigned attr  = e[3];
    int      hflip = (attr & 0x40u) != 0;
    int      vflip = (attr & 0x80u) != 0;
    unsigned tw    = w >> 3;
    unsigned th    = h >> 3;
    unsigned base  = name_base + ((attr & 1u) ? ns_off : 0u);
    unsigned chrx  = e[2] & 15u;
    unsigned chry0 = (unsigned)e[2] >> 4;
    unsigned pal_base = 128u + ((attr >> 1) & 7u) * 16u;

    set_tev_mode(tev);
    set_blend_mode(blend);

    for (unsigned ty = 0; ty < th; ty++) {
        int sub_y = y_fb + (int)ty * 8;
        if (sub_y + 8 <= r0 || sub_y >= r1) continue;

        /* Non-square V-flip (16x32 and 32x64): each w x w half flips within itself. */
        unsigned my;
        if (!vflip) {
            my = ty;
        } else if (tw == th) {
            my = th - 1u - ty;
        } else if (ty < tw) {
            my = tw - 1u - ty;
        } else {
            my = 3u * tw - 1u - ty;
        }
        unsigned chry = ((chry0 + my) & 15u) << 4;

        for (unsigned tx = 0; tx < tw; tx++) {
            int sub_x = x_fb + (int)tx * 8;
            if (sub_x + 8 <= sx0_fb || sub_x >= sx1_fb) continue;
            unsigned mx = hflip ? (tw - 1u - tx) : tx;
            unsigned addr = (base + ((chry + ((chrx + mx) & 15u)) << 4)) & 0x7FF0u;
            int slot = get_cached_tile(vram16, addr, 4, cgram, pal_base);
            if (slot >= 0)
                emit_tile8(sub_x, sub_y, z, slot, hflip, vflip, tint_rgba);
        }
    }
}

static void draw_obj_layer(const snes_t *s, const snes_gpu_band_t *b, int cfg,
                           int r0, int r1, int pad, const hspan_list_t *spans,
                           tev_mode_t math_tev, blend_mode_t math_blend, uint32_t math_rgba,
                           const int obj_dx[5]) {
    if (spans->n == 0) return;

    const uint16_t *vram16 = (const uint16_t *)snes_gpu_vram(s);
    const uint16_t *cgram  = snes_gpu_cgram(s);
    const uint8_t  *oam    = snes_gpu_oam(s);
    const unsigned size_sel  = (unsigned)b->obsel >> 5;
    const unsigned name_base = ((unsigned)b->obsel & 7u) << 13;
    const unsigned ns_off    = ((((unsigned)b->obsel >> 3) & 3u) + 1u) << 12;
    const uint8_t *zt        = s_ztab[cfg][4];
    const int xmin = -pad - 4, xmax = 256 + pad + 4;

    for (int sp = 0; sp < spans->n; sp++) {
        int sx0_fb = spans->x0[sp];
        int sx1_fb = spans->x1[sp];
        if (sx0_fb >= sx1_fb) continue;

        if (!set_band_scissor(sx0_fb, sx1_fb, r0, r1)) continue;

        /* Walk OAM 0..127 front-to-back. Stencil == 0 + INCR on both dfail
         * and pass ensures lower OAM indices always win the sprite slot over
         * higher OAM indices even when the lower-OAM sprite has a lower
         * OBJ-vs-BG priority (true SNES sprite priority masking). */
        for (int n = 0; n < 128; n++) {
            const uint8_t *e = oam + n * 4;
            unsigned hi    = (unsigned)(oam[0x200 + (n >> 2)] >> ((n & 3) * 2)) & 3u;
            unsigned raw_x = (unsigned)e[0] | ((hi & 1u) << 8);
            unsigned raw_y = (unsigned)e[1];
            unsigned large = (hi >> 1) & 1u;
            unsigned w     = k_obj_w[size_sel][large];
            unsigned h     = k_obj_h[size_sel][large];

            int x_snes = (raw_x < (unsigned)xmax) ? (int)raw_x : (int)raw_x - 512;
            if (x_snes + (int)w <= xmin || x_snes >= xmax) continue;
            unsigned attr = e[3];
            unsigned pri  = ((attr >> 4) & 3u) + 1u;
            int x_fb = x_snes + pad + obj_dx[pri];
            if (x_fb + (int)w <= sx0_fb || x_fb >= sx1_fb) continue;

            int      z    = (int)zt[pri];
            bool     can_math = ((attr >> 1) & 7u) >= 4u;
            tev_mode_t   tev   = can_math ? math_tev   : TEV_TEX_PLAIN;
            blend_mode_t blend = can_math ? math_blend : BLEND_OPAQUE;
            uint32_t     rgba  = can_math ? math_rgba  : 0xFFFFFFFFu;

            /* Normal Y placement (OBJ Y=0 sits at framebuffer row 0). */
            int y0 = (int)raw_y;
            if (y0 < r1 && y0 + (int)h > r0) {
                emit_sprite_instance(vram16, cgram, e, x_fb, y0, w, h,
                                     name_base, ns_off, z, sx0_fb, sx1_fb, r0, r1,
                                     tev, blend, rgba);
            }
            /* 8-bit Y wrap across 256 (e.g. raw_y = 240..255 protruding from top). */
            if (raw_y + h > 256u) {
                int yw = (int)raw_y - 256;
                if (yw < r1 && yw + (int)h > r0) {
                    emit_sprite_instance(vram16, cgram, e, x_fb, yw, w, h,
                                         name_base, ns_off, z, sx0_fb, sx1_fb, r0, r1,
                                         tev, blend, rgba);
                }
            }
        }
    }
}

static void restore_c2d_state(void) {
    for (int stage = 0; stage < 4; stage++)
        C3D_TexEnvInit(C3D_GetTexEnv(stage));
    /* Unbind unit 0 so the next frame's C3D_TexBind(0, &s_atlas) always
     * marks unit 0 dirty and flushes PICA200's texture cache after tile updates. */
    C3D_TexBind(0, NULL);
    C3D_DepthMap(true, -1.0f, 0.0f);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_Prepare();
}

static inline int round_stereo_px(float v) {
    return (int)(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
}

void gpu_ppu_clear_targets(bool stereo) {
    if (!s_ready || !s_fb_target[0]) return;
    /* RGBA8 opaque black (0x000000FF) + depth 0 + stencil 0, queued at the
     * head of the GX queue before any P3D commands are emitted. */
    C3D_RenderTargetClear(s_fb_target[0], C3D_CLEAR_ALL, 0x000000FFu, 0);
    if (stereo && s_fb_target[1])
        C3D_RenderTargetClear(s_fb_target[1], C3D_CLEAR_ALL, 0x000000FFu, 0);
}

static void render_eye_pass(const snes_t *s, const snes_gpu_frame_t *gf,
                            C3D_RenderTarget *target, float eye_scale) {
    const int pad   = gf->ws_pad > 0 ? gf->ws_pad : 0;
    const int width = 256 + 2 * pad;
    const int lines = gf->vis_lines;
    const uint16_t *backdrops = snes_gpu_backdrops(s);

    C3D_FrameDrawOn(target);
    C3D_BindProgram(&s_prog);
    C3D_SetAttrInfo(&s_attr);
    C3D_SetBufInfo(&s_buf[s_vbo_cur]);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_POS_SCALE,
                  2.0f / (float)FB_W, -2.0f / (float)FB_H, -1.0f / 16.0f, 0.0f);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_POS_BIAS,
                  -1.0f, 1.0f, 0.0f, 1.0f);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_TC_CLR_SCALE,
                  1.0f / (float)ATLAS_W, 1.0f / (float)ATLAS_H, 1.0f / 255.0f, 0.0f);

    C3D_DepthMap(true, -1.0f, 0.0f);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_TexBind(0, &s_atlas);

    for (int stage = 2; stage < 6; stage++) {
        C3D_TexEnv *e = C3D_GetTexEnv(stage);
        C3D_TexEnvInit(e);
    }

    s_batch_q0  = s_quad_pos;
    s_cur_tev   = TEV_NONE;
    s_cur_blend = BLEND_NONE;

    /* Stereoscopic depth offsets (in SNES pixels; >0 recedes into screen,
     * <0 pops forward toward viewer; eye_scale = -slider left, +slider right):
     *   - BG1 stage (and co-planar BG2 sharing scroll): 0 (anchored at diorama plane)
     *   - Independent parallax BG2 / far BG3/BG4: +2 (recessed backdrop)
     *   - Sprites (OBJ prio 1..4): 0, -1, -1, -2 (characters stand out from floor)
     *   - High-priority Mode 1 BG3 HUD / dialogue boxes: -2 (crisp floating UI) */
    const int dx_far  = round_stereo_px(eye_scale *  2.0f);
    const int dx_ui   = round_stereo_px(eye_scale * -2.0f);
    const int obj_dx[5] = {
        0,
        0,
        round_stereo_px(eye_scale * -1.0f),
        round_stereo_px(eye_scale * -1.4f),
        dx_ui,
    };

    for (int bi = 0; bi < gf->nbands; bi++) {
        const snes_gpu_band_t *b = &gf->bands[bi];
        int r0 = (int)b->y0 - 1;
        int r1 = (int)b->y1;
        if (r0 < 0) r0 = 0;
        if (r1 > lines) r1 = lines;
        if (r0 >= r1) continue;

        unsigned bright = b->inidisp & 0x0Fu;
        if ((b->inidisp & 0x80u) || bright == 0u) {
            continue;
        }

        unsigned mode    = b->bgmode & 7u;
        int      cfg     = (mode == 0u) ? 0 : ((b->bgmode & 8u) ? 2 : 1);
        unsigned present = (mode == 0u) ? 0x1Fu : 0x17u;
        unsigned tm      = b->tm & present;
        unsigned ts      = b->ts & present;

        uint32_t win_masks[6][WIN_WORDS];
        uint8_t  win_any = compute_band_win_masks(b, pad, win_masks);

        unsigned clip_sel = (b->cgwsel >> 6) & 3u;
        unsigned math_sel = (b->cgwsel >> 4) & 3u;
        unsigned math_layers = b->cgadsub & 0x3Fu;
        bool     do_math  = (math_layers != 0u) && (math_sel != 3u);
        bool     use_sub  = ((b->cgwsel >> 1) & 1u) != 0;
        int      sub_mode = (b->cgadsub >> 7) & 1;
        int      half_reg = (b->cgadsub >> 6) & 1;

        if (clip_sel == 3u) continue;

        bool fixed_math = do_math && (!use_sub || ts == 0u);
        int  fixed_half = (use_sub && ts == 0u) ? 0 : half_reg;
        tev_mode_t fixed_tev = TEV_TEX_PLAIN;
        uint32_t   fixed_rgba = 0xFFFFFFFFu;
        if (fixed_math && (b->fixed_color != 0u || fixed_half)) {
            if (sub_mode)
                fixed_tev = fixed_half ? TEV_TEX_SUB_HALF : TEV_TEX_SUB;
            else
                fixed_tev = fixed_half ? TEV_TEX_ADD_HALF : TEV_TEX_ADD;
            fixed_rgba = bgr555_to_rgba8(b->fixed_color, 255);
        } else {
            fixed_math = false;
        }
        bool sub_layer_math = do_math && use_sub && ts != 0u;
        blend_mode_t sub_blend = sub_mode ? BLEND_SUB_DST : BLEND_ADD_DST;

        /* 1. Backdrop strips. */
        flush_batch();
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
        if (!set_band_scissor(0, width, r0, r1)) continue;
        draw_backdrop_strips(backdrops, r0, r1, width,
                             fixed_math && ((math_layers & 0x20u) != 0u),
                             b->fixed_color, sub_mode, fixed_half);

        /* 2. Enabled BG layers. */
        flush_batch();
        C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
        bool bg2_parallax = (b->hofs[1] != b->hofs[0]) || (b->vofs[1] != b->vofs[0]);
        for (int bg = 3; bg >= 0; bg--) {
            if (!((tm >> bg) & 1u)) continue;
            int bpp = k_mode_bpp[mode][bg];
            if (!bpp) continue;

            const uint32_t *lmask = (((b->tmw & win_any) >> bg) & 1u) ? win_masks[bg] : NULL;
            hspan_list_t spans;
            extract_spans(lmask, 0, width, 0, &spans);

            bool layer_has_math = ((math_layers >> bg) & 1u) != 0u;
            tev_mode_t   ltev   = (fixed_math && layer_has_math) ? fixed_tev : TEV_TEX_PLAIN;
            uint32_t     lrgba  = (fixed_math && layer_has_math) ? fixed_rgba : 0xFFFFFFFFu;
            blend_mode_t lblend = (sub_layer_math && layer_has_math) ? sub_blend : BLEND_OPAQUE;

            int dx1 = 0, dx2 = 0;
            if (bg == 1) {
                dx1 = dx2 = bg2_parallax ? dx_far : 0;
            } else if (bg == 2) {
                dx1 = dx_far;
                dx2 = (cfg == 2) ? dx_ui : dx_far;
            } else if (bg == 3) {
                dx1 = dx2 = dx_far;
            }

            draw_bg_layer(s, b, bg, bpp, cfg, r0, r1, pad, &spans, ltev, lblend, lrgba, dx1, dx2);
        }

        /* 3. Enabled OAM sprites. */
        if (tm & 0x10u) {
            const uint32_t *omask = (b->tmw & win_any & 0x10u) ? win_masks[4] : NULL;
            hspan_list_t spans;
            extract_spans(omask, 0, width, 0, &spans);
            if (spans.n > 0) {
                flush_batch();
                C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_COLOR);
                C3D_StencilTest(true, GPU_EQUAL, 0, 0xFF, 0xFF);
                C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_INCR, GPU_STENCIL_INCR);

                bool obj_has_math = (math_layers & 0x10u) != 0u;
                tev_mode_t   otev   = (fixed_math && obj_has_math) ? fixed_tev : TEV_TEX_PLAIN;
                uint32_t     orgba  = (fixed_math && obj_has_math) ? fixed_rgba : 0xFFFFFFFFu;
                blend_mode_t oblend = (sub_layer_math && obj_has_math) ? sub_blend : BLEND_OPAQUE;

                draw_obj_layer(s, b, cfg, r0, r1, pad, &spans, otev, oblend, orgba, obj_dx);

                flush_batch();
                C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
                C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
            }
        }

        /* 4. Color-window black clip bars. */
        if (clip_sel == 1u || clip_sel == 2u) {
            const uint32_t *cmask = (win_any & 0x20u) ? win_masks[5] : NULL;
            int clip_bit = (clip_sel == 1u) ? 0 : 1;
            hspan_list_t cspans;
            if (!cmask) {
                cspans.n = (clip_bit == 0) ? 1 : 0;
                cspans.x0[0] = 0;
                cspans.x1[0] = width;
            } else {
                extract_spans(cmask, 0, width, clip_bit, &cspans);
            }
            if (cspans.n > 0) {
                flush_batch();
                C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
                if (set_band_scissor(0, width, r0, r1)) {
                    set_tev_mode(TEV_SOLID);
                    set_blend_mode(BLEND_OPAQUE);
                    for (int cs = 0; cs < cspans.n; cs++)
                        emit_quad(cspans.x0[cs], r0, cspans.x1[cs], r1, 0,
                                  0, 0, 0, 0, pack_rgba(0, 0, 0, 255));
                }
            }
        }

        /* 5. Master brightness fade (1 <= bright < 15). */
        if (bright < 15u) {
            uint8_t dark_a = (uint8_t)(((15u - bright) * 255u + 7u) / 15u);
            flush_batch();
            C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
            if (set_band_scissor(0, width, r0, r1)) {
                set_tev_mode(TEV_SOLID);
                set_blend_mode(BLEND_ALPHA);
                emit_quad(0, r0, width, r1, 0, 0, 0, 0, 0, pack_rgba(0, 0, 0, dark_a));
            }
        }
    }

    flush_batch();
}

bool gpu_ppu_render(const snes_t *s, const snes_gpu_frame_t *gf,
                    float slider_3d, int *out_width, int *out_lines) {
    if (!gpu_ppu_can_render(s, gf)) return false;

    bump_dirty_gens(s_pend_vram_dirty | gf->vram_dirty_blocks,
                    (uint16_t)(s_pend_cgram_dirty | gf->cgram_dirty_pals));
    s_pend_vram_dirty = 0;
    s_pend_cgram_dirty = 0;
    if (++s_frame_id == 0) {
        s_frame_id = 1;
        memset(s_slot_frame, 0, sizeof s_slot_frame);
    }

    const int pad   = gf->ws_pad > 0 ? gf->ws_pad : 0;
    const int width = 256 + 2 * pad;
    const int lines = gf->vis_lines;
    const bool stereo = (slider_3d > 0.01f) && (s_fb_target[1] != NULL);

    C2D_Flush();
    s_vbo_cur ^= 1u;
    s_quad_pos = 0;

    render_eye_pass(s, gf, s_fb_target[0], stereo ? -slider_3d : 0.0f);
    if (stereo) {
        C3D_TexBind(0, NULL);
        render_eye_pass(s, gf, s_fb_target[1], slider_3d);
    }

    restore_c2d_state();

    if (out_width) *out_width = width;
    if (out_lines) *out_lines = lines;
    return true;
}
