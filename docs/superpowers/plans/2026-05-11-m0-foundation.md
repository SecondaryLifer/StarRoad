# M0 Foundation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Scaffold the Super Mario RPG → Nintendo 3DS native port repository with a buildable `.3dsx` splash app, a ROM extractor that validates the user's ROM by SHA-256, a 65c816 → C transpiler skeleton that proves the build pipeline, and a static bottom-screen party-panel mockup.

**Architecture:** Pure C11 game core targeting devkitPro/libctru/citro3d. Host-side Python tooling (extract_rom.py, transpile_65c816.py) consumes the user's ROM and the Yoshifanatic1 assembly disassembly submodule to produce extracted asset blobs in `romfs/` and generated C source in `source/game/generated/`. M0 deliberately ships a one-function transpiler skeleton and one-asset extractor — the pipeline is end-to-end, the contents are minimal.

**Tech Stack:** devkitPro / devkitARM (cross-compiler), libctru (3DS system bindings), citro3d (GPU), citro2d (2D primitives + text), Python 3 with pytest (host tooling), git submodules (upstream disassembly).

**Scope boundary:** This plan covers M0 only. M1 (CPU vertical slice) and beyond get their own plans. M0 is "the build works, the pipeline links, splash boots, nothing playable."

---

## File Structure

| Path | Responsibility |
| --- | --- |
| `Makefile` | devkitPro 3DS build orchestration, delegates asset/transpile to Python |
| `README.md` | Project pitch, legal posture (no Nintendo IP), pointer to BUILDING.md |
| `BUILDING.md` | Step-by-step contributor setup (devkitPro install, venv, ROM placement) |
| `.gitignore` | Excludes `user/`, `build/`, `*.3dsx`, `*.elf`, `*.smdh`, `romfs/*.bin`, `.venv/`, `source/game/generated/*` |
| `.gitmodules` | Created by `git submodule add` for the disassembly |
| `user/.gitkeep` | Placeholder so the empty user-ROM directory exists in git |
| `romfs/.gitkeep` | Placeholder so the empty romfs directory exists in git |
| `tools/requirements.txt` | `pytest` |
| `tools/extract_rom.py` | SHA-256 validates `user/smrpg.sfc`, dumps one known asset to `romfs/` |
| `tools/transpile_65c816.py` | Parses one `.asm` file, emits one C function to `source/game/generated/` |
| `tools/tests/test_extract_rom.py` | pytest cases for SHA validation + asset extraction |
| `tools/tests/test_transpile_65c816.py` | pytest cases for parsing + emission |
| `include/cpu/cpu816.h` | `cpu816_t` struct shared by transpiled code and runtime |
| `source/main.c` | Entry point, gfx init, mainloop, splash render, exit on Start |
| `source/bottomscreen/party_panel.h` | Public API for the static party panel |
| `source/bottomscreen/party_panel.c` | citro2d render of the mocked party panel |
| `source/game/generated/stub.c` | Output of `transpile_65c816.py` (committed for buildability) |
| `third_party/disassembly/` | Yoshifanatic1 submodule, read-only |

Decomposition rationale: platform glue (`source/main.c`, `source/bottomscreen/*`) is isolated from anything game-logic; the cross-cutting CPU types (`cpu816_t`) live in `include/cpu/` so both runtime and generated code can include them without circular dependencies; host tooling lives entirely under `tools/` with its own tests so it can evolve independently of the 3DS build.

---

## Task 0: Verify host prerequisites

**Files:** none

This task is verification only — no commits. It fails fast if the host can't build.

- [ ] **Step 1: Confirm git, Python 3, and a working shell**

Run: `command -v git python3 && python3 --version`
Expected: paths printed for both, Python ≥ 3.9.

- [ ] **Step 2: Confirm devkitPro is installed**

Run: `ls /opt/devkitpro/devkitARM/bin/arm-none-eabi-gcc 2>&1`
Expected: the path is listed.

If it is not installed, stop here and tell the user to follow the install instructions in `BUILDING.md` (which is created in Task 5). For Arch / CachyOS the canonical path is:

```bash
# Run as the user, NOT as root for the second command
curl https://apt.devkitpro.org/install-devkitpro-pacman | sudo bash
sudo dkp-pacman -S 3ds-dev
# Then add to ~/.bashrc or ~/.config/fish/config.fish:
#   export DEVKITPRO=/opt/devkitpro
#   export DEVKITARM=$DEVKITPRO/devkitARM
#   export PATH=$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH
```

The plan can proceed without devkitPro installed up to and including Task 15. Only Task 16 (`make`) requires it.

- [ ] **Step 3: Confirm the user-supplied ROM is in the project root**

Run: `ls "/home/nekomian/ClaudeProjects/SuperMarioRPG/Super Mario RPG - Legend of the Seven Stars (USA).sfc"`
Expected: file exists, 4,194,304 bytes.

If missing, stop and ask the user where the ROM is.

---

## Task 1: Initialize git repo and base directories

**Files:**
- Create: `tools/`, `tools/tests/`, `source/`, `source/bottomscreen/`, `source/game/generated/`, `include/`, `include/cpu/`, `romfs/`, `user/`, `third_party/`

- [ ] **Step 1: Initialize the repo**

Run from `/home/nekomian/ClaudeProjects/SuperMarioRPG`:
```bash
git init -b main
git config user.name "nekomian"
git config user.email "claude@nekomian.pro"
```
Expected: `Initialized empty Git repository`.

- [ ] **Step 2: Create the directory skeleton**

Run:
```bash
mkdir -p tools/tests source/bottomscreen source/game/generated include/cpu romfs user third_party
```
Expected: no output.

- [ ] **Step 3: Verify the layout**

Run: `find . -type d -not -path './.git*' -not -path './docs/*' | sort`
Expected listing (order may vary):
```
.
./include
./include/cpu
./romfs
./source
./source/bottomscreen
./source/game
./source/game/generated
./third_party
./tools
./tools/tests
./user
```

- [ ] **Step 4: Add placeholder files so empty directories are tracked**

Use the Write tool to create these three empty files:
- `/home/nekomian/ClaudeProjects/SuperMarioRPG/user/.gitkeep`
- `/home/nekomian/ClaudeProjects/SuperMarioRPG/romfs/.gitkeep`
- `/home/nekomian/ClaudeProjects/SuperMarioRPG/source/game/generated/.gitkeep`

Each file is zero bytes (write empty string content).

- [ ] **Step 5: Commit**

Run:
```bash
git add user/.gitkeep romfs/.gitkeep source/game/generated/.gitkeep
git commit -m "chore: scaffold base directory layout"
```
Expected: one commit created.

