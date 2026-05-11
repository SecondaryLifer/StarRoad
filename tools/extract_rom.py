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


# M1p: the runtime needs the whole ROM in memory so transpiled code can
# dereference the (now-real) data-table pointers the boot sets up. We
# stage the validated user ROM into romfs so the 3DS app can mount it
# without the ROM being baked into git.
_ROMFS_ROM_NAME = "smrpg.sfc"


def stage_full_rom(rom: Path, out_dir: Path) -> Path:
    """Copy the (already-validated) user ROM into out_dir/smrpg.sfc.

    Done after validate_rom so we never stage a tampered image. We copy
    rather than symlink so the 3DS romfs builder gets a real file.
    """
    if not rom.is_file():
        raise RomValidationError(f"ROM not found at {rom}")
    out = out_dir / _ROMFS_ROM_NAME
    out.write_bytes(rom.read_bytes())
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
        rom_path = stage_full_rom(args.rom, args.out)
    except RomValidationError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    print(f"ROM {args.rom} validated; SHA-256 OK")
    print(f"wrote {out_path} ({out_path.stat().st_size} bytes)")
    print(f"wrote {rom_path} ({rom_path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
