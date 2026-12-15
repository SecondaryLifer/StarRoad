# How Star Road works

The technical side of the port: performance numbers, the runtime, the SA-1
translator, rendering and widescreen. The friendly overview is in the
[README](../README.md); toolchain setup is in [BUILDING.md](../BUILDING.md).
Profiling notes and design specs live in `docs/notes/` and `docs/specs/`.

## Status

Playable in Azahar on both New 3DS and Old 3DS configurations. The game boots, runs the intro and attract loop, takes input through file select and name entry, and plays through field rooms, menus, and battles. Video, audio, instruction counts, and save states match the pure interpreter bit-for-bit on the host and match bsnes across the reference test scripts.

In `tools/azahar/bench.sh` (frames 2100–2600, the Bowser's Keep attract flyover, which is the heaviest SA-1 scene we have profiled):

* **New 3DS** (Azahar New 3DS mode, 300% CPU clock ≈ 804 MHz): **60 fps** (`59.8 fps`, 100% of frames drawn). Core 0 averages **3.54 ms/frame** (`cpu+bus` 2.45 ms, `apu` 1.08 ms) across the Bowser's Keep flyover and **~3.1 ms/frame** in field gameplay. The PPU worker threads on cores 2 and 1 take **3.5–4.1 ms** in 4:3 and **~5.1 ms** in 320×224 widescreen.
* **Old 3DS** (Azahar Old 3DS mode, 100% CPU clock = 268 MHz): **100% game speed** with **~29–30 drawn fps** (`~50%` of frames rendered on core 1; the rest are skipped without slowing simulation). In `bench.sh`, Core 0 averages **12.94 ms/frame** (`cpu+bus` 9.41 ms, `apu` 3.53 ms) on the default `Hot` SA-1 tier, **11.12 ms/frame** (`cpu+bus` 7.59 ms, `apu` 3.52 ms) on the `Full` tier (`native=1`), and **15.38 ms/frame** (`97%` speed) on the pure interpreter (`native=0`).

**Hardware caveat:** these timings are from Azahar, not a physical console. Azahar charges one tick per ARM instruction at 268 MHz and does not model cache misses or memory stalls. An Old 3DS has a 16 KB L1 instruction cache and no L2 (unlike the New 3DS's 2 MB L2), so real hardware—particularly Old 3DS—will likely run somewhat slower than Azahar reports until measured and tuned on console.

## How it works

Instead of translating the whole game blind, `source/core/` implements a C runtime specifically for this cartridge (S-CPU, SA-1, PPU, and SPC700/S-DSP), and translated C code plugs into the SA-1 execution loop where most of the CPU time goes.

* **Scheduler and CPUs (`snes.c`, `sa1.c`, `cpu65816.c`):** the S-CPU runs up to one scanline ahead and brings the SA-1 up to its exact master clock whenever it touches shared memory (I-RAM, BW-RAM, `$2200–$23FF`, or DMA). Known polling loops on the S-CPU, SA-1, and SPC700 sleep or advance directly to the next timer/watch period instead of spinning.
* **SA-1 C translator (`tools/nativize.py`, `source/core/native*`):** profiling shows the SA-1 runs roughly three quarters of all instructions, almost entirely out of static ROM banks `C0–FF` (whereas the S-CPU spends much of its time in WRAM code). At build time, `nativize.py` turns the hot basic blocks from PC histograms into C specialized per `(M, X)` register width, keeping registers in locals, dropping dead flag writes within a block, and reading I-RAM/BW-RAM/ROM directly while cold bus and stack helpers live out-of-line in `native.c` (`8.2 KB` of ARM `.text`, plus `632 KB` for `sa1_native.o`). Two deduplicated bitmap tiers share that translation unit: `Full` (`1,931` blocks, ~95.7% of profiled SA-1 instructions) for the New 3DS's 2 MB L2 cache, and `Hot` (`884` blocks in `301 KB` of `.text`, ~85.2% of profiled SA-1 instructions) to keep a smaller code footprint on the Old 3DS's 16 KB L1 I-cache (`Auto` picks based on console model, or it can be switched live in Options). Untranslated stretches batch whole straight-line basic blocks into the interpreter so transitions don't single-step.
* **Deferred PPU (`ppu.c`, `platform/render.c`):** core 0 records PPU register and VRAM/CGRAM/OAM writes into a per-frame log instead of rendering inline. A software scanline renderer replays that log on cores 2+1 on New 3DS (split across scanlines) or core 1 on Old 3DS. If the worker is still busy when the next frame finishes, the log accumulates and intermediate drawings are skipped while simulation and audio stay at 60 Hz.
* **Widescreen (`ws.c`, experimental):** SMRPG's 32×32 field tilemaps wrap at 256 px and hide the streaming seam behind a hardware window at `x = [8, 247]`. During field scenes, `ws.c` matches the active BG layers against the game's metatile room maps in WRAM (`$7F:0000–$7F:7000`) and feeds 32 extra columns per side into the render PPU's log for a 320×224 output on the 400×240 top screen. Battles, menus, the world map, and non-map cutscenes fall back to 4:3 automatically. Because the extra columns only exist in the render copy of the PPU, emulation state is unaffected.


## Bottom screen

The bottom screen reads live WRAM / I-RAM and decodes the menu font, item icons, and character portraits from ROM at boot. On Old 3DS it only redraws when state or touch input changes.

## Files on the SD card

Everything lives in `sdmc:/3ds/StarRoad/`: your ROM dump (ROM-free builds),
`config.ini`, `save.srm` (flushed shortly after in-game saves and on
`HOME`/sleep/exit), `state1.sav`–`state3.sav` and `portraits.bin` (a cache
of the bottom-screen portraits). Builds from before the rename used
`sdmc:/3ds/SuperMarioRPG/`; on first start that folder is renamed to
`sdmc:/3ds/StarRoad/` (`migrate_old_dir()` in `source/main.c`).

## Build outputs

* **Installing over Wi-Fi:** `tools/serve_cia.sh` serves `StarRoad.cia` from `.cache/serve-cia/` on port 8642 and prints a QR code for FBI (*Remote Install → Scan QR Code*). Keep this on your own LAN—a personal `.cia` embeds your ROM.
* **ROM-free builds (`make dist`):** compiles with `NO_NATIVE=1` and an empty `romfs`, checks every output binary with `tools/check_no_rom.py` to verify zero ROM bytes are present, and packs `dist/StarRoad-test-<date>.zip`. At runtime, ROM-free builds load the user's own `.sfc`/`.smc` dump from `sdmc:/3ds/StarRoad/` (`source/platform/romload.c`). Note that real consoles also need `sdmc:/3ds/dspfirm.cdc` (from DSP1) for audio.
* **Running in Azahar:** load `StarRoad.3dsx` or install `StarRoad.cia`. For New 3DS behavior, enable *New 3DS mode* and set *CPU Clock Speed* to `300%`. For Old 3DS behavior, turn *New 3DS mode* off and leave clock speed at `100%`. `tools/azahar/run.sh` (`--o3ds` for Old 3DS) and `tools/azahar/bench.sh` automate headless runs on Xvfb.
