#include "portraits.h"
#include "tex_util.h"
#include "platform/dbg.h"

#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define TILE_BYTES 32                    /* 8x8 4bpp */
#define CANVAS_W   32                    /* fits 24x32, Mallow 32x24, Bowser 32x38 */
#define CANVAS_H   40
#define TEX_SIZE   64

/* Menu portrait sprite table in bank $C3 (CODE_C31869 -> DATA_C318A3):
 * sprite IDs for Mario, Toadstool, Bowser, Geno, Mallow, using sequence 2
 * (front-facing menu pose). Sprite descriptors live at $E5:0000/$1800/$2000. */
#define MENU_SIDS_ROM   0x0318A3u
#define SPRITE_PTRS_ROM 0x250000u
#define IMAGE_PTRS_ROM  0x251800u
#define ANIM_PTRS_ROM   0x252000u
#define MENU_SEQ_IDX    2u

#define CACHE_DIR   "sdmc:/3ds/SuperMarioRPG"
#define CACHE_PATH  CACHE_DIR "/portraits.bin"
#define CACHE_MAGIC 0x32504D53u          /* "SMP2" */

typedef struct {
    uint8_t  valid;
    uint8_t  idx[CANVAS_W * CANVAS_H];   /* palette index 0..15, 0 = transparent */
    uint16_t pal[16];                    /* BGR555, colour 0 transparent */
} raw_portrait_t;

static raw_portrait_t s_raw[CHAR_COUNT];
static C3D_Tex s_tex[CHAR_COUNT];
static bool    s_tex_ok[CHAR_COUNT];
static Tex3DS_SubTexture s_sub;
static unsigned s_frame;

static uint16_t rd16(const uint8_t *p, size_t off) {
    return (uint16_t)(p[off] | ((unsigned)p[off + 1] << 8));
}

static uint32_t rd24(const uint8_t *p, size_t off) {
    return (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8) | ((uint32_t)p[off + 2] << 16);
}

static u32 rgba(uint16_t c) {
    unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    return (r << 24) | (g << 16) | (b << 8) | 0xFF;
}

static void blit_tile_4bpp(raw_portrait_t *out, const uint8_t *d, int px, int py,
                           bool hflip, bool vflip, bool prio_first) {
    for (int ty = 0; ty < 8; ty++) {
        int dy = py + ty;
        if (dy < 0 || dy >= CANVAS_H) continue;
        int sy = vflip ? (7 - ty) : ty;
        for (int tx = 0; tx < 8; tx++) {
            int dx = px + tx;
            if (dx < 0 || dx >= CANVAS_W) continue;
            int sx = hflip ? tx : (7 - tx);
            uint8_t c = (uint8_t)(((d[sy * 2] >> sx) & 1) |
                                  (((d[sy * 2 + 1] >> sx) & 1) << 1) |
                                  (((d[16 + sy * 2] >> sx) & 1) << 2) |
                                  (((d[16 + sy * 2 + 1] >> sx) & 1) << 3));
            if (!c) continue;
            uint8_t *dst = &out->idx[dy * CANVAS_W + dx];
            if (!prio_first || *dst == 0) *dst = c;
        }
    }
}

/* Parse a non-grid composite sprite mold (CODE_C30F8A / CODE_C311C2). */
static void decode_comp_mold(raw_portrait_t *out, const uint8_t *rom, size_t size,
                             size_t sheet_rom, size_t anim_rom, size_t p,
                             int cx, int cy, int ox, int oy, int limit, int depth) {
    if (depth > 2) return;
    int done = 0;
    while (done < limit && p < size) {
        uint8_t b = rom[p];
        if (b == 0) break;
        if (b & 2) {
            if (p + 5 > size) break;
            int cnt = b >> 4;
            int by = (int8_t)rom[p + 1];
            int bx = (int8_t)rom[p + 2];
            size_t sub_off = rd16(rom, p + 3);
            decode_comp_mold(out, rom, size, sheet_rom, anim_rom, anim_rom + sub_off,
                             cx, cy, ox + bx, oy + by, cnt, depth + 1);
            p += 5;
            continue;
        }
        if (p + 3 > size) break;
        bool wide16 = (b & 1) != 0;
        bool hflip  = (b & 4) != 0;
        bool vflip  = (b & 8) != 0;
        int qy = (int8_t)rom[p + 1] + oy;
        int qx = (int8_t)rom[p + 2] + ox;
        p += 3;
        static const int k_qx[4] = { 0, 8, 0, 8 };
        static const int k_qy[4] = { 0, 0, 8, 8 };
        for (int bit = 0; bit < 4; bit++) {
            if (!(b & (0x80u >> bit))) continue;
            if (p + (wide16 ? 2u : 1u) > size) return;
            unsigned t1 = wide16 ? rd16(rom, p) : rom[p];
            p += wide16 ? 2u : 1u;
            if (t1 == 0) continue;
            size_t trom = sheet_rom + (size_t)(t1 - 1u) * TILE_BYTES;
            if (trom + TILE_BYTES > size) continue;
            int dx = hflip ? (8 - k_qx[bit]) : k_qx[bit];
            int dy = vflip ? (8 - k_qy[bit]) : k_qy[bit];
            blit_tile_4bpp(out, rom + trom, cx + qx + dx, cy + qy + dy, hflip, vflip, true);
        }
        done++;
    }
}

