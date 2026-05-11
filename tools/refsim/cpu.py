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


# --- execution ------------------------------------------------------------
from .decoder import AddrMode, Instruction  # noqa: E402
from .memory import Memory                  # noqa: E402


class _Halt(Exception):
    """Raised by RTS to unwind the run loop."""


def _push8(cpu: "CpuState", mem: Memory, val: int) -> None:
    mem.write8(cpu.sp & 0xFFFF, val & 0xFF)
    cpu.sp = (cpu.sp - 1) & 0xFFFF


def _pull8(cpu: "CpuState", mem: Memory) -> int:
    cpu.sp = (cpu.sp + 1) & 0xFFFF
    return mem.read8(cpu.sp & 0xFFFF)


def _effective_addr(insn: Instruction, cpu: "CpuState") -> int:
    if insn.mode is AddrMode.DP:
        return (cpu.dp + insn.operand) & 0xFFFF
    if insn.mode is AddrMode.ABS:
        return ((cpu.db << 16) | insn.operand) & 0xFFFFFF
    if insn.mode is AddrMode.DP_X:
        return (cpu.dp + insn.operand + cpu.x) & 0xFFFF
    if insn.mode is AddrMode.ABS_X:
        # 65c816 ABS,X wraps within the current data bank.
        return (cpu.db << 16) | ((insn.operand + cpu.x) & 0xFFFF)
    if insn.mode is AddrMode.ABS_Y:
        return (cpu.db << 16) | ((insn.operand + cpu.y) & 0xFFFF)
    raise RuntimeError(f"effective addr undefined for {insn}")


def _adc8(cpu: "CpuState", operand: int) -> None:
    if cpu.p & FLAG_D:
        raise RuntimeError("BCD arithmetic (D=1) is not supported in M1b")
    a = cpu.a & 0xFF
    op = operand & 0xFF
    c = 1 if cpu.flag_c else 0
    r = a + op + c
    cpu._set_flag(FLAG_C, r > 0xFF)
    r8 = r & 0xFF
    # Signed overflow: signs of A and operand match, but differ from result.
    cpu._set_flag(FLAG_V, bool((a ^ r8) & (op ^ r8) & 0x80))
    cpu.a = (cpu.a & 0xFF00) | r8
    cpu.set_zn(r8, 8)


def _sbc8(cpu: "CpuState", operand: int) -> None:
    # SBC = ADC with operand inverted (1's complement). C=1 means "no borrow".
    _adc8(cpu, (operand & 0xFF) ^ 0xFF)


def _cmp(cpu: "CpuState", lhs: int, rhs: int, width: int) -> None:
    """Compare lhs vs rhs at *width* bits; sets N, Z, C; lhs unchanged."""
    mask = (1 << width) - 1
    a = lhs & mask
    b = rhs & mask
    diff = (a - b) & mask
    cpu._set_flag(FLAG_C, a >= b)
    cpu.set_zn(diff, width)


