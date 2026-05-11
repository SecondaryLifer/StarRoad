"""65c816 CPU state for the reference interpreter.

Mirrors include/cpu/cpu816.h on the C side. The Python interpreter is the
source of truth for instruction semantics; the transpiler's emitted C must
agree with it bit-for-bit (verified by the diff harness).
"""
from __future__ import annotations

from dataclasses import dataclass


# Status flag bit positions (NVMXDIZC).
FLAG_N = 0x80
FLAG_V = 0x40
FLAG_M = 0x20
FLAG_X = 0x10
FLAG_D = 0x08
FLAG_I = 0x04
FLAG_Z = 0x02
FLAG_C = 0x01


@dataclass
class CpuState:
    a:  int = 0
    x:  int = 0
    y:  int = 0
    sp: int = 0x01FF
    dp: int = 0
    db: int = 0
    pb: int = 0
    p:  int = 0x34       # I=1, M=1, X=1 by default (matches cpu816_reset)
    e:  int = 1
    pc: int = 0          # program counter (M1a-internal)

    # --- flag accessors ----------------------------------------------------
    @property
    def flag_n(self) -> bool: return bool(self.p & FLAG_N)
    @property
    def flag_v(self) -> bool: return bool(self.p & FLAG_V)
    @property
    def flag_m(self) -> bool: return bool(self.p & FLAG_M)
    @property
    def flag_x(self) -> bool: return bool(self.p & FLAG_X)
    @property
    def flag_z(self) -> bool: return bool(self.p & FLAG_Z)
    @property
    def flag_c(self) -> bool: return bool(self.p & FLAG_C)

    def _set_flag(self, mask: int, val: bool) -> None:
        if val:
            self.p |= mask
        else:
            self.p &= ~mask & 0xFF

    def set_z(self, val: bool) -> None: self._set_flag(FLAG_Z, val)
    def set_n(self, val: bool) -> None: self._set_flag(FLAG_N, val)

    def set_zn(self, value: int, width: int) -> None:
        """Set Z/N from *value* (8 or 16 bit)."""
        mask = (1 << width) - 1
        v = value & mask
        sign_bit = 1 << (width - 1)
        self.set_z(v == 0)
        self.set_n(bool(v & sign_bit))
