# Building

## Prerequisites

### 1. Cross-compile toolchain

devkitPro has no official Arch package and their `apt.devkitpro.org` script is Debian-only. The reliable path on Arch / CachyOS is the official **Docker image** for the cross-compile, plus two AUR packages for the `.cia` packaging.

**Docker image (one-time pull, ~700 MB):**
```bash
docker pull devkitpro/devkitarm:latest
```

This image ships `arm-none-eabi-gcc`, libctru, citro2d, citro3d, `3dsxtool`, `smdhtool`, `mkromfs3ds`, etc. — everything needed to build `.elf` + `.smdh` + `.3dsx`.

**Host tools for .cia packaging** (`makerom` and `bannertool` are NOT in the devkitPro image):
```bash
paru -S projectctr-makerom-bin bannertool-git
```

Verify:
```bash
which makerom bannertool
docker run --rm devkitpro/devkitarm:latest bash -c '$DEVKITARM/bin/arm-none-eabi-gcc --version | head -1'
```

**Alternative — host-native devkitPro (Debian / Ubuntu / WSL only):** follow the official script at https://devkitpro.org/wiki/Getting_Started, then `sudo dkp-pacman -S 3ds-dev`. The Makefile auto-detects host devkitPro and skips Docker if `arm-none-eabi-gcc` is on `PATH`.

**Other platforms:** see https://devkitpro.org/wiki/Getting_Started

### 2. Python 3 + pytest (for host-side tooling)

```bash
python3 -m venv .venv
source .venv/bin/activate     # bash/zsh
# or:   source .venv/bin/activate.fish     # fish
pip install -r tools/requirements.txt
```

### 3. Your own ROM dump

Place your legally-dumped USA ROM at `user/smrpg.sfc`. The build verifies it by SHA-256:
```
740646f3535bfb365ca44e70d46ab433467b142bd84010393070bd0b141af853
```

This matches the No-Intro `Super Mario RPG - Legend of the Seven Stars (USA)` release (32 Mbit, no copier header).

## Building

```bash
# Pull the disassembly submodule if you cloned without --recurse-submodules
git submodule update --init --recursive

# Activate the Python venv (see above), then:
make                # full build: stage romfs + generate sa1_native.c + cross-compile + .cia
make 3dsx           # just the .3dsx (skips .cia packaging)
make native         # (re)generate source/game/generated/sa1_native.c from disassembly
make NO_NATIVE=1    # full build without generated SA-1 C (interpreter only)
make cia            # package .cia (needs .elf and .smdh from a prior build)
make assets         # re-stage romfs from user/smrpg.sfc only
make prof           # generate PC profile histograms (.cache/prof/*.txt) via smrpg_host
make dist           # ROM-free .3dsx + .cia zip (includes sa1_native, checked by check_no_rom.py)
make clean          # remove all build artefacts
```

The top-level Makefile auto-detects whether devkitPro is installed on your host. If `arm-none-eabi-gcc` is on `PATH`, the cross-compile runs natively. Otherwise it invokes `Makefile.devkit` inside Docker (`devkitpro/devkitarm:latest`, or `papermario-3ds-builder:latest` if present locally).

### Translated SA-1 code (`make native`)

During `make`, `make 3dsx`, or `make dist`, `tools/nativize.py` assembles SA-1 banks `$C0-$FF` directly from the public disassembly (`third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm`) and translates the hot basic blocks listed in `tools/sa1_hot_pcs.txt` into `source/game/generated/sa1_native.c`. Neither `user/smrpg.sfc` nor `.cache/prof/` is required at build time, long ROM data reads go through `cpu_native_rom` at runtime, and `tools/check_no_rom.py` verifies that `sa1_native.c` and the final `.elf`/`.3dsx`/`.cia` contain zero ROM bytes.

Two output formats:

* **`StarRoad.3dsx`** — Homebrew Launcher format. Runs in [Azahar](https://github.com/azahar-emu/azahar), [Lime3DS](https://github.com/Lime3DS), or on a real 3DS via the Homebrew Launcher (`sd:/3ds/`).
* **`StarRoad.cia`** — installable title. Install via [FBI](https://github.com/Steveice10/FBI) on a real 3DS to put it on the Home Menu. Also installs in Azahar via *File → Install CIA*.

The `.cia` build uses host-installed `makerom` and `bannertool` plus the icon, banner and jingle in `assets/`.

## Testing & Verification

```bash
# Python unit tests (decoder, width inference, ROM extraction, transpiler)
.venv/bin/pytest tools/tests/ -v

# Host C unit tests: 147,246 SingleStepTests CPU + 2,686 PPU + 1,229 APU checks
make -B -C tools/host test

# 240-frame golden picture checks (links sa1_native.c when present)
tools/host/golden.sh
GOLDEN_ARGS=-D tools/host/golden.sh
GOLDEN_ARGS="-Y 140" tools/host/golden.sh

# Headless Azahar benchmarks (frames 2100-2600, Bowser's Keep flyover)
tools/azahar/bench.sh --interp   # Old 3DS, SA-1 interpreter
tools/azahar/bench.sh            # Old 3DS, translated SA-1 (Auto -> Hot tier)
tools/azahar/bench.sh --n3ds     # New 3DS, translated SA-1 (Auto -> Full tier)
```

## ROM-free test builds

```bash
make dist
```

Builds `.cia` and `.3dsx` with `sa1_native.o` compiled in and a ROM-free `romfs`, checks every output binary and `sa1_native.c` with `tools/check_no_rom.py`, and packs `dist/StarRoad-0.2.0.zip` with `docs/TESTING.md` as `README.txt`. At runtime the app loads the player's own Super Mario RPG (USA) dump (CRC32 `1B8A0625`, `.sfc`/`.smc`, headered or unheadered) from `sdmc:/3ds/StarRoad/` (`source/platform/romload.c`) and verifies it before enabling the translated SA-1 hooks. Running plain `make` afterwards relinks your personal build.
