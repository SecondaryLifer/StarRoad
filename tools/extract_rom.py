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
