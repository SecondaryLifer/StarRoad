"""Tests for tools/refsim/cpu.py."""
from __future__ import annotations

import pytest

from tools.refsim.cpu import CpuState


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
