# SMRPG → 3DS Native Port

A long-running effort to port *Super Mario RPG: Legend of the Seven Stars* (USA, 1996) to the Nintendo 3DS as a native ARM application, using [Yoshifanatic1's 65c816 disassembly](https://github.com/Yoshifanatic1/Super-Mario-RPG-Disassembly) as the source of truth.

**Status:** M0 — Foundation. The build pipeline works; nothing playable yet.

## What this is

A 65c816-to-C static recompiler plus a hand-written 3DS runtime (software PPU, SPC700 audio core, software-rendered bottom-screen UI). The translated game code runs natively on ARM11; SA-1 cart code becomes native ARM too, sidestepping the SA-1 emulation cost that hobbles SNES emulators on the 3DS.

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
