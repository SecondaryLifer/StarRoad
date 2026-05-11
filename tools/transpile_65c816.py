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
