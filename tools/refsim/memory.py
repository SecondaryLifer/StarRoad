"""Flat 24-bit address-space memory bus for the reference interpreter.

The real SNES bus is banked and mirrored; M1a uses a flat model because
the instruction set we cover doesn't depend on banking. Full bus semantics
move in during M1 proper.
"""
from __future__ import annotations


_ADDR_MASK = 0xFFFFFF
_SIZE = 1 << 24


class Memory:
    __slots__ = ("_buf",)

    def __init__(self) -> None:
        self._buf = bytearray(_SIZE)

    def read8(self, addr: int) -> int:
        return self._buf[addr & _ADDR_MASK]

    def write8(self, addr: int, value: int) -> None:
        self._buf[addr & _ADDR_MASK] = value & 0xFF

    def load(self, addr: int, data: bytes) -> None:
        """Write *data* starting at *addr* (used to seed test fixtures)."""
        start = addr & _ADDR_MASK
        end = start + len(data)
        self._buf[start:end] = data
