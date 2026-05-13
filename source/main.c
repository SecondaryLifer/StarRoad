/* SMRPG -> 3DS native port -- M1n splash + IO trace.
 *
 * Brings up citro3d + citro2d, shows a splash on the top screen, draws the
 * static party-panel mockup on the bottom screen. Press A to invoke the
 * transpiled boot routine (smrpg_first_generated_function). Press START to
 * exit.
 *
 * Stub IO handlers count writes per (PPU/SA-1/CPU-IO) address so we can
 * see what the boot path is touching. The splash redraws after each boot
 * press to show the most-written IO addresses.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>
#include <setjmp.h>

/* Override libctru's default main-thread stack size. The transpiled boot
 * path has deep call chains that GCC at -O2 doesn't always tail-call-
 * optimize, so the default ~32 KB stack overflows almost immediately.
 * 16 MB is generous and fits easily on New 3DS. */
unsigned int __stacksize__ = 16 * 1024 * 1024;

#include <stdio.h>

#include "bottomscreen/party_panel.h"
#include "smrpg_generated.h"      /* from source/game/generated/ */
#include "cpu/cpu816.h"
#include "cpu/cpu816_bus.h"

/* M1p: load the 4 MB SMRPG ROM image into the bus's flat 16 MB RAM
 * buffer so transpiled code's now-real DATA_/CODE_ pointers actually
 * land on game data. SMRPG uses a SA-1 hybrid mapping where the
 * 4 MB ROM occupies banks $C0-$FF at $00:00-$FF:FF. We copy linearly:
 * ROM byte i lands at bus->ram[0xC00000 + i]. Mirrors at $00-$3F
 * $8000-$FFFF are deferred -- the boot's data accesses go through the
 * label-derived $C0-$FF addresses, which is the primary path. */
#define SMRPG_ROM_SIZE     0x400000u  /* 4 MB */
#define SMRPG_ROM_BUS_BASE 0xC00000u

static int  s_rom_loaded = 0;
static char s_rom_err[80];
static char s_persistent_hint[96];

static int load_rom_into_bus(smrpg_bus_t *bus, char *err_buf, size_t err_buf_sz) {
    FILE *f = fopen("romfs:/smrpg.sfc", "rb");
    if (!f) {
        snprintf(err_buf, err_buf_sz, "ROM open failed (romfs:/smrpg.sfc)");
        return -1;
    }
    size_t n = fread(bus->ram + SMRPG_ROM_BUS_BASE, 1, SMRPG_ROM_SIZE, f);
    fclose(f);
    if (n != SMRPG_ROM_SIZE) {
        snprintf(err_buf, err_buf_sz,
                 "ROM short read: got %zu / %u bytes", n, SMRPG_ROM_SIZE);
        return -1;
    }
    return 0;
}

static C2D_TextBuf  s_splash_buf;
static C2D_Text     s_splash_title;
static C2D_Text     s_splash_sub;
static C2D_Text     s_splash_hint;
static C2D_Text     s_splash_status;
static C2D_Text     s_splash_io[6];
static char         s_status_buf[256];   /* widened in M1z for EXC info */
static char         s_io_bufs[6][96];
static int          s_boot_runs = 0;

/* Per-IO-slot write counters. Slot indices match smrpg_bus_io_slot:
 *   0x000-0x0FF : $2100-$21FF PPU
 *   0x100-0x1FF : $2200-$22FF SA-1
 *   0x200-0x3FF : $4200-$43FF CPU IO
 */
static uint32_t s_io_write_counts[0x400];

/* Boot fuse: longjmp out of the transpiled call chain after N IO ops, so we
 * get visible counters even if the boot is stuck in a wait-for-handler loop.
 * Without this, splash never updates and we have no debug visibility. */
static jmp_buf s_boot_abort_jmp;
static int     s_boot_armed = 0;
static uint32_t s_io_total = 0;
static int     s_last_abort_was_fuse = 0;
static int     s_last_abort_kind = 0;   /* 0=none, 1=IO fuse, 2=Fn fuse, 3=ARM exception */

/* M1z: ARM exception handler. The boot has historically hard-crashed
 * Azahar whenever it ran past the fade animation. Install a handler
 * that catches data-abort / prefetch-abort / undef-inst / VFP faults
 * inside the boot, records what blew up, and longjmps back to the
 * main loop so we see the crash details instead of losing the app. */
typedef struct {
    int  valid;
    u32  type;
    u32  fsr;
    u32  far;
    u32  pc;
    u32  lr;
    u32  sp;
} smrpg_crash_info_t;
static volatile smrpg_crash_info_t s_crash_info;
static u8 s_exception_stack[0x1000] __attribute__((aligned(8)));

static void smrpg_exception_handler(ERRF_ExceptionInfo *excep, CpuRegisters *regs) {
    s_crash_info.valid = 1;
    s_crash_info.type  = (u32)excep->type;
    s_crash_info.fsr   = excep->fsr;
    s_crash_info.far   = excep->far;
    s_crash_info.pc    = regs->pc;
    s_crash_info.lr    = regs->lr;
    s_crash_info.sp    = regs->sp;
    if (s_boot_armed) {
        s_boot_armed = 0;
        s_last_abort_was_fuse = 1;
        s_last_abort_kind = 3;
        longjmp(s_boot_abort_jmp, 1);
    }
    /* Fault outside boot run: nothing we can do gracefully, let it
     * propagate to the OS exception screen. */
}
/* M1z: bump IO fuse back to 50M with the exception handler installed.
 * Now the boot reaches the historical crash zone but the handler
 * captures fault info before Azahar dies. */
#define BOOT_FUSE_IO_LIMIT 50000000u