/* Decode character `id`'s front-facing menu portrait directly from ROM using
 * the game's own C3:18A3 -> E5:0000/1800/2000 sprite descriptor tables. */
static bool load_rom_portrait(const uint8_t *rom, size_t size, int id, unsigned sid) {
    if (!rom || size < 0x370000u) return false;
    size_t sp_off = SPRITE_PTRS_ROM + (size_t)sid * 4u;
    if (sp_off + 4 > size) return false;

    uint16_t w0 = rd16(rom, sp_off);
    uint16_t anim_id = rd16(rom, sp_off + 2) & 0x03FFu;
    unsigned img_idx = w0 & 0x01FFu;
    unsigned pal_sub = (w0 >> 9) & 0x07u;

    size_t img_off = IMAGE_PTRS_ROM + (size_t)img_idx * 4u;
    size_t anm_ptr = ANIM_PTRS_ROM + (size_t)anim_id * 3u;
    if (img_off + 4 > size || anm_ptr + 3 > size) return false;

    uint16_t tword = rd16(rom, img_off);
    uint16_t pbase = rd16(rom, img_off + 2);
    size_t sheet_rom = (((size_t)(tword & 0x0Fu) + 0x28u) << 16) + (tword & 0xFFF0u);
    size_t pal_rom   = SPRITE_PTRS_ROM + pbase + (size_t)pal_sub * 30u;
    uint32_t anim_snes = rd24(rom, anm_ptr);
    if (anim_snes < 0xC00000u || anim_snes >= 0xC00000u + size) return false;
    size_t anim_rom = anim_snes - 0xC00000u;
    if (pal_rom + 30 > size || anim_rom + 6 > size) return false;

    uint16_t seq_tbl  = rd16(rom, anim_rom + 2);
    uint16_t mold_tbl = rd16(rom, anim_rom + 4);
    if (anim_rom + seq_tbl + (MENU_SEQ_IDX + 1u) * 2u > size) return false;
    uint16_t seq_off = rd16(rom, anim_rom + seq_tbl + MENU_SEQ_IDX * 2u);
    if (anim_rom + seq_off + 2 > size) return false;
    unsigned mold_idx = rom[anim_rom + seq_off + 1];
    if (anim_rom + mold_tbl + (mold_idx + 1u) * 2u > size) return false;
    uint16_t mpw = rd16(rom, anim_rom + mold_tbl + mold_idx * 2u);
    size_t mrom = anim_rom + (mpw & 0x3FFFu);
    if (mrom + 2 > size) return false;

    raw_portrait_t p;
    memset(&p, 0, sizeof p);
    for (int c = 1; c < 16; c++) p.pal[c] = rd16(rom, pal_rom + (size_t)(c - 1) * 2u);

    /* Anchor at (cx=16, cy=36) so 24x32 grids sit at (4..27, 8..39), Mallow's
     * 32x24 grid sits on the same baseline, and Bowser (32x38, cy=38) fits
     * cleanly in 32x40 without clipping horns or claws. */
    int cx = 16, cy = (mpw & 0x8000u) ? 36 : 38;
    if (mpw & 0x8000u) {
        /* DATA_C310C0: 3x3 (9), 3x4 (12), 4x3 (12), 4x4 (16). */
        static const uint8_t k_gw[4] = { 3, 3, 4, 4 };
        static const uint8_t k_gh[4] = { 3, 4, 3, 4 };
        uint8_t hdr = rom[mrom];
        int gw = k_gw[hdr & 3], gh = k_gh[hdr & 3], ntiles = gw * gh;
        int yadj = (hdr & 0x30) ? ((hdr & 0x10) ? 1 : -1) : 0;
        size_t tp = mrom + 1;
        uint16_t hi = 0;
        if (hdr & 0x08) {
            if (tp + 2 > size) return false;
            hi = rd16(rom, tp);
            tp += 2;
        }
        if (tp + (size_t)ntiles > size) return false;
        int x0 = cx - gw * 4;
        int y0 = cy - (gh * 8 - yadj) + 4;
        for (int i = 0; i < ntiles; i++) {
            unsigned t1 = rom[tp + (size_t)i] | ((hi & (1u << i)) ? 0x100u : 0u);
            if (t1 == 0) continue;
            size_t trom = sheet_rom + (size_t)(t1 - 1u) * TILE_BYTES;
            if (trom + TILE_BYTES > size) continue;
            blit_tile_4bpp(&p, rom + trom, x0 + (i % gw) * 8, y0 + (i / gw) * 8,
                           false, false, false);
        }
    } else {
        decode_comp_mold(&p, rom, size, sheet_rom, anim_rom, mrom, cx, cy, 0, 0, 64, 0);
    }

    bool any_pixel = false;
    for (int i = 0; i < CANVAS_W * CANVAS_H; i++) {
        if (p.idx[i]) { any_pixel = true; break; }
    }
    if (!any_pixel) return false;
    p.valid = 1;
    s_raw[id] = p;
    return true;
}

