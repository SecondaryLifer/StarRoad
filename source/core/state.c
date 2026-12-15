/* SMRPG runtime -- save states.
 *
 * A state is the snes_t struct itself, minus what can be rebuilt (the PPU
 * framebuffer and decoded-tile caches) and minus the host-side plumbing
 * (render PPU, command logs, callbacks, profiling), which stays as it is in
 * the machine being loaded into.
 *
 * The struct holds pointers into itself (CPU page tables, idle-loop watch
 * pointers) and into the ROM copy. The header records where the machine
 * and its ROM lived when the state was taken, and loading rebases every
 * such pointer onto the current machine. A state only loads into the same
 * build (same struct layout): the header carries sizeof(snes_t) and a
 * layout fingerprint, and anything else is rejected.
 */
#include "snes_internal.h"

#include <stddef.h>
#include <string.h>

#define STATE_MAGIC   0x53524D53u   /* "SMRS" little-endian */
#define STATE_VERSION 2u

typedef struct {
    uint32_t magic, version;
    uint32_t struct_size, layout;
    uint64_t old_base, old_rom;
    uint32_t rom_size, checksum;   /* FNV-1a over the payload */
} state_header_t;

/* Struct pieces that are stored, as [begin, end) offsets into snes_t.
 * Skipped: ppu.fb (redrawn next frame) and ppu.tc2..end of ppu_t (tile
 * caches, rebuilt from VRAM). */
#define PPU_OFF       offsetof(snes_t, ppu)
#define SKIP1_BEGIN   (PPU_OFF + offsetof(ppu_t, fb))
#define SKIP1_END     (PPU_OFF + offsetof(ppu_t, vram))
#define SKIP2_BEGIN   (PPU_OFF + offsetof(ppu_t, tc2))
#define SKIP2_END     (PPU_OFF + sizeof(ppu_t))

static const size_t k_piece[3][2] = {
    { 0, SKIP1_BEGIN },
    { SKIP1_END, SKIP2_BEGIN },
    { SKIP2_END, sizeof(snes_t) },
};

static uint32_t layout_fingerprint(void) {
    /* Offsets of a spread of fields: any reshuffle changes it. */
    uint32_t h = 2166136261u;
    const uint32_t v[] = {
        (uint32_t)offsetof(snes_t, sa1), (uint32_t)offsetof(snes_t, ppu),
        (uint32_t)offsetof(snes_t, apu), (uint32_t)offsetof(snes_t, wram),
        (uint32_t)offsetof(snes_t, bwram), (uint32_t)offsetof(snes_t, r),
        (uint32_t)offsetof(snes_t, deferred), (uint32_t)sizeof(ppu_t),
        (uint32_t)sizeof(apu_t), (uint32_t)sizeof(cpu65816_t),
        (uint32_t)sizeof(void *),
    };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) { h ^= v[i]; h *= 16777619u; }
    return h;
}

static uint32_t fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

size_t snes_state_size(void) {
    size_t n = sizeof(state_header_t);
    for (int i = 0; i < 3; i++) n += k_piece[i][1] - k_piece[i][0];
    return n;
}

size_t snes_state_save(const snes_t *s, uint8_t *buf, size_t size) {
    if (size < snes_state_size()) return 0;
    state_header_t h;
    memset(&h, 0, sizeof h);
    h.magic = STATE_MAGIC;
    h.version = STATE_VERSION;
    h.struct_size = (uint32_t)sizeof(snes_t);
    h.layout = layout_fingerprint();
    h.old_base = (uint64_t)(uintptr_t)s;
    h.old_rom = (uint64_t)(uintptr_t)s->rom;
    h.rom_size = s->rom_size;
    memcpy(buf, &h, sizeof h);
    size_t pos = sizeof h;
    for (int i = 0; i < 3; i++) {
        size_t n = k_piece[i][1] - k_piece[i][0];
        memcpy(buf + pos, (const uint8_t *)s + k_piece[i][0], n);
        pos += n;
    }
    h.checksum = fnv1a(buf + sizeof h, pos - sizeof h);
    memcpy(buf, &h, sizeof h);
    return pos;
}

