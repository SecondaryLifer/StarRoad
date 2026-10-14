# SMRPG → 3DS Native Port

A long-running effort to port *Super Mario RPG: Legend of the Seven Stars* (USA, 1996) to the Nintendo 3DS as a native ARM application, using [Yoshifanatic1's 65c816 disassembly](https://github.com/Yoshifanatic1/Super-Mario-RPG-Disassembly) as the source of truth.

**Status (2026-10-14):** playable in Azahar. The game boots, plays the intro, takes input through name entry and the opening cutscene, and Mario walks around Bowser's Keep at a steady 60 fps (Azahar CPU clock at 300%, which approximates a New 3DS at 804 MHz). Picture and audio are frame-matched against bsnes on the host. Not yet measured on real hardware.

## What this is

A portable C runtime for this one cartridge (SNES CPU + SA-1 + PPU + SPC700/DSP), tuned for the New 3DS: the PPU renders on core 2 while core 0 runs the two 65c816 CPUs and the APU, and polling loops on either CPU sleep instead of spinning. The 65c816-to-C static recompiler from M1 (`tools/transpile_65c816.py`) is kept as the planned accelerator for hot routines on top of the interpreter (design spec §5.7).

## Installing on a 3DS over Wi-Fi

`tools/serve_cia.sh` serves `SuperMarioRPG.cia` on the LAN (port 8642) and
prints a QR code. In FBI: Remote Install -> Scan QR Code. Only the .cia is
served, from `.cache/serve-cia/`. The .cia has your ROM inside it, so keep
this on your own network.

## Running it in Azahar

Install `SuperMarioRPG.cia` (or load the `.3dsx`). Azahar emulates the 3DS CPU at 268 MHz by default, which is slower than a New 3DS, so raise **CPU Clock Speed** in Azahar's settings to 300% for full speed. Enable "New 3DS mode" too: the renderer thread needs the New 3DS's second application core and otherwise falls back to rendering inline.

## What this is not

* An SNES emulator. snes9x_3ds exists.
* A distribution of any copyrighted material. **No Nintendo IP is committed to this repository, ever.** You must dump your own legally-owned ROM and place it at `user/smrpg.sfc`.
* A finished project. See `docs/superpowers/specs/` for the full roadmap.

## Build

See `BUILDING.md`.

## Design

See `docs/superpowers/specs/2026-05-11-smrpg-3ds-port-design.md`.

## Legal

The repository ships only original code and references to upstream open-source work. Build artifacts produced on your machine that contain extracted ROM data are for your personal use only and must not be redistributed.
