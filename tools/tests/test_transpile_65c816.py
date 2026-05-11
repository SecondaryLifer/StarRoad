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
