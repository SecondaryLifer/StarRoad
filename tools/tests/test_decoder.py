"""Tests for tools/refsim/decoder.py."""
from __future__ import annotations

import textwrap
from pathlib import Path

import pytest

from tools.refsim.decoder import (
    AddrMode,
    DecodeError,
    Instruction,
    decode_routine,
    decode_routine_with_labels,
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


def _write(tmp_path: Path, body: str) -> Path:
    p = tmp_path / "t.asm"
    p.write_text(textwrap.dedent(body).lstrip())
    return p


@pytest.mark.parametrize("mnemonic,addr_mode,operand_text,expect_mode,expect_operand", [
    ("STZ", "DP",      "$10",       AddrMode.DP,    0x10),
    ("STZ", "ABS",     "$1234",     AddrMode.ABS,   0x1234),
    ("CMP", "IMM",     "#$05",      AddrMode.IMM,   0x05),
    ("CMP", "DP",      "$20",       AddrMode.DP,    0x20),
    ("CPX", "IMM",     "#$FF",      AddrMode.IMM,   0xFF),
    ("CPY", "IMM",     "#$01",      AddrMode.IMM,   0x01),
    ("ASL", "IMPLIED", "",          AddrMode.IMPLIED, None),
    ("LSR", "IMPLIED", "",          AddrMode.IMPLIED, None),
    ("ASL", "DP",      "$30",       AddrMode.DP,    0x30),
    ("REP", "IMM",     "#$30",      AddrMode.IMM,   0x30),
    ("SEP", "IMM",     "#$20",      AddrMode.IMM,   0x20),
])
def test_decoder_accepts_new_opcodes(tmp_path, mnemonic, addr_mode, operand_text,
                                      expect_mode, expect_operand):
    suffix = ""
    if expect_mode is AddrMode.DP:    suffix = ".b "
    elif expect_mode is AddrMode.ABS: suffix = ".w "
    elif expect_mode is AddrMode.IMM: suffix = ".b "
    line = f"    {mnemonic}{suffix}{operand_text}".rstrip() if operand_text else f"    {mnemonic}"
    src = _write(tmp_path, f"""
        ENTRY:
        {line}
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is expect_mode
    assert insns[0].operand == expect_operand


@pytest.mark.parametrize("mnemonic", ["BCC", "BCS", "BPL", "BMI"])
def test_decoder_accepts_new_branches(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            {mnemonic}.b TARGET
        TARGET:
            RTS
    """)
    insns, labels, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.LABEL
    assert insns[0].operand == "TARGET"
    assert labels["TARGET"] == 1


@pytest.mark.parametrize("mnemonic", ["CLC", "SEC"])
def test_decoder_accepts_flag_only_opcodes(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            {mnemonic}
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.IMPLIED


def test_decoder_captures_entry_a8_x8(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTS
    """)
    routine = decode_routine_with_labels(src, "ENTRY")
    # New return shape: 3-tuple (insns, labels, entry_state).
    insns, labels, entry = routine
    assert entry == {"a": 8, "x": 8}
    assert insns[0].opcode == "RTS"


def test_decoder_captures_entry_a16_x16(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A16
            .X16
            RTS
    """)
    insns, labels, entry = decode_routine_with_labels(src, "ENTRY")
    assert entry == {"a": 16, "x": 16}


def test_decoder_partial_entry_returns_none_for_missing(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A16
            RTS
    """)
    insns, labels, entry = decode_routine_with_labels(src, "ENTRY")
    assert entry == {"a": 16, "x": None}


def test_decoder_no_entry_directives_returns_none_pair(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            RTS
    """)
    insns, labels, entry = decode_routine_with_labels(src, "ENTRY")
    assert entry == {"a": None, "x": None}


@pytest.mark.parametrize("mnemonic", ["JSR", "JSL"])
def test_decoder_accepts_subroutine_calls(tmp_path, mnemonic):
    suffix = ".l" if mnemonic == "JSL" else ".w"
    src = _write(tmp_path, f"""
        ENTRY:
            .A8
            .X8
            {mnemonic}{suffix} TARGET
            RTS
    """)
    insns, labels, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.LABEL
    assert insns[0].operand == "TARGET"


def test_decoder_accepts_rtl(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTL
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "RTL"
    assert insns[0].mode is AddrMode.IMPLIED


# --- M1f -----------------------------------------------------------------
@pytest.mark.parametrize("mnemonic", [
    "TXA", "TAX", "TYA", "TAY", "TXS", "TSX",
    "TCD", "TDC", "TCS", "TSC", "TXY", "TYX",
    "PHB", "PLB", "PHD", "PLD", "PHK",
    "PHX", "PLX", "PHY", "PLY",
    "RTI",
])
def test_decoder_accepts_implied_m1f(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            .A8
            .X8
            {mnemonic}
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.IMPLIED


def test_decoder_accepts_pea(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            PEA.w #$1234
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "PEA"
    assert insns[0].mode is AddrMode.IMM
    assert insns[0].operand == 0x1234


def test_decoder_accepts_pei(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            PEI.b $20
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "PEI"
    assert insns[0].mode is AddrMode.DP
    assert insns[0].operand == 0x20


@pytest.mark.parametrize("mnemonic", ["BIT", "TRB", "TSB"])
def test_decoder_accepts_bit_ops(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            .A8
            .X8
            {mnemonic}.b $10
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.DP


def test_decoder_accepts_bit_imm(tmp_path):
    """BIT also has an immediate form."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            BIT.b #$80
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "BIT"
    assert insns[0].mode is AddrMode.IMM
    assert insns[0].operand == 0x80


@pytest.mark.parametrize("mnemonic", ["BVC", "BVS"])
def test_decoder_accepts_m1f_branches(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            .A8
            .X8
            {mnemonic}.b TARGET
        TARGET:
            RTS
    """)
    insns, labels, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.LABEL
    assert labels["TARGET"] == 1


# --- M1g: indirect / long addressing + JML/BRL + block moves ---
@pytest.mark.parametrize("syntax,expected_mode", [
    ("LDA.b ($20)",      AddrMode.DP_IND),
    ("LDA.b ($20),y",    AddrMode.DP_IND_Y),
    ("LDA.b ($20,x)",    AddrMode.DP_X_IND),
    ("LDA.b [$20]",      AddrMode.DP_IND_LONG),
    ("LDA.b [$20],y",    AddrMode.DP_IND_LONG_Y),
])
def test_decoder_accepts_m1g_indirect_modes(tmp_path, syntax, expected_mode):
    src = _write(tmp_path, f"""
        ENTRY:
            .A8
            .X8
            {syntax}
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "LDA"
    assert insns[0].mode is expected_mode
    assert insns[0].operand == 0x20


def test_decoder_accepts_abs_long(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.l $C12345
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.ABS_LONG
    assert insns[0].operand == 0xC12345


def test_decoder_accepts_abs_long_x(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.l $C12345,x
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.ABS_LONG_X


def test_decoder_accepts_jml_label(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JML.l FAR_TARGET
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "JML"
    assert insns[0].mode is AddrMode.LABEL
    assert insns[0].operand == "FAR_TARGET"


def test_decoder_rejects_jml_numeric(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JML.l $C12345
    """)
    with pytest.raises(DecodeError, match="JML"):
        decode_routine_with_labels(src, "ENTRY")


def test_decoder_accepts_brl_label(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            BRL.b FAR_TARGET
        FAR_TARGET:
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "BRL"
    assert insns[0].mode is AddrMode.LABEL


def test_decoder_accepts_block_move(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            MVN $7E,$00
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "MVN"
    assert insns[0].mode is AddrMode.BLOCK_MOVE
    # Operand packs (src_bank << 8) | dst_bank.
    assert insns[0].operand == (0x7E << 8) | 0x00


# --- M1h: parser maturity ---
def test_decoder_resolves_register_symbols(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            STA.w !REGISTER_ScreenDisplayRegister
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    # !REGISTER_ScreenDisplayRegister equates to $002100; we keep the low 16 bits.
    assert insns[0].opcode == "STA"
    assert insns[0].mode is AddrMode.ABS
    assert insns[0].operand == 0x2100


def test_decoder_resolves_register_symbol_with_x_index(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            STA.w !REGISTER_OAMDataWritePort,x
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.ABS_X


def test_decoder_accepts_imm_label(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.w #DATA_FF0248
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "LDA"
    assert insns[0].mode is AddrMode.IMM
    # M1o: self-describing label resolves to its 24-bit ROM address.
    assert insns[0].operand == 0xFF0248


def test_decoder_accepts_imm_register_label(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDX.w #!REGISTER_OAMDataWritePort
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    # After symbol substitution this becomes #$2104 (the OAMDataWritePort low 16).
    assert insns[0].opcode == "LDX"
    assert insns[0].mode is AddrMode.IMM
    assert insns[0].operand == 0x2104


def test_decoder_accepts_jmp_abs_indirect_x_numeric(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w ($1234,x)
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "JMP"
    assert insns[0].mode is AddrMode.ABS_IND_X
    assert insns[0].operand == 0x1234


def test_decoder_accepts_jmp_abs_indirect_x_label(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w (DATA_C08376,x)
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "JMP"
    assert insns[0].mode is AddrMode.ABS_IND_X
    # JMP (addr,x) is a stub that doesn't run through _LABEL_MEM_RE -- this
    # path still resolves the label name to 0 since the ABS_IND_X parser
    # routes through _INSN_RE / _JMP_ABS_IND_X_RE, not _LABEL_MEM_RE.
    assert insns[0].operand == 0


# --- M1i: routine terminators + data-line tolerance + broader symbols -----

def test_decoder_stops_on_rtl(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$01
            RTL
            db $00, $00, $00
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert len(insns) == 2
    assert insns[-1].opcode == "RTL"


def test_decoder_stops_on_rti(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$01
            RTI
            db $FF
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[-1].opcode == "RTI"


def test_decoder_tolerates_db_after_jml(tmp_path):
    """Routine ending with JML.l followed by data should decode cleanly."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JML.l SOMEWHERE
            db $00, $00, $00
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert len(insns) == 1
    assert insns[0].opcode == "JML"


def test_decoder_tolerates_dw_data_line(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w SOMEWHERE
            dw $1234, $5678
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert len(insns) == 1


def test_decoder_resolves_non_register_symbol_via_monkeypatch(tmp_path, monkeypatch):
    """Verify the broader symbol substitution works for any !Name, not just !REGISTER_*."""
    from tools.refsim import decoder
    monkeypatch.setattr(decoder, "_SYMBOLS", {"PPUStatusFlag2_ConsoleRegion": 0x42})
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            BIT.b #!PPUStatusFlag2_ConsoleRegion
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "BIT"
    assert insns[0].mode is AddrMode.IMM
    assert insns[0].operand == 0x42


def test_decoder_loads_global_definitions_symbols():
    """Sanity check: the broader symbol loader pulls in non-REGISTER_ entries."""
    from tools.refsim.decoder import _get_symbols
    syms = _get_symbols()
    # Should have grown well beyond the 187 hardware-register entries from M1h.
    assert len(syms) > 300


# --- M1j ---
def test_decoder_evaluates_shift_expression(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$7E2200>>16
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "LDA"
    assert insns[0].mode is AddrMode.IMM
    assert insns[0].operand == 0x7E


def test_decoder_evaluates_label_offset(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDX.w #DATA_FDFF20+$02
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "LDX"
    assert insns[0].mode is AddrMode.IMM
    # M1o: DATA_FDFF20 resolves to $FDFF20; +$02 → $FDFF22.
    assert insns[0].operand == 0xFDFF22


def test_decoder_evaluates_mvn_with_shifts(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            MVN $003050>>16,$7F8000>>16
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "MVN"
    assert insns[0].mode is AddrMode.BLOCK_MOVE
    assert insns[0].operand == (0x00 << 8) | 0x7F


def test_decoder_evaluates_label_offset_indexed(tmp_path):
    """Label+offset inside an ABS,Y operand."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.w DATA_DDB000+$02,y
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "LDA"
    assert insns[0].mode is AddrMode.ABS_Y
    # M1o: DATA_DDB000 → $DDB000, +$02 → $DDB002. ABS_Y stores full
    # post-expression-eval value (the expression-substitution path emits a
    # raw $hex literal before _INSN_RE re-parses it, so width-masking is
    # whatever _INSN_RE applies). Asserting against the substituted
    # numeric to stay shape-agnostic.
    assert insns[0].operand == 0xDDB002


def test_decoder_simple_mvn_still_works(tmp_path):
    """Quick-reject filter must leave plain MVN untouched."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            MVN $7E,$00
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "MVN"
    assert insns[0].mode is AddrMode.BLOCK_MOVE
    assert insns[0].operand == (0x7E << 8) | 0x00


def test_decoder_accepts_nop_with_operand(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            NOP #3
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "NOP"
    assert insns[0].mode is AddrMode.IMPLIED


def test_decoder_accepts_dma_struct_stub(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            STA.w DMA[$00].Parameters
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "STA"
    assert insns[0].mode is AddrMode.ABS
    assert insns[0].operand == 0


@pytest.mark.parametrize("mnemonic", ["ROR", "ROL"])
def test_decoder_accepts_ror_rol(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            .A8
            .X8
            {mnemonic}
            {mnemonic}.b $10
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.IMPLIED
    assert insns[1].mode is AddrMode.DP


# --- M1k: label-form long/absolute addressing ---

def test_decoder_accepts_lda_long_label(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.l DATA_FA0000
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "LDA"
    assert insns[0].mode is AddrMode.ABS_LONG
    # M1o: self-describing label → full 24-bit address for ABS_LONG.
    assert insns[0].operand == 0xFA0000


def test_decoder_accepts_lda_long_label_indexed_x(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.l DATA_FA0000,x
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.ABS_LONG_X
    assert insns[0].operand == 0xFA0000


def test_decoder_resolves_abs_label_low_16_bits(tmp_path):
    """M1o: .w label-form stores low 16 bits (bank comes from DBR)."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.w DATA_DDB000
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.ABS
    assert insns[0].operand == 0xB000


def test_decoder_resolves_code_label_immediate(tmp_path):
    """M1o: CODE_xxxxxx labels resolve same as DATA_."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDX.w #CODE_C0FFA0
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.IMM
    assert insns[0].operand == 0xC0FFA0


def test_decoder_accepts_lda_abs_label_indexed_y(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.w DATA_DDB000,y
            RTS
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].mode is AddrMode.ABS_Y


def test_decoder_jmp_label_still_routes_through_branches(tmp_path):
    """Regression: M1k label-mem path must not steal JMP.w LABEL from _INSN_RE."""
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w SOMEWHERE
    """)
    insns, _, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == "JMP"
    assert insns[0].mode is AddrMode.LABEL
    assert insns[0].operand == "SOMEWHERE"