static inline void fuse_tick(void) {
    s_io_total++;
    if (s_io_total > BOOT_FUSE_IO_LIMIT && s_boot_armed) {
        s_boot_armed = 0;
        s_last_abort_was_fuse = 1;
        s_last_abort_kind = 1;
        longjmp(s_boot_abort_jmp, 1);
    }
}

/* Counts every transpiled function entry so we catch pure-CPU runaway loops
 * (e.g. infinite recursion through main-game-loop routines that never hit
 * IO). Limit is generous: the boot reasonably entries ~50k functions before
 * settling into the main loop. */
static uint32_t s_fn_entries = 0;
/* M1v5: drop Fn fuse to 10M for fast diagnostic feedback. If the boot
 * truly converges, 10M will see it. If it hangs, we'll know in ~5 sec. */
#define BOOT_FUSE_FN_LIMIT 10000000u

void smrpg_fuse_tick(void) {
    s_fn_entries++;
    if (s_fn_entries > BOOT_FUSE_FN_LIMIT && s_boot_armed) {
        s_boot_armed = 0;
        s_last_abort_was_fuse = 1;
        s_last_abort_kind = 2;
        longjmp(s_boot_abort_jmp, 1);
    }
}

/* M1t per-function call counter. Each transpiled function passes its
 * unique ID; the transpiler also emits `smrpg_fn_names[]` so we can
 * look up the routine name to display on the splash. 6K functions max,
 * uint32 counter = 24 KB, neglibile. Tracks the single hottest fn and
 * the last fn entered (= leaf when fuse trips). */
#define SMRPG_MAX_FN_IDS 20000
static uint32_t s_fn_call_counts[SMRPG_MAX_FN_IDS];
static int      s_last_fn_id   = -1;
static int      s_hottest_fn_id = -1;
static uint32_t s_hottest_fn_count = 0;
extern const char *const smrpg_fn_names[];    /* defined in generated.c */
extern const int         smrpg_fn_names_count;

void smrpg_fuse_tick_id(int id) {
    s_fn_entries++;
    s_last_fn_id = id;
    if ((unsigned)id < SMRPG_MAX_FN_IDS) {
        uint32_t c = ++s_fn_call_counts[id];
        if (c > s_hottest_fn_count) {
            s_hottest_fn_count = c;
            s_hottest_fn_id    = id;
        }
    }
    if (s_fn_entries > BOOT_FUSE_FN_LIMIT && s_boot_armed) {
        s_boot_armed = 0;
        s_last_abort_was_fuse = 1;
        s_last_abort_kind = 2;
        longjmp(s_boot_abort_jmp, 1);
    }
}

/* M1q-trace: dispatch-fire counter so we can see on-device whether the
 * lowered JMP (addr,x) switches actually run. Top-1 (table,entry,count)
 * surfaces on the splash. We only track the single hottest pair to avoid
 * a sort on every tick — replace if the new count exceeds the stored. */
static uint32_t s_dispatch_total;
static uint32_t s_dispatch_top_table;
static int      s_dispatch_top_entry;
static uint32_t s_dispatch_top_count;
/* Per-table running counts for the slot we currently track. Reset when a
 * different (table,entry) overtakes the leader. Cheap and good enough to
 * confirm whether the decompressor is reaching its $FF terminator. */
static uint32_t s_dispatch_cur_count;
static uint32_t s_dispatch_cur_table;
static int      s_dispatch_cur_entry = -1;

/* M1u-trace: dedicated counter for the decompressor's end-of-stream
 * marker. CODE_C0FBCA is dispatch entry 15 of DATA_C0FBCC (byte $FF in
 * the compressed stream). Each fire = one successful decompressor call
 * that ran to completion. If this stays 0 while Disp ticks into the
 * millions, the decompressor is never terminating. */
static uint32_t s_decomp_eos_fires;
/* Also keep per-entry counts for the C0FBCC table so we can see which
 * handler dominates if EOS doesn't fire. */
static uint32_t s_c0fbcc_entry_hits[16];

void smrpg_dispatch_trace(uint32_t table, int entry) {
    s_dispatch_total++;
    if (table == 0xC0FBCCu && (unsigned)entry < 16) {
        s_c0fbcc_entry_hits[entry]++;
        if (entry == 15) s_decomp_eos_fires++;
    }
    if (table == s_dispatch_cur_table && entry == s_dispatch_cur_entry) {
        s_dispatch_cur_count++;
    } else {
        s_dispatch_cur_table = table;
        s_dispatch_cur_entry = entry;
        s_dispatch_cur_count = 1;
    }
    if (s_dispatch_cur_count > s_dispatch_top_count) {
        s_dispatch_top_table = table;
        s_dispatch_top_entry = entry;
        s_dispatch_top_count = s_dispatch_cur_count;
    }
}

/* M2e-trace: record consecutive-read streaks. The boot's poll loop reads
 * the same address millions of times in a row; the address with the
 * longest run is almost certainly the flag it's waiting on. */
static uint32_t s_trace_last_addr = 0xFFFFFFFF;
static uint32_t s_trace_streak = 0;
static uint32_t s_trace_hot_addr = 0;
static uint32_t s_trace_hot_streak = 0;

/* Per-bank counters: 200M test showed no consecutive reads anywhere, so
 * the boot might be polling multiple addresses or reading sequentially.
 * Per-bank counters reveal which memory REGION is hot even if no single
 * address dominates. */
static uint32_t s_reads_per_bank[256];
/* Within bank $00 specifically (where 99%+ of reads landed), break down
 * by 256-byte page so we can tell which region: WRAM-mirror ($0000-$1FFF),
 * SA-1 BWRAM ($6000-$7FFF), or ROM ($8000-$FFFF). */
static uint32_t s_reads_per_page_bank0[256];

