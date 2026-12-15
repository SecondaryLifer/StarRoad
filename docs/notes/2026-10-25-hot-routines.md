# 2026-10-25 — Which code to recompile first (profiling, step 1)

Goal: find the routines worth translating to native C (design spec §5.7,
"recompiled hot routines as accelerators"), instead of a whole-game port.

## Method

`smrpg_host -H hist.txt` writes every executed instruction address with
its count, per CPU. `tools/host/hot_routines.py` rolls the PCs up into
routines (a routine starts at every JSR/JSL target in the disassembly;
each PC is credited to the closest start below it in the same bank).
Instruction count is the proxy for interpreter time. Idle polling is
already skipped by the interpreter, so the counts are real work.

Runs: `input_menu_full` (24000 frames: prologue, Keep, battles, menus,
Mario's Pad) + `input_newgame` (12000), and the no-input attract scene
frames 2100-2600 (the heaviest Old 3DS scene, `tools/azahar/bench.sh`).

## Findings

- **The SA-1 executes 76% of all emulated instructions**, ~100% of them
  from ROM banks C0-FF: static code, ideal for ahead-of-time translation.
- The S-CPU runs 47-75% of its (fewer) instructions from WRAM (code the
  game copies to RAM, bank 7F): harder to translate, and less of the cost.
- SA-1 work is concentrated: top 10 routines = 48% of SA-1 instructions in
  gameplay, top 30 = 80%. The attract scene's top list differs (bank C9
  map/tile routines lead) but overlaps.
- The union of both top lists is **50 routines covering 85.5% of gameplay
  SA-1 instructions and 69.9% of the attract scene**.

Gameplay top 40 (SA-1):

```
sa1: 330367593 instructions, 386 routines
 10.45%  cum  10.45%  CODE_C28135
  8.07%  cum  18.52%  CODE_C3146D
  6.62%  cum  25.14%  CODE_C30586
  3.92%  cum  29.07%  CODE_C276C8
  3.76%  cum  32.82%  CODE_C06E60
  3.51%  cum  36.34%  CODE_C06FCF
  3.13%  cum  39.46%  CODE_C27F32
  3.02%  cum  42.48%  CODE_C26DB6
  2.95%  cum  45.43%  CODE_C06D71
  2.71%  cum  48.14%  CODE_C0AAF3
  2.64%  cum  50.78%  CODE_C0B45D
  2.63%  cum  53.42%  CODE_C20851
  2.58%  cum  55.99%  CODE_C2777A
  2.30%  cum  58.29%  CODE_C0B568
  2.29%  cum  60.58%  CODE_C06DA1
  2.20%  cum  62.78%  CODE_C30565
  1.80%  cum  64.58%  CODE_C3C078
  1.63%  cum  66.21%  CODE_C06C87
  1.50%  cum  67.71%  CODE_C029C6
  1.49%  cum  69.20%  CODE_C0B255
  1.45%  cum  70.65%  CODE_C00F82
  1.30%  cum  71.96%  CODE_C08082
  1.23%  cum  73.19%  CODE_C9C2CB
  1.22%  cum  74.41%  CODE_C3C17E
  1.09%  cum  75.50%  CODE_C01017
  1.07%  cum  76.57%  CODE_C979C7
  0.78%  cum  77.35%  CODE_C0124F
  0.76%  cum  78.12%  CODE_C274CE
  0.76%  cum  78.87%  CODE_C02950
  0.76%  cum  79.63%  CODE_C286E8
  0.70%  cum  80.34%  CODE_C01306
  0.70%  cum  81.03%  CODE_C0F7AC
  0.69%  cum  81.73%  CODE_C00D68
  0.68%  cum  82.41%  CODE_C9AC7D
  0.57%  cum  82.98%  CODE_C0ADB0
  0.57%  cum  83.55%  CODE_C27025
  0.54%  cum  84.09%  CODE_C27400
  0.50%  cum  84.59%  CODE_C013B3
  0.49%  cum  85.07%  CODE_C9DD43
  0.47%  cum  85.54%  CODE_C20627
```

Attract scene top 25 (SA-1):

```
sa1: 8114016 instructions, 205 routines
  7.60%  cum   7.60%  CODE_C9DF8F
  6.57%  cum  14.17%  CODE_C9DC1D
  5.57%  cum  19.74%  CODE_C0AAF3
  4.80%  cum  24.54%  CODE_C9C2CB
  3.38%  cum  27.92%  CODE_C06E60
  3.27%  cum  31.19%  CODE_C9AC7D
  3.11%  cum  34.30%  CODE_C0B255
  2.93%  cum  37.23%  CODE_C979C7
  2.64%  cum  39.87%  CODE_C06D71
  2.56%  cum  42.43%  CODE_C01017
  2.50%  cum  44.93%  CODE_C00F82
  2.43%  cum  47.36%  CODE_C06FCF
  2.35%  cum  49.71%  CODE_C0F7AC
  2.28%  cum  51.98%  CODE_C06DA1
  1.86%  cum  53.85%  CODE_C9AD73
  1.84%  cum  55.69%  CODE_C01306
  1.73%  cum  57.42%  CODE_C0124F
  1.69%  cum  59.10%  CODE_C0FA3A
  1.66%  cum  60.76%  CODE_C06C87
  1.65%  cum  62.41%  CODE_C9D97E
  1.57%  cum  63.98%  CODE_C0B299
  1.51%  cum  65.49%  CODE_C97E7F
  1.49%  cum  66.98%  CODE_C981CF
  1.48%  cum  68.46%  CODE_C9CE5D
  1.43%  cum  69.89%  CODE_C0ADE7
```