---

## Task 2: Add the upstream disassembly as a submodule

**Files:**
- Modify: `.gitmodules` (created by git)
- Create: `third_party/disassembly/` (populated by git)

- [ ] **Step 1: Add the submodule**

Run:
```bash
git submodule add https://github.com/Yoshifanatic1/Super-Mario-RPG-Disassembly.git third_party/disassembly
```
Expected: clones the repo into `third_party/disassembly`. May take 30–60 seconds.

- [ ] **Step 2: Pin to current upstream HEAD**

Run:
```bash
cd third_party/disassembly && git log -1 --format="%H %s" && cd ../..
```
Expected: prints the upstream commit hash and message. This is the pin.

- [ ] **Step 3: Confirm submodule status**

Run: `git submodule status`
Expected: one line beginning with the commit SHA and `third_party/disassembly`.

- [ ] **Step 4: Commit**

Run:
```bash
git add .gitmodules third_party/disassembly
git commit -m "chore: vendor Yoshifanatic1 disassembly as submodule"
```
Expected: one commit.

---

## Task 3: Create .gitignore

**Files:**
- Create: `.gitignore`

- [ ] **Step 1: Write the file**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/.gitignore` with this exact content:

```gitignore
# User-supplied ROM and extracted assets — never commit Nintendo IP
user/*
!user/.gitkeep
romfs/*
!romfs/.gitkeep

# devkitPro build output
build/
*.3dsx
*.elf
*.smdh
*.cia
*.map

# Python venv and caches
.venv/
__pycache__/
*.pyc
.pytest_cache/

# Generated transpiler output is regenerable; gitignore for now and
# revisit when stable (M1+). Until then re-run `make transpile`.
source/game/generated/*
!source/game/generated/.gitkeep

# Editor noise
.vscode/
.idea/
*.swp
.DS_Store
```

- [ ] **Step 2: Verify nothing previously-committed becomes ignored unexpectedly**

Run: `git status --ignored`
Expected: only `.gitignore` itself shows up under "Untracked". No previously-tracked file should appear under "Ignored".

- [ ] **Step 3: Commit**

Run:
```bash
git add .gitignore
git commit -m "chore: add .gitignore (excludes ROM, build output, venv)"
```

---

## Task 4: Move the user-supplied ROM into `user/`

**Files:**
- Move: `Super Mario RPG - Legend of the Seven Stars (USA).sfc` → `user/smrpg.sfc`

- [ ] **Step 1: Move the ROM**

Run:
```bash
mv "/home/nekomian/ClaudeProjects/SuperMarioRPG/Super Mario RPG - Legend of the Seven Stars (USA).sfc" \
   "/home/nekomian/ClaudeProjects/SuperMarioRPG/user/smrpg.sfc"
```
Expected: no output. The original filename is gone, `user/smrpg.sfc` exists.

- [ ] **Step 2: Verify SHA-256 matches the value baked into the plan**

Run: `sha256sum /home/nekomian/ClaudeProjects/SuperMarioRPG/user/smrpg.sfc`
Expected: `740646f3535bfb365ca44e70d46ab433467b142bd84010393070bd0b141af853  user/smrpg.sfc`

If the hash differs, stop and tell the user — the rest of the plan assumes this exact dump.

- [ ] **Step 3: Verify .gitignore is doing its job**

Run: `git status`
Expected: `user/smrpg.sfc` does NOT appear in any section. (If it does, .gitignore is wrong.)

- [ ] **Step 4: No commit needed**

The ROM is not committed and nothing else changed.

---

## Task 5: Create README.md and BUILDING.md

**Files:**
- Create: `README.md`
- Create: `BUILDING.md`

- [ ] **Step 1: Write README.md**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/README.md`:

````markdown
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
````

- [ ] **Step 2: Write BUILDING.md**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/BUILDING.md`:

````markdown
# Building

## Prerequisites

### 1. devkitPro toolchain (for the 3DS cross-compile)

**Arch / CachyOS:**
```bash
curl https://apt.devkitpro.org/install-devkitpro-pacman | sudo bash
sudo dkp-pacman -S 3ds-dev
```

Then add to your shell rc (`~/.bashrc`, `~/.config/fish/config.fish`, etc.):
```bash
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
export PATH=$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH
```

**Other platforms:** see https://devkitpro.org/wiki/Getting_Started

Verify with: `arm-none-eabi-gcc --version`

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
make                # full build (assets + transpile + 3dsx)
make assets         # re-extract assets only
make transpile      # regenerate C from disassembly only
make clean          # remove build artifacts
```

The output `SuperMarioRPG.3dsx` runs in [Azahar](https://github.com/azahar-emu/azahar), [Lime3DS](https://github.com/Lime3DS), or on a real 3DS via the Homebrew Launcher.

## Testing the Python tooling

```bash
source .venv/bin/activate
pytest tools/tests/ -v
```
````

- [ ] **Step 3: Commit**

Run:
```bash
git add README.md BUILDING.md
git commit -m "docs: add README and contributor build instructions"
```

---

## Task 6: Set up Python venv and pytest

**Files:**
- Create: `tools/requirements.txt`
- Create: `.venv/` (gitignored, not committed)

- [ ] **Step 1: Write tools/requirements.txt**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/requirements.txt`:

```
pytest>=7.0
```

- [ ] **Step 2: Create the venv**

Run:
```bash
python3 -m venv /home/nekomian/ClaudeProjects/SuperMarioRPG/.venv
```
Expected: no output, `.venv/` directory created.

- [ ] **Step 3: Install pytest into the venv**

Run:
```bash
/home/nekomian/ClaudeProjects/SuperMarioRPG/.venv/bin/pip install -r /home/nekomian/ClaudeProjects/SuperMarioRPG/tools/requirements.txt
```
Expected: successful install of pytest and its dependencies.

- [ ] **Step 4: Verify pytest works**

Run: `/home/nekomian/ClaudeProjects/SuperMarioRPG/.venv/bin/pytest --version`
Expected: `pytest 7.x.y` or similar.

- [ ] **Step 5: Commit**

Run:
```bash
git add tools/requirements.txt
git commit -m "chore: pin Python dev dependencies (pytest)"
```

(`.venv/` is gitignored — do not commit it.)

---

## Task 7: extract_rom.py — SHA-256 validation (TDD)

**Files:**
- Create: `tools/extract_rom.py`
- Create: `tools/tests/test_extract_rom.py`
- Create: `tools/tests/__init__.py`
- Create: `tools/__init__.py`

- [ ] **Step 1: Create empty __init__.py files so pytest sees the package**

Use the Write tool to create two zero-byte files:
- `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/__init__.py`
- `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/__init__.py`

- [ ] **Step 2: Write the failing test**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_extract_rom.py`:

```python
"""Tests for tools/extract_rom.py."""
from __future__ import annotations

import hashlib
import tempfile
from pathlib import Path

import pytest

from tools.extract_rom import EXPECTED_SHA256, RomValidationError, validate_rom


def _write_bytes(path: Path, data: bytes) -> None:
    path.write_bytes(data)


def test_validate_rom_accepts_matching_hash(tmp_path: Path) -> None:
    fake_rom = tmp_path / "fake.sfc"
    _write_bytes(fake_rom, b"\x00" * 32)
    fake_hash = hashlib.sha256(b"\x00" * 32).hexdigest()
    # Should not raise when we pass an explicit expected hash that matches.
    validate_rom(fake_rom, expected_sha256=fake_hash)


def test_validate_rom_rejects_mismatched_hash(tmp_path: Path) -> None:
    fake_rom = tmp_path / "fake.sfc"
    _write_bytes(fake_rom, b"\x01" * 32)
    with pytest.raises(RomValidationError) as exc:
        validate_rom(fake_rom, expected_sha256="0" * 64)
    assert "SHA-256 mismatch" in str(exc.value)


def test_validate_rom_rejects_missing_file(tmp_path: Path) -> None:
    missing = tmp_path / "nope.sfc"
    with pytest.raises(RomValidationError) as exc:
        validate_rom(missing)
    assert "not found" in str(exc.value).lower()


def test_expected_sha256_is_lowercase_hex_64_chars() -> None:
    assert len(EXPECTED_SHA256) == 64
    assert EXPECTED_SHA256 == EXPECTED_SHA256.lower()
    int(EXPECTED_SHA256, 16)  # raises if not hex
```

- [ ] **Step 3: Run the test to confirm it fails**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_extract_rom.py -v
```
Expected: tests fail with `ImportError` or `ModuleNotFoundError: No module named 'tools.extract_rom'`.

- [ ] **Step 4: Write the minimal implementation**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/extract_rom.py`:

```python
"""Extract assets from the user's Super Mario RPG ROM.

For M0 the extractor only validates the ROM by SHA-256 and emits one known
asset to romfs/. Future milestones expand the asset coverage.
"""
from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path

# Canonical SHA-256 of "Super Mario RPG - Legend of the Seven Stars (USA).sfc"
# (32 Mbit, header-less). Other valid dumps may be added to a whitelist later.
EXPECTED_SHA256 = "740646f3535bfb365ca44e70d46ab433467b142bd84010393070bd0b141af853"


class RomValidationError(RuntimeError):
    """Raised when the user-supplied ROM fails validation."""


def validate_rom(path: Path, expected_sha256: str = EXPECTED_SHA256) -> None:
    """Verify that *path* exists and matches the expected SHA-256."""
    if not path.is_file():
        raise RomValidationError(f"ROM not found at {path}")

    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    actual = h.hexdigest()
    if actual != expected_sha256:
        raise RomValidationError(
            f"SHA-256 mismatch for {path}: got {actual}, expected {expected_sha256}"
        )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--rom",
        type=Path,
        default=Path("user/smrpg.sfc"),
        help="Path to user-supplied ROM (default: user/smrpg.sfc)",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=Path("romfs"),
        help="Output directory for extracted assets (default: romfs)",
    )
    args = parser.parse_args(argv)
    try:
        validate_rom(args.rom)
    except RomValidationError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    print(f"ROM {args.rom} validated; SHA-256 OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
```

- [ ] **Step 5: Run the tests to confirm they pass**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_extract_rom.py -v
```
Expected: all four tests pass.

- [ ] **Step 6: Smoke-run against the real ROM**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/python -m tools.extract_rom
```
Expected output: `ROM user/smrpg.sfc validated; SHA-256 OK`. Exit code 0.

- [ ] **Step 7: Commit**

Run:
```bash
git add tools/__init__.py tools/tests/__init__.py tools/extract_rom.py tools/tests/test_extract_rom.py
git commit -m "feat(tools): extract_rom.py validates user ROM by SHA-256"
```

---

## Task 8: extract_rom.py — extract one asset (TDD)

The asset chosen for M0 is the SNES internal ROM header at offset `0x7FC0` (21 bytes — title, mode, ROM size, country, etc.). It's small, easy to verify, and lets the rest of the build prove the asset pipeline works.

**Files:**
- Modify: `tools/extract_rom.py`
- Modify: `tools/tests/test_extract_rom.py`

- [ ] **Step 1: Add the failing test**

Use the Edit tool to append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_extract_rom.py` (append after the last existing test):

```python


def test_extract_header_writes_21_bytes(tmp_path: Path) -> None:
    from tools.extract_rom import extract_internal_header

    fake_rom = tmp_path / "fake.sfc"
    # 32 KB so offset 0x7FC0 is in range; fill header region with known bytes.
    data = bytearray(b"\x00" * 0x8000)
    for i in range(21):
        data[0x7FC0 + i] = (0x41 + i) & 0xFF  # 'A', 'B', 'C', ...
    fake_rom.write_bytes(bytes(data))

    out_dir = tmp_path / "out"
    out_dir.mkdir()
    out_file = extract_internal_header(fake_rom, out_dir)

    assert out_file == out_dir / "snes_header.bin"
    assert out_file.read_bytes() == bytes(range(0x41, 0x41 + 21))


def test_extract_header_rejects_too_short(tmp_path: Path) -> None:
    from tools.extract_rom import extract_internal_header

    fake_rom = tmp_path / "tiny.sfc"
    fake_rom.write_bytes(b"\x00" * 0x100)  # way smaller than 0x8000
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    with pytest.raises(RomValidationError):
        extract_internal_header(fake_rom, out_dir)
```

- [ ] **Step 2: Run to confirm failure**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_extract_rom.py -v
```
Expected: the two new tests fail with `ImportError: cannot import name 'extract_internal_header'`.

- [ ] **Step 3: Implement extract_internal_header**

Use the Edit tool on `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/extract_rom.py`. Replace:

```python
def validate_rom(path: Path, expected_sha256: str = EXPECTED_SHA256) -> None:
```

with the new helper added above it, and update `main()` to call the extractor. The full replacement section — replace from `def validate_rom` through the end of `main` — is:

```python
def validate_rom(path: Path, expected_sha256: str = EXPECTED_SHA256) -> None:
    """Verify that *path* exists and matches the expected SHA-256."""
    if not path.is_file():
        raise RomValidationError(f"ROM not found at {path}")

    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    actual = h.hexdigest()
    if actual != expected_sha256:
        raise RomValidationError(
            f"SHA-256 mismatch for {path}: got {actual}, expected {expected_sha256}"
        )


# Offset of the SNES internal ROM header in a LoROM image.
# 21 bytes: 0x7FC0..0x7FD4 hold the title, then mode/size/country/etc.
_HEADER_OFFSET = 0x7FC0
_HEADER_LEN = 21


def extract_internal_header(rom: Path, out_dir: Path) -> Path:
    """Slice the 21-byte internal SNES header out of *rom* into *out_dir*.

    Returns the path of the written file.
    """
    if not rom.is_file():
        raise RomValidationError(f"ROM not found at {rom}")
    data = rom.read_bytes()
    end = _HEADER_OFFSET + _HEADER_LEN
    if len(data) < end:
        raise RomValidationError(
            f"ROM too short for header extract: {len(data)} bytes, need >= {end}"
        )
    out = out_dir / "snes_header.bin"
    out.write_bytes(data[_HEADER_OFFSET:end])
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--rom",
        type=Path,
        default=Path("user/smrpg.sfc"),
        help="Path to user-supplied ROM (default: user/smrpg.sfc)",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=Path("romfs"),
        help="Output directory for extracted assets (default: romfs)",
    )
    args = parser.parse_args(argv)
    try:
        validate_rom(args.rom)
        args.out.mkdir(parents=True, exist_ok=True)
        out_path = extract_internal_header(args.rom, args.out)
    except RomValidationError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    print(f"ROM {args.rom} validated; SHA-256 OK")
    print(f"wrote {out_path} ({out_path.stat().st_size} bytes)")
    return 0
```

- [ ] **Step 4: Run tests, confirm pass**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_extract_rom.py -v
```
Expected: all six tests pass.

- [ ] **Step 5: Smoke-run end-to-end**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/python -m tools.extract_rom
ls -la romfs/snes_header.bin
```
Expected: `romfs/snes_header.bin` exists, exactly 21 bytes. (The bytes encode the title "SUPER MARIOR RPG     " padded with spaces — sanity check with `xxd romfs/snes_header.bin` if curious.)

- [ ] **Step 6: Commit**

Run:
```bash
git add tools/extract_rom.py tools/tests/test_extract_rom.py
git commit -m "feat(tools): extract SNES internal header to romfs/snes_header.bin"
```

---

## Task 9: transpile_65c816.py — parse one .asm file (TDD)

The M0 transpiler is intentionally trivial: it reads a single `.asm` file, locates the first label, and records what it found. No instruction translation yet — that's M1.

**Files:**
- Create: `tools/transpile_65c816.py`
- Create: `tools/tests/test_transpile_65c816.py`

- [ ] **Step 1: Write the failing test**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_transpile_65c816.py`:

```python
"""Tests for tools/transpile_65c816.py."""
from __future__ import annotations

from pathlib import Path

import pytest

from tools.transpile_65c816 import (
    Label,
    TranspileError,
    parse_first_label,
)


def test_parse_first_label_finds_label(tmp_path: Path) -> None:
    src = tmp_path / "tiny.asm"
    src.write_text(
        "; comment line\n"
        "\n"
        "CODE_C00000:\n"
        "    RTS\n"
    )
    label = parse_first_label(src)
    assert label == Label(name="CODE_C00000", line=3, source=src)


def test_parse_first_label_skips_comments_and_blank_lines(tmp_path: Path) -> None:
    src = tmp_path / "tiny.asm"
    src.write_text(
        "\n"
        ";; header\n"
        "; more\n"
        "ENTRY_Reset:\n"
        "    SEI\n"
    )
    label = parse_first_label(src)
    assert label.name == "ENTRY_Reset"
    assert label.line == 4


def test_parse_first_label_errors_on_no_label(tmp_path: Path) -> None:
    src = tmp_path / "no_labels.asm"
    src.write_text("    NOP\n    NOP\n")
    with pytest.raises(TranspileError):
        parse_first_label(src)


def test_parse_first_label_errors_on_missing_file(tmp_path: Path) -> None:
    with pytest.raises(TranspileError):
        parse_first_label(tmp_path / "absent.asm")
```

- [ ] **Step 2: Run to confirm failure**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
```
Expected: all four tests fail with `ModuleNotFoundError`.

- [ ] **Step 3: Implement parse_first_label**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/transpile_65c816.py`:

```python
"""Static recompiler from 65c816 assembly to C.

For M0 this is a skeleton that proves the build pipeline links generated C
code from the disassembly submodule. It parses one .asm file, locates its
first label, and emits one C function with an empty body. M1 onward adds
instruction-level translation.
"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path


class TranspileError(RuntimeError):
    """Raised when the transpiler cannot proceed."""


@dataclass(frozen=True)
class Label:
    """A 65c816 label discovered in an .asm source file."""
    name: str
    line: int
    source: Path


_LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*:")


def parse_first_label(path: Path) -> Label:
    """Return the first label found in *path*.

    Skips blank lines and lines whose first non-whitespace character is ``;``.
    Raises TranspileError if the file is missing or contains no label.
    """
    if not path.is_file():
        raise TranspileError(f"asm source not found: {path}")
    with path.open("r", encoding="utf-8", errors="replace") as f:
        for lineno, raw in enumerate(f, start=1):
            stripped = raw.strip()
            if not stripped or stripped.startswith(";"):
                continue
            m = _LABEL_RE.match(stripped)
            if m:
                return Label(name=m.group(1), line=lineno, source=path)
    raise TranspileError(f"no label found in {path}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--asm",
        type=Path,
        required=True,
        help="Path to a single .asm source file to transpile",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path("source/game/generated"),
        help="Output directory for generated C files",
    )
    args = parser.parse_args(argv)
    try:
        label = parse_first_label(args.asm)
    except TranspileError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    print(f"found {label.name} at {label.source}:{label.line}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
```

- [ ] **Step 4: Run the tests, confirm pass**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
```
Expected: all four tests pass.

- [ ] **Step 5: Commit**

Run:
```bash
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler skeleton parses first label in .asm file"
```

---

## Task 10: transpile_65c816.py — emit one C function (TDD)

**Files:**
- Modify: `tools/transpile_65c816.py`
- Modify: `tools/tests/test_transpile_65c816.py`

- [ ] **Step 1: Add the failing emission tests**

Use the Edit tool to append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_transpile_65c816.py`:

```python


def test_emit_stub_writes_header_and_source(tmp_path: Path) -> None:
    from tools.transpile_65c816 import Label, emit_stub

    src = tmp_path / "in.asm"
    src.write_text("CODE_C00000:\n    RTS\n")
    label = Label(name="CODE_C00000", line=1, source=src)

    out_dir = tmp_path / "out"
    out_dir.mkdir()
    c_path, h_path = emit_stub(label, out_dir)

    assert c_path == out_dir / "smrpg_generated.c"
    assert h_path == out_dir / "smrpg_generated.h"

    c_text = c_path.read_text()
    h_text = h_path.read_text()

    # The C file includes its own header and declares the function.
    assert '#include "smrpg_generated.h"' in c_text
    assert "void smrpg_CODE_C00000(cpu816_t *cpu)" in c_text
    # Function uses (void)cpu to silence unused-param warnings under -Wall.
    assert "(void)cpu;" in c_text

    # The header declares the function and includes cpu816.h.
    assert "cpu/cpu816.h" in h_text
    assert "void smrpg_CODE_C00000(cpu816_t *cpu)" in h_text


def test_emit_stub_rejects_invalid_label_name(tmp_path: Path) -> None:
    from tools.transpile_65c816 import Label, emit_stub, TranspileError

    src = tmp_path / "in.asm"
    src.write_text("X:\n    RTS\n")
    # Bad name: would produce an invalid C identifier prefix collision.
    bad = Label(name="123bad", line=1, source=src)
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    with pytest.raises(TranspileError):
        emit_stub(bad, out_dir)
```

- [ ] **Step 2: Run to confirm failure**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
```
Expected: the two new tests fail with `ImportError: cannot import name 'emit_stub'`.

- [ ] **Step 3: Implement emit_stub and wire it into main**

Use the Edit tool on `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/transpile_65c816.py`. Replace the `main` function and everything below it with:

```python
_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def emit_stub(label: Label, out_dir: Path) -> tuple[Path, Path]:
    """Emit a C source + header pair declaring one stub function.

    The function takes a ``cpu816_t *`` and returns void. Its body is empty
    (a placeholder until M1 fills in actual translated instructions).

    Returns (c_path, h_path) of the written files.
    """
    if not _IDENT_RE.match(label.name):
        raise TranspileError(
            f"label name {label.name!r} is not a valid C identifier suffix"
        )

    out_dir.mkdir(parents=True, exist_ok=True)
    c_path = out_dir / "smrpg_generated.c"
    h_path = out_dir / "smrpg_generated.h"

    fn = f"smrpg_{label.name}"
    h_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        "#ifndef SMRPG_GENERATED_H\n"
        "#define SMRPG_GENERATED_H\n"
        "\n"
        '#include "cpu/cpu816.h"\n'
        "\n"
        f"void {fn}(cpu816_t *cpu);\n"
        "\n"
        "#endif /* SMRPG_GENERATED_H */\n"
    )
    c_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        '#include "smrpg_generated.h"\n'
        "\n"
        f"/* Source: {label.source}:{label.line} ({label.name}) */\n"
        f"void {fn}(cpu816_t *cpu) {{\n"
        "    /* M0 stub: no instructions translated yet. */\n"
        "    (void)cpu;\n"
        "}\n"
    )
    h_path.write_text(h_text)
    c_path.write_text(c_text)
    return c_path, h_path


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--asm",
        type=Path,
        required=True,
        help="Path to a single .asm source file to transpile",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path("source/game/generated"),
        help="Output directory for generated C files",
    )
    args = parser.parse_args(argv)
    try:
        label = parse_first_label(args.asm)
        c_path, h_path = emit_stub(label, args.out_dir)
    except TranspileError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    print(f"found {label.name} at {label.source}:{label.line}")
    print(f"wrote {c_path}")
    print(f"wrote {h_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
```

- [ ] **Step 4: Run all transpiler tests, confirm pass**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
```
Expected: all six tests pass.

- [ ] **Step 5: Commit**

Run:
```bash
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler emits stub C function from first label"
```

---

## Task 11: Generate real output by running the tools against the submodule

**Files:**
- Create: `source/game/generated/smrpg_generated.c` (transpiler output)
- Create: `source/game/generated/smrpg_generated.h` (transpiler output)
- Create / overwrite: `romfs/snes_header.bin` (extractor output)

These are build outputs, gitignored.

- [ ] **Step 1: Pick a real .asm file from the submodule**

Run:
```bash
ls /home/nekomian/ClaudeProjects/SuperMarioRPG/third_party/disassembly/*.asm 2>/dev/null | head -5
```

If no files are listed in the root, look one level deeper:
```bash
find /home/nekomian/ClaudeProjects/SuperMarioRPG/third_party/disassembly -maxdepth 3 -name "*.asm" 2>/dev/null | head -5
```

Choose the lexicographically first `.asm` file that has at least one label. Record its path. (For documentation: as of the pinned submodule commit, expect to find files like `SMRPG.asm`, `Memory.asm`, etc.)

- [ ] **Step 2: Run the transpiler against that file**

Run (replacing `<PATH>` with the path chosen in Step 1):
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && \
  .venv/bin/python -m tools.transpile_65c816 --asm <PATH>
```
Expected output: three lines like `found ... wrote source/game/generated/smrpg_generated.c ... wrote source/game/generated/smrpg_generated.h`.

If it errors with "no label found", try the next .asm file. If every file errors, the upstream disassembly structure has changed — escalate; this plan assumed labeled .asm files.

- [ ] **Step 3: Run the extractor**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/python -m tools.extract_rom
```
Expected: `ROM user/smrpg.sfc validated; SHA-256 OK` and a `wrote romfs/snes_header.bin (21 bytes)` line.

- [ ] **Step 4: Verify the generated C looks plausible**

A real syntax check needs `cpu/cpu816.h`, which is created in Task 12. For now, just verify the generated file starts as expected:

```bash
head -3 /home/nekomian/ClaudeProjects/SuperMarioRPG/source/game/generated/smrpg_generated.c
```
Expected: file starts with `/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */` and the next line is `#include "smrpg_generated.h"`.

- [ ] **Step 5: No commit**

Generated outputs are gitignored. Confirm with:
```bash
git status
```
Expected: working tree clean (or only changes from un-applied earlier steps).

---

## Task 12: Define cpu816_t in include/cpu/cpu816.h

**Files:**
- Create: `include/cpu/cpu816.h`

- [ ] **Step 1: Write the header**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/include/cpu/cpu816.h`:

```c
/* 65c816 CPU state shared by the runtime and transpiled game code.
 *
 * The same struct represents both the SNES main CPU and the SA-1
 * coprocessor; each runs with its own instance.
 */
#ifndef SMRPG_CPU_CPU816_H
#define SMRPG_CPU_CPU816_H

#include <stdint.h>

typedef struct {
    uint16_t a;    /* accumulator */
    uint16_t x;    /* index X */
    uint16_t y;    /* index Y */
    uint16_t sp;   /* stack pointer */
    uint16_t dp;   /* direct page */
    uint8_t  db;   /* data bank */
    uint8_t  pb;   /* program bank */
    uint8_t  p;    /* status flags: N V M X D I Z C */
    uint8_t  e;    /* emulation mode flag */
} cpu816_t;

/* Initialise a fresh CPU state (e=1, all regs zero). */
static inline void cpu816_reset(cpu816_t *cpu) {
    cpu->a = cpu->x = cpu->y = 0;
    cpu->sp = 0x01FF;
    cpu->dp = 0;
    cpu->db = cpu->pb = 0;
    cpu->p = 0x34;   /* I=1, M=1, X=1 */
    cpu->e = 1;
}

#endif /* SMRPG_CPU_CPU816_H */
```

- [ ] **Step 2: Re-verify the generated C compiles syntactically now**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && \
  gcc -fsyntax-only -Iinclude -Isource/game/generated \
    source/game/generated/smrpg_generated.c
```
Expected: no output (success).

- [ ] **Step 3: Commit**

Run:
```bash
git add include/cpu/cpu816.h
git commit -m "feat(cpu): add cpu816_t struct shared by runtime and generated code"
```

---

## Task 13: Bottom-screen party panel (static mockup)

**Files:**
- Create: `source/bottomscreen/party_panel.h`
- Create: `source/bottomscreen/party_panel.c`

- [ ] **Step 1: Write the header**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/source/bottomscreen/party_panel.h`:

```c
/* M0 static party panel rendered on the 3DS bottom screen.
 *
 * No real game state behind it yet -- contents are hardcoded so we can
 * verify the layout and citro2d wiring before plugging into game data.
 */
#ifndef SMRPG_BOTTOMSCREEN_PARTY_PANEL_H
#define SMRPG_BOTTOMSCREEN_PARTY_PANEL_H

#include <citro2d.h>

/* Allocate text resources used by the panel. Call once after C2D init. */
void party_panel_init(void);

/* Free text resources. Call once before C2D exit. */
void party_panel_fini(void);

/* Render the panel onto *target* (expected to be the bottom-screen render
 * target). Call between C2D_TargetClear and C3D_FrameEnd.
 */
void party_panel_draw(C3D_RenderTarget *target);

#endif /* SMRPG_BOTTOMSCREEN_PARTY_PANEL_H */
```

- [ ] **Step 2: Write the implementation**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/source/bottomscreen/party_panel.c`:

```c
#include "party_panel.h"

#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>

static C2D_TextBuf s_static_buf;
static C2D_Text    s_title;
static C2D_Text    s_mario_line;
static C2D_Text    s_mallow_line;
static C2D_Text    s_geno_line;
static C2D_Text    s_footer;

static void make_text(C2D_Text *out, const char *str) {
    C2D_TextParse(out, s_static_buf, str);
    C2D_TextOptimize(out);
}

void party_panel_init(void) {
    s_static_buf = C2D_TextBufNew(512);
    make_text(&s_title,       "Party");
    make_text(&s_mario_line,  "Mario   HP 30/30  FP 5  Lv 2");
    make_text(&s_mallow_line, "Mallow  HP 24/24  FP 5  Lv 2");
    make_text(&s_geno_line,   "Geno    HP --     FP -  Lv -");
    make_text(&s_footer,      "M0 mockup -- no live data yet");
}

void party_panel_fini(void) {
    C2D_TextBufDelete(s_static_buf);
}

void party_panel_draw(C3D_RenderTarget *target) {
    static const u32 clear_colour = C2D_Color32(0x10, 0x10, 0x18, 0xFF);
    static const u32 white        = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    static const u32 dim          = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);

    C2D_TargetClear(target, clear_colour);
    C2D_SceneBegin(target);

    /* Title */
    C2D_DrawText(&s_title, C2D_WithColor, 10.0f, 6.0f, 0.5f, 0.7f, 0.7f, white);

    /* Party rows */
    C2D_DrawText(&s_mario_line,  C2D_WithColor, 10.0f, 40.0f,  0.5f, 0.5f, 0.5f, white);
    C2D_DrawText(&s_mallow_line, C2D_WithColor, 10.0f, 70.0f,  0.5f, 0.5f, 0.5f, white);
    C2D_DrawText(&s_geno_line,   C2D_WithColor, 10.0f, 100.0f, 0.5f, 0.5f, 0.5f, dim);

    /* Footer */
    C2D_DrawText(&s_footer, C2D_WithColor, 10.0f, 210.0f, 0.5f, 0.45f, 0.45f, dim);
}
```

- [ ] **Step 3: No standalone test (3DS code; verified by build in Task 16)**

- [ ] **Step 4: Commit**

Run:
```bash
git add source/bottomscreen/party_panel.h source/bottomscreen/party_panel.c
git commit -m "feat(bottomscreen): static M0 party-panel mockup using citro2d"
```

---

## Task 14: main.c with splash and mainloop

**Files:**
- Create: `source/main.c`

- [ ] **Step 1: Write main.c**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/source/main.c`:

```c
/* SMRPG -> 3DS native port -- M0 splash entry point.
 *
 * Brings up citro3d + citro2d, shows a splash on the top screen, draws the
 * static party-panel mockup on the bottom screen, and exits cleanly when
 * the user presses START. Calls the generated stub function once at boot
 * solely to prove the transpiler output links into the binary.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>

#include "bottomscreen/party_panel.h"
#include "smrpg_generated.h"      /* from source/game/generated/ */
#include "cpu/cpu816.h"

static C2D_TextBuf  s_splash_buf;
static C2D_Text     s_splash_title;
static C2D_Text     s_splash_sub;
static C2D_Text     s_splash_hint;

static void splash_init(void) {
    s_splash_buf = C2D_TextBufNew(256);
    C2D_TextParse(&s_splash_title, s_splash_buf, "SMRPG 3DS port -- M0");
    C2D_TextOptimize(&s_splash_title);
    C2D_TextParse(&s_splash_sub, s_splash_buf,
        "build pipeline live; nothing playable yet");
    C2D_TextOptimize(&s_splash_sub);
    C2D_TextParse(&s_splash_hint, s_splash_buf, "Press START to exit");
    C2D_TextOptimize(&s_splash_hint);
}

static void splash_fini(void) {
    C2D_TextBufDelete(s_splash_buf);
}

static void splash_draw(C3D_RenderTarget *top) {
    static const u32 bg    = C2D_Color32(0x08, 0x08, 0x10, 0xFF);
    static const u32 white = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    static const u32 dim   = C2D_Color32(0xAA, 0xAA, 0xB0, 0xFF);

    C2D_TargetClear(top, bg);
    C2D_SceneBegin(top);

    C2D_DrawText(&s_splash_title, C2D_WithColor,  80.0f, 80.0f, 0.5f, 1.0f, 1.0f, white);
    C2D_DrawText(&s_splash_sub,   C2D_WithColor,  60.0f, 120.0f, 0.5f, 0.6f, 0.6f, white);
    C2D_DrawText(&s_splash_hint,  C2D_WithColor, 130.0f, 200.0f, 0.5f, 0.5f, 0.5f, dim);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();

    C3D_RenderTarget *top    = C2D_CreateScreenTarget(GFX_TOP,    GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    splash_init();
    party_panel_init();

    /* Call the generated stub once at boot -- purely a link-time proof. */
    cpu816_t cpu;
    cpu816_reset(&cpu);
    smrpg_first_generated_function(&cpu);

    while (aptMainLoop()) {
        hidScanInput();
        u32 kDown = hidKeysDown();
        if (kDown & KEY_START) break;

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        splash_draw(top);
        party_panel_draw(bottom);
        C3D_FrameEnd(0);
    }

    party_panel_fini();
    splash_fini();
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
```

**Note on the function name `smrpg_first_generated_function`:** the transpiler emits a function whose real name depends on the label it found (e.g. `smrpg_CODE_C00000`). To keep `main.c` independent of which label happens to be first in the disassembly, the transpiler also emits a stable alias `smrpg_first_generated_function` that forwards to the real function. Step 2 modifies the transpiler to emit that alias.

- [ ] **Step 2: Modify the transpiler to also emit the stable alias**

Use the Edit tool on `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/transpile_65c816.py`. Replace:

```python
    c_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        '#include "smrpg_generated.h"\n'
        "\n"
        f"/* Source: {label.source}:{label.line} ({label.name}) */\n"
        f"void {fn}(cpu816_t *cpu) {{\n"
        "    /* M0 stub: no instructions translated yet. */\n"
        "    (void)cpu;\n"
        "}\n"
    )
```

with:

```python
    c_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        '#include "smrpg_generated.h"\n'
        "\n"
        f"/* Source: {label.source}:{label.line} ({label.name}) */\n"
        f"void {fn}(cpu816_t *cpu) {{\n"
        "    /* M0 stub: no instructions translated yet. */\n"
        "    (void)cpu;\n"
        "}\n"
        "\n"
        "/* Stable alias so the runtime can call into the first generated\n"
        " * function without depending on the upstream label name.\n"
        " */\n"
        f"void smrpg_first_generated_function(cpu816_t *cpu) {{\n"
        f"    {fn}(cpu);\n"
        "}\n"
    )
```

And update `h_text` to also declare the alias. Replace:

```python
    h_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        "#ifndef SMRPG_GENERATED_H\n"
        "#define SMRPG_GENERATED_H\n"
        "\n"
        '#include "cpu/cpu816.h"\n'
        "\n"
        f"void {fn}(cpu816_t *cpu);\n"
        "\n"
        "#endif /* SMRPG_GENERATED_H */\n"
    )