/* Direct-page byte-level counters for $00:0000-$00:00FF (since 175M of
 * 225M reads concentrated there). Tells us which specific DP variable
 * the boot is hammering. */
static uint32_t s_reads_per_dp_byte[256];
static uint32_t s_total_traced_reads = 0;

void smrpg_bus_trace_read(uint32_t addr) {
    s_total_traced_reads++;
    uint8_t bank = (addr >> 16) & 0xFF;
    s_reads_per_bank[bank]++;
    if (bank == 0) {
        uint8_t page = (addr >> 8) & 0xFF;
        s_reads_per_page_bank0[page]++;
        if (page == 0) {
            s_reads_per_dp_byte[addr & 0xFF]++;
        }
    }
    if (addr == s_trace_last_addr) {
        s_trace_streak++;
        if (s_trace_streak > s_trace_hot_streak) {
            s_trace_hot_streak = s_trace_streak;
            s_trace_hot_addr = addr;
        }
    } else {
        s_trace_last_addr = addr;
        s_trace_streak = 1;
    }
}

/* Find the bank with the most reads (returns -1 if none traced yet). */
static int hottest_bank(void) {
    int hot = -1;
    uint32_t hc = 0;
    for (int i = 0; i < 256; i++) {
        if (s_reads_per_bank[i] > hc) {
            hc = s_reads_per_bank[i];
            hot = i;
        }
    }
    return hot;
}

/* Hottest 256-byte page within bank $00 (returns -1 if none). */
static int hottest_page_bank0(void) {
    int hot = -1;
    uint32_t hc = 0;
    for (int i = 0; i < 256; i++) {
        if (s_reads_per_page_bank0[i] > hc) {
            hc = s_reads_per_page_bank0[i];
            hot = i;
        }
    }
    return hot;
}

/* Find top-3 DP byte addresses by read count. */
static void top3_dp(int out_idx[3], uint32_t out_cnt[3]) {
    for (int j = 0; j < 3; j++) { out_idx[j] = -1; out_cnt[j] = 0; }
    for (int i = 0; i < 256; i++) {
        uint32_t c = s_reads_per_dp_byte[i];
        for (int j = 0; j < 3; j++) {
            if (c > out_cnt[j]) {
                for (int k = 2; k > j; k--) {
                    out_cnt[k] = out_cnt[k-1];
                    out_idx[k] = out_idx[k-1];
                }
                out_cnt[j] = c;
                out_idx[j] = i;
                break;
            }
        }
    }
}

/* M1v9 revert: M1v4 had DMA writes skip fuse_tick so the fade animation
 * could complete, but on Azahar that let the boot run far past where it
 * had ever run before AND ended in a hard crash (user reports app dies
 * the moment A is pressed). Re-include DMA in the fuse so the boot
 * trips early and we can characterize the new crash incrementally. The
 * unused flag is kept around (no harm) in case we want to selectively
 * suppress in the future. */
static int s_in_dma_dispatch;

static void io_log_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    int slot = smrpg_bus_io_slot(addr);
    if (slot >= 0 && slot < 0x400) {
        s_io_write_counts[slot]++;
    }
    bus->ram[addr & (SMRPG_BUS_SIZE - 1)] = v;
    /* M2: re-add M1x's exemption now that the M1z exception handler
     * can recover from any latent crash. MDMA-to-$2100 is the fade-
     * brightness pattern and should not eat the budget. CPU-direct
     * STA $2100 still counts. */
    if (s_in_dma_dispatch && (addr & 0xFFFF) == 0x2100) return;
    fuse_tick();
}

/* M2a: NMI/vblank stubs.
 * The boot path waits for vblank by polling $4210 (read-clear NMI flag,
 * bit 7) and/or $4212 (HVBlank status, bit 7 = vblank). With no handler
 * those reads return 0x00 from the RAM fallback, and the BPL loops never
 * exit. Returning 0x80 always-pending lets each boot pass complete one
 * iteration and return to the splash. Real frame timing comes later.
 */
/* $4210/$4212 must TOGGLE so the boot's wait-for-edge loops actually exit.
 * Returning a constant 0x80 made BPL/BMI loops spin forever depending on
 * which way they read the flag. Alternating between 0x80 and 0x00 simulates
 * vblank transitions and lets BOTH "wait for set" and "wait for clear"
 * patterns make progress. */
static uint8_t s_rdnmi_toggle;
static uint8_t s_hvbjoy_toggle;
static uint8_t io_rdnmi_read(smrpg_bus_t *bus, uint32_t addr) {
    (void)bus; (void)addr;
    fuse_tick();
    s_rdnmi_toggle ^= 0x80;
    return s_rdnmi_toggle;
}
static uint8_t io_hvbjoy_read(smrpg_bus_t *bus, uint32_t addr) {
    (void)bus; (void)addr;
    fuse_tick();
    s_hvbjoy_toggle ^= 0x80;
    return s_hvbjoy_toggle;
}

/* M2b: VRAM write tracking.
 * SNES PPU VRAM is 64 KB (32 K words). Writes go through:
 *   $2115 VRAMAddressIncrementMode — bit 7=incr-on-$2119, else $2118.
 *                                    bits 0-1 = increment 1/32/128/128.
 *   $2116/$2117 = address lo/hi (15-bit word address).
 *   $2118 = data lo, $2119 = data hi.
 * For M2b we just buffer everything; no rendering. Visibility: the
 * splash shows total VRAM bytes written.
 */
static uint8_t  s_vram[0x10000];      /* 64 KB byte view */
static uint16_t s_vram_word_addr = 0; /* 15-bit; we just mask before use */
static uint8_t  s_vram_incr_mode = 0; /* contents of $2115 */
static uint32_t s_vram_writes = 0;