def execute(insn: Instruction, cpu: "CpuState", mem: Memory,
            labels: dict[str, int]) -> int | None:
    """Execute *insn*. Returns a new PC if control-flow changed, else None."""
    op = insn.opcode

    if op == "LDA":
        if insn.mode is AddrMode.IMM:
            v = insn.operand & 0xFF
        else:
            v = mem.read8(_effective_addr(insn, cpu))
        cpu.a = (cpu.a & 0xFF00) | v
        cpu.set_zn(v, 8)
        return None

    if op == "LDX":
        if insn.mode is AddrMode.IMM:
            v = insn.operand & 0xFF
        else:
            v = mem.read8(_effective_addr(insn, cpu))
        cpu.x = (cpu.x & 0xFF00) | v
        cpu.set_zn(v, 8)
        return None

    if op == "STA":
        mem.write8(_effective_addr(insn, cpu), cpu.a & 0xFF)
        return None

    if op == "STX":
        mem.write8(_effective_addr(insn, cpu), cpu.x & 0xFF)
        return None

    if op == "INC":   # implied-A (M1a 8-bit only)
        v = (cpu.a + 1) & 0xFF
        cpu.a = (cpu.a & 0xFF00) | v
        cpu.set_zn(v, 8)
        return None

    if op == "DEC":
        v = (cpu.a - 1) & 0xFF
        cpu.a = (cpu.a & 0xFF00) | v
        cpu.set_zn(v, 8)
        return None

    if op == "BRA":
        return labels[insn.operand]
    if op == "BEQ":
        return labels[insn.operand] if cpu.flag_z else None
    if op == "BNE":
        return labels[insn.operand] if not cpu.flag_z else None
    if op == "JMP":
        return labels[insn.operand]

    if op == "ADC":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        _adc8(cpu, v)
        return None
    if op == "SBC":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        _sbc8(cpu, v)
        return None
    if op == "AND":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        r = (cpu.a & 0xFF) & v
        cpu.a = (cpu.a & 0xFF00) | r
        cpu.set_zn(r, 8)
        return None
    if op == "ORA":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        r = (cpu.a & 0xFF) | v
        cpu.a = (cpu.a & 0xFF00) | r
        cpu.set_zn(r, 8)
        return None
    if op == "EOR":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        r = (cpu.a & 0xFF) ^ v
        cpu.a = (cpu.a & 0xFF00) | r
        cpu.set_zn(r, 8)
        return None

    if op == "PHA":
        _push8(cpu, mem, cpu.a & 0xFF)
        return None
    if op == "PLA":
        v = _pull8(cpu, mem)
        cpu.a = (cpu.a & 0xFF00) | v
        cpu.set_zn(v, 8)
        return None
    if op == "PHP":
        _push8(cpu, mem, cpu.p)
        return None
    if op == "PLP":
        cpu.p = _pull8(cpu, mem)
        return None

    if op == "RTS":
        raise _Halt

    # --- M1d helpers (8-bit forms; 16-bit gated path comes in Task 5) ---
    if op == "STZ":
        mem.write8(_effective_addr(insn, cpu), 0)
        return None

    if op == "CMP":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        _cmp(cpu, cpu.a, v, 8)
        return None
    if op == "CPX":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        _cmp(cpu, cpu.x, v, 8)
        return None
    if op == "CPY":
        v = insn.operand & 0xFF if insn.mode is AddrMode.IMM else mem.read8(_effective_addr(insn, cpu))
        _cmp(cpu, cpu.y, v, 8)
        return None

    if op == "CLC":
        cpu._set_flag(FLAG_C, False)
        return None
    if op == "SEC":
        cpu._set_flag(FLAG_C, True)
        return None

    if op == "BCC":
        return labels[insn.operand] if not cpu.flag_c else None
    if op == "BCS":
        return labels[insn.operand] if cpu.flag_c else None
    if op == "BPL":
        return labels[insn.operand] if not cpu.flag_n else None
    if op == "BMI":
        return labels[insn.operand] if cpu.flag_n else None

    if op == "ASL":
        # 8-bit only here; 16-bit branch added in Task 5.
        if insn.mode is AddrMode.IMPLIED:
            v = cpu.a & 0xFF
            r = (v << 1) & 0xFF
            cpu._set_flag(FLAG_C, bool(v & 0x80))
            cpu.a = (cpu.a & 0xFF00) | r
            cpu.set_zn(r, 8)
        else:
            ea = _effective_addr(insn, cpu)
            v = mem.read8(ea)
            r = (v << 1) & 0xFF
            cpu._set_flag(FLAG_C, bool(v & 0x80))
            mem.write8(ea, r)
            cpu.set_zn(r, 8)
        return None
    if op == "LSR":
        if insn.mode is AddrMode.IMPLIED:
            v = cpu.a & 0xFF
            r = v >> 1
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            cpu.a = (cpu.a & 0xFF00) | r
            cpu.set_zn(r, 8)
        else:
            ea = _effective_addr(insn, cpu)
            v = mem.read8(ea)
            r = v >> 1
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            mem.write8(ea, r)
            cpu.set_zn(r, 8)
        return None

    if op == "REP":
        cpu.p &= ~(insn.operand & 0xFF) & 0xFF
        return None
    if op == "SEP":
        cpu.p |= (insn.operand & 0xFF)
        return None

    raise RuntimeError(f"unhandled opcode {op}")


def run(cpu: "CpuState", mem: Memory, insns: list[Instruction],
        labels: dict[str, int]) -> None:
    """Execute *insns* starting at index 0 until an RTS unwinds."""
    cpu.pc = 0
    try:
        while True:
            insn = insns[cpu.pc]
            new_pc = execute(insn, cpu, mem, labels)
            cpu.pc = new_pc if new_pc is not None else cpu.pc + 1
    except _Halt:
        return
