# Super Mario RPG — Nintendo 3DS Native Port: Design Spec

**Date:** 2026-05-11
**Status:** Approved (architecture only — implementation plan TBD)
**Upstream disassembly:** [Yoshifanatic1/Super-Mario-RPG-Disassembly](https://github.com/Yoshifanatic1/Super-Mario-RPG-Disassembly)

## 1. Project goal and non-goals

**Goal.** Produce a native, fully playable port of *Super Mario RPG: Legend of the Seven Stars* (USA, 1996) for the Nintendo 3DS, using Yoshifanatic1's 65c816 assembly disassembly as the source of truth.

**Why native, not emulation.** snes9x_3ds runs SMRPG poorly on New 3DS XL because the game uses the SA-1 enhancement chip — a 10.74 MHz secondary 65c816 inside the cart. Emulating SA-1 alongside the main CPU exceeds the available budget on ARM11. A native port that converts both CPUs' code to ARM instructions removes the bottleneck entirely.

**Non-goals.**
- HD textures, widescreen, rewind, netplay, or other enhancement features beyond M7 polish.
- Switch/PC ports (the architecture admits them via a thin platform layer, but they are out of scope).
- Translation patches, ROM hacks, or non-USA regional variants.
- Distributing any Nintendo-owned assets.

## 2. Target hardware

- **Primary:** New 3DS / New 2DS XL (only). Old 3DS / 2DS / original 3DS XL are explicitly out of scope.
- **Why New-3DS-only:** the ~3x ARM clock plus the second app core let us write the PPU, SA-1 scheduler, and audio glue straightforwardly — no lazy-flag transpilation pass, no hand-tuned NEON, no SA-1/main-CPU interleave. Decision locked 2026-05-11 (after M1d) as a speed-to-playable optimization. Backporting to Old 3DS is not architecturally precluded — it would require revisiting items currently descoped (lazy flags, PPU optimization, single-core SA-1 scheduling), but is not a current goal.
- **Thread layout on New 3DS:** core 0 = main CPU + game logic, core 1 = UI / input, core 2 = SA-1 coprocessor thread, core 3 = audio (SPC700) thread.

## 3. Architecture overview

### 3.1 Toolchain

- **Build system:** devkitPro / devkitARM, libctru, citro3d, citro2d.
- **Output artifacts:** `.3dsx` for development; `.cia` for installation.
- **Source language:** C11 for game-core code we author (`source/cpu/`, `source/ppu/`, `source/sa1/`, `source/game/`, `source/platform/`). C++ is permitted only inside `third_party/` runtime libraries (notably `snes_spc`) and in host-side tooling.
- **Host-side tooling language:** Python 3.

### 3.2 Repository layout

```
SuperMarioRPG/
├── Makefile                    # devkitPro 3DS build
├── source/                     # 3DS-side C code
│   ├── main.c                  # Entry point, mainloop
│   ├── platform/               # 3DS-specific: input, video, audio, fs
│   ├── ppu/                    # Software SNES PPU
│   ├── apu/                    # SPC700 emulation (snes_spc port)
│   ├── cpu/                    # 65c816 runtime helpers (flags, mem, banks)
│   ├── sa1/                    # SA-1 coprocessor runtime + scheduling
│   ├── game/                   # Translated + hand-written game code
│   │   ├── generated/          # Output of static recomp (do not edit)
│   │   └── hand/               # Hand-rewritten subsystems (WEAK overrides)
│   └── bottomscreen/           # Party panel UI (citro2d)
├── include/                    # Headers
├── romfs/                      # Asset blobs packed into .3dsx
├── tools/                      # Host-side Python
│   ├── extract_rom.py          # Pulls assets from user's smrpg.sfc
│   ├── transpile_65c816.py     # 65c816 → C static recompiler
│   └── disasm_sync.py          # Pulls latest Yoshifanatic1 disassembly
├── third_party/
│   ├── disassembly/            # Yoshifanatic1 submodule (read-only)
│   └── snes_spc/               # Audio core
├── docs/specs/                 # This design doc
└── user/                       # gitignored: user drops smrpg.sfc here
```

### 3.3 Repository discipline

- `third_party/disassembly` is a read-only submodule; we never modify it, only consume its labels and structure. We may contribute labels back upstream.
- `user/smrpg.sfc` is gitignored. Build fails clearly if missing.
- `source/game/generated/` is committed so contributors do not need to re-run transpilation just to build, but `make transpile` regenerates it from the submodule.
- No Nintendo IP committed to git, ever. Only build artifacts on the user's machine contain extracted assets.

## 4. Build pipeline

```
┌─────────────────────────┐    ┌─────────────────────────────┐
│ user/smrpg.sfc          │    │ third_party/disassembly/    │
│ (user-supplied ROM)     │    │ (Yoshifanatic1 submodule)   │
└────────────┬────────────┘    └──────────────┬──────────────┘
             │                                │
             ▼                                ▼
   ┌──────────────────┐            ┌──────────────────────┐
   │ extract_rom.py   │            │ transpile_65c816.py  │
   │ → romfs/*.bin    │            │ → source/game/       │
   │   (gfx, palette, │            │   generated/*.c      │
   │   maps, scripts) │            │                      │
   └─────────┬────────┘            └───────────┬──────────┘
             │                                 │
             └──────────────┬──────────────────┘
                            ▼
              ┌────────────────────────┐
              │ devkitARM Makefile     │
              │ → SuperMarioRPG.3dsx   │
              │ → SuperMarioRPG.cia    │
              └────────────────────────┘
```

- `make` runs the full chain.
- `make transpile` regenerates only C code (cached by source-file hash).
- `make assets` regenerates only the romfs blobs.
- ROM is verified by SHA-256 before extraction so a wrong dump fails loud, not silently.

### 4.1 Expected ROM

- File: `user/smrpg.sfc`
- Region: USA (`Super Mario RPG - Legend of the Seven Stars (USA)`)
- Size: 4,194,304 bytes (32 Mbit, header-less)
- Cart: SHVC-1A1M-30 (SA-1 + S-DSP)
- A canonical SHA-256 is encoded into the extractor; mismatch aborts with an explanation.

## 5. The 65c816 → C transpiler

This is the technical core of the project and the largest risk.

### 5.1 Translation model

**One function per label.** The disassembly groups code by named labels. Each label becomes a C function. Jumps within a label-bounded region stay as `goto`s; cross-label jumps become function calls. This keeps stack traces readable.

### 5.2 CPU state

The transpiler emits explicit state-passing — no hidden globals — so the main CPU and SA-1 each have their own struct and translated code is reentrant.

```c
typedef struct {
    uint16_t a, x, y;      // accumulator, index registers
    uint16_t sp;           // stack pointer
    uint8_t  db, pb;       // data bank, program bank
    uint16_t dp;           // direct page
    uint8_t  p;            // status flags (NVMXDIZC)
    uint8_t  e;            // emulation mode flag
} cpu816_t;
```

### 5.3 Memory access

All loads/stores in translated code go through `mem_read8(bus, addr)` / `mem_write8(bus, addr, val)`. The bus dispatches to ROM, WRAM, SRAM, PPU registers, APU ports, or SA-1 IO. When the operand region is statically known, the transpiler inlines a direct access to elide dispatch cost.

### 5.4 Lazy flag handling

NVZC flag computation is deferred. The transpiler analyses which flags are *consumed* before being clobbered and only emits flag updates when needed. A `--no-lazy-flags` mode emits every update eagerly — used for verification and as the default for releases until lazy mode is trusted (see R3).

### 5.5 M/X width tracking

65c816 A and X/Y registers are 8 or 16 bits wide depending on status flags set via `sep`/`rep`. The transpiler does static analysis of these instructions per code path and emits `uint8_t` vs `uint16_t` operations directly — no runtime width branching.

### 5.6 Override mechanism

Every translated function is emitted with `WEAK` linker attribute. A hand-rewritten version in `source/game/hand/` overrides it at link time. This lets us incrementally replace generated code with hand-tuned C without breaking the build.

### 5.7 What the transpiler does not handle

- **Self-modifying code** is flagged into a `__manual_review__` table for hand-porting (see R5).
- **Computed jumps / jump tables** are detected via the disassembly's `dw` data tables and emitted as `switch` statements.
- **Unlabeled bytes** are emitted as a raw blob and executed by a fallback 65c816 interpreter. This path is slow but guarantees the game can boot before the disassembly is "done."

## 6. Asset extraction

`extract_rom.py` uses the disassembly's `.asm` label table as the source of truth for asset offsets. We parse labels like `GFX_BowserSprite:`, slice the ROM, convert SNES bitplane formats to RGBA8 for PICA200 compatibility, and write to `romfs/`.

**Output formats:**
- Graphics: pre-converted RGBA8 plus indexed palettes (`.t3x` for citro2d, raw blobs for software PPU).
- Maps and tilemaps: raw, parsed at runtime.
- Music and SFX (SPC files): raw, fed to SPC700 emulator.
- Scripts (event / battle): raw, interpreted by translated game code.

## 7. Runtime architecture

### 7.1 Main loop and frame timing

SNES NTSC runs at 60.0988 Hz, 3DS at 59.83 Hz. Close enough to lock to 3DS vsync without visible drift.

```
1. poll input         (libctru hidScanInput)
2. step CPU(s)        (run main 65c816 + SA-1 until VBlank)
3. render PPU frame   (software → 256×224 RGBA8 buffer)
4. blit to top screen (PICA200 textured quad, pillarboxed)
5. update APU         (mix SPC700 samples for the frame, ~735)
6. update bottom UI   (citro2d party panel, only if changed)
7. wait for vsync     (C3D_FrameEnd)
```

If the CPU step misses budget, the next frame's render is skipped, not the simulation — gameplay timing stays correct, visuals briefly tear. Standard emulator pattern.

### 7.2 CPU scheduling

Two `cpu816_t` instances: `cpu_main` (3.58 MHz) and `cpu_sa1` (10.74 MHz). Both translated by the same transpiler — SA-1 routines live in `source/game/sa1/`. They communicate through SA-1's IRAM and BWRAM as modelled by `sa1_bus.c`, which implements the IO ports SMRPG uses to hand work back and forth.

**Threading model (build-time selectable):**
- **Old 3DS:** single-threaded. Main CPU runs to a yield point, then SA-1 runs, then frame finishes.
- **New 3DS:** SA-1 runs on core 2 in parallel, with a lock-free message queue for IO port writes and a frame-end barrier so the PPU sees a consistent state.

The main CPU is never multithreaded. The only threading boundary is the SA-1 / main-CPU bus.

### 7.3 PPU (software renderer)

- Per-scanline rendering (required by SMRPG's HDMA effects: rolling clouds, water reflections, Booster Hill scroll).
- One file per layer concern: sprites, backgrounds, color math, windowing, Mode 7, HDMA.
- Output buffer: 256×224×4 bytes in linear memory, uploaded once per frame to a PICA200 texture, drawn as a textured quad at (72, 8) on the top screen (pillarboxed, no scaling).
- VRAM/CGRAM/OAM writes from translated code are posted through `ppu_write_*` accessors.

### 7.4 APU (SPC700 + S-DSP)

- Drop in `snes_spc` (blargg's library, MIT, ~5k LOC C++). Mature, fast, accurate.
- Runs on core 3 of New 3DS if available, otherwise mixed inline at frame boundaries on Old 3DS.
- Output: 32 kHz stereo, resampled to 3DS native 32728 Hz, fed to `ndsp` via CSND channel.
- Music data is just the SPC files extracted from ROM — no porting needed.

### 7.5 Input mapping (default, remappable later)

| 3DS | SNES |
| --- | --- |
| A | A |
| B | B |
| X | X |
| Y | Y |
| L | L |
| R | R |
| Start | Start |
| Select | Select |
| D-pad | D-pad |
| Circle Pad | D-pad (4-way snap) |
| C-stick (New 3DS) | reserved for new bindings (open menu, rotate map) |
| ZL / ZR (New 3DS) | reserved for new bindings |

### 7.6 Save data

- SMRPG uses 8 KB of battery-backed SRAM (3 save slots + settings).
- Mapped to `sdmc:/3ds/SuperMarioRPG/save.srm` — same byte layout as a standard SNES emulator save file, interchangeable with snes9x_3ds.
- Auto-flushed on save-menu confirm, never on every write (would thrash the SD card).

### 7.7 Bottom screen

Permanent party / status panel: HP, FP, levels, current location, mini-map. Touch shortcuts for menu / items. Information that is normally hidden behind menus in the SNES version is surfaced here. Hand-built with citro2d; updated only when state changes.

### 7.8 Memory footprint on 3DS

3DS gives a homebrew app ~64 MB on Old, ~124 MB on New. SMRPG's working set is small:

| Region | Size |
| --- | --- |
| WRAM | 128 KB |
| VRAM | 64 KB |
| CGRAM | 512 B |
| OAM | 544 B |
| SA-1 IRAM | 2 KB |
| SA-1 BWRAM | 256 KB |
| ROM mirror (RO) | 4 MB |
| Extracted assets | ~3 MB |
| Renderer buffers | ~512 KB |

Comfortable on Old 3DS. `.text` size is the unknown — depends on transpiler output compactness.

### 7.9 Error handling philosophy

Translated code does not "fail" gracefully. An unmapped bus access is a defect, not a runtime condition. In dev builds, we trap to a debug overlay; in release, we hard-reboot the app. This matches real-SNES behaviour (open bus) while treating divergence as something to fix, not mask.

## 8. Roadmap

Each milestone leaves the project in a coherent, demonstrable state. Estimates are deliberately wide.

### M0 — Foundation (this session's deliverable)

- Repo scaffolded; `Makefile` builds an empty `.3dsx` that boots, shows a "SMRPG 3DS port — M0" splash, exits cleanly.
- `extract_rom.py` validates ROM by SHA-256 and dumps a few known-offset assets to `romfs/`.
- `transpile_65c816.py` skeleton: parses one `.asm` file, emits one C function, links into the build.
- Bottom screen shows a static party-panel mockup (no real game state behind it).
- Yoshifanatic1 disassembly added as a submodule.
- `docs/` has this spec plus `BUILDING.md` for contributors.

**Done when:** clone the repo, drop the ROM in `user/`, run `make`, install the `.3dsx`, see the splash plus bottom panel.

### M1 — CPU vertical slice (months)

- Transpiler covers full 65c816 ISA, all addressing modes, M/X tracking, lazy flags.
- Memory bus for WRAM/ROM/SRAM. PPU and SA-1 ports stubbed safely.
- Translated boot code runs from reset vector until it hits unimplemented subsystem.
- Reference-interpreter diff harness catches transpiler regressions automatically.

**Done when:** the game's boot sequence executes natively for several thousand instructions before hitting an unimplemented subsystem, with zero diff against the reference interpreter.

### M2 — First pixel (months)

- Software PPU: BG1/BG2/BG3, sprites, palette, basic windowing. Mode 7 stubbed.
- Translated code pushes title screen to VRAM; we see it on the 3DS top screen.
- HDMA partially supported for the title sequence.

**Done when:** the real title screen renders correctly. No audio yet.

### M3 — Walking around (months)

- SA-1 transpilation working end-to-end (graphics decompression depends on it).
- APU integrated; music plays during title and first map.
- Input wired through to translated joypad polling.
- Mode 7 working (overworld map).
- First overworld map walkable.

**Done when:** new game → opening cutscene → Mario walks around his house and onto the world map with music playing. No battles, no menus working yet.

### M4 — First battle (months)

- Battle system shakes out SA-1 edge cases.
- Menu rendering: items, equipment, status.
- Save/load to SD card.

**Done when:** new game → Hammer Bros. tutorial battle → save in Mushroom Way → reload.

### M5 — Prologue complete (months)

- All PPU effects: color math, mosaic, full HDMA.
- Sound effects.
- Cutscene primitives.
- Bug bash for the prologue.

**Done when:** Bowser's Castle → Exor crash → Mario's Pad → Mushroom Kingdom plays cleanly.

### M6 — Full game (1+ years)

- All remaining maps, enemies, special effects (Geno Whirl, Booster Hill, Yoshi racing, Toad Town flood, etc.).

**Done when:** the game is playable from new game to final credits with no known crashes, no missing renderable, and no missing gameplay system.

### M7 — Polish

- Bottom-screen party panel hooked to live state.
- Configurable controls.
- C-stick bindings.
- Optional QoL: fast-forward in non-battle, save states.
- `.cia` build.

**Done when:** a release is in good enough shape to hand to other 3DS users.

## 9. Risks

### R1 — Yoshifanatic1's disassembly is incomplete (HIGH)

The biggest schedule risk. Many code regions are labeled by address only, some compressed-graphics formats are not fully reversed, data tables are partial.

**Mitigation.** Fallback interpreter runs anything unlabeled. We can ship a working port before the disassembly is finished. Hand-rewrite priority follows what is already understood. Contribute labels back upstream.

### R2 — SA-1 timing edge cases (HIGH)

Our threading model is not cycle-exact, and SMRPG may rely on relative timing between main CPU and SA-1.

**Mitigation.** Default scheduler behavior at IO-port boundaries is "complete the work before returning" — correctness over parallelism. Reference-emulator diff test catches divergence. Hand-port affected routines if real cycle dependencies are found.

### R3 — Lazy flag transpilation bugs (MEDIUM-HIGH)

**REMOVED 2026-05-11.** Originally MEDIUM-HIGH and "single biggest source of obscure bugs." Removed when the project committed to New-3DS-only (see §2): eager flag updates fit the New 3DS budget, so we always emit every flag every time. Trivially correct and bisectable.

### R4 — Software PPU performance (LOW)

Per-scanline rendering with all SMRPG's HDMA / color-math effects fits the New 3DS budget straightforwardly. Original concern (MEDIUM) was about Old 3DS, which is no longer a target.

**Mitigation if needed.** Hybrid renderer (PICA200 for sprites + Mode 7, software for backgrounds) is still held in reserve in case a specific late-game effect (e.g. Booster Hill, Yoshi racing) exceeds budget.

### R5 — Self-modifying / dynamic code (MEDIUM)

SMRPG's compression routines and some graphics tricks write code and execute it.

**Mitigation.** Identify offenders in M1/M2, hand-port them. Decompressors are small, hot, well-understood — perfect candidates.

### R6 — Audio sync drift (LOW-MEDIUM)

3DS audio clock ≠ SNES APU clock; frame slips cause underruns.

**Mitigation.** Double-buffered audio with 2-frame jitter cushion. On underrun, repeat last buffer rather than going silent. Standard emulator pattern.

### R7 — Legal (LOW personal, MEDIUM distribution)

Reimplemented code is defensible; extracted assets in a distributed binary are not.

**Mitigation.** No Nintendo IP in git. Releases ship the `.3dsx`/`.cia` shell only; assets injected at install time on the user's device from the user's ROM. Avoid SMRPG branding in identifiers or strings.

### R8 — Solo-developer burnout (HIGH, structural)

Years of niche, low-feedback work. Most decomp ports stall at M1–M2.

**Mitigation.** Every milestone leaves the project in a coherent, demonstrable state. Hybrid + fallback-interpreter approach means every milestone is *valuable*, not just the last. Design for parking — picking it back up months later does not mean re-learning the whole architecture.

## 10. Open questions

None at design time. Re-evaluate at M2 once we have:

- Real PPU perf numbers on Old 3DS (informs R4 decision).
- Transpiler output `.text` size (informs whether we have memory headroom for more features).
- Lazy-vs-eager flag divergence count from the test harness (informs R3 confidence).