Examples: C28135 = per-object screen position arithmetic; C3146D = loop
over the object table at $3200 building sprite data; C30586 = clear/fill
the OAM buffer in BW-RAM $40:35E0.

## What step 2 has to solve (not started)

1. **Timing.** The S-CPU and SA-1 interleave every 32 master clocks (more
   than ~48 broke the Keep flyover). Translated code must keep the same
   master-clock accounting and stop at slice ends, so the unit is a
   basic block (or a few), not a whole routine: native block runs,
   charges its exact cycles, returns the next PC; the interpreter's
   dispatcher keeps going while budget remains. Bit-exact against the
   golden frames/audio is the bar.
2. **M/X width.** The same code runs with 8- or 16-bit A/X/Y; translate per
   (PC, M, X) entry state and fall back to the interpreter on mismatch.
3. **Memory.** SA-1 accesses mostly hit I-RAM/BW-RAM/ROM through page
   tables; IO ($22xx) must stay on the slow path.
4. **Verification.** Run each block both ways on the host (shadow mode)
   and compare registers/memory/clock after every block.
5. Measure the real gain per routine in Azahar (Old 3DS) before scaling up.

## Pilot result (same day): works, exact, but no speed-up yet

Built:
- `cpu65816_impl.h`: the interpreter's opcode switch split into one inline
  function per opcode (`op_A6(c, op)`), shared by the interpreter and by
  translated code. Neutral for the interpreter (17.82 vs 17.80 ms).
- `tools/nativize.py`: hottest SA-1 PCs (from `smrpg_host -H`, which now
  also records the M/X state per PC) -> one C function per ROM bank, a
  label per instruction calling `op_XX` with constant operand bytes
  (`CPU_NATIVE` fetch8), gotos along static successors. 500 PCs = 50% of
  SA-1 instructions.
- `native.h`/`native_gen.h`/`native.c`, hook in `run_core` (compiled only
  with `-DSMRPG_NATIVE`, i.e. when a module exists in
  `source/game/generated/`). `smrpg_host -N` = interpreter only.
- Bit-exact: golden frames, menu_full audio, instruction counts, save
  state round trips all identical with native on.

Measured (Azahar Old 3DS, attract window, CPU+bus per frame):
interpreter 17.80 ms; interpreter + per-instruction native lookup 18.85;
+ native code (50% of SA-1 insns) 19.36. Host: 7.45 s -> 7.37 s.

Why: native code runs only **4.07 instructions per call** (host count).
The S-CPU/SA-1 interleave is 32 master clocks, so each SA-1 slice is ~4
instructions; save/restore + entry checks + label dispatch per call cost
about what skipping decode saves. Also 250 KB of code and 40 s compile
for 500 instructions.

Conclusion: translation can't pay off under the fine fixed-slice
scheduler (which also costs the interpreter ~half its time). The lever is
the scheduler: let the S-CPU run ahead and bring the SA-1 up to date only
when the S-CPU touches shared state (I-RAM, BW-RAM, $22xx, DMA) — exact
ordering for every shared access, long uninterrupted SA-1 runs. Open
issue: SA-1 -> S-CPU IRQ/NMI would arrive late by up to the run-ahead
(bound it, e.g. one scanline). Changes timing vs the golden set; validate
against bsnes (tools/host/compare.py) instead.

## Scheduler rework (same day) — the change that paid off

- **Sync on shared access** (`snes.c`, `cpu65816_impl.h charge()`): S-CPU
  pages for I-RAM / BW-RAM carry `CPU_SHARED` (bit 7 of rcost). Before an
  S-CPU access to such a page, to $2200-$23FF, to BW-RAM through IO, or a
  DMA start, the SA-1 is brought up to the S-CPU's exact clock
  (`sa1_catch_up`). Shared accesses are therefore in true time order with
  any slice length; `SYNC_SLICE` went 32 -> 1364 (one line) with no change
  against bsnes (480/480 reference frames).
- **Virtual spinning** (`cpu_spin_check`, `run_until`): S-CPU poll loops
  with exit branches (`LDA $02 / BNE out / LDA $4D / BEQ loop` at
  $7F:F775 waits for the SA-1) are now idle loops. They spin one extra
  iteration to measure the period, sleep, and wake at the start of the
  iteration the spinning loop would be in (SA-1 checks the watch once per
  period). Plain sleeping (resume at the run window's end, as older idle
  loops do) shifted the whole timeline vs bsnes; this doesn't.
- **Code-page fetch cache** (`fetch8`): page pointer/cost cached while
  execution stays in one plain page; dropped after IO or a sync.
- Native code: wake polling done in place (was exiting every 4 clocks);
  runs now average ~27 instructions per call. Still no measurable gain on
  the 3DS: the generic per-opcode translation is ~700 bytes / 175 ARM
  instructions per SNES instruction, no fewer instructions than the
  interpreter. A useful recompiler needs specialised code generation
  (registers in host registers, constant addresses, lazy flags). Kept
  compiled out (no module) — zero cost.

Old 3DS (Azahar, heavy attract window, core 0 per frame):

| step | CPU+bus | speed |
|---|---|---|
| start of day | 19.3 ms | 64% |
| + SPC idle skip, DSP rate table | 18.3 | 71% |
| + sync on shared access, slice 256 | 15.3 | 81% |
| + slice 1364 | 14.9 | 83% |
| + wake poll per loop period | 13.6 | 89% |
| + fetch cache | 12.6 | 92% |

New-game playthrough on the Old 3DS CIA: 98% average, 100% in normal
play; dips are palette fades (SA-1 multiplier loops C3C078/C3C17E,
~50k SA-1 instructions/frame) and the intro flyover. With widescreen on:
97% (calibration search now backs off exponentially in scenes where a
layer never matches).
