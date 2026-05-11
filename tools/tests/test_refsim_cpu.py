"""Tests for tools/refsim/cpu.py."""
from __future__ import annotations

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
