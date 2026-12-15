# How Star Road works

The technical side of the port: performance numbers, the runtime, the SA-1
translator, rendering and widescreen. The friendly overview is in the
[README](../README.md); toolchain setup is in [BUILDING.md](../BUILDING.md).
Profiling notes and design specs live in `docs/notes/` and `docs/specs/`.

## Status

Playable in Azahar on both New 3DS and Old 3DS configurations. The game boots, runs the intro and attract loop, takes input through file select and name entry, and plays through field rooms, menus, and battles. Video, audio, instruction counts, and save states match the pure interpreter bit-for-bit on the host and match bsnes across the reference test scripts.

In headless Azahar benchmarks (`tools/azahar/run.sh` and `tools/azahar/bench.sh`):

* **New 3DS** (Azahar New 3DS mode, 300% CPU clock ≈ 804 MHz): **60 fps** (`59.8 fps`, 100% of frames drawn) across all scenes. Core 0 averages **3.88 ms/frame** (`cpu+bus` 2.73 ms, `apu` 1.15 ms) across the Bowser's Keep Mode 7 flyover (`frames 2100–2600`) and **1.8–3.5 ms/frame** across widescreen field rooms, menus, and battles.
* **Old 3DS** (Azahar Old 3DS mode, 100% CPU clock = 268 MHz): **60 fps** (`59.8 fps`, 100% of frames drawn) on PICA200-rendered Mode 0/1 scenes—including the Peach flower-garden and Bowser Clown Car intro (**8.0–8.8 ms/frame** on Core 0), widescreen Bowser's Keep field rooms (**7.4–9.5 ms/frame**), and battles (**10.6–13.4 ms/frame**)—with Core 1 sleeping at 0 ms. On Mode 7 scenes (the title sword, Bowser's Keep flyover, and world map), rendering falls back per-frame to the non-blocking Core 1 software PPU at **~30 drawn fps** (`13.39 ms/frame` Core 0, **99% game speed** on the `Hot` SA-1 tier vs `15.69 ms/frame`, `92%` speed on the pure interpreter).

**Hardware note:** Azahar charges one tick per ARM instruction at 268 MHz and does not model cache misses or memory stalls. Because an Old 3DS has only a 16 KB L1 instruction/data cache and no L2 (unlike the New 3DS's 2 MB L2), the `0.2.0` hot paths are sized specifically for 16 KB L1: `cpu65816.o` is `20.3 KB` (`run_core` `13.6 KB`), `gpu_ppu.o` is `15.7 KB`, `native.o` is `8.9 KB`, `render.o` is `5.0 KB` (with the old 64 KB RGB565 LUT replaced by register SWAR shifts), and `sa1_native.o` packs each hot bank into a locality-ordered `.text.hot.*` function.

## How it works

Instead of translating the whole game blind, `source/core/` implements a C runtime specifically for this cartridge (S-CPU, SA-1, PPU, and SPC700/S-DSP), and translated C code plugs into the SA-1 execution loop where most of the CPU time goes.

* **Scheduler and L1-compact CPUs (`snes.c`, `sa1.c`, `cpu65816.c`):** the S-CPU runs up to one scanline ahead and brings the SA-1 up to its exact master clock whenever it touches shared memory (I-RAM, BW-RAM, `$2200–$23FF`, or DMA). Known polling loops on the S-CPU, SA-1, and SPC700 sleep or advance directly to the next timer/watch period instead of spinning. Factoring cold bus/BCD/system paths out of `run_core` keeps the hot 65c816 interpreter loop in `13.6 KB` of ARMv6K `.text` (`20.3 KB` total for `cpu65816.o`), fitting inside the Old 3DS 16 KB L1 I-cache.
* **ROM-free disassembly SA-1 C translator (`tools/nativize.py`, `tools/sa1_hot_pcs.txt`, `source/core/native*`):** profiling shows the SA-1 runs roughly three quarters of all instructions out of static ROM banks `C0–FF`. At build time, `nativize.py` assembles banks `C0–FF` directly from `third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm` (without reading any ROM file) and translates the hot blocks in `tools/sa1_hot_pcs.txt` into C specialized per `(M, X)` width, reading ROM data tables through `cpu_native_rom` at runtime so zero ROM bytes appear in the binary. Two deduplicated bitmap tiers share `sa1_native.o` (`748.8 KB`, plus `8.9 KB` for `native.o`): `Full` (`1,926` blocks, ~95.8% of profiled SA-1 instructions) for New 3DS's 2 MB L2, and `Hot` (`961` blocks, ~86.9% overall and 97.6% on the opening intro, ordered by call/branch locality in 5 `.text.hot.*` bank functions) for Old 3DS's 16 KB L1 (`Auto` picks by console model).
* **PICA200 hardware GPU PPU & non-blocking software fallback (`platform/gpu_ppu.c`, `platform/render.c`, `ppu.c`):** during frame execution, `snes.c` records merged scanline register bands, per-scanline HDMA `cgram[0]` backdrops, widescreen side columns, and 512-word VRAM / 16-color CGRAM dirty bitmasks (`snes_gpu_frame_t`). For Mode 0 and Mode 1 frames (gameplay, intro, battles, and menus), `gpu_ppu.c` (`15.7 KB` `.text`) draws directly into a `512×256` VRAM `C3D_RenderTarget` from a generation-cached `512×512` `RGBA5551` Morton 8×8 tile atlas in linear FCRAM, using a custom PICA200 vertex shader, hardware stencil OAM sprite priority masking, window/band scissors, and TEV color math while Core 1 sleeps. When a Mode 7 frame arrives, rendering falls back seamlessly to `render.c`, which never stalls Core 0 when Core 1 is busy—dropping stale logs and resyncing `rppu` via 512-word delta-VRAM copies (`snes_render_resync_fast()`, `< 0.02 ms`, keeping 95%+ of the software tile cache warm) and branchless SWAR RGB565 conversion.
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
* **ROM-free builds (`make dist`):** generates `sa1_native.c` from `third_party/disassembly`, compiles with `sa1_native.o` enabled and an empty `romfs`, checks every output binary and `sa1_native.c` with `tools/check_no_rom.py` to verify zero ROM bytes are present, and packs `dist/StarRoad-0.2.0.zip`. At runtime, ROM-free builds load and verify the user's own `.sfc`/`.smc` dump from `sdmc:/3ds/StarRoad/` (`source/platform/romload.c`). Note that real consoles also need `sdmc:/3ds/dspfirm.cdc` (from DSP1) for audio.
* **Running in Azahar:** load `StarRoad.3dsx` or install `StarRoad.cia`. For New 3DS behavior, enable *New 3DS mode* and set *CPU Clock Speed* to `300%`. For Old 3DS behavior, turn *New 3DS mode* off and leave clock speed at `100%`. `tools/azahar/run.sh` (`--o3ds` for Old 3DS) and `tools/azahar/bench.sh` automate headless runs on Xvfb.
