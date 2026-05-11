"""Tests for tools/refsim/cpu.py."""
from __future__ import annotations

import pytest

from tools.refsim.cpu import CpuState, execute, FLAG_N, FLAG_V, FLAG_I, FLAG_D, FLAG_C
from tools.refsim.decoder import AddrMode, Instruction
from tools.refsim.memory import Memory


def test_cpu_state_defaults_match_m0_runtime() -> None:
    cpu = CpuState()
    assert cpu.a == 0
    assert cpu.x == 0
    assert cpu.y == 0
    assert cpu.sp == 0x01FF
    assert cpu.dp == 0
    assert cpu.db == 0
    assert cpu.pb == 0
    assert cpu.p == 0x34       # I=1, M=1, X=1
    assert cpu.e == 1
    # PC is M1a-specific (M0 runtime doesn't track it explicitly).
    assert cpu.pc == 0


def test_cpu_flag_helpers_read_status_bits() -> None:
    cpu = CpuState(p=0b10100011)   # N=1, V=0, M=1, X=0, D=0, I=0, Z=1, C=1
    assert cpu.flag_n is True
    assert cpu.flag_v is False
    assert cpu.flag_m is True
    assert cpu.flag_x is False
    assert cpu.flag_z is True
    assert cpu.flag_c is True


def test_cpu_set_zn_from_value_sets_zero_when_zero() -> None:
    cpu = CpuState(p=0)
    cpu.set_zn(0, width=8)
    assert cpu.flag_z is True
    assert cpu.flag_n is False


def test_cpu_set_zn_from_value_sets_negative_for_high_bit() -> None:
    cpu = CpuState(p=0)
    cpu.set_zn(0x80, width=8)
    assert cpu.flag_z is False
    assert cpu.flag_n is True


def test_memory_read_write_round_trip() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    mem.write8(0x7E0042, 0xAB)
    assert mem.read8(0x7E0042) == 0xAB


def test_memory_uninit_reads_zero() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    assert mem.read8(0x12_3456) == 0x00


def test_memory_addresses_mask_to_24_bits() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    mem.write8(0x01_0000, 0x55)
    assert mem.read8(0xFF01_0000 & 0xFFFFFF) == 0x55


def test_memory_load_bytes_at_address() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    mem.load(0x008000, b"\xA9\x05\x8D\x00\x30")
    assert mem.read8(0x008000) == 0xA9
    assert mem.read8(0x008004) == 0x30


def test_run_lda_imm_sets_a_and_zn() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x05),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.a == 0x05
    assert cpu.flag_z is False
    assert cpu.flag_n is False


def test_run_lda_imm_zero_sets_z_flag() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x00),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.a == 0
    assert cpu.flag_z is True


def test_run_sta_dp_writes_memory() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0xAB),
        Instruction("STA", AddrMode.DP,  0x42),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert mem.read8(0x42) == 0xAB


def test_run_sta_abs_writes_memory() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x55),
        Instruction("STA", AddrMode.ABS, 0x3000),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert mem.read8(0x3000) == 0x55


def test_run_inc_and_dec_on_a() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x01),
        Instruction("INC", AddrMode.IMPLIED, None),
        Instruction("INC", AddrMode.IMPLIED, None),
        Instruction("DEC", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.a == 0x02


def test_run_ldx_stx_round_trip() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDX", AddrMode.IMM, 0x77),
        Instruction("STX", AddrMode.DP,  0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.x == 0x77
    assert mem.read8(0x10) == 0x77


def test_run_bra_jumps_unconditionally() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    insns = [
        Instruction("LDA", AddrMode.IMM, 0x01),     # 0
        Instruction("BRA", AddrMode.LABEL, "END"),  # 1
        Instruction("LDA", AddrMode.IMM, 0xFF),     # 2 -- should be skipped
        Instruction("RTS", AddrMode.IMPLIED, None), # 3 -- "END" (the BRA jumps here)
    ]
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, insns, {"END": 3})
    assert cpu.a == 0x01


def test_run_beq_taken_when_zero() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    insns = [
        Instruction("LDA", AddrMode.IMM, 0x00),      # sets Z=1
        Instruction("BEQ", AddrMode.LABEL, "SKIP"),
        Instruction("LDA", AddrMode.IMM, 0xFF),      # skipped
        Instruction("RTS", AddrMode.IMPLIED, None),  # SKIP
    ]
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, insns, {"SKIP": 3})
    assert cpu.a == 0x00


def test_run_bne_not_taken_when_zero() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    insns = [
        Instruction("LDA", AddrMode.IMM, 0x00),      # Z=1
        Instruction("BNE", AddrMode.LABEL, "SKIP"),  # not taken
        Instruction("LDA", AddrMode.IMM, 0xFF),
        Instruction("RTS", AddrMode.IMPLIED, None),  # SKIP
    ]
    cpu = CpuState()
    mem = Memory()
    run(cpu, mem, insns, {"SKIP": 3})
    assert cpu.a == 0xFF


