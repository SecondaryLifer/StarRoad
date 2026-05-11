"""Tests for tools/refsim/decoder.py."""
from __future__ import annotations

from pathlib import Path

import pytest

from tools.refsim.decoder import (
    AddrMode,
    DecodeError,
    Instruction,
    decode_routine,
)


def test_decode_lda_immediate_8bit(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.b #$05\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.IMM, 0x05)
    assert insns[1] == Instruction("RTS", AddrMode.IMPLIED, None)


def test_decode_sta_absolute() -> None:
    text = "ENTRY:\n    STA.w $3000\n    RTS\n"
    insns = list(_decode_text(text))
    assert insns[0] == Instruction("STA", AddrMode.ABS, 0x3000)


def test_decode_branch_records_label_target() -> None:
    text = (
        "ENTRY:\n"
        "    LDA.b #$00\n"
        "    BEQ.b SKIP\n"
        "    INC\n"
        "SKIP:\n"
        "    RTS\n"
    )
    insns = list(_decode_text(text))
    # The branch operand is the target label name, not a raw offset.
    assert insns[1].opcode == "BEQ"
    assert insns[1].mode == AddrMode.LABEL
    assert insns[1].operand == "SKIP"


def test_decode_unknown_opcode_errors() -> None:
    text = "ENTRY:\n    NOTREAL\n    RTS\n"
    with pytest.raises(DecodeError):
        list(_decode_text(text))


def test_decode_unknown_label_errors(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("OTHER:\n    RTS\n")
    with pytest.raises(DecodeError):
        decode_routine(src, "ENTRY")


def test_decode_pha_implied(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    PHA\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("PHA", AddrMode.IMPLIED, None)


def test_decode_adc_immediate(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    ADC.b #$10\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("ADC", AddrMode.IMM, 0x10)


def test_decode_and_absolute(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    AND.w $1234\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("AND", AddrMode.ABS, 0x1234)


def test_decode_lda_dp_x(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.b $07,x\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.DP_X, 0x07)


def test_decode_lda_abs_x(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.w $1234,x\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.ABS_X, 0x1234)


def test_decode_lda_abs_y(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.w $5678,y\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.ABS_Y, 0x5678)


# --- helper used by tests that don't need a temp file ---
def _decode_text(text: str):
    from tools.refsim.decoder import _decode_lines
    return _decode_lines(text.splitlines(), start_label="ENTRY")
