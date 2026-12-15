/* SMRPG runtime -- widescreen side columns from the room map.
 *
 * SMRPG's field BG tilemaps are 32x32 tiles (256 px) and wrap: the game
 * streams map columns/rows into VRAM as the camera moves, and masks the
 * outer 8 pixels with a window to hide the seam. So VRAM never holds what
 * lies beyond the screen. The room itself is in WRAM, though, as the game
 * builds every strip from it (CODE_C95B61 / C95D79 / C95F9F, C969xx):
 *
 *   layer 0  map $7F:0000 (16-bit metatile ids)  defs $7F:5000
 *   layer 1  map $7F:2000 (16-bit)               defs $7F:6000
 *   layer 2  map $7F:4000 (low byte only)        defs $7F:7000
 *
 * A metatile is 2x2 tiles; its definition is 4 tilemap entries (TL, TR,
 * BL, BR). Map index = ((my << (5 + $314E)) + mx) * 2. Metatiles outside
 * [$3120, $3124) x [$3122, $3126) use definition 0 (empty); $3119 bits 0/1
 * make the room wrap horizontally/vertically with periods $3138/$313A.
 *
 * Instead of reproducing the camera arithmetic, each BG layer is matched
 * against the map: find the map layer and offset (dx, dy) for which the
 * visible tiles in VRAM equal the map's tiles at (screen tile + d). While
 * the camera scrolls the offset stays the same, so after the first match
 * a frame costs one quick re-check. At every frame start the tiles for the
 * side columns (and the 8-pixel seams) are sent to the render PPU through
 * the render log. If nothing matches (no room map: title, world map,
 * cutscenes drawn otherwise) the sides stay empty.
 *
 * Only the render PPU uses this; emulation is unaffected.
 */
#include "snes_internal.h"

#ifdef SMRPG_DEBUG_HOOKS
#include <stdio.h>
#include <stdlib.h>
#endif

#define WS_LAYERS 3
static const uint16_t k_map[WS_LAYERS]  = { 0x0000, 0x2000, 0x4000 };
static const uint16_t k_defs[WS_LAYERS] = { 0x5000, 0x6000, 0x7000 };

static inline uint16_t rd16(const uint8_t *b, unsigned off) {
    return (uint16_t)(b[off & 0xFFFF] | (b[(off + 1) & 0xFFFF] << 8));
}

/* Room parameters from SA-1 I-RAM, read once per use. */
typedef struct {
    const uint8_t *bank;        /* WRAM $7F:0000 */
    int lo_x, lo_y, hi_x, hi_y; /* valid metatile rectangle */
    int wrap_x, wrap_y;         /* periods, 0 = no wrap */
    int shift;                  /* row stride = 1 << shift metatiles */
} room_t;

static void room_read(const snes_t *s, room_t *r) {
    const uint8_t *ir = s->iram;   /* $3000 */
    r->bank = s->wram + 0x10000;
    r->lo_x = (int16_t)rd16(ir, 0x120);
    r->lo_y = (int16_t)rd16(ir, 0x122);
    r->hi_x = (int16_t)rd16(ir, 0x124);
    r->hi_y = (int16_t)rd16(ir, 0x126);
    r->wrap_x = (ir[0x119] & 1) ? (int8_t)ir[0x138] : 0;
    r->wrap_y = (ir[0x119] & 2) ? (int8_t)ir[0x13A] : 0;
    r->shift = ir[0x14E] == 0 ? 5 : ir[0x14E] == 1 ? 6 : 7;
}

static int room_sane(const room_t *r) {
    return r->lo_x < r->hi_x && r->lo_y < r->hi_y &&
           r->hi_x - r->lo_x <= 128 && r->hi_y - r->lo_y <= 128 &&
           r->lo_x >= -128 && r->lo_y >= -128;
}

/* What the PPU shows at unwrapped tile (tc, tr) of BG bg (32x32 map). */
static inline const uint16_t *vram_map_ptr(const snes_t *s, int bg) {
    return s->ppu.vram + ((unsigned)(s->ppu.bgsc[bg] & 0x7Cu) << 8);
}

static inline uint16_t vmap_at(const uint16_t *vmap, int tc, int tr) {
    return vmap[(((unsigned)tr & 31u) << 5) | ((unsigned)tc & 31u)];
}