```

with:

```python
    h_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        "#ifndef SMRPG_GENERATED_H\n"
        "#define SMRPG_GENERATED_H\n"
        "\n"
        '#include "cpu/cpu816.h"\n'
        "\n"
        f"void {fn}(cpu816_t *cpu);\n"
        "void smrpg_first_generated_function(cpu816_t *cpu);\n"
        "\n"
        "#endif /* SMRPG_GENERATED_H */\n"
    )
```

- [ ] **Step 3: Update the transpiler emission test to require the alias**

Use the Edit tool to add this assertion inside `test_emit_stub_writes_header_and_source` in `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_transpile_65c816.py`. Find the line:

```python
    assert "(void)cpu;" in c_text
```

and insert immediately after it:

```python
    assert "smrpg_first_generated_function(cpu816_t *cpu)" in c_text
    assert "smrpg_first_generated_function(cpu816_t *cpu)" in h_text
```

- [ ] **Step 4: Run transpiler tests, confirm pass**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
```
Expected: all six tests pass.

- [ ] **Step 5: Re-run the transpiler so the generated files contain the alias**

Use the same `.asm` path chosen in Task 11 Step 1:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && \
  .venv/bin/python -m tools.transpile_65c816 --asm <PATH>
```

- [ ] **Step 6: Commit (the main.c + transpiler-alias changes go together)**

Run:
```bash
git add source/main.c tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat: M0 splash mainloop + transpiler emits stable entry alias"
```

---

## Task 15: Create the Makefile

**Files:**
- Create: `Makefile`

This Makefile is derived from the standard devkitPro 3DS application template, with additions for our `make assets` and `make transpile` targets.

- [ ] **Step 1: Write the Makefile**

Use the Write tool to create `/home/nekomian/ClaudeProjects/SuperMarioRPG/Makefile`:

```makefile
#---------------------------------------------------------------------------------
# SMRPG 3DS port -- M0 build (devkitPro / devkitARM)
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Set DEVKITPRO in your environment. See BUILDING.md.")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET   := SuperMarioRPG
BUILD    := build
SOURCES  := source source/bottomscreen source/game/generated
DATA     := data
INCLUDES := include source/game/generated
ROMFS    := romfs