static const uint16_t VRAM_INCR_TABLE[4] = {1, 32, 128, 128};

static void io_vram_addr_lo_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    s_vram_word_addr = (s_vram_word_addr & 0xFF00) | v;
}
static void io_vram_addr_hi_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    s_vram_word_addr = (s_vram_word_addr & 0x00FF) | ((uint16_t)v << 8);
}
static void io_vram_incr_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    s_vram_incr_mode = v;
}
static void io_vram_data_lo_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    uint32_t byte_addr = ((uint32_t)(s_vram_word_addr & 0x7FFF)) * 2;
    s_vram[byte_addr] = v;
    s_vram_writes++;
    if (!(s_vram_incr_mode & 0x80)) {
        s_vram_word_addr += VRAM_INCR_TABLE[s_vram_incr_mode & 0x03];
    }
}
static void io_vram_data_hi_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    uint32_t byte_addr = ((uint32_t)(s_vram_word_addr & 0x7FFF)) * 2 + 1;
    s_vram[byte_addr] = v;
    s_vram_writes++;
    if (s_vram_incr_mode & 0x80) {
        s_vram_word_addr += VRAM_INCR_TABLE[s_vram_incr_mode & 0x03];
    }
}

/* M2c: CGRAM (palette) write tracking.
 * SNES CGRAM is 512 bytes = 256 colors in BGR555 format.
 *   $2121 CGRAMAddress — sets the byte address (auto-increment after each $2122 write).
 *   $2122 CGRAMData — write low byte then high byte alternating; address only
 *                     advances after the second write.
 * The toggle latch (s_cgram_latch) tracks low/high half. SNES quirk: the
 * address register $2121 is byte-granular but writes alternate halves.
 */
static uint8_t  s_cgram[512];
static uint16_t s_cgram_addr = 0;
static uint8_t  s_cgram_latch = 0;
static uint32_t s_cgram_writes = 0;

static void io_cgram_addr_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    s_cgram_addr = ((uint16_t)v) * 2;   /* $2121 is colour-index, *2 = byte addr */
    s_cgram_latch = 0;
}
static void io_cgram_data_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus; (void)addr;
    if (s_cgram_addr < sizeof s_cgram) {
        s_cgram[s_cgram_addr] = v;
        s_cgram_writes++;
        s_cgram_addr++;
    }
}

/* M2d: General-purpose DMA channels.
 *   $4300 + N*0x10 + 0 = DMAPN  (params: dir, B-bus mode, mode bits 1-0)
 *   $4300 + N*0x10 + 1 = BBADN  (B-bus dest = $21XX low byte)
 *   $4300 + N*0x10 + 2 = A1TLN  (A-bus src lo)
 *   $4300 + N*0x10 + 3 = A1THN  (A-bus src hi)
 *   $4300 + N*0x10 + 4 = A1BN   (A-bus src bank)
 *   $4300 + N*0x10 + 5 = DASLN  (count lo)
 *   $4300 + N*0x10 + 6 = DASHN  (count hi)
 * $420B (MDMAEN): write — bit N triggers channel N. Count=0 means 64KB.
 *
 * Transfer modes (bits 1-0 of DMAPN):
 *   0: 1 byte  to 1 reg  (B+0)
 *   1: 2 bytes to 2 regs (B+0, B+1)
 *   2: 2 bytes to 1 reg  (B+0, B+0)
 *   3: 4 bytes to 2 regs (B+0, B+0, B+1, B+1)
 *   4: 4 bytes to 4 regs (B+0..B+3)
 *
 * Bit 4 of DMAPN: 1 = fixed A-bus address; 0 = increment.
 * Bit 3 of DMAPN: 1 = decrement increment; 0 = increment (normal).
 * Bit 7: direction. 1 = B→A (PPU reads), 0 = A→B (the common case).
 */
static uint8_t  s_dma_regs[8][0x10];
static uint32_t s_dma_transfers = 0;
static uint32_t s_dma_bytes = 0;
/* Record the B-bus destination ($21XX low byte) of the LAST DMA transfer
 * so we know whether boot DMAs were targeting VRAM ($18-$19), CGRAM ($22),
 * or something else. */
static uint8_t  s_last_dma_b_target = 0xFF;
static uint32_t s_last_dma_count = 0;

static void io_dma_chan_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)bus;
    uint32_t off = (addr & 0xFFFF) - 0x4300;
    uint32_t ch = (off >> 4) & 0x07;
    uint32_t reg = off & 0x0F;
    s_dma_regs[ch][reg] = v;
}