/* Visible tiles of BG bg, inside the game's masked border (x 8..247,
 * lines 8..215), as unwrapped tile ranges [c0, c1) x [r0, r1). */
static void visible_tiles(const snes_t *s, int bg, int *c0, int *c1, int *r0, int *r1) {
    int h = s->ppu.hofs[bg] & 0x3FF, v = s->ppu.vofs[bg] & 0x3FF;
    *c0 = (h + 16) >> 3;
    *c1 = (h + 240) >> 3;
    *r0 = (v + 1 + 16) >> 3;    /* PPU line y shows BG row y + vofs, y >= 1 */
    *r1 = (v + 1 + 208) >> 3;
}

/* Does map layer ml at offset (dx, dy) reproduce what VRAM shows? Needs
 * almost every sampled tile to match and a few that aren't the empty
 * metatile (an all-empty view proves nothing). */
static int verify(const snes_t *s, const room_t *r, int bg, int ml, int dx, int dy) {
    const uint16_t *vmap = vram_map_ptr(s, bg);
    const unsigned map_base = k_map[ml], defs_base = k_defs[ml];
    const unsigned id_mask = (ml == 2) ? 0xFFu : 0xFFFFu;
    int c0, c1, r0, r1, c, rr, n = 0, bad = 0, solid = 0;
    uint16_t empty[4];
    for (int i = 0; i < 4; i++) empty[i] = rd16(r->bank, defs_base + (unsigned)i * 2u);
    visible_tiles(s, bg, &c0, &c1, &r0, &r1);
    for (rr = r0; rr < r1; rr += 2) {
        const uint16_t *vrow = vmap + (((unsigned)rr & 31u) << 5);
        int ty = rr + dy;
        int my = ty >> 1;
        if (r->wrap_y > 0) {
            while (my < r->lo_y) my += r->wrap_y;
            while (my >= r->hi_y) my -= r->wrap_y;
        }
        int in_y = (my >= r->lo_y && my < r->hi_y);
        unsigned row_base = in_y ? (unsigned)(my << r->shift) : 0;
        unsigned sub_y = (unsigned)(ty & 1);
        for (c = c0; c < c1; c += 2) {
            uint16_t want = vrow[(unsigned)c & 31u];
            int tx = c + dx;
            uint16_t got;
            if (in_y) {
                int mx = tx >> 1;
                if (r->wrap_x > 0) {
                    while (mx < r->lo_x) mx += r->wrap_x;
                    while (mx >= r->hi_x) mx -= r->wrap_x;
                }
                if (mx >= r->lo_x && mx < r->hi_x) {
                    unsigned idx = ((row_base + (unsigned)mx) * 2u) & 0xFFFFu;
                    unsigned id = rd16(r->bank, map_base + idx) & id_mask;
                    unsigned def = (defs_base + id * 8u) & 0xFFFFu;
                    got = rd16(r->bank, def + (unsigned)(tx & 1) * 2u + sub_y * 4u);
                } else {
                    got = empty[(unsigned)(tx & 1) + sub_y * 2u];
                }
            } else {
                got = empty[(unsigned)(tx & 1) + sub_y * 2u];
            }
            n++;
            if (want != got) {
                if (++bad * 20 > n + 20) return 0;   /* > ~5% wrong: early out */
                continue;
            }
            if (got != empty[0] && got != empty[1] && got != empty[2] && got != empty[3]) solid++;
        }
    }
    return n > 0 && bad * 20 <= n && solid >= 8;
}

/* Full search: anchor on a few distinctive visible tiles, try every map
 * position holding the same entry. Iterates metatiles directly, skipping
 * empty metatiles (id == 0) when the anchor tile isn't in empty[0..3]. */