typedef struct {
    uintptr_t old_base, new_base, old_rom, new_rom;
    size_t rom_size;
} rebase_t;

static const void *rebase(const rebase_t *r, const void *p) {
    uintptr_t a = (uintptr_t)p;
    if (!p) return NULL;
    if (a >= r->old_base && a < r->old_base + sizeof(snes_t))
        return (const void *)(a - r->old_base + r->new_base);
    if (a >= r->old_rom && a < r->old_rom + r->rom_size)
        return (const void *)(a - r->old_rom + r->new_rom);
    return p;   /* not ours: leave it (cannot happen for valid states) */
}

/* A stored pointer must be NULL or point at `len` bytes inside the old
 * machine or the old ROM; anything else means a damaged state. */
static int ptr_ok(const rebase_t *r, const void *p, size_t len) {
    uintptr_t a = (uintptr_t)p;
    if (!p) return 1;
    if (a >= r->old_base && a - r->old_base + len <= sizeof(snes_t)) return 1;
    if (a >= r->old_rom && a - r->old_rom + len <= r->rom_size) return 1;
    return 0;
}

static int cpu_ok(const rebase_t *r, const cpu65816_t *c) {
    for (int i = 0; i < CPU_PAGES; i++)
        if (!ptr_ok(r, c->rpage[i], 0x1000) || !ptr_ok(r, c->wpage[i], 0x1000)) return 0;
    if (c->watch_n > 4) return 0;
    for (int i = 0; i < 4; i++)
        if (!ptr_ok(r, c->watch_ptr[i], 2)) return 0;
    return ptr_ok(r, c->excl_lo, 0) && ptr_ok(r, c->excl_hi, 0) &&
           ptr_ok(r, c->wake_watch, sizeof *c);
}

static void rebase_cpu(const rebase_t *r, cpu65816_t *c) {
    for (int i = 0; i < CPU_PAGES; i++) {
        c->rpage[i] = (uint8_t *)rebase(r, c->rpage[i]);
        c->wpage[i] = (uint8_t *)rebase(r, c->wpage[i]);
    }
    for (int i = 0; i < 4; i++) c->watch_ptr[i] = (const uint8_t *)rebase(r, c->watch_ptr[i]);
    c->excl_lo = (const uint8_t *)rebase(r, c->excl_lo);
    c->excl_hi = (const uint8_t *)rebase(r, c->excl_hi);
    c->wake_watch = (const cpu65816_t *)rebase(r, c->wake_watch);
}

/* Host-side fields of one CPU that must survive a load untouched. */
typedef struct {
    int (*vector_hook)(void *, uint16_t, uint16_t *);
    void *ctx;
    uint8_t (*read_io)(void *, uint32_t);
    void (*write_io)(void *, uint32_t, uint8_t);
    void (*sync_hook)(void *, int64_t);
#ifdef SMRPG_DEBUG_HOOKS
    void (*exec_hook)(struct cpu65816 *);
#endif
} cpu_glue_t;

static void glue_keep(cpu_glue_t *g, const cpu65816_t *c) {
    g->vector_hook = c->vector_hook;
    g->ctx = c->ctx;
    g->read_io = c->read_io;
    g->write_io = c->write_io;
    g->sync_hook = c->sync_hook;
#ifdef SMRPG_DEBUG_HOOKS
    g->exec_hook = c->exec_hook;
#endif
}

static void glue_put(cpu65816_t *c, const cpu_glue_t *g) {
    c->vector_hook = g->vector_hook;
    c->ctx = g->ctx;
    c->read_io = g->read_io;
    c->write_io = g->write_io;
    c->sync_hook = g->sync_hook;
#ifdef SMRPG_DEBUG_HOOKS
    c->exec_hook = g->exec_hook;
#endif
}

