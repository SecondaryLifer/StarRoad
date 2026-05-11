"""Tests for tools/transpile_65c816.py."""
from __future__ import annotations

import textwrap
from pathlib import Path

import pytest

from tools.refsim.decoder import AddrMode, Instruction
from tools.transpile_65c816 import (
    Label,
    TranspileError,
    _emit_insn,
    emit_routine,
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
    assert "smrpg_first_generated_function(cpu816_t *cpu)" in c_text

    # The header declares the function and includes cpu816.h.
    assert "cpu/cpu816.h" in h_text
    assert "void smrpg_CODE_C00000(cpu816_t *cpu)" in h_text
    assert "smrpg_first_generated_function(cpu816_t *cpu)" in h_text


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


def test_emit_routine_lda_sta_rts(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine

    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    .A8\n"
        "    .X8\n"
        "    LDA.b #$05\n"
        "    STA.w $3000\n"
        "    RTS\n"
    )
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    c_path, h_path = emit_routine(src, "ENTRY", out_dir)

    c_text = c_path.read_text()
    h_text = h_path.read_text()

    assert "void smrpg_ENTRY(cpu816_t *cpu, smrpg_bus_t *mem)" in c_text
    assert "cpu->a = (cpu->a & 0xFF00) | (0x05);" in c_text
    assert "smrpg_bus_write8(mem," in c_text   # STA absolute now goes through the bus
    assert "return;" in c_text       # RTS

    assert "void smrpg_ENTRY(cpu816_t *cpu, smrpg_bus_t *mem);" in h_text


def test_emit_routine_branch_uses_goto(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine

    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    .A8\n"
        "    .X8\n"
        "    LDA.b #$00\n"
        "    BEQ.b SKIP\n"
        "    LDA.b #$FF\n"
        "SKIP:\n"
        "    RTS\n"
    )
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    c_path, _ = emit_routine(src, "ENTRY", out_dir)
    c_text = c_path.read_text()

    # Branch becomes "if (cpu->p & FLAG_Z) goto L_SKIP;" and SKIP gets a label.
    assert "goto L_SKIP" in c_text
    assert "L_SKIP:" in c_text


def test_emit_routine_with_pha_pla(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    .A8\n"
        "    .X8\n"
        "    LDA.b #$AB\n"
        "    PHA\n"
        "    LDA.b #$00\n"
        "    PLA\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    assert "smrpg_bus_write8(mem, cpu->sp" in c_text  # push writes via sp through the bus
    assert "cpu->sp = (cpu->sp - 1)" in c_text       # decrement after PHA
    assert "cpu->sp = (cpu->sp + 1)" in c_text       # increment before PLA


def test_emit_routine_with_adc(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    .A8\n"
        "    .X8\n"
        "    LDA.b #$05\n"
        "    ADC.b #$03\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    assert "cpu->p & 0x01" in c_text   # carry-in read
    assert "0x40" in c_text             # V flag bit referenced somewhere


def test_emit_routine_with_and(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    .A8\n"
        "    .X8\n"
        "    LDA.b #$FF\n"
        "    AND.b #$0F\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    # AND emits "... & ((uint8_t)(0x0F))" (parens around the cast).
    assert "0x0F" in c_text
    assert " & ((uint8_t)" in c_text


def test_emit_routine_with_indexed_modes(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    .A8\n"
        "    .X8\n"
        "    LDA.b $07,x\n"
        "    STA.w $3000,y\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    # DP,X uses cpu->x in the EA expression.
    assert "0x07 + cpu->x" in c_text
    # ABS,Y uses cpu->y and the data-bank shift.
    assert "0x3000 + cpu->y" in c_text
    assert "cpu->db << 16" in c_text


def _emit(tmp_path: Path, body: str) -> str:
    src = tmp_path / "t.asm"
    src.write_text(textwrap.dedent(body).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    c_path, _ = emit_routine(src, "ENTRY", out)
    return c_path.read_text()


def test_emit_stz_dp(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            STZ.b $10
            RTS
    """)
    assert "smrpg_bus_write8(mem, ((cpu->dp + 0x10) & 0xFFFF), 0);" in c


def test_emit_cmp_imm(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            CMP.b #$05
            RTS
    """)
    # Spot-check: emitted C should compare A to 0x05 and set N/Z/C.
    assert "0x01" in c   # carry bit
    assert "0x05" in c
    assert "cpu->a" in c.lower() or "cpu->A" in c


def test_emit_clc_sec(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            CLC
            SEC
            RTS
    """)
    assert "cpu->p &= ~0x01" in c
    assert "cpu->p |= 0x01" in c


def test_emit_branches(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            BCC.b T1
            BCS.b T2
            BPL.b T3
            BMI.b T4
        T1:
        T2:
        T3:
        T4:
            RTS
    """)
    # Branches now also tick the boot fuse (M1m-fuse-branches).
    assert "if (!(cpu->p & 0x01)) { smrpg_fuse_tick(); goto L_T1;" in c
    assert "if (cpu->p & 0x01) { smrpg_fuse_tick(); goto L_T2;" in c
    assert "if (!(cpu->p & 0x80)) { smrpg_fuse_tick(); goto L_T3;" in c
    assert "if (cpu->p & 0x80) { smrpg_fuse_tick(); goto L_T4;" in c


def test_emit_asl_a(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            ASL
            RTS
    """)
    assert "cpu->a" in c.lower()


def test_emit_rep_sep(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            REP.b #$30
            SEP.b #$20
            RTS
    """)
    assert "cpu->p &= ~0x30" in c
    assert "cpu->p |= 0x20" in c


def test_emit_lda_imm_16bit_when_tagged():
    ins = Instruction("LDA", AddrMode.IMM, 0x1234, a_width=16)
    c = _emit_insn(ins)
    assert "0x1234" in c
    assert "cpu->a = 0x1234" in c or "cpu->a = (uint16_t)0x1234" in c


def test_emit_sta_dp_16bit_uses_store16():
    ins = Instruction("STA", AddrMode.DP, 0x10, a_width=16)
    c = _emit_insn(ins)
    assert "STORE16" in c


def test_emit_lda_dp_16bit_uses_load16():
    ins = Instruction("LDA", AddrMode.DP, 0x10, a_width=16)
    c = _emit_insn(ins)
    assert "LOAD16" in c


def test_emit_inc_a_16bit():
    ins = Instruction("INC", AddrMode.IMPLIED, None, a_width=16)
    c = _emit_insn(ins)
    assert "0xFFFF" in c


def test_emit_routine_without_directives_defaults_to_8bit(tmp_path):
    """M1h: routines without .A?/.X? now default to 8-bit and transpile."""
    src = tmp_path / "t.asm"
    src.write_text(textwrap.dedent("""
        ENTRY:
            LDA.b #$05
            RTS
    """).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    c_path, _h_path = emit_routine(src, "ENTRY", out)
    c_text = c_path.read_text()
    # Routine emits real code at 8-bit width, not a skip-stub.
    assert "0x05" in c_text
    assert "smrpg_ENTRY" in c_text
    assert "M1d skip" not in c_text


def test_emit_partial_directive_now_defaults_missing_side(tmp_path):
    """M1s: a partial .A? / .X? directive at the routine head used to
    raise. Now the decoder infers missing widths from `.b`/`.w` immediate
    suffixes and the analyzer defaults the remaining side to 8-bit, so
    we emit real code instead of a skip-stub."""
    src = tmp_path / "t.asm"
    src.write_text(textwrap.dedent("""
        ENTRY:
            .A8
            LDA.b #$05
            RTS
    """).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    c_path, _h_path = emit_routine(src, "ENTRY", out)
    c_text = c_path.read_text()
    assert "M1d skip" not in c_text
    assert "0x05" in c_text


def test_emit_jsr_emits_function_call(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            JSR.w SOMEROUTINE
            RTS
    """)
    assert "smrpg_SOMEROUTINE(cpu, mem);" in c


def test_emit_jsl_emits_function_call(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            JSL.l FARROUTINE
            RTS
    """)
    assert "smrpg_FARROUTINE(cpu, mem);" in c


def test_emit_rtl_emits_return(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTL
    """)
    assert "return;" in c


def test_emit_jsr_forward_declares_target_in_header(tmp_path):
    src = tmp_path / "t.asm"
    src.write_text(textwrap.dedent("""
        ENTRY:
            .A8
            .X8
            JSR.w OTHER1
            JSL.l OTHER2
            RTS
    """).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    c_path, h_path = emit_routine(src, "ENTRY", out)
    h_text = h_path.read_text()
    assert "void smrpg_OTHER1(cpu816_t *cpu, smrpg_bus_t *mem);" in h_text
    assert "void smrpg_OTHER2(cpu816_t *cpu, smrpg_bus_t *mem);" in h_text


# --- M1f --------------------------------------------------------------
def test_emit_txa_8bit(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            TXA
            RTS
    """)
    assert "cpu->a = (cpu->a & 0xFF00) | (cpu->x & 0xFF);" in c


def test_emit_txa_16bit_when_tagged():
    ins = Instruction("TXA", AddrMode.IMPLIED, None, a_width=16)
    c = _emit_insn(ins)
    assert "cpu->a = cpu->x;" in c


def test_emit_phb_plb(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            PHB
            PLB
            RTS
    """)
    assert "smrpg_bus_write8(mem, cpu->sp & 0xFFFF, cpu->db);" in c
    assert "cpu->db = _v;" in c


def test_emit_pea(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            PEA.w #$1234
            RTS
    """)
    assert "0x12" in c   # high byte pushed
    assert "0x34" in c   # low byte


def test_emit_bit_imm_only_z(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            BIT.b #$80
            RTS
    """)
    # BIT #imm only touches Z, leaves N and V alone.
    assert "~0x02" in c   # clears only Z bit
    assert "~0xC2" not in c   # does NOT clear N/V/Z mask


def test_emit_bit_dp_sets_nvz(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            BIT.b $10
            RTS
    """)
    # Non-immediate BIT clears N V Z mask = 0xC2.
    assert "~0xC2" in c


def test_emit_trb_and_tsb(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            TRB.b $10
            TSB.b $20
            RTS
    """)
    assert "_v & ~(uint8_t)cpu->a" in c
    assert "_v | (uint8_t)cpu->a" in c


def test_emit_bvc_bvs(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            BVC.b T1
            BVS.b T2
        T1:
        T2:
            RTS
    """)
    assert "if (!(cpu->p & 0x40)) { smrpg_fuse_tick(); goto L_T1;" in c
    assert "if (cpu->p & 0x40) { smrpg_fuse_tick(); goto L_T2;" in c


def test_emit_rti(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTI
    """)
    assert "cpu->p  = smrpg_bus_read8(mem, cpu->sp & 0xFFFF);" in c
    assert "return;" in c


# --- M1g: indirect / long addressing + JML/BRL + block moves ---
def test_emit_lda_dp_ind(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b ($20)
            RTS
    """)
    # The DP_IND ea expression dereferences two bytes at $20/$21.
    assert "cpu->dp + 0x20" in c


def test_emit_lda_abs_long(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.l $C12345
            RTS
    """)
    assert "0xC12345" in c


def test_emit_jml_goto(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            JML.l FAR
        FAR:
            RTS
    """)
    assert "goto L_FAR;" in c


def test_emit_brl_goto(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            BRL.b FAR
        FAR:
            RTS
    """)
    assert "goto L_FAR;" in c


def test_emit_mvn(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            MVN $7E,$00
            RTS
    """)
    assert "cpu->db = 0x00;" in c
    assert "(0x7E << 16)" in c
    assert "(cpu->x +1) & 0xFFFF" in c


def test_emit_mvp(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            MVP $7E,$00
            RTS
    """)
    assert "(cpu->x -1) & 0xFFFF" in c


# --- M1h: transpiler emission ---
def test_emit_ldy_imm(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDY.b #$10
            RTS
    """)
    # M1r: 8-bit LDY zeros Y high byte (real 65c816 spec).
    assert "cpu->y = (uint16_t)(0x10);" in c


def test_emit_sty_dp(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            STY.b $20
            RTS
    """)
    assert "smrpg_bus_write8(mem, ((cpu->dp + 0x20) & 0xFFFF), (uint8_t)cpu->y);" in c


def test_m1r_8bit_tax_zeros_x_high_byte(tmp_path):
    """M1r: 8-bit TAX writes (uint16_t)(cpu->a & 0xFF) so stale X high
    bits can't poison subsequent indexed operations like the M1q
    JMP (addr,x) dispatch switch."""
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            TAX
            RTS
    """)
    assert "cpu->x = (uint16_t)(cpu->a & 0xFF);" in c
    assert "cpu->x & 0xFF00" not in c


def test_m1r_8bit_ldx_zeros_x_high_byte(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDX.b #$05
            RTS
    """)
    assert "cpu->x = (uint16_t)(0x05);" in c


def test_m1u_dec_dp_decrements_memory_not_a(tmp_path):
    """M1u: `DEC.b $26` decrements the memory byte at DP $26, NOT the
    accumulator. The decompressor's CODE_C0FAA1 inner loop depends on
    this — pre-M1u it spun forever because A kept changing in the loop
    body while DP $26 was never touched."""
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            DEC.b $26
            RTS
    """)
    assert "cpu->dp + 0x26" in c
    assert "smrpg_bus_write8" in c
    # Make sure we are NOT writing the modified value back to cpu->a.
    assert "cpu->a = (cpu->a & 0xFF00) | (((cpu->a - 1)" not in c


def test_m1u_inc_abs_increments_memory(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            INC.w $1234
            RTS
    """)
    # Read-modify-store at (DBR << 16 | $1234).
    assert "smrpg_bus_read8" in c
    assert "smrpg_bus_write8" in c
    assert "0x1234" in c


def test_emit_inx_dex(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            INX
            DEX
            INY
            DEY
            RTS
    """)
    assert "cpu->x + 1" in c
    assert "cpu->x - 1" in c
    assert "cpu->y + 1" in c
    assert "cpu->y - 1" in c


def test_emit_sei_cld_cli(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            SEI
            CLD
            CLI
            RTS
    """)
    assert "cpu->p |= 0x04;" in c   # SEI
    assert "cpu->p &= ~0x08;" in c  # CLD
    assert "cpu->p &= ~0x04;" in c  # CLI


def test_emit_xce(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            XCE
            RTS
    """)
    assert "_old_c = cpu->p & 0x01;" in c
    assert "_old_e = cpu->e;" in c


def test_emit_xba(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            XBA
            RTS
    """)
    assert "uint8_t _lo = (uint8_t)cpu->a;" in c
    assert "((uint16_t)_lo << 8) | _hi;" in c


def test_emit_jmp_abs_ind_x_emits_stub(tmp_path):
    """Single-routine emit has no dispatch_tables context, so the
    M1h return-stub is still the correct fallback."""
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w (DATA_C08376,x)
    """)
    assert "M1h stub: JMP (addr,x) jump table" in c


def test_emit_routines_bulk_lowers_jmp_abs_ind_x_dispatch(tmp_path):
    """M1q: bulk emit picks the dispatch table out of the asm and
    lowers JMP (DATA_xxx,x) into a real C switch instead of returning."""
    asm = tmp_path / "t.asm"
    asm.write_text(textwrap.dedent("""
        CODE_C00100:
            .A8
            .X8
            JMP.w (DATA_C08376,x)

        DATA_C08376:
            dw CODE_C00200
            dw CODE_C00300

        CODE_C00200:
            .A8
            .X8
            LDA.b #$AA
            RTS

        CODE_C00300:
            .A8
            .X8
            LDA.b #$BB
            RTS
    """).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    from tools.transpile_65c816 import emit_routines_bulk
    c_path, _, _ = emit_routines_bulk(asm, "CODE_C00100", out)
    body = c_path.read_text()
    # Stub gone; switch present; both handlers reachable. The M1q-trace
    # hook bumps a runtime counter before each handler call.
    assert "M1h stub: JMP (addr,x) jump table" not in body
    assert "switch (cpu->x & 0xFFFF)" in body
    assert "smrpg_dispatch_trace(0xC08376u, 0); smrpg_CODE_C00200(cpu, mem); return;" in body
    assert "smrpg_dispatch_trace(0xC08376u, 1); smrpg_CODE_C00300(cpu, mem); return;" in body
    # Handlers got transpiled even though they're only reachable via the
    # indirect jump table.
    assert "void smrpg_CODE_C00200(" in body
    assert "void smrpg_CODE_C00300(" in body


# --- M1j ---
def test_emit_ror_a(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            ROR
            RTS
    """)
    assert "uint8_t _ci = (cpu->p & 0x01) ? 0x80 : 0;" in c
    assert "(_v >> 1) | _ci" in c


def test_emit_rol_a(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            ROL
            RTS
    """)
    assert "((uint16_t)(cpu->a & 0xFF) << 1) | ((cpu->p & 0x01) ? 1 : 0)" in c


# --- M1l: bus-routed reads/writes -------------------------------------
def test_emit_uses_bus_for_8bit_loads(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b $10
            STA.b $20
            RTS
    """)
    # 8-bit reads/writes must route through the bus, not raw mem[].
    assert "smrpg_bus_read8(mem," in c
    assert "smrpg_bus_write8(mem," in c
    # The function body (everything before the wrapper alias) must not
    # contain bare `mem[` access -- this fixture has no PHA/PLA/PEA, so
    # nothing legitimate uses the index operator on `mem`.
    body_after_signature = c.split(") {", 1)[1] if ") {" in c else c
    body_only = body_after_signature.split("smrpg_first_generated_function")[0]
    assert "mem[" not in body_only


def test_emit_function_signature_uses_bus_type(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTS
    """)
    assert "smrpg_bus_t *mem" in c


# --- M1m: bulk emitter ----------------------------------------------------
def test_emit_routines_bulk_basic(tmp_path):
    """Bulk emit a small routine graph."""
    asm = tmp_path / "t.asm"
    asm.write_text(textwrap.dedent("""
        ENTRY:
            .A8
            .X8
            JSR.w SUB1
            JSR.w SUB2
            RTS

        SUB1:
            .A8
            .X8
            LDA.b #$01
            RTS

        SUB2:
            .A8
            .X8
            JSR.w SUB1
            RTS
    """).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    from tools.transpile_65c816 import emit_routines_bulk
    c_path, h_path, stats = emit_routines_bulk(asm, "ENTRY", out)
    body = c_path.read_text()
    assert "void smrpg_ENTRY(" in body
    assert "void smrpg_SUB1(" in body
    assert "void smrpg_SUB2(" in body
    assert stats["reachable"] == 3
    assert stats["ok"] == 3
    assert stats["skipped_width"] == 0
    # Wrapper alias points at ENTRY now, not the M0 stub.
    assert "smrpg_ENTRY(cpu, &_smrpg_stub_bus);" in body
