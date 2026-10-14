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

`.cache/input_newgame.txt` reaches gameplay: START at frame 1500, A presses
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