APP_TITLE       := SMRPG 3DS Port
APP_DESCRIPTION := Native 3DS port of Super Mario RPG (M0 splash)
APP_AUTHOR      := nekomian

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

CFLAGS := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH)
CFLAGS += $(INCLUDE) -DARM11 -D_3DS

CXXFLAGS := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++11
ASFLAGS  := -g $(ARCH)
LDFLAGS   = -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)

LIBS    := -lcitro2d -lcitro3d -lctru -lm
LIBDIRS := $(CTRULIB)

#---------------------------------------------------------------------------------
# Python tooling -- runs on the host before the devkitPro build.
# Expects an active venv at .venv/.
#---------------------------------------------------------------------------------
PYTHON  := $(TOPDIR)/.venv/bin/python
ROM     := $(TOPDIR)/user/smrpg.sfc
ROMFS_DIR := $(TOPDIR)/romfs
GENDIR    := $(TOPDIR)/source/game/generated
DISASM    := $(TOPDIR)/third_party/disassembly

# Lexicographically first .asm file in the submodule with a label.
FIRST_ASM := $(firstword $(sort $(wildcard $(DISASM)/*.asm) $(wildcard $(DISASM)/*/*.asm)))

.PHONY: assets transpile

assets:
	@echo "[extract] $(ROM) -> $(ROMFS_DIR)"
	@$(PYTHON) -m tools.extract_rom --rom $(ROM) --out $(ROMFS_DIR)

