STAR ROAD 0.1.0
===============

A fan-made 3DS app that runs Super Mario RPG: Legend of the Seven Stars
(SNES, 1996). It does NOT contain the game: you need your own copy, dumped
from your own cartridge. Not affiliated with Nintendo or Square Enix.

This is an early release (0.1.0). Expect bugs; please report them (see the end).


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
  Options  screen mode, widescreen (experimental), frame skip,
           fast-forward speed, ZR mode, FPS counter
  Info     console, speed and frame numbers (useful for bug reports)

In-game saves are stored in sd:/3ds/StarRoad/save.srm.


OLD 3DS vs NEW 3DS
------------------
* New 3DS / New 2DS: full speed, 60 fps.
* Old 3DS / 2DS: the game runs at full speed in normal play, drawing about
  20 frames per second (frames are skipped, the game isn't slowed down).
  Palette fades and the intro over Bowser's Keep can be slower for a
  second or two. Widescreen costs a little extra on the Old 3DS.


CHANGES IN 0.1.0
----------------
* Faster drawing on the New 3DS with widescreen (both extra cores draw).
* Sound keeps playing during fast forward.
* Party HP and flowers update live during battles.
* Widescreen no longer cuts off the save box and other text boxes.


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