/* MDMAEN trigger: for each set bit in v, run that channel. */
static void io_mdmaen_write(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    (void)addr;
    s_in_dma_dispatch = 1;
    for (int ch = 0; ch < 8; ch++) {
        if (!(v & (1 << ch))) continue;
        uint8_t  param  = s_dma_regs[ch][0];
        uint8_t  bbase  = s_dma_regs[ch][1];     /* $21XX low byte */
        uint16_t a_off  = (uint16_t)s_dma_regs[ch][2] |
                          ((uint16_t)s_dma_regs[ch][3] << 8);
        uint8_t  a_bank = s_dma_regs[ch][4];
        uint32_t count  = (uint32_t)s_dma_regs[ch][5] |
                          ((uint32_t)s_dma_regs[ch][6] << 8);
        if (count == 0) count = 0x10000;
        uint8_t mode = param & 0x07;
        uint8_t fixed = param & 0x08;        /* B side mode oddities; ignore for now */
        uint8_t a_dir = (param & 0x10) ? 0 : ((param & 0x08) ? -1 : 1);
        /* Re-derive A direction cleanly: bit 3=decrement, bit 4=fixed. */
        a_dir = (param & 0x10) ? 0 : ((param & 0x08) ? (uint8_t)-1 : 1);
        (void)fixed;

        /* The per-mode B-offset pattern: which $21XX register each byte goes to. */
        static const uint8_t b_off[8][4] = {
            {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1},
            {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1},
        };
        uint8_t bsteps = (mode == 0 || mode == 2 || mode == 6) ? 1 :
                         (mode == 1 || mode == 5) ? 2 :
                         (mode == 3 || mode == 7) ? 4 :
                         (mode == 4) ? 4 : 1;
        (void)bsteps;

        uint32_t step = 0;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t a_addr = ((uint32_t)a_bank << 16) | a_off;
            uint8_t b_target = bbase + b_off[mode][step & 0x3];
            if (param & 0x80) {
                /* B->A (PPU read into RAM). Rare in boot. Ignored for now. */
            } else {
                /* A->B. The common direction. Read source byte, write to $21XX. */
                uint8_t byte_val = bus->ram[a_addr & (SMRPG_BUS_SIZE - 1)];
                uint32_t b_addr = 0x002100 + b_target;
                smrpg_bus_write8(bus, b_addr, byte_val);
            }
            if (a_dir) {
                a_off = (uint16_t)(a_off + (int8_t)a_dir);
            }
            step++;
            s_dma_bytes++;
        }
        /* Per SNES manual: writeback the consumed count = 0. */
        s_dma_regs[ch][5] = 0;
        s_dma_regs[ch][6] = 0;
        s_dma_transfers++;
        s_last_dma_b_target = bbase;
        s_last_dma_count = count;
    }
    s_in_dma_dispatch = 0;
}

static uint32_t slot_to_addr(int slot) {
    if (slot < 0x100)  return 0x2100 + slot;
    if (slot < 0x200)  return 0x2200 + (slot - 0x100);
    return 0x4200 + (slot - 0x200);
}

static void install_io_handlers(smrpg_bus_t *bus) {
    for (int i = 0; i < 0x400; i++) {
        bus->io_write[i] = io_log_write;
    }
    /* M2a: vblank-poll stubs. Slot indices: $4210 -> 0x210, $4212 -> 0x212. */
    bus->io_read[0x210] = io_rdnmi_read;
    bus->io_read[0x212] = io_hvbjoy_read;
    /* M2b: VRAM write tracking. Slot indices: $2115 -> 0x015, $2116 -> 0x016,
     * $2117 -> 0x017, $2118 -> 0x018, $2119 -> 0x019. */
    bus->io_write[0x015] = io_vram_incr_write;
    bus->io_write[0x016] = io_vram_addr_lo_write;
    bus->io_write[0x017] = io_vram_addr_hi_write;
    bus->io_write[0x018] = io_vram_data_lo_write;
    bus->io_write[0x019] = io_vram_data_hi_write;
    /* M2c: CGRAM (palette). $2121 -> 0x021, $2122 -> 0x022. */
    bus->io_write[0x021] = io_cgram_addr_write;
    bus->io_write[0x022] = io_cgram_data_write;
    /* M2d: DMA. $420B -> 0x20B (MDMAEN); $4300-$437F -> 0x300-0x37F. */
    bus->io_write[0x20B] = io_mdmaen_write;
    for (int s = 0x300; s < 0x380; s++) {
        bus->io_write[s] = io_dma_chan_write;
    }
}

static void splash_init(void) {
    s_splash_buf = C2D_TextBufNew(2048);
    C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- M2");
    C2D_TextOptimize(&s_splash_title);
    C2D_TextParse(&s_splash_sub, s_splash_buf,
        "Boot path transpiled. Press A to run, START to exit.");
    C2D_TextOptimize(&s_splash_sub);
    C2D_TextParse(&s_splash_hint, s_splash_buf,
        "Top IO writes appear below after first run.");
    C2D_TextOptimize(&s_splash_hint);
    s_status_buf[0] = 0;
    C2D_TextParse(&s_splash_status, s_splash_buf, " ");
    C2D_TextOptimize(&s_splash_status);
    for (int i = 0; i < 6; i++) {
        s_io_bufs[i][0] = 0;
        C2D_TextParse(&s_splash_io[i], s_splash_buf, " ");
        C2D_TextOptimize(&s_splash_io[i]);
    }
}

static void splash_fini(void) {
    C2D_TextBufDelete(s_splash_buf);
}

/* Sort IO slots by write count descending; populate s_splash_io with top-N. */
static void refresh_io_lines(void) {
    int top_idx[6] = {-1,-1,-1,-1,-1,-1};
    uint32_t top_cnt[6] = {0,0,0,0,0,0};
    for (int i = 0; i < 0x400; i++) {
        uint32_t c = s_io_write_counts[i];
        if (c == 0) continue;
        for (int j = 0; j < 6; j++) {
            if (c > top_cnt[j]) {
                for (int k = 5; k > j; k--) {
                    top_cnt[k] = top_cnt[k-1];
                    top_idx[k] = top_idx[k-1];
                }
                top_cnt[j] = c;
                top_idx[j] = i;
                break;
            }
        }
    }
    C2D_TextBufClear(s_splash_buf);
    C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- M2");
    C2D_TextOptimize(&s_splash_title);
    C2D_TextParse(&s_splash_sub, s_splash_buf,
        "Boot path transpiled. Press A to re-run, START to exit.");
    C2D_TextOptimize(&s_splash_sub);
    C2D_TextParse(&s_splash_hint, s_splash_buf,
        "Top IO writes (cumulative across runs):");
    C2D_TextOptimize(&s_splash_hint);
    snprintf(s_status_buf, sizeof s_status_buf,
        "Boots:%d %s Fn:%lu IO:%lu V:%lu C:%lu DMA:%lu/%lu",
        s_boot_runs,
        s_last_abort_was_fuse ? "FUSE" : "OK",
        (unsigned long)s_fn_entries,
        (unsigned long)s_io_total,
        (unsigned long)s_vram_writes,
        (unsigned long)s_cgram_writes,
        (unsigned long)s_dma_transfers,
        (unsigned long)s_dma_bytes);
    C2D_TextParse(&s_splash_status, s_splash_buf, s_status_buf);
    C2D_TextOptimize(&s_splash_status);
    for (int j = 0; j < 6; j++) {
        if (top_idx[j] < 0) {
            s_io_bufs[j][0] = 0;
        } else {
            uint32_t a = slot_to_addr(top_idx[j]);
            const char *bank = "??";
            if (a >= 0x2100 && a <= 0x21FF) bank = "PPU";
            else if (a >= 0x2200 && a <= 0x22FF) bank = "SA1";
            else if (a >= 0x4200 && a <= 0x43FF) bank = "CPU";
            snprintf(s_io_bufs[j], sizeof s_io_bufs[j],
                "$%04lX [%s] x %lu",
                (unsigned long)a, bank, (unsigned long)top_cnt[j]);
        }
        C2D_TextParse(&s_splash_io[j], s_splash_buf,
            s_io_bufs[j][0] ? s_io_bufs[j] : " ");
        C2D_TextOptimize(&s_splash_io[j]);
    }
}

