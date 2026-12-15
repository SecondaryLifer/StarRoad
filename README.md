# Star Road

A native Nintendo 3DS port of **Super Mario RPG: Legend of the Seven Stars** (SNES, 1996).
It isn't a general SNES emulator: it runs on a small runtime written for this one
cartridge, and most of the game's heaviest code is translated to native 3DS code
ahead of time.

<p align="center">
  <img src="docs/screenshots/field.png" width="380" alt="Mario in the hall of Bowser's Keep on the wide top screen; on the bottom screen the Party tab with his HP, flowers, coins and where he is">
  <img src="docs/screenshots/battle.png" width="380" alt="The chandelier battle against Bowser, with Mario's battle commands on the top screen; on the bottom screen his full stats and equipment">
</p>

**Star Road contains no game data.** You need your own ROM of the USA version.

**Join the Star Road & Star Haven 3DS Discord: [discord.gg/zHq9tH49Z](https://discord.gg/zHq9tH49Z)**
for help, news about new versions, console testing and bug reports. Bug reports here on
GitHub are welcome too.

## Install

<img src="docs/qr.png" align="right" width="180" alt="QR code for the latest StarRoad.cia">

1. On a 3DS with custom firmware, open **FBI → Remote Install →
   Scan QR Code** and scan the code on the right. It always installs the newest release.
   You can also download `StarRoad.cia` or `StarRoad.3dsx` from
   [Releases](../../releases/latest) (install `.cia` with **FBI**, or put `.3dsx` in
   `/3ds/` for the Homebrew Launcher).
2. Copy your ROM into `/3ds/StarRoad/` on the SD card. Any file name works, `.sfc` or
   `.smc`, with or without a copier header.
3. Start Star Road from the HOME menu.

For sound, the 3DS needs `/3ds/dspfirm.cdc`. If you've never made it, run the
**DSP1** homebrew once. If the ROM is missing or the wrong version, the screen
tells you what to do.

Coming from an older test build? Your old folder, with your saves and states, is
moved over to `/3ds/StarRoad/` automatically the first time you start.

Full instructions: [the player readme](docs/TESTING.md).

## Features

- Hardware 3DS GPU drawing: 60 fps on the New 3DS family, and up to 60 fps in normal
  play on the original 3DS and 2DS (Mode 7 scenes like the title screen and world map
  draw on the CPU at about 30 fps)
- Stereoscopic 3D slider support: parallax backgrounds, isometric rooms, characters,
  floating menus/dialogue boxes and Mode 7 world-map views separate smoothly with the
  3DS 3D slider (at zero extra cost when turned off)
- Widescreen for walking around (experimental): more of the room on the wide top
  screen, while battles and menus stay 4:3
- 4:3, Stretch or 1:1 picture, and an FPS counter if you want one
- Fast-forward at 2×, 3× or 4× (hold or toggle)
- Three save-state slots, and loading one never undoes the saves you made in the game
- In-game saves are written to the SD card right after you save, and again when you
  go to HOME, close the lid or quit
- A touch bottom screen with tabs along the bottom:
  - **Party**: everyone's HP and FP, portraits, equipment, coins and where you are;
    tap someone to see their full stats
  - **Items**: your items and spare equipment
  - **States**: tap twice to save or load a slot
  - **Options**: picture, widescreen, renderer, frame skip, fast-forward and more
  - **Info**: console, renderer, speed and frame numbers (handy for bug reports)

## Controls

| | |
|---|---|
| A, B, X, Y, L, R, Start, Select | same as on the SNES |
| D-pad or Circle Pad | move (diagonals work) |
| ZR | fast-forward (New 3DS) |
| ZL | next bottom-screen tab (New 3DS) |
| C-Stick | ← → tabs, ↑ picture mode, ↓ widescreen (New 3DS) |
| 3D Slider | stereoscopic 3D depth |
| Start + Select | quit |

## Status

Star Road plays from the intro through the field, menus and battles. Release 0.2.3
fixes the Level-Up Bonus screen softlock and mid-dialogue softlocks (such as Toad's
scenes in Mario's Pad and Mushroom Way) and adds stereoscopic 3D slider support,
building on 0.2.1–0.2.2's real-hardware Old & New 3DS fixes and translated SA-1 code.
Real-console testing is still young, so bug reports (especially from Old 3DS and 2DS)
remain very welcome.

## Layout

| | |
|---|---|
| `source/core/` | the runtime: both CPUs, the SA-1 chip, graphics and sound |
| `source/platform/`, `source/bottomscreen/` | the 3DS side: video, audio, saves, settings, the touch screen |
| `tools/` | ROM extraction, the code translator, test and benchmark scripts |
| `docs/` | the player readme and the technical notes |
| `BUILDING.md` | how to build it yourself |

## Credits

- [Yoshifanatic1's disassembly](https://github.com/Yoshifanatic1/Super-Mario-RPG-Disassembly),
  used as a reference.

## Legal

Star Road is a fan project. It is not affiliated with or endorsed by Nintendo or
Square Enix. *Super Mario RPG* is a trademark of Nintendo. This repository and the
ROM-free builds contain no game data: graphics, music and text are read from the
player's own ROM. The screenshots show the game running on the port.