transpile:
	@if [ -z "$(FIRST_ASM)" ]; then \
	    echo "error: no .asm files in $(DISASM). Run 'git submodule update --init'." 1>&2; \
	    exit 1; \
	fi
	@echo "[transpile] $(FIRST_ASM) -> $(GENDIR)"
	@$(PYTHON) -m tools.transpile_65c816 --asm $(FIRST_ASM) --out-dir $(GENDIR)

#---------------------------------------------------------------------------------
# Standard devkitPro 3DS build below this line.
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
                   $(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

ifeq ($(strip $(CPPFILES)),)
  export LD := $(CC)
else
  export LD := $(CXX)
endif

export OFILES_SOURCES := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES         := $(OFILES_SOURCES)

export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                  -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifneq ($(ROMFS),)
    export _3DSXFLAGS += --romfs=$(CURDIR)/$(ROMFS)
endif

.PHONY: $(BUILD) clean all pretool

all: pretool $(BUILD)

# Run host-side asset extraction + transpilation before the cross-compile.
pretool: assets transpile

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).3dsx $(TARGET).smdh $(TARGET).elf
	@rm -f $(ROMFS_DIR)/snes_header.bin
	@rm -f $(GENDIR)/smrpg_generated.c $(GENDIR)/smrpg_generated.h

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).3dsx	:	$(OUTPUT).elf
$(OUTPUT).elf	:	$(OFILES)