static int search(const snes_t *s, const room_t *r, int bg, int *ml_out, int *dx_out, int *dy_out) {
    const uint16_t *vmap = vram_map_ptr(s, bg);
    int c0, c1, r0, r1, tries = 0;
    visible_tiles(s, bg, &c0, &c1, &r0, &r1);
    for (int ml = 0; ml < WS_LAYERS; ml++) {
        const unsigned map_base = k_map[ml], defs_base = k_defs[ml];
        const unsigned id_mask = (ml == 2) ? 0xFFu : 0xFFFFu;
        uint16_t empty[4];
        for (int i = 0; i < 4; i++) empty[i] = rd16(r->bank, defs_base + (unsigned)i * 2u);
        int anchors = 0;
        for (int rr = (r0 + r1) / 2; rr < r1 && anchors < 3; rr += 3) {
            for (int c = (c0 + c1) / 2 - 6; c < c1 && anchors < 3; c += 5) {
                uint16_t v = vmap_at(vmap, c, rr);
                if (v == empty[0] || v == vmap_at(vmap, c + 1, rr)) continue;
                anchors++;
                int skip_e01 = (v != empty[1]);
                int skip_e23 = (v != empty[2] && v != empty[3]);
                for (int my = r->lo_y; my < r->hi_y; my++) {
                    unsigned row_base = (unsigned)(my << r->shift);
                    for (int sy_sub = 0; sy_sub < 2; sy_sub++) {
                        int ty = my * 2 + sy_sub;
                        unsigned sub_y = (unsigned)sy_sub * 4u;
                        int skip_id0 = sy_sub ? skip_e23 : skip_e01;
                        for (int mx = r->lo_x; mx < r->hi_x; mx++) {
                            unsigned idx = ((row_base + (unsigned)mx) * 2u) & 0xFFFFu;
                            unsigned id = rd16(r->bank, map_base + idx) & id_mask;
                            if (!id && skip_id0) continue;
                            unsigned def = (defs_base + id * 8u) & 0xFFFFu;
                            if (rd16(r->bank, def + sub_y) == v) {
                                int tx = mx * 2;
                                if (++tries > 4000) return 0;
                                if (verify(s, r, bg, ml, tx - c, ty - rr)) {
                                    *ml_out = ml;
                                    *dx_out = tx - c;
                                    *dy_out = ty - rr;
                                    return 1;
                                }
                            }
                            if (rd16(r->bank, def + sub_y + 2u) == v) {
                                int tx = mx * 2 + 1;
                                if (++tries > 4000) return 0;
                                if (verify(s, r, bg, ml, tx - c, ty - rr)) {
                                    *ml_out = ml;
                                    *dx_out = tx - c;
                                    *dy_out = ty - rr;
                                    return 1;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    return 0;
}

/* How much of the visible layer is its most common tile, in percent
 * (100 = flat layer). Sampled on a 2x2 grid. */
static int layer_dominance(const snes_t *s, int bg) {
    const uint16_t *vmap = vram_map_ptr(s, bg);
    uint16_t samp[256];
    int c0, c1, r0, r1, n = 0, best = 0, cnt = 0;
    uint16_t cand = 0;
    visible_tiles(s, bg, &c0, &c1, &r0, &r1);
    /* Boyer-Moore majority vote, then count over the cached samples. */
    for (int rr = r0; rr < r1; rr += 2) {
        const uint16_t *vrow = vmap + (((unsigned)rr & 31u) << 5);
        for (int c = c0; c < c1; c += 2) {
            uint16_t v = vrow[(unsigned)c & 31u];
            if (n < 256) samp[n++] = v;
            if (!cnt) { cand = v; cnt = 1; }
            else cnt += v == cand ? 1 : -1;
        }
    }
    for (int i = 0; i < n; i++)
        if (samp[i] == cand) best++;
    return n ? best * 100 / n : 100;
}

void ws_reset(snes_t *s) {
    for (int i = 0; i < 3; i++) {
        s->ws_cal[i].ml = -1;
        s->ws_cal[i].retry_at = 0;
        s->ws_cal[i].fails = 0;
        s->ws_cal[i].bgsc = 0xFF;
    }
    s->ws_room = 0xFFFF;
    s->ws_wide = 0;
    s->ws_good = s->ws_bad = 0;
}

static int calibrate(snes_t *s, const room_t *r, int bg) {
    int ml = s->ws_cal[bg].ml, dx = s->ws_cal[bg].dx, dy = s->ws_cal[bg].dy;
    if (ml >= 0) {
        if (verify(s, r, bg, ml, dx, dy)) return 1;
        /* hofs/vofs are 10 bits: a wrap moves the unwrapped tile by 128. */
        static const int k_wrap[4][2] = { {128, 0}, {-128, 0}, {0, 128}, {0, -128} };
        for (int i = 0; i < 4; i++)
            if (verify(s, r, bg, ml, dx + k_wrap[i][0], dy + k_wrap[i][1])) {
                s->ws_cal[bg].dx = (int16_t)(dx + k_wrap[i][0]);
                s->ws_cal[bg].dy = (int16_t)(dy + k_wrap[i][1]);
                return 1;
            }
        s->ws_cal[bg].ml = -1;
    }
    if ((uint32_t)s->frames < s->ws_cal[bg].retry_at) return 0;
    if (search(s, r, bg, &ml, &dx, &dy)) {
        s->ws_cal[bg].fails = 0;
        s->ws_cal[bg].ml = (int8_t)ml;
        s->ws_cal[bg].dx = (int16_t)dx;
        s->ws_cal[bg].dy = (int16_t)dy;
        return 1;
    }
    /* A full search scans the whole room map: back off while a layer keeps
     * not matching (sky/backdrop layers never will), 15 frames doubling up
     * to 240. A new room or tilemap setup starts over. */
    if (s->ws_cal[bg].fails < 4) s->ws_cal[bg].fails++;
    s->ws_cal[bg].retry_at = (uint32_t)s->frames + (15u << s->ws_cal[bg].fails);
    return 0;
}

void ws_capture(snes_t *s) {
    const int pad = s->ws_pad;
    room_t r;
    int any = 0, missing = 0;
    uint16_t room = (uint16_t)(s->iram[0x030] | (s->iram[0x031] << 8));
    room_read(s, &r);
    /* New room or new tilemap setup: forget the old matches and backoff. */
    for (int bg = 0; bg < 3; bg++) {
        if (room != s->ws_room || s->ppu.bgsc[bg] != s->ws_cal[bg].bgsc) {
            s->ws_cal[bg].ml = -1;
            s->ws_cal[bg].retry_at = 0;
            s->ws_cal[bg].fails = 0;
            s->ws_cal[bg].bgsc = s->ppu.bgsc[bg];
        }
    }
    s->ws_room = room;
    for (int bg = 0; bg < 3; bg++) {
        const int h = s->ppu.hofs[bg] & 0x3FF, v = s->ppu.vofs[bg] & 0x3FF;
        const int tc0 = (h - pad) >> 3;
        const int simple = (s->ppu.bgmode & 7) == 1 && !((s->ppu.bgmode >> (4 + bg)) & 1) &&
                           !(s->ppu.bgsc[bg] & 3);
        int ok = simple && room_sane(&r) && calibrate(s, &r, bg);
        /* Not a room map. The layer can still go wide:
         *   flat layer (one tile everywhere): repeat VRAM, exact;
         *   sparse layer (mostly one tile, e.g. objects the game draws into
         *   an empty layer, like the Keep's chandeliers): sides left empty,
         *   since repeating would duplicate the objects;
         *   backdrop scrolling apart from BG1 (sky, clouds): repeat.
         * Anything else (a dense layer we can't extend) keeps the frame 4:3. */
        int wrap = 0, empty_ok = 0, dom = -1;
        if (!ok && simple) {
            dom = layer_dominance(s, bg);
            int parallax = bg > 0 &&
                           ((s->ppu.hofs[bg] & 0x3FF) != (s->ppu.hofs[0] & 0x3FF) ||
                            (s->ppu.vofs[bg] & 0x3FF) != (s->ppu.vofs[0] & 0x3FF));
            /* Measured: Keep chandeliers (objects in a parallax layer) 90%,
             * red sky / cloud backdrops 52-71%. */
            if (dom >= 100) wrap = 1;
            else if (parallax) { if (dom < 85) wrap = 1; else empty_ok = 1; }
            else if (dom >= 50) empty_ok = 1;
        }
        snes_plog_push(s, PLOG(PLOG_WSHDR, (uint16_t)tc0, bg | (ok ? 0x80 : 0) | (wrap ? 0x40 : 0)));
#ifdef SMRPG_DEBUG_HOOKS
        {
            static int wsdbg_init;
            static int wsdbg_on;
            static uint64_t wsdbg_frame;
            if (!wsdbg_init) {
                const char *env = getenv("WSDEBUG");
                if (env && env[0]) { wsdbg_on = 1; wsdbg_frame = (uint64_t)atoll(env); }
                wsdbg_init = 1;
            }
            if (wsdbg_on && s->frames == wsdbg_frame) {
                if (simple && dom < 0) dom = layer_dominance(s, bg);
                fprintf(stderr, "ws bg%d simple=%d ok=%d wrap=%d empty_ok=%d dom=%d ml=%d d=(%d,%d) h=%d v=%d tm=%02X\n",
                        bg, simple, ok, wrap, empty_ok, dom, s->ws_cal[bg].ml,
                        s->ws_cal[bg].dx, s->ws_cal[bg].dy, h, v, s->ppu.tm);
            }
        }
#endif
        if (!ok) {
            if (!wrap && !empty_ok && ((s->ppu.tm >> bg) & 1)) missing = 1;
            continue;
        }
        if ((s->ppu.tm >> bg) & 1) any = 1;
        const int dx = s->ws_cal[bg].dx, dy = s->ws_cal[bg].dy, ml = s->ws_cal[bg].ml;
        const int row0 = (v + 1) >> 3;   /* first BG row line 1 shows */
        const unsigned map_base = k_map[ml], defs_base = k_defs[ml];
        const unsigned id_mask = (ml == 2) ? 0xFFu : 0xFFFFu;
        uint16_t empty[4];
        for (int i = 0; i < 4; i++) empty[i] = rd16(r.bank, defs_base + (unsigned)i * 2u);
        for (int k = 0; k < PPU_WS_COLS; k++) {
            int tc = tc0 + k;
            int x0 = tc * 8 - h, x1 = x0 + 8;    /* screen pixels of this column */
            if (x1 <= -pad || x0 >= 256 + pad) break;
            if (!(x0 < 8 || x1 > 248)) continue;  /* centre: VRAM is right */
            snes_plog_push(s, PLOG(PLOG_WSCOL, k, bg));
            int tx = tc + dx;
            int mx = tx >> 1;
            if (r.wrap_x > 0) {
                while (mx < r.lo_x) mx += r.wrap_x;
                while (mx >= r.hi_x) mx -= r.wrap_x;
            }
            unsigned sub_x = (unsigned)(tx & 1);
            if (mx < r.lo_x || mx >= r.hi_x) {
                /* Entire column is outside the room: leave transparent. */
                uint16_t e0 = empty[sub_x], e1 = empty[sub_x + 2u];
                for (int row = 0; row < 32; row++) {
                    int tr = row0 + ((row - row0) & 31);
                    int ty = tr + dy;
                    snes_plog_push(s, PLOG(PLOG_WSDATA, (ty & 1) ? e1 : e0, 1));
                }
                continue;
            }
            int prev_my = -32768, prev_in = 0;
            unsigned prev_def = 0;
            for (int row = 0; row < 32; row++) {
                /* The unwrapped row that tilemap row `row` stands for on
                 * screen this frame. */
                int tr = row0 + ((row - row0) & 31);
                int ty = tr + dy;
                int my = ty >> 1;
                if (my != prev_my) {
                    prev_my = my;
                    int wmy = my;
                    if (r.wrap_y > 0) {
                        while (wmy < r.lo_y) wmy += r.wrap_y;
                        while (wmy >= r.hi_y) wmy -= r.wrap_y;
                    }
                    prev_in = (wmy >= r.lo_y && wmy < r.hi_y);
                    if (prev_in) {
                        unsigned idx = ((unsigned)((wmy << r.shift) + mx) * 2u) & 0xFFFFu;
                        unsigned id = rd16(r.bank, map_base + idx) & id_mask;
                        prev_def = (defs_base + id * 8u) & 0xFFFFu;
                    }
                }
                uint16_t e = prev_in
                    ? rd16(r.bank, prev_def + sub_x * 2u + (unsigned)(ty & 1) * 4u)
                    : empty[sub_x + (unsigned)(ty & 1) * 2u];
                /* Outside the room the game would show its empty metatile,
                 * which can be a solid colour it never lets you see: leave
                 * those tiles transparent so the layers behind show. */
                snes_plog_push(s, PLOG(PLOG_WSDATA, e, prev_in ? 0 : 1));
            }
        }
    }

    /* The frame is shown wide while the main-screen map layers are room maps:
     * on after 2 such frames, off after 10 without (battles, menus, the
     * world map and cutscenes fall back to 4:3, without flicker). */
    if (any && !missing) {
        s->ws_bad = 0;
        if (!s->ws_wide && ++s->ws_good >= 2) s->ws_wide = 1;
    } else {
        s->ws_good = 0;
        if (s->ws_wide && ++s->ws_bad >= 10) s->ws_wide = 0;
    }
    snes_plog_push(s, PLOG(PLOG_WSHDR, 0, 3 | (s->ws_wide ? 0x80 : 0)));
}