# --- M1b: stack -----------------------------------------------------------
def _run_one(insns, *, initial_a=0, initial_p=0x34):
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    cpu = CpuState(a=initial_a, p=initial_p)
    mem = Memory()
    run(cpu, mem, insns, {})
    return cpu


def test_run_pha_pla_round_trip() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    sp0 = cpu.sp
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x55),
        Instruction("PHA", AddrMode.IMPLIED, None),
        Instruction("LDA", AddrMode.IMM, 0x00),
        Instruction("PLA", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.a == 0x55
    assert cpu.sp == sp0   # balanced push/pull


def test_run_pha_decrements_sp_and_writes_stack() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    sp0 = cpu.sp
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0xAB),
        Instruction("PHA", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert mem.read8(sp0) == 0xAB
    assert cpu.sp == (sp0 - 1) & 0xFFFF


def test_run_php_plp_round_trip() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(p=0x80)   # N=1, all else 0
    mem = Memory()
    run(cpu, mem, [
        Instruction("PHP", AddrMode.IMPLIED, None),
        Instruction("LDA", AddrMode.IMM, 0x00),   # sets Z=1, clobbers P
        Instruction("PLP", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.p == 0x80


# --- M1b: arithmetic ------------------------------------------------------
def test_run_adc_simple_no_carry() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x05),
        Instruction("ADC", AddrMode.IMM, 0x03),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x08
    assert cpu.flag_c is False
    assert cpu.flag_v is False
    assert cpu.flag_z is False


def test_run_adc_sets_carry_on_overflow_unsigned() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0xFF),
        Instruction("ADC", AddrMode.IMM, 0x01),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x00
    assert cpu.flag_c is True
    assert cpu.flag_z is True


def test_run_adc_sets_v_on_signed_overflow() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 0x50 + 0x50 = 0xA0; both positive operands, negative result -> V set.
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x50),
        Instruction("ADC", AddrMode.IMM, 0x50),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0xA0
    assert cpu.flag_v is True
    assert cpu.flag_n is True


def test_run_sbc_simple_with_initial_carry_set() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 65c816 SBC needs C pre-set for a clean subtract.
    # 10 - 3 = 7 (C stays set => no borrow).
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x0A),
        Instruction("SBC", AddrMode.IMM, 0x03),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], initial_p=0x35)  # C=1
    assert cpu.a == 0x07
    assert cpu.flag_c is True


def test_run_sbc_clears_carry_on_borrow() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 0x05 - 0x10 with C=1: result = 0xF5, C cleared (borrow).
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x05),
        Instruction("SBC", AddrMode.IMM, 0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], initial_p=0x35)
    assert cpu.a == 0xF5
    assert cpu.flag_c is False


def test_run_adc_with_d_flag_set_raises() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(p=0x3C)   # D=1 + I=1 + M=1 + X=1
    mem = Memory()
    with pytest.raises(RuntimeError):
        run(cpu, mem, [
            Instruction("LDA", AddrMode.IMM, 0x05),
            Instruction("ADC", AddrMode.IMM, 0x03),
            Instruction("RTS", AddrMode.IMPLIED, None),
        ], {})


# --- M1b: logic -----------------------------------------------------------
def test_run_and_clears_bits() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0xFF),
        Instruction("AND", AddrMode.IMM, 0x0F),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x0F
    assert cpu.flag_z is False
    assert cpu.flag_n is False


def test_run_ora_sets_bits() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x10),
        Instruction("ORA", AddrMode.IMM, 0x80),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x90
    assert cpu.flag_n is True


def test_run_eor_inverts_with_ff() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0xAA),
        Instruction("EOR", AddrMode.IMM, 0xFF),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x55