-include $(DEPENDS)

endif
```

- [ ] **Step 2: Sanity-check the makefile syntax**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && make -n assets 2>&1 | head -5
```
Expected: prints the `python -m tools.extract_rom` command without running it. No make syntax errors.

- [ ] **Step 3: Commit**

Run:
```bash
git add Makefile
git commit -m "build: add devkitPro 3DS Makefile with asset + transpile pretools"
```

---

## Task 16: Build the .3dsx and smoke-test

**Files:** none new

This is the integration test. It requires devkitPro from Task 0.

- [ ] **Step 1: Confirm devkitPro environment variables**

Run:
```bash
echo "DEVKITPRO=$DEVKITPRO DEVKITARM=$DEVKITARM"
arm-none-eabi-gcc --version | head -1
```
Expected: both env vars set; gcc version printed. If not, source your shell rc or set them per BUILDING.md instructions.

- [ ] **Step 2: Run the full build**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && make
```
Expected end of output: a line like `built ... arm-none-eabi-strip ... SuperMarioRPG.3dsx` and a return code of 0.

If the build fails, common causes:
- `cannot find -lcitro2d`: devkitPro `3ds-dev` group not fully installed; run `sudo dkp-pacman -S 3ds-dev`.
- Missing `.venv`: re-run Task 6.
- `error: no .asm files in ...`: re-run `git submodule update --init --recursive`.

- [ ] **Step 3: Verify the artefacts**

Run:
```bash
ls -la /home/nekomian/ClaudeProjects/SuperMarioRPG/SuperMarioRPG.3dsx \
       /home/nekomian/ClaudeProjects/SuperMarioRPG/SuperMarioRPG.smdh \
       /home/nekomian/ClaudeProjects/SuperMarioRPG/SuperMarioRPG.elf