static void build_texture(int id) {
    const raw_portrait_t *p = &s_raw[id];
    u32 pix[TEX_SIZE * TEX_SIZE];
    memset(pix, 0, sizeof pix);
    for (int y = 0; y < CANVAS_H; y++) {
        for (int x = 0; x < CANVAS_W; x++) {
            uint8_t c = p->idx[y * CANVAS_W + x];
            if (c) pix[y * TEX_SIZE + x] = rgba(p->pal[c & 15]);
        }
    }
    if (!s_tex_ok[id]) {
        s_tex_ok[id] = C3D_TexInit(&s_tex[id], TEX_SIZE, TEX_SIZE, GPU_RGBA8);
        if (!s_tex_ok[id]) return;
        C3D_TexSetFilter(&s_tex[id], GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&s_tex[id], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    }
    tex_upload_rgba8(&s_tex[id], pix, TEX_SIZE, TEX_SIZE);
}

static void save_cache(void) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(CACHE_DIR, 0777);
    FILE *f = fopen(CACHE_PATH, "wb");
    if (!f) return;
    uint32_t magic = CACHE_MAGIC;
    fwrite(&magic, sizeof magic, 1, f);
    fwrite(s_raw, sizeof s_raw, 1, f);
    fclose(f);
}

static void load_cache(void) {
    FILE *f = fopen(CACHE_PATH, "rb");
    if (!f) return;
    uint32_t magic = 0;
    raw_portrait_t tmp[CHAR_COUNT];
    if (fread(&magic, sizeof magic, 1, f) == 1 && magic == CACHE_MAGIC &&
        fread(tmp, sizeof tmp, 1, f) == 1) {
        for (int i = 0; i < CHAR_COUNT; i++)
            if (tmp[i].valid && !s_raw[i].valid) s_raw[i] = tmp[i];
    }
    fclose(f);
}

void portraits_init(const uint8_t *rom, size_t size) {
    static const uint8_t k_default_sids[CHAR_COUNT] = { 0x02, 0x08, 0x0E, 0x1A, 0x14 };
    tex_sub(&s_sub, 0, 0, CANVAS_W, CANVAS_H, TEX_SIZE, TEX_SIZE);
    memset(s_raw, 0, sizeof s_raw);

    int loaded = 0;
    if (rom) {
        bool tbl_ok = size >= MENU_SIDS_ROM + CHAR_COUNT;
        if (tbl_ok) {
            for (int i = 0; i < CHAR_COUNT; i++)
                if (rom[MENU_SIDS_ROM + i] >= 0x40) tbl_ok = false;
        }
        for (int i = 0; i < CHAR_COUNT; i++) {
            unsigned sid = tbl_ok ? rom[MENU_SIDS_ROM + i] : k_default_sids[i];
            if (!load_rom_portrait(rom, size, i, sid) && tbl_ok && sid != k_default_sids[i])
                load_rom_portrait(rom, size, i, k_default_sids[i]);
            if (s_raw[i].valid) loaded++;
        }
    }
    load_cache();
    for (int i = 0; i < CHAR_COUNT; i++)
        if (s_raw[i].valid) build_texture(i);
    dbg_log("[portraits] loaded %d/%d from ROM", loaded, CHAR_COUNT);
}

void portraits_fini(void) {
    for (int i = 0; i < CHAR_COUNT; i++) {
        if (s_tex_ok[i]) C3D_TexDelete(&s_tex[i]);
        s_tex_ok[i] = false;
    }
}

/* One OAM entry, small (8x8) sprites only. */
typedef struct { int x, y, tile, attr; } obj_t;

