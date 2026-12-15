# 2026-10-24 — Old 3DS support, save states, fast forward

## TL;DR

The Old 3DS went from 15 fps / ~25% game speed (everything inline on
core 0) to full game speed in normal play in Azahar (CPU clock 100%, New
3DS mode off), with 15–30 frames drawn per second. New 3DS is unchanged
(60 fps, every frame drawn). Added save states (3 slots), fast forward
(ZR), frame-skip setting and a save flush on HOME/sleep. All core changes
are bit-exact: golden frames, the full audio stream of the new-game and
menu/battle scripts, and instruction counts are identical to before.

## Renderer / frame skipping (render.c)

- The core always runs deferred (PPU register log per frame).
- New 3DS: worker on core 2. Old 3DS: `APT_SetAppCpuTimeLimit` (tries
  80, 70, ... 30 %), then the worker on core 1. Neither: inline.
- While the worker is busy the log keeps growing across frames; the next
  job replays all of it but only draws lines after the last PLOG_FRAME
  (`snes_render_job_t.render_from`). `-K N` in smrpg_host tests this:
  golden stays 240/240 with N = 3 and 7.
- Main loop: vsync wait only when on time (`C3D_FRAME_SYNCDRAW` vs 0);
  bottom screen redrawn every 4th frame without core 2 (every frame for
  half a second after a touch).
- `cia/SuperMarioRPG.rsf` AffinityMask 1 -> 3: the kernel checks thread
  cores against it, so a CIA with mask 1 can't create the core-1 worker
  on real hardware (Azahar doesn't check). Untested on hardware.

## Save states (core/state.c, platform/savestate.c)

- A state is snes_t minus the PPU framebuffer and tile caches (rebuilt
  via the dirty flags) minus host plumbing; ~650 KB on 3DS.
- Pointers into the machine/ROM (page tables, idle-loop watch pointers,
  wake_watch, excl_lo/hi) are rebased from the saved base addresses, so
  a state loads into a machine at any address. The header carries
  sizeof(snes_t) and a layout fingerprint; other builds are rejected.
- `smrpg_host -X N` saves at frame N, loads into a second machine and
  runs both in lockstep comparing WRAM/BW-RAM/I-RAM/VRAM/ARAM/audio/
  picture: 3000-10400 frames identical from five points incl. battle.
- The frontend keeps BW-RAM $0000-$1FFF (the game's save slots) across a
  load, so a state never undoes an in-game save.

## Old 3DS performance work (all exact)

Measured with `tools/azahar/bench.sh` (no input, frames 2100-2600, the
attract-mode Bowser's Keep flyover, the heaviest SA-1 scene seen):
core 0 25.6 ms -> ~23 ms per frame, 64% -> ~72% speed. With real input
the new-game script runs at ~100% speed throughout.

- SPC700 idle loop ($0223, timers + port 0 poll): whole passes are
  applied at once up to just before the next timer increment
  (`spc700_idle_skip`). 90% of SPC700 instructions were in that loop.
- DSP envelope rate counters: 31 per-sample decrements replaced by a
  0x7800-entry bit-mask table indexed by the global sample counter.
  APU time -24%.
- `cpu65816_t` interrupt/sleep flags packed into one word (`attn`); the
  interleave slices call `cpu_run_slice` directly.

## Profiling on the 3DS build

`tools/azahar/run.sh --gdb PORT` + `tools/azahar/sample.py PORT elf`
interrupts Azahar via its GDB stub and histograms the PC (filter `$a`/`$d`
mapping symbols). Caveats: the stub only stops at JIT block boundaries,
and time inside HLE services shows up as `svcSendSyncRequest`.

Findings: run_core ~42%, its call/loop overhead is a big part of that
because a 32-master-clock slice runs only ~3 instructions per call;
about 30 ARM instructions of dispatch per emulated instruction (GCC
spills the emulated registers). Further CPU gains need a different
execution model (threaded code or the planned recompiler), not tuning.

## Next

1. Measure on real hardware (Info tab: console, renderer, drawn %).
2. PPU speed for more drawn frames on Old 3DS (ideas in the 10-14 note).
3. Recompiled hot SA-1 routines for the heavy scenes.

## 2026-10-25 — Widescreen (experimental) and diagonal circle pad

- Circle pad maps to 8 directions (tan 22.5° sectors); it only gave 4.
- Widescreen: the render PPU draws `ws_pad` (32) extra columns per side
  into `wfb`; only the render PPU ever has it set, so emulation and the
  golden frames are unchanged.
- Why it needs game knowledge: SMRPG's field tilemaps are 32x32 tiles and
  wrap; the game streams columns/rows into VRAM from strip buffers at
  `$7F:7400` and masks the outer 8 px with window 1 = [8, 247] (lines
  8-215) to hide the seam. The room itself is in WRAM as metatile maps
  (layer 0/1/2: map `$7F:0000/2000/4000`, defs `$7F:5000/6000/7000`, valid
  rect `$3120-$3126`, stride `32 << $314E`; builders C9:5B61/5D79/5F9F).
- `ws.c` matches each BG layer against the map (search once per room,
  then one verify per frame) and pushes the side/seam column tiles into
  the render log at frame start (PLOG_WSHDR/WSCOL/WSDATA). Out-of-room
  tiles are transparent. Window edges at x <= 8 / >= 247 extend past the
  screen.
- Layers that aren't room maps: flat -> repeat VRAM; parallax backdrop
  (scrolls apart from BG1, dominant tile < 85%) -> repeat; sparse
  (objects drawn into an empty layer, e.g. Keep chandeliers, 90%) -> empty
  sides; anything else -> the frame stays 4:3. On after 2 matching frames,
  off after 10 without (battles/menus/world map fall back to 4:3).
- Sprites: OBJ X >= 256 + pad wraps left as on the SNES, below is the right
  side; per-line limits doubled on the wide render. The game keeps
  objects slightly off-screen in OAM, so most NPCs show in the sides.
- Known: the intro castle cutscene cuts the castle at the old right edge
  (drawn outside the room rect); objects the game draws as BG tiles near
  an edge can be missing in the side area. Cost: ~+25% PPU work.
- Host: `smrpg_host -S 32` dumps wide frames; `WSDEBUG=<frame>` prints
  each layer's decision.
