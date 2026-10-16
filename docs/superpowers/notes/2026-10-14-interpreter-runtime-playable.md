# 2026-10-14 — Interpreter runtime: playable in Azahar

## TL;DR

The pure static-recomp boot never got past one transpiler bug at a time
with no ground truth. This session switched to the design spec's
fallback-interpreter path (§5.7, R1) as the primary engine: a portable C
SNES + SA-1 runtime in `source/core/`, verified frame by frame against
bsnes. The game now boots to gameplay and runs at 60 fps in Azahar with
the CPU clock at 300% (≈ New 3DS 804 MHz). Real-hardware speed is still
unmeasured.

## Layout

| Path | What |
|------|------|
| `source/core/cpu65816.*` | 65c816 interpreter (S-CPU and SA-1), page-table bus, idle-loop sleeping |
| `source/core/snes.c` | S-CPU bus, CPU IO, DMA/HDMA, frame timing, APU sync, deferred-render log |
| `source/core/sa1.c` | SA-1: MMC, BW-RAM/I-RAM, bitmap view, IRQ/messages, DMA, CC1, arithmetic, bit reader |
| `source/core/ppu.c` | software PPU, all modes; tile cache, direct-to-depth-buffer BG drawing |
| `source/core/apu.c`, `spc700.c`, `dsp.c` | SPC700 + S-DSP |
| `source/main.c`, `source/platform/` | 3DS frontend; `render.c` = PPU worker on core 2 |
| `tools/oracle/` | headless libretro host (bsnes / snes9x cores in `.cache/`) |
| `tools/host/` | `smrpg_host`, tests (CPU vs SingleStepTests, PPU, APU), `golden.sh`, `compare.py` |
| `tools/azahar/run.sh` | headless Azahar on Xvfb with a private config (`-c 300` = CPU clock) |

## Verification loop

1. `make -C tools/host test` — CPU (147k SingleStepTests cases), PPU, APU unit tests.
2. `tools/host/golden.sh` — 240 frames of the new-game script must stay
   bit-identical (`GOLDEN_ARGS=-D` checks the deferred-render path).
   `golden.sh record` re-baselines after an intended timing change.
3. `python3 tools/host/compare.py FRAME` — port vs snes9x (picture + WRAM/VRAM/BW-RAM diff).
4. `make && tools/azahar/run.sh -c 300 -k "<keys>"` — on the 3DS build.

`tools/host/inputs/input_newgame.txt` reaches gameplay: START at frame 1500, A presses
through file select, type "A", START, A on Done, then A every 150 frames.

## Things learned (also in the vault)

- **S-CPU/SA-1 interleave must be fine.** At 96 master clocks the Bowser's
  Keep flyover streamed a stale tilemap row (stray BG tiles); 48 and below
  match bsnes. Running at 32.
- **SMRPG's SA-1 rewrites BMAP ~25×/frame** in busy scenes; a full
  page-table rebuild per write cost ~5M ARM instructions per frame.
- **Save slots are BW-RAM $0000-$1FFF**; above that is scratch RAM.
- **Azahar charges exactly one tick per ARM instruction at 268 MHz** (5-
  and 9-instruction loops measure 5.06 / 9.11 ticks). Its CPU clock
  setting scales that; 300% ≈ 804 MHz at IPC 1.
- **A `user/` folder in Azahar's working directory switches it to portable
  mode** — the cause of May's "Azahar keeps the old build" blocker.

## Per-frame cost (Azahar ticks, intro / Bowser's Keep)

- core 0: CPUs + bus ~8 ms in normal play (22 ms in heavy SA-1 loading
  scenes), APU ~6 ms
- core 2: PPU ~30 ms
Budget on real hardware is roughly 33-50 Azahar-ms per core per frame.

## Next

1. Measure on a real New 3DS (bottom screen shows FPS and emu ms).
2. More PPU margin if hardware needs it (sprites through the direct path,
   ARMv6 SIMD for the depth test, or splitting lines across two workers).
3. Bottom-screen party panel from live WRAM (HP/FP/location).
4. Recompiled hot routines (SA-1 workloads) as accelerators.

## Game RAM/ROM map used by the bottom screen (SMRPG USA)

| What | Where |
|------|-------|
| Character stats | WRAM `$7FF800 + 0x14*id` (id 0 Mario, 1 Toadstool, 2 Bowser, 3 Geno, 4 Mallow): +0 level, +1 HP, +3 max HP, +5..+9 speed/atk/def/mag atk/mag def, +10 EXP, +12 weapon, +13 armor, +14 accessory |
| Coins / FP / max FP / frog coins | `$7FF8AF` (16-bit) / `$7FF8B1` / `$7FF8B2` / `$7FF8B3` (16-bit) |
| Equipment / item inventory | `$7FF864` (30) / `$7FF882` (29), 0xFF = empty |
| Party | SA-1 I-RAM `$3032` count, `$3033+` ids (battle setup at C2:9622) |
| Room id | I-RAM `$3030` (16-bit): Bowser's Keep 0x003/0x004/0x105/0x00A, Mario's house 0x0BD, outside 0x010 |
| Mode | `$7E000B` = $C0 field, $C2 battle, $C3 menu |
| Menu font | ROM 0x2490FE, 8x12 2bpp row-interleaved, 24 B/glyph, code-indexed; 0x21-0x29/0x3B-0x3E are item icons |
| Item names | ROM 0x3A46EF, 15 B each, first byte = icon glyph |
| Mario menu portrait | ROM tiles 0x30C4C0 (3x4 tiles, rows 0x200 apart), palette colours 1-15 at 0x256AF2 |

`tools/host/inputs/input_menu_full.txt` drives the host build from power-on through
the Bowser fight (target the chain, not Bowser) to Mario's Pad and through
the X menu (opened at frame 23985). snes9x diverges from frame ~5910 (a
counter seeded 5 frames apart); bsnes matches the port there.