```
Expected: all three exist. `.3dsx` is typically 200–600 KB at this stage.

- [ ] **Step 4: Manual smoke test (user-driven)**

The build cannot be automatically verified end-to-end without a 3DS or emulator. Tell the user:

> Build succeeded. To smoke-test the splash:
>
> **Option A — Azahar emulator on this machine** (already installed at `~/.local/share/azahar-emu`):
> launch Azahar and open `/home/nekomian/ClaudeProjects/SuperMarioRPG/SuperMarioRPG.3dsx`. You should see the SMRPG M0 splash on the top screen and the static party panel on the bottom screen. Press Start to exit.
>
> **Option B — real New 3DS XL:** copy `SuperMarioRPG.3dsx` to `sd:/3ds/` and launch via the Homebrew Launcher.

This is a user-verified step. Do not mark Task 16 complete until the user confirms the splash renders.

- [ ] **Step 5: No commit yet — wait for smoke-test confirmation**

---

## Task 17: Final commit and tag M0

**Files:** none new

- [ ] **Step 1: Verify the working tree is clean**

Run: `git status`
Expected: nothing to commit; working tree clean. (All committed; build artefacts and generated files are gitignored.)

- [ ] **Step 2: Run the full Python test suite once more**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/ -v
```
Expected: 12 tests pass (4 SHA + 2 header extract + 4 parse + 2 emit).