/* Convert SNES BGR555 (15-bit) to 3DS RGBA8888. */
static u32 bgr555_to_rgba(uint16_t bgr) {
    uint8_t r = (bgr & 0x1F) * 0xFF / 0x1F;
    uint8_t g = ((bgr >> 5) & 0x1F) * 0xFF / 0x1F;
    uint8_t b = ((bgr >> 10) & 0x1F) * 0xFF / 0x1F;
    return C2D_Color32(r, g, b, 0xFF);
}

/* Draw the CGRAM palette as a 16x16 grid of colored squares (256 colors). */
static void draw_cgram_swatch(C3D_RenderTarget *top, float ox, float oy, float cell) {
    (void)top;
    for (int i = 0; i < 256; i++) {
        uint16_t bgr = (uint16_t)s_cgram[i * 2] | ((uint16_t)s_cgram[i * 2 + 1] << 8);
        u32 rgba = bgr555_to_rgba(bgr);
        int x = i & 0xF;
        int y = i >> 4;
        C2D_DrawRectSolid(ox + x * cell, oy + y * cell, 0.4f,
                          cell - 1.0f, cell - 1.0f, rgba);
    }
}

/* Draw a "heatmap" of the first 64 KB of VRAM as 32×32 cells where each
 * cell's brightness comes from the average byte value of the 64 bytes
 * it represents. Down-sampled from 64×64 to keep us comfortably under
 * citro2d's batched-object limit per frame. */
static void draw_vram_heatmap(C3D_RenderTarget *top, float ox, float oy, float cell) {
    (void)top;
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            int base = (y * 32 + x) * 64;
            uint32_t sum = 0;
            for (int k = 0; k < 64; k++) sum += s_vram[base + k];
            uint8_t v = (uint8_t)(sum / 64);
            u32 rgba = C2D_Color32(v, v, v, 0xFF);
            C2D_DrawRectSolid(ox + x * cell, oy + y * cell, 0.4f,
                              cell, cell, rgba);
        }
    }
}

static void splash_draw(C3D_RenderTarget *top) {
    const u32 bg     = C2D_Color32(0x08, 0x08, 0x10, 0xFF);
    const u32 white  = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    const u32 dim    = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);
    const u32 accent = C2D_Color32(0x80, 0xFF, 0x80, 0xFF);

    C2D_TargetClear(top, bg);
    C2D_SceneBegin(top);

    C2D_DrawText(&s_splash_title,  C2D_WithColor,   8.0f,  4.0f, 0.5f, 0.55f, 0.55f, white);
    /* M1v6: the hint line was being parsed but never drawn. ROM-status
     * messages (loaded / load FAILED) have been invisible the whole time.
     * Render it just under the title now. */
    C2D_DrawText(&s_splash_hint,   C2D_WithColor,   8.0f, 18.0f, 0.5f, 0.34f, 0.34f, dim);
    C2D_DrawText(&s_splash_status, C2D_WithColor,   8.0f, 32.0f, 0.5f, 0.34f, 0.34f, accent);
    C2D_DrawText(&s_splash_sub,    C2D_WithColor,   8.0f, 52.0f, 0.5f, 0.34f, 0.34f, dim);

    /* CGRAM swatch: 16x16 grid of 6px squares = 96px wide, on the left. */
    draw_cgram_swatch(top, 8.0f, 70.0f, 6.0f);

    /* VRAM heatmap: 32x32 cells of 4px each = 128px square. */
    draw_vram_heatmap(top, 120.0f, 70.0f, 4.0f);

    /* IO list to the right of the heatmap. */
    float y = 70.0f;
    for (int j = 0; j < 6; j++) {
        if (s_io_bufs[j][0]) {
            C2D_DrawText(&s_splash_io[j], C2D_WithColor,
                256.0f, y, 0.5f, 0.36f, 0.36f, white);
            y += 16.0f;
        }
    }
}

/* Live status updated every frame (independent of boot runs) so we can see
 * the main loop is alive even before any boot press, and what keys are
 * being seen. */
static uint32_t s_frame = 0;
static u32      s_last_kdown = 0;
static u32      s_last_kheld = 0;
static u32      s_kdown_seen = 0;   /* OR of every kDown bit ever seen */