int snes_state_load(snes_t *s, const uint8_t *buf, size_t size) {
    state_header_t h;
    if (size < sizeof h) return -1;
    memcpy(&h, buf, sizeof h);
    if (h.magic != STATE_MAGIC || h.version != STATE_VERSION) return -1;
    if (h.struct_size != sizeof(snes_t) || h.layout != layout_fingerprint()) return -2;
    if (h.rom_size != s->rom_size) return -3;
    if (size < snes_state_size()) return -1;
    if (fnv1a(buf + sizeof h, snes_state_size() - sizeof h) != h.checksum) return -4;

    /* Validate the stored pointers before touching the live machine (both
     * CPUs sit in the first stored piece, at their struct offsets). */
    {
        rebase_t r0 = { (uintptr_t)h.old_base, 0, (uintptr_t)h.old_rom, 0, h.rom_size };
        cpu65816_t tmp;
        memcpy(&tmp, buf + sizeof h + offsetof(snes_t, cpu), sizeof tmp);
        if (!cpu_ok(&r0, &tmp)) return -5;
        memcpy(&tmp, buf + sizeof h + offsetof(snes_t, sa1), sizeof tmp);
        if (!cpu_ok(&r0, &tmp)) return -5;
    }

    /* Keep the host side of the live machine. */
    uint8_t *rom = s->rom;
    uint32_t rom_size = s->rom_size, rom_mask = s->rom_mask;
    int deferred = s->deferred;
    int ws_pad = s->ws_pad;
    ppu_t *rppu = s->rppu, *rppu2 = s->rppu2;
    uint32_t *plog0 = s->plog[0], *plog1 = s->plog[1];
    uint32_t cap0 = s->plog_cap[0], cap1 = s->plog_cap[1];
    uint64_t (*prof_tick)(void) = s->prof_tick;
    int32_t watch_lo = s->watch_lo, watch_hi = s->watch_hi;
    void (*watch_hook)(snes_t *, uint32_t, uint8_t) = s->watch_hook;
    void (*ppu_write_hook)(snes_t *, int, int, uint8_t, uint8_t) = s->ppu_write_hook;
    cpu_glue_t gcpu, gsa1;
    uint8_t nat_cpu = s->cpu.native_on, nat_sa1 = s->sa1.native_on;
    glue_keep(&gcpu, &s->cpu);
    glue_keep(&gsa1, &s->sa1);

    size_t pos = sizeof h;
    for (int i = 0; i < 3; i++) {
        size_t n = k_piece[i][1] - k_piece[i][0];
        memcpy((uint8_t *)s + k_piece[i][0], buf + pos, n);
        pos += n;
    }

    s->rom = rom;
    s->rom_size = rom_size;
    s->rom_mask = rom_mask;
    s->deferred = deferred;
    s->ws_pad = ws_pad;
    ws_reset(s);
    s->rppu = rppu;
    s->rppu2 = rppu2;
    s->plog[0] = plog0;
    s->plog[1] = plog1;
    s->plog_cap[0] = cap0;
    s->plog_cap[1] = cap1;
    s->plog_len[0] = s->plog_len[1] = 0;
    s->plog_frame_at[0] = s->plog_frame_at[1] = 0;
    s->prof_tick = prof_tick;
    memset(&s->prof, 0, sizeof s->prof);
    s->prof_cpu_insns0 = s->cpu.insns;
    s->prof_sa1_insns0 = s->sa1.insns;
    s->watch_lo = watch_lo;
    s->watch_hi = watch_hi;
    s->watch_hook = watch_hook;
    s->ppu_write_hook = ppu_write_hook;
    glue_put(&s->cpu, &gcpu);
    glue_put(&s->sa1, &gsa1);
    s->cpu.native_on = nat_cpu;
    s->sa1.native_on = nat_sa1;

    rebase_t r = {
        (uintptr_t)h.old_base, (uintptr_t)s, (uintptr_t)h.old_rom, (uintptr_t)rom, rom_size,
    };
    rebase_cpu(&r, &s->cpu);
    rebase_cpu(&r, &s->sa1);

    /* Caches were not stored: decode everything again. */
    memset(s->ppu.dirty2, 1, sizeof s->ppu.dirty2);
    memset(s->ppu.dirty4, 1, sizeof s->ppu.dirty4);
    memset(s->ppu.dirty8, 1, sizeof s->ppu.dirty8);
    s->ppu.obj_dirty = 1;
    s->ppu.win_dirty = 1;

    snes_render_resync(s);
    return 0;
}