- [ ] **Step 3: Tag the milestone**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && \
  git tag -a m0 -m "M0 Foundation: build pipeline live, splash boots"
```
Expected: tag created (no output on success).

- [ ] **Step 4: Show the final state**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && \
  git log --oneline && echo "---" && git tag
```
Expected: 13–14 commits + the `m0` tag.

---

## Self-review summary (filled in during plan authoring)

**Spec coverage:**
- Repo scaffolded + Makefile + .3dsx splash → Tasks 1, 14, 15, 16
- extract_rom.py SHA-256 validation + asset dump → Tasks 7, 8
- transpile_65c816.py skeleton parses + emits one C function → Tasks 9, 10
- Bottom-screen static party panel → Task 13
- Yoshifanatic1 disassembly as submodule → Task 2
- BUILDING.md for contributors → Task 5
- Design doc already present from brainstorming, referenced from README → Task 5

**Placeholder scan:** no TODO/TBD/handwave entries. Where M0 deliberately stops short of M1 functionality (transpiler emits one stub, extractor pulls one asset), this is called out explicitly as scope, not omission.

**Type consistency:** `cpu816_t` defined once in `include/cpu/cpu816.h` (Task 12), used by the generated stub (Tasks 10, 14) and by `main.c` (Task 14). Function name conventions: generated functions are `smrpg_<LABEL_NAME>`; the stable entry point is `smrpg_first_generated_function` (Task 14 Step 2 modifies the transpiler to emit this alias, and Task 14 Step 3 updates the test to require it).

**Scope:** M0 only. No drift into M1 (no real instruction translation, no real asset pipeline beyond one header slice, no PPU/APU/SA-1 work).
