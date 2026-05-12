"""Unit tests for the M/X width dataflow analyzer."""
from __future__ import annotations

import textwrap
from pathlib import Path

import pytest

from tools.refsim.decoder import decode_routine_with_labels
from tools.refsim.widths import analyze, UnprovableWidthsError


def _decode(tmp_path: Path, body: str):
    p = tmp_path / "t.asm"
    p.write_text(textwrap.dedent(body).lstrip())
    return decode_routine_with_labels(p, "ENTRY")


def test_widths_linear_a8(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$05
            STA.b $10
            RTS
    """)
    analyze(insns, labels, entry)
    assert all(i.a_width == 8 and i.x_width == 8 for i in insns)


def test_widths_rep_flips_a_to_16(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$05
            REP.b #$20
            LDA.b #$00
            RTS
    """)
    analyze(insns, labels, entry)
    # Indices: 0 LDA(8), 1 REP(8), 2 LDA(16), 3 RTS(16)
    assert insns[0].a_width == 8
    assert insns[1].a_width == 8   # REP itself runs *before* the flip in our model
    assert insns[2].a_width == 16
    assert insns[3].a_width == 16


def test_widths_sep_flips_a_to_8(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A16
            .X16
            LDA.w #$1234
            SEP.b #$20
            LDA.b #$05
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 16
    assert insns[2].a_width == 8


def test_widths_branch_join_consistent(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$00
            BEQ.b TGT
            LDA.b #$01
        TGT:
            STA.b $10
            RTS
    """)
    analyze(insns, labels, entry)
    # Every reachable insn has a_width=8.
    for ins in insns:
        assert ins.a_width == 8


def test_widths_branch_join_conflicting_raises(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$00
            BEQ.b TGT
            REP.b #$20
        TGT:
            STA.b $10
            RTS
    """)
    with pytest.raises(UnprovableWidthsError, match="TGT"):
        analyze(insns, labels, entry)


def test_widths_no_directive_defaults_a8_x16(tmp_path):
    """M1v: no directive + no M1s hint => default A=8, X=16.
    The SNES reset path runs `REP $30` very early so X-flag=0 across
    most of the game. Defaulting X=8 made every CODE_C0F7B6/handler
    emit 8-bit INY and the decompressor never terminated. A stays 8
    because M-flag flips back to 1 routinely (boot path, common case)."""
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            LDA.b #$05
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 8
    assert insns[0].x_width == 16


def test_widths_m1s_infers_x16_from_ldy_w_immediate(tmp_path):
    """M1s: a `LDY.w #imm` at the routine head with no directive infers
    X-flag=0 (16-bit Y), because asar would refuse to assemble the .w
    suffix on the immediate otherwise."""
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            LDY.w #$0001
            INY
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].x_width == 16
    assert insns[1].x_width == 16


def test_widths_m1s_infers_a16_from_lda_w_immediate(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            LDA.w #$1234
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 16


def test_widths_partial_directive_defaults_missing_side(tmp_path):
    """M1s + M1v: partial directive sets one side; the other is
    defaulted (A=8 / X=16). Explicit `.A?/.X?` directives always
    win against the default."""
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            LDA.b #$05
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 8
    assert insns[0].x_width == 16


def test_widths_rep_30_flips_both(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            REP.b #$30
            LDA.b #$00
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[1].a_width == 16
    assert insns[1].x_width == 16


def test_widths_sep_with_carry_bit_ignored(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A16
            .X16
            SEP.b #$11
            LDA.w #$0000
            RTS
    """)
    analyze(insns, labels, entry)
    # Only X bit (0x10) was set; A unchanged. Carry bit (0x01) ignored.
    assert insns[1].a_width == 16
    assert insns[1].x_width == 8


def test_widths_unreachable_after_rts_left_untagged(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTS
    """)
    # The decoder stops at RTS so this is implicitly satisfied; for completeness
    # we directly check that the analyzer doesn't fail and tags the RTS.
    analyze(insns, labels, entry)
    assert insns[0].a_width == 8


def test_widths_mixed_a16_x8_entry(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A16
            .X8
            LDA.w #$1234
            LDX.b #$05
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 16
    assert insns[0].x_width == 8


def test_widths_jmp_terminates_block(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w TGT
        TGT:
            LDA.b #$00
            RTS
    """)
    analyze(insns, labels, entry)
    # Instruction at TGT (index 1) should be tagged via the JMP edge.
    assert insns[1].a_width == 8