# --- M1c: indexed modes ---------------------------------------------------
def test_run_lda_dp_x_reads_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(x=0x03)
    mem = Memory()
    mem.write8(0x0010 + 0x03, 0x99)
    run(cpu, mem, [
        Instruction("LDA", AddrMode.DP_X, 0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert (cpu.a & 0xFF) == 0x99


def test_run_lda_abs_x_reads_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(x=0x10)
    mem = Memory()
    mem.write8(0x2000 + 0x10, 0xAA)
    run(cpu, mem, [
        Instruction("LDA", AddrMode.ABS_X, 0x2000),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert (cpu.a & 0xFF) == 0xAA


def test_run_lda_abs_y_reads_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(y=0x05)
    mem = Memory()
    mem.write8(0x3000 + 0x05, 0xBB)
    run(cpu, mem, [
        Instruction("LDA", AddrMode.ABS_Y, 0x3000),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert (cpu.a & 0xFF) == 0xBB


def test_run_sta_dp_x_writes_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(x=0x02)
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x77),
        Instruction("STA", AddrMode.DP_X, 0x40),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert mem.read8(0x40 + 0x02) == 0x77


# --- M1d: 8-bit handlers for new opcodes ----------------------------------
def _make_cpu(p=0x34):
    cpu = CpuState()
    cpu.p = p
    return cpu


def _exec_one(insn, cpu, mem=None, labels=None):
    """Execute one instruction; convenience for the cumulative test style."""
    mem = mem or Memory()
    labels = labels or {}
    execute(insn, cpu, mem, labels)
    return cpu, mem


# --- STZ ---
def test_refsim_stz_dp_writes_zero():
    cpu = _make_cpu()
    mem = Memory(); mem.write8(0x10, 0xAB)
    _exec_one(Instruction("STZ", AddrMode.DP, 0x10), cpu, mem)
    assert mem.read8(0x10) == 0


def test_refsim_stz_abs_writes_zero():
    cpu = _make_cpu()
    mem = Memory(); mem.write8(0x1234, 0xFF)
    _exec_one(Instruction("STZ", AddrMode.ABS, 0x1234), cpu, mem)
    assert mem.read8(0x1234) == 0


# --- CMP / CPX / CPY (8-bit) ---
@pytest.mark.parametrize("a,op,exp_z,exp_n,exp_c", [
    (0x10, 0x10, True,  False, True),    # equal
    (0x10, 0x05, False, False, True),    # a > op
    (0x05, 0x10, False, True,  False),   # a < op (borrow → C clear, result negative)
    (0x80, 0x01, False, False, True),   # 0x80-0x01=0x7F (N=0, bit7 of result), C set
])
def test_refsim_cmp_imm_sets_flags(a, op, exp_z, exp_n, exp_c):
    cpu = _make_cpu()
    cpu.a = a
    _exec_one(Instruction("CMP", AddrMode.IMM, op), cpu)
    assert cpu.flag_z is exp_z
    assert cpu.flag_n is exp_n
    assert cpu.flag_c is exp_c
    assert cpu.a == a   # CMP must not modify A


def test_refsim_cpx_imm_sets_flags():
    cpu = _make_cpu()
    cpu.x = 0x42
    _exec_one(Instruction("CPX", AddrMode.IMM, 0x42), cpu)
    assert cpu.flag_z is True and cpu.flag_c is True


def test_refsim_cpy_imm_sets_flags():
    cpu = _make_cpu()
    cpu.y = 0x10
    _exec_one(Instruction("CPY", AddrMode.IMM, 0x20), cpu)
    assert cpu.flag_z is False and cpu.flag_c is False


# --- CLC / SEC ---
def test_refsim_clc_clears_carry():
    cpu = _make_cpu(p=0x35)   # C=1
    _exec_one(Instruction("CLC", AddrMode.IMPLIED, None), cpu)
    assert cpu.flag_c is False


def test_refsim_sec_sets_carry():
    cpu = _make_cpu(p=0x34)   # C=0
    _exec_one(Instruction("SEC", AddrMode.IMPLIED, None), cpu)
    assert cpu.flag_c is True


# --- BCC / BCS / BPL / BMI ---
@pytest.mark.parametrize("opcode,p_in,should_branch", [
    ("BCC", 0x34, True),    # C=0
    ("BCC", 0x35, False),
    ("BCS", 0x35, True),    # C=1
    ("BCS", 0x34, False),
    ("BPL", 0x34, True),    # N=0
    ("BPL", 0xB4, False),
    ("BMI", 0xB4, True),    # N=1
    ("BMI", 0x34, False),
])
def test_refsim_new_branches(opcode, p_in, should_branch):
    cpu = _make_cpu(p=p_in)
    insn = Instruction(opcode, AddrMode.LABEL, "TGT")
    new_pc = execute(insn, cpu, Memory(), {"TGT": 42})
    if should_branch:
        assert new_pc == 42
    else:
        assert new_pc is None


# --- ASL / LSR (8-bit, accumulator) ---
@pytest.mark.parametrize("a_in,exp_a,exp_c", [
    (0x01, 0x02, False),
    (0x80, 0x00, True),    # carry out, A becomes zero (also Z=1)
    (0xFF, 0xFE, True),
])
def test_refsim_asl_a_8bit(a_in, exp_a, exp_c):
    cpu = _make_cpu()
    cpu.a = a_in
    _exec_one(Instruction("ASL", AddrMode.IMPLIED, None), cpu)
    assert cpu.a & 0xFF == exp_a
    assert cpu.flag_c is exp_c


@pytest.mark.parametrize("a_in,exp_a,exp_c", [
    (0x02, 0x01, False),
    (0x01, 0x00, True),    # carry out
    (0xFF, 0x7F, True),
])
def test_refsim_lsr_a_8bit(a_in, exp_a, exp_c):
    cpu = _make_cpu()
    cpu.a = a_in
    _exec_one(Instruction("LSR", AddrMode.IMPLIED, None), cpu)
    assert cpu.a & 0xFF == exp_a
    assert cpu.flag_c is exp_c


# --- REP / SEP ---
def test_refsim_rep_clears_status_bits():
    cpu = _make_cpu(p=0x34)   # M=1, X=1
    _exec_one(Instruction("REP", AddrMode.IMM, 0x30), cpu)
    assert cpu.p & 0x30 == 0   # both M and X cleared


def test_refsim_sep_sets_status_bits():
    cpu = _make_cpu(p=0x04)   # nothing set besides I
    _exec_one(Instruction("SEP", AddrMode.IMM, 0x20), cpu)
    assert cpu.p & 0x20 == 0x20


# --- M1d Task 5: width-aware execution ------------------------------------
def _make_a16_x16():
    cpu = CpuState()
    cpu.p = 0x04   # I=1, M=0, X=0  (16-bit A and X)
    return cpu


def _tag(insn, *, a=None, x=None):
    insn.a_width = a
    insn.x_width = x
    return insn


def test_refsim_lda_imm_16bit_via_tag():
    cpu = _make_a16_x16()
    ins = _tag(Instruction("LDA", AddrMode.IMM, 0x1234), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x1234


def test_refsim_lda_dp_16bit_via_tag():
    cpu = _make_a16_x16()
    mem = Memory(); mem.write8(0x10, 0x34); mem.write8(0x11, 0x12)
    ins = _tag(Instruction("LDA", AddrMode.DP, 0x10), a=16)
    _exec_one(ins, cpu, mem)
    assert cpu.a == 0x1234


def test_refsim_sta_dp_16bit_writes_two_bytes():
    cpu = _make_a16_x16(); cpu.a = 0xBEEF
    mem = Memory()
    ins = _tag(Instruction("STA", AddrMode.DP, 0x20), a=16)
    _exec_one(ins, cpu, mem)
    assert mem.read8(0x20) == 0xEF
    assert mem.read8(0x21) == 0xBE


def test_refsim_inc_a_16bit():
    cpu = _make_a16_x16(); cpu.a = 0x00FF
    ins = _tag(Instruction("INC", AddrMode.IMPLIED, None), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0100   # no truncation to 8-bit


def test_refsim_adc_imm_16bit_carries_correctly():
    cpu = _make_a16_x16(); cpu.a = 0x00FF
    ins = _tag(Instruction("ADC", AddrMode.IMM, 0x0001), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0100
    assert cpu.flag_c is False


def test_refsim_adc_imm_16bit_overflow_to_carry():
    cpu = _make_a16_x16(); cpu.a = 0xFFFF
    ins = _tag(Instruction("ADC", AddrMode.IMM, 0x0001), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0000
    assert cpu.flag_c is True


def test_refsim_cmp_imm_16bit():
    cpu = _make_a16_x16(); cpu.a = 0x1234
    ins = _tag(Instruction("CMP", AddrMode.IMM, 0x1234), a=16)
    _exec_one(ins, cpu)
    assert cpu.flag_z is True and cpu.flag_c is True
    assert cpu.a == 0x1234   # unchanged


def test_refsim_asl_a_16bit_carries_msb():
    cpu = _make_a16_x16(); cpu.a = 0x8000
    ins = _tag(Instruction("ASL", AddrMode.IMPLIED, None), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0000
    assert cpu.flag_c is True


def test_refsim_lsr_a_16bit_carries_lsb():
    cpu = _make_a16_x16(); cpu.a = 0x0001
    ins = _tag(Instruction("LSR", AddrMode.IMPLIED, None), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0000
    assert cpu.flag_c is True


def test_refsim_pha_pla_16bit_round_trip():
    cpu = _make_a16_x16(); cpu.a = 0xCAFE
    mem = Memory()
    push = _tag(Instruction("PHA", AddrMode.IMPLIED, None), a=16)
    pull = _tag(Instruction("PLA", AddrMode.IMPLIED, None), a=16)
    _exec_one(push, cpu, mem)
    cpu.a = 0   # clobber to prove pull restores
    _exec_one(pull, cpu, mem)
    assert cpu.a == 0xCAFE


def test_refsim_stz_16bit_writes_two_zero_bytes():
    cpu = _make_a16_x16()
    mem = Memory(); mem.write8(0x10, 0xFF); mem.write8(0x11, 0xFF)
    ins = _tag(Instruction("STZ", AddrMode.DP, 0x10), a=16)
    _exec_one(ins, cpu, mem)
    assert mem.read8(0x10) == 0
    assert mem.read8(0x11) == 0


def test_refsim_indexed_dpx_with_16bit_x():
    cpu = _make_a16_x16(); cpu.x = 0x0100
    mem = Memory(); mem.write8(0x0102, 0x42)
    # DP=0x00, operand=0x02; with X=0x100 (16-bit), EA = 0+2+0x100 = 0x102.
    ins = _tag(Instruction("LDA", AddrMode.DP_X, 0x02), a=16, x=16)
    # Memory now needs two bytes for 16-bit LDA: 0x0102 and 0x0103.
    mem.write8(0x0103, 0x00)
    _exec_one(ins, cpu, mem)
    assert cpu.a == 0x0042


def test_refsim_ldx_imm_16bit_via_tag():
    cpu = _make_a16_x16()
    ins = _tag(Instruction("LDX", AddrMode.IMM, 0x1234), x=16)
    _exec_one(ins, cpu)
    assert cpu.x == 0x1234


def test_refsim_stx_dp_16bit_writes_two_bytes():
    cpu = _make_a16_x16(); cpu.x = 0xBEEF
    mem = Memory()
    ins = _tag(Instruction("STX", AddrMode.DP, 0x20), x=16)
    _exec_one(ins, cpu, mem)
    assert mem.read8(0x20) == 0xEF
    assert mem.read8(0x21) == 0xBE


def test_refsim_cpx_imm_16bit():
    cpu = _make_a16_x16(); cpu.x = 0x1234
    ins = _tag(Instruction("CPX", AddrMode.IMM, 0x1234), x=16)
    _exec_one(ins, cpu)
    assert cpu.flag_z is True and cpu.flag_c is True
    assert cpu.x == 0x1234   # CPX does not modify X


def test_refsim_rtl_unwinds_like_rts():
    cpu = _make_cpu()
    mem = Memory()
    insns = [Instruction("RTL", AddrMode.IMPLIED, None)]
    # run() should return cleanly (RTL raises _Halt internally).
    from tools.refsim.cpu import run
    run(cpu, mem, insns, {})
    # No assertion needed -- if run didn't return, _Halt wasn't caught.


def test_refsim_jsr_calls_into_target_routine():
    """JSR with a known target recurses; the callee mutates state observable afterwards."""
    cpu = _make_cpu()
    mem = Memory()

    caller_insns = [
        Instruction("JSR", AddrMode.LABEL, "CALLEE"),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ]
    callee_insns = [
        Instruction("LDA", AddrMode.IMM, 0x42),
        Instruction("STA", AddrMode.DP, 0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ]
    routines = {"CALLEE": (callee_insns, {})}

    from tools.refsim.cpu import run
    run(cpu, mem, caller_insns, {}, routines)
    assert mem.read8(0x10) == 0x42
    assert cpu.a & 0xFF == 0x42


def test_refsim_jsl_calls_then_rtl_unwinds():
    cpu = _make_cpu()
    mem = Memory()

    caller_insns = [
        Instruction("JSL", AddrMode.LABEL, "CALLEE"),
        Instruction("LDA", AddrMode.IMM, 0xAA),
        Instruction("STA", AddrMode.DP, 0x20),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ]
    callee_insns = [
        Instruction("LDA", AddrMode.IMM, 0x99),
        Instruction("STA", AddrMode.DP, 0x10),
        Instruction("RTL", AddrMode.IMPLIED, None),
    ]
    routines = {"CALLEE": (callee_insns, {})}

    from tools.refsim.cpu import run
    run(cpu, mem, caller_insns, {}, routines)
    # Callee wrote 0x99 to $10 then RTL unwound; caller continued and wrote 0xAA to $20.
    assert mem.read8(0x10) == 0x99
    assert mem.read8(0x20) == 0xAA


def test_refsim_jsr_unknown_target_is_noop():
    """JSR to a label not in *routines* falls through silently."""
    cpu = _make_cpu()
    mem = Memory()

    insns = [
        Instruction("JSR", AddrMode.LABEL, "MISSING"),
        Instruction("LDA", AddrMode.IMM, 0x33),
        Instruction("STA", AddrMode.DP, 0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ]
    from tools.refsim.cpu import run
    run(cpu, mem, insns, {}, routines={})
    assert mem.read8(0x10) == 0x33   # caller continued past the no-op JSR


# --- M1f: transfers ---
def test_refsim_txa_8bit_copies_low_byte():
    cpu = _make_cpu(); cpu.x = 0x1234
    _exec_one(Instruction("TXA", AddrMode.IMPLIED, None), cpu)
    assert cpu.a & 0xFF == 0x34


def test_refsim_tax_16bit_copies_all():
    cpu = _make_a16_x16(); cpu.a = 0xCAFE
    ins = _tag(Instruction("TAX", AddrMode.IMPLIED, None), x=16)
    _exec_one(ins, cpu)
    assert cpu.x == 0xCAFE


def test_refsim_tcd_copies_full_16bit_a_to_dp():
    cpu = _make_cpu(); cpu.a = 0x1234
    _exec_one(Instruction("TCD", AddrMode.IMPLIED, None), cpu)
    assert cpu.dp == 0x1234


def test_refsim_tdc_copies_dp_to_a():
    cpu = _make_cpu(); cpu.dp = 0xBEEF
    _exec_one(Instruction("TDC", AddrMode.IMPLIED, None), cpu)
    assert cpu.a == 0xBEEF


def test_refsim_txs_full_16bit_regardless_of_x_width():
    cpu = _make_cpu(); cpu.x = 0xABCD   # X is 8-bit in default M=X=1, but TXS uses full 16 in native.
    cpu.e = 0   # native mode
    _exec_one(Instruction("TXS", AddrMode.IMPLIED, None), cpu)
    assert cpu.sp == 0xABCD


# --- M1f: misc stack ---
def test_refsim_phb_plb_round_trip():
    cpu = _make_cpu(); cpu.db = 0x42
    mem = Memory()
    _exec_one(Instruction("PHB", AddrMode.IMPLIED, None), cpu, mem)
    cpu.db = 0
    _exec_one(Instruction("PLB", AddrMode.IMPLIED, None), cpu, mem)
    assert cpu.db == 0x42


def test_refsim_phd_pld_round_trip():
    cpu = _make_cpu(); cpu.dp = 0x1234
    mem = Memory()
    _exec_one(Instruction("PHD", AddrMode.IMPLIED, None), cpu, mem)
    cpu.dp = 0
    _exec_one(Instruction("PLD", AddrMode.IMPLIED, None), cpu, mem)
    assert cpu.dp == 0x1234


def test_refsim_phx_plx_16bit_round_trip():
    cpu = _make_a16_x16(); cpu.x = 0xBEEF
    mem = Memory()
    push = _tag(Instruction("PHX", AddrMode.IMPLIED, None), x=16)
    pull = _tag(Instruction("PLX", AddrMode.IMPLIED, None), x=16)
    _exec_one(push, cpu, mem)
    cpu.x = 0
    _exec_one(pull, cpu, mem)
    assert cpu.x == 0xBEEF


def test_refsim_pea_pushes_immediate():
    cpu = _make_cpu()
    mem = Memory()
    _exec_one(Instruction("PEA", AddrMode.IMM, 0x1234), cpu, mem)
    # Stack grows downward from 0x01FF. After two pushes, SP = 0x01FD.
    # Low byte at SP+1 = 0x01FE; high byte at SP+2 = 0x01FF.
    assert mem.read8(0x01FE) == 0x34
    assert mem.read8(0x01FF) == 0x12


def test_refsim_pei_pushes_dp_word():
    cpu = _make_cpu()
    mem = Memory()
    mem.write8(0x0020, 0x78)
    mem.write8(0x0021, 0x56)
    _exec_one(Instruction("PEI", AddrMode.DP, 0x20), cpu, mem)
    assert mem.read8(0x01FE) == 0x78
    assert mem.read8(0x01FF) == 0x56


# --- M1f: bit ops ---
def test_refsim_bit_imm_only_sets_z():
    cpu = _make_cpu(); cpu.a = 0x80
    cpu.p &= ~FLAG_N & ~FLAG_V   # clear N, V to be sure they stay clear
    _exec_one(Instruction("BIT", AddrMode.IMM, 0x01), cpu)
    assert cpu.flag_z is True    # 0x80 & 0x01 == 0
    # N and V must NOT have been touched (BIT #imm leaves them alone).
    assert cpu.flag_n is False
    assert cpu.flag_v is False


def test_refsim_bit_dp_sets_n_v_from_operand():
    cpu = _make_cpu(); cpu.a = 0xFF
    mem = Memory(); mem.write8(0x10, 0xC0)   # bit 7 and bit 6 set.
    _exec_one(Instruction("BIT", AddrMode.DP, 0x10), cpu, mem)
    assert cpu.flag_n is True   # bit 7 of operand
    assert cpu.flag_v is True   # bit 6 of operand
    assert cpu.flag_z is False  # 0xFF & 0xC0 != 0


def test_refsim_trb_clears_bits_set_in_a():
    cpu = _make_cpu(); cpu.a = 0x0F
    mem = Memory(); mem.write8(0x10, 0xFF)
    _exec_one(Instruction("TRB", AddrMode.DP, 0x10), cpu, mem)
    assert mem.read8(0x10) == 0xF0    # low nibble cleared
    assert cpu.flag_z is False         # A & oldM = 0x0F != 0


def test_refsim_tsb_sets_bits_from_a():
    cpu = _make_cpu(); cpu.a = 0x0F
    mem = Memory(); mem.write8(0x10, 0xF0)
    _exec_one(Instruction("TSB", AddrMode.DP, 0x10), cpu, mem)
    assert mem.read8(0x10) == 0xFF
    assert cpu.flag_z is True          # A & oldM = 0x0F & 0xF0 = 0


# --- M1f: branches ---
@pytest.mark.parametrize("opcode,p_in,should_branch", [
    ("BVC", 0x34, True),    # V=0
    ("BVC", 0x74, False),   # V=1
    ("BVS", 0x74, True),
    ("BVS", 0x34, False),
])
def test_refsim_v_branches(opcode, p_in, should_branch):
    cpu = _make_cpu(p=p_in)
    insn = Instruction(opcode, AddrMode.LABEL, "TGT")
    new_pc = execute(insn, cpu, Memory(), {"TGT": 42})
    if should_branch:
        assert new_pc == 42
    else:
        assert new_pc is None


# --- M1f: interrupts ---
def test_refsim_rti_pulls_p_and_unwinds():
    cpu = _make_cpu()
    mem = Memory()
    # Pre-seed the stack with P=0xA5 then PCL=0x12, PCH=0x34, PB=0x56.
    # Stack-grow-down: SP currently 0x01FF, RTI pulls 4 bytes from 0x0200,0x0201,0x0202,0x0203.
    mem.write8(0x0200, 0xA5)   # P
    mem.write8(0x0201, 0x12)   # PCL
    mem.write8(0x0202, 0x34)   # PCH
    mem.write8(0x0203, 0x56)   # PB
    cpu.sp = 0x01FF

    from tools.refsim.cpu import run
    insns = [Instruction("RTI", AddrMode.IMPLIED, None)]
    run(cpu, mem, insns, {})
    assert cpu.p == 0xA5


# --- M1g: indirect addressing ---
def test_refsim_lda_dp_ind():
    """LDA (DP) -- fetch 16-bit pointer at DP, then read from (db|ptr)."""
    cpu = _make_cpu(); cpu.dp = 0
    mem = Memory()
    mem.write8(0x0020, 0x34)   # pointer low
    mem.write8(0x0021, 0x12)   # pointer high
    mem.write8(0x1234, 0xAB)   # actual data
    _exec_one(Instruction("LDA", AddrMode.DP_IND, 0x20), cpu, mem)
    assert cpu.a & 0xFF == 0xAB


def test_refsim_lda_dp_ind_y():
    cpu = _make_cpu(); cpu.dp = 0; cpu.y = 0x10
    mem = Memory()
    mem.write8(0x0020, 0x00)
    mem.write8(0x0021, 0x12)
    mem.write8(0x1210, 0xCD)
    _exec_one(Instruction("LDA", AddrMode.DP_IND_Y, 0x20), cpu, mem)
    assert cpu.a & 0xFF == 0xCD


def test_refsim_lda_dp_ind_long():
    cpu = _make_cpu(); cpu.dp = 0
    mem = Memory()
    # [$20] points to $C12345 (24-bit pointer at $20/$21/$22).
    mem.write8(0x0020, 0x45)
    mem.write8(0x0021, 0x23)
    mem.write8(0x0022, 0xC1)
    mem.write8(0xC12345, 0xEF)
    _exec_one(Instruction("LDA", AddrMode.DP_IND_LONG, 0x20), cpu, mem)
    assert cpu.a & 0xFF == 0xEF


def test_refsim_lda_abs_long():
    cpu = _make_cpu()
    mem = Memory()
    mem.write8(0xC12345, 0x77)
    _exec_one(Instruction("LDA", AddrMode.ABS_LONG, 0xC12345), cpu, mem)
    assert cpu.a & 0xFF == 0x77


def test_refsim_lda_abs_long_x():
    cpu = _make_cpu(); cpu.x = 0x10
    mem = Memory()
    mem.write8(0xC12355, 0x99)
    _exec_one(Instruction("LDA", AddrMode.ABS_LONG_X, 0xC12345), cpu, mem)
    assert cpu.a & 0xFF == 0x99


# --- M1g: long jumps ---
def test_refsim_jml_resolves_label():
    cpu = _make_cpu()
    insn = Instruction("JML", AddrMode.LABEL, "TGT")
    new_pc = execute(insn, cpu, Memory(), {"TGT": 99})
    assert new_pc == 99


def test_refsim_brl_resolves_label():
    cpu = _make_cpu()
    insn = Instruction("BRL", AddrMode.LABEL, "TGT")
    new_pc = execute(insn, cpu, Memory(), {"TGT": 7})
    assert new_pc == 7


# --- M1g: block moves ---
def test_refsim_mvn_copies_forward():
    cpu = _make_cpu()
    cpu.a = 3   # A+1 = 4 bytes
    cpu.x = 0x0100
    cpu.y = 0x0200
    mem = Memory()
    for i in range(4):
        mem.write8(0x0100 + i, 0x10 + i)
    # MVN $00,$00 -- both banks 0.
    _exec_one(Instruction("MVN", AddrMode.BLOCK_MOVE, (0x00 << 8) | 0x00), cpu, mem)
    for i in range(4):
        assert mem.read8(0x0200 + i) == 0x10 + i
    assert cpu.a & 0xFFFF == 0xFFFF


def test_refsim_mvp_copies_backward():
    cpu = _make_cpu()
    cpu.a = 3
    cpu.x = 0x0103
    cpu.y = 0x0203
    mem = Memory()
    for i in range(4):
        mem.write8(0x0100 + i, 0x10 + i)
    _exec_one(Instruction("MVP", AddrMode.BLOCK_MOVE, (0x00 << 8) | 0x00), cpu, mem)
    for i in range(4):
        assert mem.read8(0x0200 + i) == 0x10 + i
    assert cpu.a & 0xFFFF == 0xFFFF


# --- M1h: Y register + INX/INY/DEX/DEY ---
def test_refsim_ldy_imm():
    cpu = _make_cpu()
    _exec_one(Instruction("LDY", AddrMode.IMM, 0x42), cpu)
    assert cpu.y & 0xFF == 0x42


def test_refsim_sty_dp():
    cpu = _make_cpu(); cpu.y = 0xAB
    mem = Memory()
    _exec_one(Instruction("STY", AddrMode.DP, 0x10), cpu, mem)
    assert mem.read8(0x10) == 0xAB


def test_refsim_inx_8bit_wraps():
    cpu = _make_cpu(); cpu.x = 0xFF
    _exec_one(Instruction("INX", AddrMode.IMPLIED, None), cpu)
    assert cpu.x & 0xFF == 0x00
    assert cpu.flag_z is True


def test_refsim_iny_increments():
    cpu = _make_cpu(); cpu.y = 0x10
    _exec_one(Instruction("INY", AddrMode.IMPLIED, None), cpu)
    assert cpu.y & 0xFF == 0x11


def test_refsim_dex_decrements():
    cpu = _make_cpu(); cpu.x = 0x01
    _exec_one(Instruction("DEX", AddrMode.IMPLIED, None), cpu)
    assert cpu.x & 0xFF == 0x00
    assert cpu.flag_z is True


def test_refsim_dey_decrements_with_underflow():
    cpu = _make_cpu(); cpu.y = 0x00
    _exec_one(Instruction("DEY", AddrMode.IMPLIED, None), cpu)
    assert cpu.y & 0xFF == 0xFF
    assert cpu.flag_n is True


def test_refsim_ldy_16bit_via_tag():
    cpu = _make_a16_x16()
    ins = _tag(Instruction("LDY", AddrMode.IMM, 0x1234), x=16)
    _exec_one(ins, cpu)
    assert cpu.y == 0x1234


# --- M1h: mode-control + misc ---
def test_refsim_sei_sets_i_flag():
    cpu = _make_cpu(p=0x00)
    _exec_one(Instruction("SEI", AddrMode.IMPLIED, None), cpu)
    assert cpu.p & FLAG_I != 0


def test_refsim_cli_clears_i_flag():
    cpu = _make_cpu(p=0x04)
    _exec_one(Instruction("CLI", AddrMode.IMPLIED, None), cpu)
    assert cpu.p & FLAG_I == 0


def test_refsim_cld_clears_d_flag():
    cpu = _make_cpu(p=0x08)
    _exec_one(Instruction("CLD", AddrMode.IMPLIED, None), cpu)
    assert cpu.p & FLAG_D == 0


def test_refsim_xce_exchanges_c_and_e():
    cpu = _make_cpu(); cpu.e = 1; cpu.p &= ~FLAG_C
    # E=1, C=0 -> after XCE: C=1, E=0 (entering native mode)
    _exec_one(Instruction("XCE", AddrMode.IMPLIED, None), cpu)
    assert cpu.e == 0
    assert cpu.flag_c is True


def test_refsim_xba_swaps_low_and_high():
    cpu = _make_cpu(); cpu.a = 0x1234
    _exec_one(Instruction("XBA", AddrMode.IMPLIED, None), cpu)
    assert cpu.a == 0x3412


def test_refsim_nop_is_noop():
    cpu = _make_cpu(); cpu.a = 0x42
    _exec_one(Instruction("NOP", AddrMode.IMPLIED, None), cpu)
    assert cpu.a == 0x42


# --- M1j: ROR/ROL ---
def test_refsim_ror_a_8bit_shifts_carry_in():
    cpu = _make_cpu()
    cpu.a = 0x80
    cpu.p |= FLAG_C   # carry in
    _exec_one(Instruction("ROR", AddrMode.IMPLIED, None), cpu)
    # 0x80 >> 1 = 0x40, OR carry-in (0x80) = 0xC0; carry-out = bit 0 of 0x80 = 0
    assert cpu.a & 0xFF == 0xC0
    assert cpu.flag_c is False


def test_refsim_rol_a_8bit_carries_msb():
    cpu = _make_cpu()
    cpu.a = 0x80
    cpu.p &= ~FLAG_C
    _exec_one(Instruction("ROL", AddrMode.IMPLIED, None), cpu)
    assert cpu.a & 0xFF == 0x00
    assert cpu.flag_c is True