static bool read_obj(const uint8_t *oam, int i, obj_t *o) {
    int hi = (oam[512 + i / 4] >> ((i & 3) * 2)) & 3;
    if (hi & 2) return false;                     /* large sprite */
    o->x = oam[i * 4] | ((hi & 1) << 8);
    o->y = oam[i * 4 + 1];
    o->tile = oam[i * 4 + 2] | ((oam[i * 4 + 3] & 1) << 8);
    o->attr = oam[i * 4 + 3];
    return o->y < 224 && o->x < 256;
}

/* Live menu fallback/override for modified ROMs: find 3x4 or 4x3 blocks of
 * consecutive 8x8 tiles (12 tiles) in OAM, sorted top to bottom. */
#define GRID_TILES 12

static int find_portraits(const uint8_t *oam, int first[], int gws[], int max) {
    int n = 0, ys[3];
    for (int i = 0; i + GRID_TILES <= 128 && n < max; i++) {
        obj_t a, b;
        if (!read_obj(oam, i, &a)) continue;
        int matched_gw = 0;
        for (int try_gw = 3; try_gw <= 4 && !matched_gw; try_gw++) {
            bool ok = true;
            for (int k = 1; k < GRID_TILES && ok; k++)
                ok = read_obj(oam, i + k, &b) && b.tile == a.tile + k && b.attr == a.attr &&
                     b.x == a.x + (k % try_gw) * 8 && b.y == a.y + (k / try_gw) * 8;
            if (ok) matched_gw = try_gw;
        }
        if (!matched_gw) continue;
        int j = n++;
        for (; j > 0 && ys[j - 1] > a.y; j--) {
            first[j] = first[j - 1];
            gws[j]   = gws[j - 1];
            ys[j]    = ys[j - 1];
        }
        first[j] = i;
        gws[j]   = matched_gw;
        ys[j]    = a.y;
        i += GRID_TILES - 1;
    }
    return n;
}

void portraits_capture(snes_t *s, const game_state_t *gs) {
    if (++s_frame % 30) return;                   /* twice a second is plenty */
    if (!gs->valid || !gs->in_menu || gs->count < 1) return;

    const uint8_t *oam = snes_oam(s);
    int first[3], gws[3];
    if (find_portraits(oam, first, gws, 3) != gs->count) return;

    const uint8_t *vram = snes_vram(s);
    const uint16_t *cg = snes_cgram(s);
    uint8_t obsel = snes_obsel(s);
    unsigned base = (unsigned)(obsel & 7) << 14;               /* bytes */
    unsigned gap = (unsigned)(((obsel >> 3) & 3) + 1) << 13;
    bool changed = false;

    for (int slot = 0; slot < gs->count; slot++) {
        int id = gs->member[slot].id;
        if (id < 0 || id >= CHAR_COUNT) continue;
        int gw = gws[slot], gh = GRID_TILES / gw;
        int x0 = 16 - gw * 4, y0 = 36 - gh * 8 + 4;
        obj_t o = {0};
        if (!read_obj(oam, first[slot], &o)) continue;
        raw_portrait_t p;
        memset(&p, 0, sizeof p);
        p.valid = 1;
        for (int t = 0; t < GRID_TILES; t++) {
            unsigned tile = (unsigned)(o.tile + t);
            unsigned addr = (base + (tile & 0xFF) * TILE_BYTES + ((tile & 0x100) ? gap : 0)) & 0xFFFF;
            blit_tile_4bpp(&p, vram + addr, x0 + (t % gw) * 8, y0 + (t / gw) * 8,
                           false, false, false);
        }
        int pal = 128 + ((o.attr >> 1) & 7) * 16;
        p.pal[0] = 0;
        for (int c = 1; c < 16; c++) p.pal[c] = cg[pal + c];
        if (s_raw[id].valid && !memcmp(&s_raw[id], &p, sizeof p)) continue;
        s_raw[id] = p;
        build_texture(id);
        changed = true;
        dbg_log("[portraits] captured %s", game_state_char_name(id));
    }
    if (changed) save_cache();
}

bool portraits_draw(int id, float x, float y) {
    if (id < 0 || id >= CHAR_COUNT || !s_tex_ok[id]) return false;
    C2D_Image img = { &s_tex[id], &s_sub };
    /* Callers pass the top-left of a 24x32 box; our 32x40 canvas is centred
     * horizontally (+4 px each side) with feet aligned to y + 32 (+8 px top). */
    C2D_DrawImageAt(img, x - 4.0f, y - 8.0f, 0.5f, NULL, 1.0f, 1.0f);
    return true;
}