static void refresh_live_status(void) {
    /* Append the live state into s_status_buf without disturbing post-boot
     * fields. Use a separate buffer + text slot? Simpler: rebuild here. */
    int t_idx[3]; uint32_t t_cnt[3];
    top3_dp(t_idx, t_cnt);
    /* Read the 24-bit pointer stored at DP $20:$21:$22 from the bus's RAM.
     * If this points into the ROM range ($C0:0000+), the boot is trying
     * to dereference ROM data we haven't loaded into the runtime. */
    smrpg_bus_t *bus = smrpg_first_generated_bus();
    uint32_t ptr_20 = (uint32_t)bus->ram[0x20]
                    | ((uint32_t)bus->ram[0x21] << 8)
                    | ((uint32_t)bus->ram[0x22] << 16);
    const char *hot_name = "?";
    if (s_hottest_fn_id >= 0 && s_hottest_fn_id < smrpg_fn_names_count) {
        hot_name = smrpg_fn_names[s_hottest_fn_id];
    }
    const char *last_name = "?";
    if (s_last_fn_id >= 0 && s_last_fn_id < smrpg_fn_names_count) {
        last_name = smrpg_fn_names[s_last_fn_id];
    }
    /* Scan for the hottest CODE_ function (skip numeric-only IDs like
     * smrpg_8386469 which are stubs for JSL $7FF7A5 etc.). Linear over
     * all IDs but only runs once per status refresh. */
    int code_top_id = -1;
    uint32_t code_top_count = 0;
    for (int i = 0; i < smrpg_fn_names_count; i++) {
        if (s_fn_call_counts[i] <= code_top_count) continue;
        const char *nm = smrpg_fn_names[i];
        if (nm[0] != 'C') continue;   /* skip stubs whose names are pure digits */
        code_top_count = s_fn_call_counts[i];
        code_top_id    = i;
    }
    const char *code_hot_name =
        (code_top_id >= 0) ? smrpg_fn_names[code_top_id] : "?";
    /* Find the hottest entry of DATA_C0FBCC for the splash. */
    int   c0_top_entry = -1;
    uint32_t c0_top_hits = 0;
    for (int i = 0; i < 16; i++) {
        if (s_c0fbcc_entry_hits[i] > c0_top_hits) {
            c0_top_hits  = s_c0fbcc_entry_hits[i];
            c0_top_entry = i;
        }
    }
    const char *abort_label =
        s_last_abort_kind == 1 ? "IO" :
        s_last_abort_kind == 2 ? "FN" :
        s_last_abort_kind == 3 ? "EXC" :
        (s_boot_runs ? "OK" : "-");
    int len = snprintf(s_status_buf, sizeof s_status_buf,
        "B:%d %s Fn:%lu hot=%s x%lu C=%s x%lu DMA:%lu/%lu->%02X EOS:%lu",
        s_boot_runs,
        abort_label,
        (unsigned long)s_fn_entries,
        hot_name,
        (unsigned long)s_hottest_fn_count,
        code_hot_name,
        (unsigned long)code_top_count,
        (unsigned long)s_dma_transfers,
        (unsigned long)s_dma_bytes,
        (unsigned)s_last_dma_b_target,
        (unsigned long)s_decomp_eos_fires);
    if (s_crash_info.valid && len > 0 && len < (int)sizeof s_status_buf) {
        snprintf(s_status_buf + len, sizeof s_status_buf - len,
            " | EXC t=%lu PC=%08lX FAR=%08lX FSR=%lX",
            (unsigned long)s_crash_info.type,
            (unsigned long)s_crash_info.pc,
            (unsigned long)s_crash_info.far,
            (unsigned long)s_crash_info.fsr);
    }
    (void)c0_top_entry;
    (void)c0_top_hits;
    (void)ptr_20;
    (void)last_name;
    (void)t_idx;
    (void)t_cnt;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    gfxInitDefault();
    /* M1z: install the ARM exception handler before any boot code can
     * run. After this call any data-abort / prefetch-abort / undef-inst
     * inside this thread invokes smrpg_exception_handler on its own
     * stack, captures the fault, and longjmps to the boot's setjmp. */
    threadOnException(smrpg_exception_handler,
                      s_exception_stack + sizeof(s_exception_stack),
                      NULL);
    /* M1p: mount the bundled romfs that the .3dsx/.cia carry. The full
     * SMRPG ROM ships inside romfs/smrpg.sfc (staged by tools/extract_rom
     * after SHA-256 validation), so we can fopen("romfs:/smrpg.sfc"). */
    Result rfs_rc = romfsInit();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    /* Bumped from default 4096 to 16384 — the VRAM heatmap + CGRAM swatch
     * alone draw ~2.5k rects per frame, plus there's text and the party
     * panel on the bottom screen. Default would overflow and corrupt
     * geometry. */
    C2D_Init(16384);
    C2D_Prepare();

    C3D_RenderTarget *top    = C2D_CreateScreenTarget(GFX_TOP,    GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    splash_init();
    party_panel_init();

    /* Wire IO write counters into the bus the wrapper holds. */
    install_io_handlers(smrpg_first_generated_bus());

    /* M1p: pull the ROM into the bus before the user can press KEY_A.
     * If load fails, keep running so the splash can show the error, but
     * leave s_rom_loaded=0 so we refuse to launch the transpiled boot
     * (it would dereference zeros and trip the fuse). */
    if (R_FAILED(rfs_rc)) {
        snprintf(s_rom_err, sizeof s_rom_err, "romfsInit failed: 0x%08lX",
                 (unsigned long)rfs_rc);
    } else if (load_rom_into_bus(smrpg_first_generated_bus(),
                                 s_rom_err, sizeof s_rom_err) == 0) {
        s_rom_loaded = 1;
    }
    /* Persistent ROM-status hint string. refresh_live_status() re-applies
     * this verbatim each tick so it doesn't get clobbered by transient
     * messages -- without that, the "ROM load FAILED" message would only
     * be visible for the first ~130ms after launch and the user couldn't
     * tell why pressing A does nothing. */
    if (s_rom_loaded) {
        snprintf(s_persistent_hint, sizeof s_persistent_hint,
            "ROM OK build %s. Press A.", __TIME__);
    } else {
        snprintf(s_persistent_hint, sizeof s_persistent_hint,
            "ROM FAILED: %s", s_rom_err);
    }
    C2D_TextParse(&s_splash_hint, s_splash_buf, s_persistent_hint);
    C2D_TextOptimize(&s_splash_hint);

    cpu816_t cpu;
    cpu816_reset(&cpu);

    while (aptMainLoop()) {
        hidScanInput();
        u32 kDown = hidKeysDown();
        s_last_kdown = kDown;
        s_kdown_seen |= kDown;
        s_last_kheld = hidKeysHeld();
        if (kDown & KEY_START) break;
        if ((kDown & KEY_A) && s_rom_loaded) {
            s_io_total = 0;
            s_fn_entries = 0;
            s_last_abort_was_fuse = 0;
            s_last_abort_kind = 0;
            s_trace_last_addr = 0xFFFFFFFF;
            s_trace_streak = 0;
            s_trace_hot_addr = 0;
            s_trace_hot_streak = 0;
            s_total_traced_reads = 0;
            memset(s_reads_per_bank, 0, sizeof s_reads_per_bank);
            memset(s_reads_per_page_bank0, 0, sizeof s_reads_per_page_bank0);
            memset(s_reads_per_dp_byte, 0, sizeof s_reads_per_dp_byte);
            /* M1q-trace: reset dispatch counters per boot run. */
            s_dispatch_total = 0;
            s_dispatch_top_table = 0;
            s_dispatch_top_entry = -1;
            s_dispatch_top_count = 0;
            s_dispatch_cur_table = 0;
            s_dispatch_cur_entry = -1;
            s_dispatch_cur_count = 0;
            /* M1t: reset per-function hit counters. memset is ~80 KB but
             * runs in microseconds — cheap compared to the boot itself. */
            memset(s_fn_call_counts, 0, sizeof s_fn_call_counts);
            s_last_fn_id = -1;
            s_hottest_fn_id = -1;
            s_hottest_fn_count = 0;
            s_decomp_eos_fires = 0;
            memset(s_c0fbcc_entry_hits, 0, sizeof s_c0fbcc_entry_hits);
            s_dma_transfers = 0;
            s_dma_bytes = 0;
            s_last_dma_b_target = 0xFF;
            s_last_dma_count = 0;
            s_in_dma_dispatch = 0;
            s_crash_info.valid = 0;
            s_boot_armed = 1;
            if (setjmp(s_boot_abort_jmp) == 0) {
                cpu816_reset(&cpu);
                smrpg_first_generated_function(&cpu);
            }
            s_boot_armed = 0;
            s_boot_runs++;
            refresh_io_lines();
        }
        if (kDown & KEY_SELECT) {
            /* Inject a test palette + test VRAM pattern so we can verify
             * the renderer pipeline works even though the boot is stuck
             * before any real upload. */
            for (int i = 0; i < 256; i++) {
                /* Smooth rainbow ramp across 256 entries. */
                uint16_t r = (i & 0x1F);
                uint16_t g = ((i >> 1) & 0x1F);
                uint16_t b = ((i >> 2) & 0x1F);
                uint16_t bgr = r | (g << 5) | (b << 10);
                s_cgram[i * 2]     = (uint8_t)bgr;
                s_cgram[i * 2 + 1] = (uint8_t)(bgr >> 8);
            }
            /* Test VRAM pattern: gradient across address range. */
            for (int i = 0; i < 0x10000; i++) {
                s_vram[i] = (uint8_t)(i >> 8);
            }
            s_cgram_writes = 256;
            s_vram_writes = 0x10000;
            refresh_io_lines();
        }

        s_frame++;
        /* Update live status text every 8 frames (cheap enough). */
        if ((s_frame & 0x07) == 0) {
            refresh_live_status();
            C2D_TextBufClear(s_splash_buf);
            C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- live");
            C2D_TextOptimize(&s_splash_title);
            /* Show input pipeline state. `seen` is the OR of every kDown
             * bit ever observed in this session, so it captures keys you
             * pressed earlier too. If `seen` is 00000000 after pressing
             * buttons, Azahar simply isn't routing input to the app. */
            char sub[120];
            snprintf(sub, sizeof sub,
                "kdown=%08lX held=%08lX seen=%08lX",
                (unsigned long)s_last_kdown,
                (unsigned long)s_last_kheld,
                (unsigned long)s_kdown_seen);
            C2D_TextParse(&s_splash_sub, s_splash_buf, sub);
            C2D_TextOptimize(&s_splash_sub);
            C2D_TextParse(&s_splash_hint, s_splash_buf,
                s_persistent_hint[0] ? s_persistent_hint
                                     : "Live status updates every frame:");
            C2D_TextOptimize(&s_splash_hint);
            C2D_TextParse(&s_splash_status, s_splash_buf, s_status_buf);
            C2D_TextOptimize(&s_splash_status);
            /* re-parse the IO lines (they still point at the freed buf). */
            for (int j = 0; j < 6; j++) {
                C2D_TextParse(&s_splash_io[j], s_splash_buf,
                    s_io_bufs[j][0] ? s_io_bufs[j] : " ");
                C2D_TextOptimize(&s_splash_io[j]);
            }
        }

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        splash_draw(top);
        party_panel_draw(bottom);
        C3D_FrameEnd(0);
    }

    party_panel_fini();
    splash_fini();
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
