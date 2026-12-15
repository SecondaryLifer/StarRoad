# Star Road

<p align="center">
  <img src="assets/hero.png" width="880" alt="Star Road: a little floating island at night with a road of golden stars and seven coloured stars rising into the sky">
</p>

A native Nintendo 3DS port of **Super Mario RPG: Legend of the Seven Stars** (SNES, 1996).
It isn't a general SNES emulator: it runs on a small runtime written for this one
cartridge, and most of the game's heaviest code is translated to native 3DS code
ahead of time.

**Star Road contains no game data.** You need your own ROM of the USA version.

## Install

1. On a 3DS with custom firmware, install `StarRoad.cia` with **FBI**, or put
   `StarRoad.3dsx` in `/3ds/` and start it from the Homebrew Launcher.
2. Copy your ROM into `/3ds/StarRoad/` on the SD card. Any file name works, `.sfc` or
   `.smc`, with or without a copier header.
3. Start Star Road from the HOME menu.

For sound, the 3DS needs `/3ds/dspfirm.cdc`. If you've never made it, run the
**DSP1** homebrew once. If the ROM is missing or the wrong version, the bottom screen
tells you what to do.

Coming from an older test build? Your old folder, with your saves and states, is
moved over to `/3ds/StarRoad/` automatically the first time you start.

Full instructions: [the player readme](docs/TESTING.md).

## Features

- 60 fps on the New 3DS family; full game speed on the original 3DS and 2DS, drawing
  about every other frame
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
  - **Options**: picture, widescreen, frame skip, fast-forward and more
  - **Info**: console, speed and frame numbers (handy for bug reports)

## Controls

| | |
|---|---|
| A, B, X, Y, L, R, Start, Select | same as on the SNES |
| D-pad or Circle Pad | move (diagonals work) |
| ZR | fast-forward (New 3DS) |
| ZL | next bottom-screen tab (New 3DS) |
| C-Stick | ← → tabs, ↑ picture mode, ↓ widescreen (New 3DS) |
| Start + Select | quit |

## Status

Star Road plays from the intro through the field, menus and battles, and has been
tested a lot in the Azahar emulator in both New 3DS and Old 3DS modes. It hasn't had
much time on real consoles yet, so expect the original 3DS in particular to need some
tuning. Bug reports are very welcome.

## Building

See [BUILDING.md](BUILDING.md). Everything builds in the devkitARM Docker image (or a
local devkitPro install) and needs your own USA ROM at `user/smrpg.sfc`.

```bash
git submodule update --init --recursive
make          # your own build, with your ROM inside: keep it to yourself
make dist     # a ROM-free StarRoad .cia / .3dsx that loads the ROM from the SD card
```

`tools/serve_cia.sh` shows a QR code so FBI can install your build over Wi-Fi. If
you're curious how it all works under the hood, see
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Layout

| | |
|---|---|
| `source/core/` | the runtime: both CPUs, the SA-1 chip, graphics and sound |
| `source/platform/`, `source/bottomscreen/` | the 3DS side: video, audio, saves, settings, the touch screen |
| `tools/` | ROM extraction, the code translator, test and benchmark scripts |
| `docs/` | the player readme and the technical notes |

## Credits

- [Yoshifanatic1's disassembly](https://github.com/Yoshifanatic1/Super-Mario-RPG-Disassembly),
  used as a reference.
- The header art, HOME Menu banner, icon and jingle are original and drawn from code
  by `tools/make_art.py`.

## Legal

Star Road is a fan project. It is not affiliated with or endorsed by Nintendo or
Square Enix. *Super Mario RPG* is a trademark of Nintendo. This repository and the
ROM-free builds contain no game data: graphics, music and text are read from the
player's own ROM. A build made with `make` has your ROM inside and is for you only;
please don't share it.

Some code has been generated / checked using LLMs.
