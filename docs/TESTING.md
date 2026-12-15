STAR ROAD 0.2.2
===============

A fan-made 3DS app that runs Super Mario RPG: Legend of the Seven Stars
(SNES, 1996). It does NOT contain the game: you need your own copy, dumped
from your own cartridge. Not affiliated with Nintendo or Square Enix.

This is an early release (0.2.2). Expect bugs; please report them (see the end).


WHAT YOU NEED
-------------
* A 3DS / 2DS / New 3DS with custom firmware (Luma3DS).
  - .cia: install with FBI.
  - .3dsx: run from the Homebrew Launcher (put it in sd:/3ds/).
* Your own ROM of Super Mario RPG - Legend of the Seven Stars (USA).
  - .sfc or .smc, 4 MB (a 512-byte copier header is fine)
  - CRC32 1B8A0625 (the No-Intro "(USA)" dump). Other versions
    (Japan, Europe, hacks) are not supported.
* For sound: sd:/3ds/dspfirm.cdc. If you have never made it, run the
  "DSP1" homebrew once. Without it the game runs silently.


SETUP
-----
1. Download StarRoad.cia or StarRoad.3dsx from Releases:
       https://github.com/SecondaryLifer/StarRoad/releases/latest
   Install StarRoad.cia with FBI (or copy StarRoad.3dsx to sd:/3ds/).
2. Copy your ROM into this folder on the SD card (any file name):
       sd:/3ds/StarRoad/
   The app creates the folder the first time you start it, so you can also
   start it once, then copy the ROM.
3. Start "Star Road".

If the ROM is missing or the wrong version, the screen says so.


CONTROLS
--------
SNES buttons map to the same 3DS buttons (A, B, X, Y, L, R, Start,
Select). D-pad or Circle Pad to move (diagonals work).
ZR             fast forward (hold; can be changed to toggle in Options)
START+SELECT   quit

Bottom screen (touch):
  Party    HP, flowers, coins, equipment
  Items    your items and spare equipment
  States   3 save-state slots (tap twice to save/load). Loading a state
           never undoes saves you made in the game.
  Options  screen mode, widescreen (experimental), renderer (GPU / Software),
           frame skip, SA-1 native mode, fast-forward speed, ZR mode, FPS counter
  Info     console, renderer, speed and frame numbers (useful for bug reports)

In-game saves are stored in sd:/3ds/StarRoad/save.srm.


OLD 3DS vs NEW 3DS
------------------
* New 3DS / New 2DS: full speed, 60 fps.
* Old 3DS / 2DS: normal play, battles, menus and the opening Peach intro now
  draw on the 3DS GPU (up to 60 fps at full speed), with translated SA-1
  native code active ("Auto: Hot"). Mode 7 scenes (the title sword, Bowser's
  Keep flyover and the world map) switch automatically to CPU drawing at
  around 30 drawn fps without stalling gameplay. Real Old 3DS reports are
  still very helpful while we keep tuning for console hardware.


CHANGES IN 0.2.2
----------------
* Fixed a startup crash (ARM11 svcBreak in __system_allocateHeaps) on real
  New 3DS / New 2DS consoles introduced in 0.2.1 when capping the linear heap
  without capping the application heap inside the 96 MB virtual heap region.


CHANGES IN 0.2.1
----------------
* Fixed a real-hardware freeze and solid blue screen on Old 3DS / 2DS in 0.2.0:
  offscreen render target format & GX clear ordering now match PICA200 hardware
  rules without mid-frame command-list splits, vertex attributes are 4-byte
  aligned with exact 16-byte layout and double-buffered VBOs, empty-band
  scissors no longer underflow, and CIA kernel permissions are fixed.
* Reduced per-frame Old 3DS cache-flush overhead (8 MB linear heap instead of
  30 MB, zero per-tile GSP cache-flush IPC calls) and compacted the SPC700
  audio interpreter to fit inside the Old 3DS 16 KB instruction cache.


CHANGES IN 0.2.0
----------------
* Hardware 3DS GPU (PICA200) renderer for normal rooms, widescreen field
  play, battles, menus and the opening intro, with automatic fallback to
  CPU drawing on Mode 7 scenes.
* Translated SA-1 native code is now included in the ROM-free release
  ("Auto: Hot" on Old 3DS, "Auto: Full" on New 3DS -- fixes "SA-1 native: N/A"
  in 0.1.0), built directly from the open-source disassembly with zero ROM
  data inside.
* Major Old 3DS speed & cache fixes: Core 0 never stalls waiting on Core 1,
  the 65c816 CPU interpreter fits inside the Old 3DS 16 KB instruction cache,
  and the 64 KB software colour lookup table was replaced with register math.
* The FPS overlay and Info tab now show both drawn FPS and actual game speed %.


KNOWN ISSUES
------------
* Being investigated: talking to the Toad in Mario's house can leave the
  text box stuck. If it happens to you, please send a save state from
  just before talking to him (sd:/3ds/StarRoad/state1.sav etc.) and
  save.srm.
* Widescreen is experimental: battles, menus, the world map and most
  cutscenes stay 4:3 on purpose; some rooms may show odd tiles or
  missing objects at the far left/right.
* Save states from other test builds may not load (in-game saves always
  do).


REPORTING BUGS
--------------
Please include:
* Old or New 3DS, and .cia or .3dsx
* Where in the game it happened and what you did
* A photo of the Info tab right after it happened
* For crashes: the exact error text if one appears
