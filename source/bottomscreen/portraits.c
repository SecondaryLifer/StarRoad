#include "portraits.h"
#include "tex_util.h"
#include "platform/dbg.h"

#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define TILE_BYTES 32                    /* 8x8 4bpp */
#define TILES      12                    /* 3 x 4 */
#define TEX_SIZE   32

/* Mario's front-facing frame in his field sprite sheet (16 tiles per row,
 * so rows are 0x200 apart) and his sprite palette, colours 1-15. Both
 * found by matching the main menu's OBJ tiles and CGRAM against the ROM. */
#define MARIO_TILES_ROM 0x30C4C0u
#define MARIO_ROW_STRIDE 0x200u
#define MARIO_PAL_ROM   0x256AF2u

#define CACHE_DIR  "sdmc:/3ds/SuperMarioRPG"
#define CACHE_PATH CACHE_DIR "/portraits.bin"
#define CACHE_MAGIC 0x31504D53u          /* "SMP1" */

typedef struct {
    uint8_t  valid;
    uint8_t  tiles[TILES * TILE_BYTES];  /* row-major, 3 per row */
    uint16_t pal[16];                    /* BGR555, colour 0 transparent */
} raw_portrait_t;

static raw_portrait_t s_raw[CHAR_COUNT];
static C3D_Tex s_tex[CHAR_COUNT];
static bool    s_tex_ok[CHAR_COUNT];
static Tex3DS_SubTexture s_sub;
static unsigned s_frame;

static u32 rgba(uint16_t c) {
    unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    return (r << 24) | (g << 16) | (b << 8) | 0xFF;
}

static void build_texture(int id) {
    const raw_portrait_t *p = &s_raw[id];
    u32 pix[TEX_SIZE * TEX_SIZE];
    memset(pix, 0, sizeof pix);
    for (int t = 0; t < TILES; t++) {
        const uint8_t *d = p->tiles + t * TILE_BYTES;
        int tx = (t % 3) * 8, ty = (t / 3) * 8;
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                int b = 7 - x;
                int c = ((d[y * 2] >> b) & 1) | (((d[y * 2 + 1] >> b) & 1) << 1) |
                        (((d[16 + y * 2] >> b) & 1) << 2) | (((d[16 + y * 2 + 1] >> b) & 1) << 3);
                if (c) pix[(ty + y) * TEX_SIZE + tx + x] = rgba(p->pal[c]);
            }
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
    tex_sub(&s_sub, 0, 0, PORTRAIT_W, PORTRAIT_H, TEX_SIZE, TEX_SIZE);
    if (rom && size >= MARIO_TILES_ROM + 3 * MARIO_ROW_STRIDE + 3 * TILE_BYTES &&
        size >= MARIO_PAL_ROM + 30) {
        raw_portrait_t *m = &s_raw[CHAR_MARIO];
        for (int row = 0; row < 4; row++)
            memcpy(m->tiles + row * 3 * TILE_BYTES,
                   rom + MARIO_TILES_ROM + row * MARIO_ROW_STRIDE, 3 * TILE_BYTES);
        for (int c = 1; c < 16; c++)
            m->pal[c] = (uint16_t)(rom[MARIO_PAL_ROM + (c - 1) * 2] |
                                   (rom[MARIO_PAL_ROM + (c - 1) * 2 + 1] << 8));
        m->valid = 1;
    }
    load_cache();
    for (int i = 0; i < CHAR_COUNT; i++)
        if (s_raw[i].valid) build_texture(i);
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

/* Find 3x4 blocks of consecutive tiles (the menu portraits) and return
 * their first OAM index, sorted top to bottom. */
static int find_portraits(const uint8_t *oam, int first[], int max) {
    int n = 0, ys[3];
    for (int i = 0; i + TILES <= 128 && n < max; i++) {
        obj_t a, b;
        if (!read_obj(oam, i, &a)) continue;
        bool ok = true;
        for (int k = 1; k < TILES && ok; k++)
            ok = read_obj(oam, i + k, &b) && b.tile == a.tile + k && b.attr == a.attr &&
                 b.x == a.x + (k % 3) * 8 && b.y == a.y + (k / 3) * 8;
        if (!ok) continue;
        int j = n++;
        for (; j > 0 && ys[j - 1] > a.y; j--) {
            first[j] = first[j - 1];
            ys[j] = ys[j - 1];
        }
        first[j] = i;
        ys[j] = a.y;
        i += TILES - 1;
    }
    return n;
}

void portraits_capture(snes_t *s, const game_state_t *gs) {
    if (++s_frame % 30) return;                   /* twice a second is plenty */
    if (!gs->valid || !gs->in_menu || gs->count < 1) return;

    const uint8_t *oam = snes_oam(s);
    int first[3];
    if (find_portraits(oam, first, 3) != gs->count) return;

    const uint8_t *vram = snes_vram(s);
    const uint16_t *cg = snes_cgram(s);
    uint8_t obsel = snes_obsel(s);
    unsigned base = (unsigned)(obsel & 7) << 14;               /* bytes */
    unsigned gap = (unsigned)(((obsel >> 3) & 3) + 1) << 13;
    bool changed = false;

    for (int slot = 0; slot < gs->count; slot++) {
        int id = gs->member[slot].id;
        obj_t o;
        read_obj(oam, first[slot], &o);
        raw_portrait_t p = { .valid = 1 };
        for (int t = 0; t < TILES; t++) {
            unsigned tile = (unsigned)(o.tile + t);
            unsigned addr = (base + (tile & 0xFF) * TILE_BYTES + ((tile & 0x100) ? gap : 0)) & 0xFFFF;
            memcpy(p.tiles + t * TILE_BYTES, vram + addr, TILE_BYTES);
        }
        int pal = 128 + ((o.attr >> 1) & 7) * 16;
        for (int c = 0; c < 16; c++) p.pal[c] = cg[pal + c];
        if (id == CHAR_MARIO || (s_raw[id].valid && !memcmp(&s_raw[id], &p, sizeof p))) continue;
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
    C2D_DrawImageAt(img, x, y, 0.5f, NULL, 1.0f, 1.0f);
    return true;
}
