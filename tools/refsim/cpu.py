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


def _read16(mem: Memory, addr: int) -> int:
    return mem.read8(addr) | (mem.read8((addr + 1) & 0xFFFFFF) << 8)


def _read24(mem: Memory, addr: int) -> int:
    return (mem.read8(addr)
            | (mem.read8((addr + 1) & 0xFFFFFF) << 8)
            | (mem.read8((addr + 2) & 0xFFFFFF) << 16))


def _effective_addr(insn: Instruction, cpu: "CpuState", mem: Memory) -> int:
    xw = _x_width(insn, cpu)
    x_mask = (1 << xw) - 1
    x_off = cpu.x & x_mask
    y_off = cpu.y & x_mask
    if insn.mode is AddrMode.DP:
        return (cpu.dp + insn.operand) & 0xFFFF
    if insn.mode is AddrMode.ABS:
        return ((cpu.db << 16) | insn.operand) & 0xFFFFFF
    if insn.mode is AddrMode.DP_X:
        return (cpu.dp + insn.operand + x_off) & 0xFFFF
    if insn.mode is AddrMode.ABS_X:
        # 65c816 ABS,X wraps within the current data bank.
        return (cpu.db << 16) | ((insn.operand + x_off) & 0xFFFF)
    if insn.mode is AddrMode.ABS_Y:
        return (cpu.db << 16) | ((insn.operand + y_off) & 0xFFFF)
    # --- M1g ---
    if insn.mode is AddrMode.ABS_LONG:
        return insn.operand & 0xFFFFFF
    if insn.mode is AddrMode.ABS_LONG_X:
        return (insn.operand + x_off) & 0xFFFFFF
    if insn.mode is AddrMode.DP_IND:
        ptr = (cpu.dp + insn.operand) & 0xFFFF
        addr16 = _read16(mem, ptr)
        return ((cpu.db << 16) | addr16) & 0xFFFFFF
    if insn.mode is AddrMode.DP_IND_Y:
        ptr = (cpu.dp + insn.operand) & 0xFFFF
        addr16 = _read16(mem, ptr)
        return ((cpu.db << 16) | ((addr16 + y_off) & 0xFFFF)) & 0xFFFFFF
    if insn.mode is AddrMode.DP_X_IND:
        ptr = (cpu.dp + insn.operand + x_off) & 0xFFFF
        addr16 = _read16(mem, ptr)
        return ((cpu.db << 16) | addr16) & 0xFFFFFF
    if insn.mode is AddrMode.DP_IND_LONG:
        ptr = (cpu.dp + insn.operand) & 0xFFFF
        return _read24(mem, ptr)
    if insn.mode is AddrMode.DP_IND_LONG_Y:
        ptr = (cpu.dp + insn.operand) & 0xFFFF
        return (_read24(mem, ptr) + y_off) & 0xFFFFFF
    if insn.mode is AddrMode.ABS_IND_X:
        # Pointer at (operand + X) within bank 0; read 16-bit pointer.
        ptr = (insn.operand + x_off) & 0xFFFF
        return _read16(mem, ptr)
    raise RuntimeError(f"effective addr undefined for {insn}")


def _cmp(cpu: "CpuState", lhs: int, rhs: int, width: int) -> None:
    """Compare lhs vs rhs at *width* bits; sets N, Z, C; lhs unchanged."""
    mask = (1 << width) - 1
    a = lhs & mask
    b = rhs & mask
    diff = (a - b) & mask
    cpu._set_flag(FLAG_C, a >= b)
    cpu.set_zn(diff, width)


def _a_width(insn: Instruction, cpu: "CpuState") -> int:
    """Return 8 or 16 for the A-side width of *insn*.

    Prefers the analyzer tag; falls back to live P[M] for hand-constructed
    instructions in unit tests.
    """
    if insn.a_width is not None:
        return insn.a_width
    return 8 if (cpu.p & FLAG_M) else 16


def _x_width(insn: Instruction, cpu: "CpuState") -> int:
    if insn.x_width is not None:
        return insn.x_width
    return 8 if (cpu.p & FLAG_X) else 16


def _read_op(insn: Instruction, cpu: "CpuState", mem: Memory, width: int) -> int:
    """Read the operand value at the requested width, honouring address mode."""
    if insn.mode is AddrMode.IMM:
        return insn.operand & ((1 << width) - 1)
    ea = _effective_addr(insn, cpu, mem)
    if width == 8:
        return mem.read8(ea)
    return mem.read8(ea) | (mem.read8(ea + 1) << 8)


def _write_a(cpu: "CpuState", value: int, width: int) -> None:
    if width == 8:
        cpu.a = (cpu.a & 0xFF00) | (value & 0xFF)
    else:
        cpu.a = value & 0xFFFF


def _write_xr(cpu: "CpuState", value: int, width: int, *, target: str) -> None:
    val = value & ((1 << width) - 1)
    if width == 8:
        if target == "x":
            cpu.x = (cpu.x & 0xFF00) | val
        else:
            cpu.y = (cpu.y & 0xFF00) | val
    else:
        if target == "x":
            cpu.x = val
        else:
            cpu.y = val


def _write_mem(mem: Memory, addr: int, value: int, width: int) -> None:
    mem.write8(addr, value & 0xFF)
    if width == 16:
        mem.write8(addr + 1, (value >> 8) & 0xFF)


def _read_mem(mem: Memory, addr: int, width: int) -> int:
    if width == 8:
        return mem.read8(addr)
    return mem.read8(addr) | (mem.read8(addr + 1) << 8)


def _adc(cpu: "CpuState", operand: int, width: int) -> None:
    if cpu.p & FLAG_D:
        raise RuntimeError("BCD arithmetic (D=1) is not supported")
    mask = (1 << width) - 1
    a = cpu.a & mask
    op = operand & mask
    c = 1 if cpu.flag_c else 0
    r = a + op + c
    cpu._set_flag(FLAG_C, r > mask)
    rw = r & mask
    sign_bit = 1 << (width - 1)
    cpu._set_flag(FLAG_V, bool((a ^ rw) & (op ^ rw) & sign_bit))
    _write_a(cpu, rw, width)
    cpu.set_zn(rw, width)


def _sbc(cpu: "CpuState", operand: int, width: int) -> None:
    mask = (1 << width) - 1
    _adc(cpu, (operand & mask) ^ mask, width)


def execute(insn: Instruction, cpu: "CpuState", mem: Memory,
            labels: dict[str, int],
            routines: dict[str, tuple[list[Instruction], dict[str, int]]] | None = None) -> int | None:
    """Execute *insn*. Returns a new PC if control-flow changed, else None."""
    op = insn.opcode

    if op == "LDA":
        w = _a_width(insn, cpu)
        v = _read_op(insn, cpu, mem, w)
        _write_a(cpu, v, w)
        cpu.set_zn(v, w)
        return None

    if op == "LDX":
        w = _x_width(insn, cpu)
        v = _read_op(insn, cpu, mem, w)
        _write_xr(cpu, v, w, target="x")
        cpu.set_zn(v, w)
        return None

    if op == "STA":
        w = _a_width(insn, cpu)
        _write_mem(mem, _effective_addr(insn, cpu, mem), cpu.a, w)
        return None

    if op == "STX":
        w = _x_width(insn, cpu)
        _write_mem(mem, _effective_addr(insn, cpu, mem), cpu.x, w)
        return None

    if op == "INC":
        w = _a_width(insn, cpu)
        if insn.mode is AddrMode.IMPLIED:
            mask = (1 << w) - 1
            v = ((cpu.a & mask) + 1) & mask
            _write_a(cpu, v, w)
            cpu.set_zn(v, w)
        else:
            ea = _effective_addr(insn, cpu, mem)
            cur = _read_mem(mem, ea, w)
            mask = (1 << w) - 1
            v = (cur + 1) & mask
            _write_mem(mem, ea, v, w)
            cpu.set_zn(v, w)
        return None

    if op == "DEC":
        w = _a_width(insn, cpu)
        if insn.mode is AddrMode.IMPLIED:
            mask = (1 << w) - 1
            v = ((cpu.a & mask) - 1) & mask
            _write_a(cpu, v, w)
            cpu.set_zn(v, w)
        else:
            ea = _effective_addr(insn, cpu, mem)
            cur = _read_mem(mem, ea, w)
            mask = (1 << w) - 1
            v = (cur - 1) & mask
            _write_mem(mem, ea, v, w)
            cpu.set_zn(v, w)
        return None

    if op == "BRA":
        return labels[insn.operand]
    if op == "BEQ":
        return labels[insn.operand] if cpu.flag_z else None
    if op == "BNE":
        return labels[insn.operand] if not cpu.flag_z else None
    if op == "JMP" and insn.mode is AddrMode.ABS_IND_X:
        # Look up indexed pointer in mem; jump there. For the refsim, only
        # internal labels are reachable, so this is mostly a stub --
        # treat as a no-op end-of-block (next insn will run).
        return None
    if op == "JMP":
        return labels[insn.operand]

    if op == "ADC":
        w = _a_width(insn, cpu)
        _adc(cpu, _read_op(insn, cpu, mem, w), w)
        return None
    if op == "SBC":
        w = _a_width(insn, cpu)
        _sbc(cpu, _read_op(insn, cpu, mem, w), w)
        return None

    if op in ("AND", "ORA", "EOR"):
        w = _a_width(insn, cpu)
        v = _read_op(insn, cpu, mem, w)
        mask = (1 << w) - 1
        a = cpu.a & mask
        if   op == "AND": r = a & v
        elif op == "ORA": r = a | v
        else:             r = a ^ v
        _write_a(cpu, r, w)
        cpu.set_zn(r, w)
        return None

    if op == "PHA":
        w = _a_width(insn, cpu)
        if w == 16:
            _push8(cpu, mem, (cpu.a >> 8) & 0xFF)
            _push8(cpu, mem, cpu.a & 0xFF)
        else:
            _push8(cpu, mem, cpu.a & 0xFF)
        return None
    if op == "PLA":
        w = _a_width(insn, cpu)
        if w == 16:
            lo = _pull8(cpu, mem)
            hi = _pull8(cpu, mem)
            v = (hi << 8) | lo
            cpu.a = v
            cpu.set_zn(v, 16)
        else:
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

    # --- M1d helpers (width-aware) ---
    if op == "STZ":
        w = _a_width(insn, cpu)
        _write_mem(mem, _effective_addr(insn, cpu, mem), 0, w)
        return None

    if op == "CMP":
        w = _a_width(insn, cpu)
        _cmp(cpu, cpu.a, _read_op(insn, cpu, mem, w), w)
        return None
    if op == "CPX":
        w = _x_width(insn, cpu)
        _cmp(cpu, cpu.x, _read_op(insn, cpu, mem, w), w)
        return None
    if op == "CPY":
        w = _x_width(insn, cpu)
        _cmp(cpu, cpu.y, _read_op(insn, cpu, mem, w), w)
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
        w = _a_width(insn, cpu)
        mask = (1 << w) - 1
        sign = 1 << (w - 1)
        if insn.mode is AddrMode.IMPLIED:
            v = cpu.a & mask
            r = (v << 1) & mask
            cpu._set_flag(FLAG_C, bool(v & sign))
            _write_a(cpu, r, w)
            cpu.set_zn(r, w)
        else:
            ea = _effective_addr(insn, cpu, mem)
            v = _read_mem(mem, ea, w)
            r = (v << 1) & mask
            cpu._set_flag(FLAG_C, bool(v & sign))
            _write_mem(mem, ea, r, w)
            cpu.set_zn(r, w)
        return None

    if op == "LSR":
        w = _a_width(insn, cpu)
        mask = (1 << w) - 1
        if insn.mode is AddrMode.IMPLIED:
            v = cpu.a & mask
            r = v >> 1
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            _write_a(cpu, r, w)
            cpu.set_zn(r, w)
        else:
            ea = _effective_addr(insn, cpu, mem)
            v = _read_mem(mem, ea, w)
            r = v >> 1
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            _write_mem(mem, ea, r, w)
            cpu.set_zn(r, w)
        return None

    # --- M1j: rotate through carry ---
    if op == "ROR":
        w = _a_width(insn, cpu)
        mask = (1 << w) - 1
        sign = 1 << (w - 1)
        c_in = sign if cpu.flag_c else 0
        if insn.mode is AddrMode.IMPLIED:
            v = cpu.a & mask
            r = (v >> 1) | c_in
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            _write_a(cpu, r, w)
            cpu.set_zn(r, w)
        else:
            ea = _effective_addr(insn, cpu, mem)
            v = _read_mem(mem, ea, w)
            r = (v >> 1) | c_in
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            _write_mem(mem, ea, r, w)
            cpu.set_zn(r, w)
        return None

    if op == "ROL":
        w = _a_width(insn, cpu)
        mask = (1 << w) - 1
        sign = 1 << (w - 1)
        c_in = 1 if cpu.flag_c else 0
        if insn.mode is AddrMode.IMPLIED:
            v = cpu.a & mask
            r = ((v << 1) | c_in) & mask
            cpu._set_flag(FLAG_C, bool(v & sign))
            _write_a(cpu, r, w)
            cpu.set_zn(r, w)
        else:
            ea = _effective_addr(insn, cpu, mem)
            v = _read_mem(mem, ea, w)
            r = ((v << 1) | c_in) & mask
            cpu._set_flag(FLAG_C, bool(v & sign))
            _write_mem(mem, ea, r, w)
            cpu.set_zn(r, w)
        return None

    if op == "REP":
        cpu.p &= ~(insn.operand & 0xFF) & 0xFF
        return None
    if op == "SEP":
        cpu.p |= (insn.operand & 0xFF)
        return None

    # --- M1e: subroutine calls (C-call-stack convention) ---
    if op in ("JSR", "JSL"):
        target = insn.operand   # label name
        if routines is not None and target in routines:
            tgt_insns, tgt_labels = routines[target]
            # Save and restore caller's PC across the recursive call.
            saved_pc = cpu.pc
            try:
                run(cpu, mem, tgt_insns, tgt_labels, routines)
            finally:
                cpu.pc = saved_pc
        # If target unknown: no-op (stub matches transpiler's external-symbol stub).
        return None

    if op == "RTL":
        raise _Halt

    # --- M1f: transfers ---
    # Width semantics: register destination's width determines the copy width.
    if op == "TXA":
        w = _a_width(insn, cpu)
        _write_a(cpu, cpu.x, w)
        cpu.set_zn(cpu.a & ((1 << w) - 1), w)
        return None
    if op == "TAX":
        w = _x_width(insn, cpu)
        _write_xr(cpu, cpu.a, w, target="x")
        cpu.set_zn(cpu.x & ((1 << w) - 1), w)
        return None
    if op == "TYA":
        w = _a_width(insn, cpu)
        _write_a(cpu, cpu.y, w)
        cpu.set_zn(cpu.a & ((1 << w) - 1), w)
        return None
    if op == "TAY":
        w = _x_width(insn, cpu)
        _write_xr(cpu, cpu.a, w, target="y")
        cpu.set_zn(cpu.y & ((1 << w) - 1), w)
        return None
    if op == "TXS":
        # In native mode (e=0), full 16-bit X copied to SP regardless of X-bit width.
        cpu.sp = cpu.x & 0xFFFF
        return None
    if op == "TSX":
        w = _x_width(insn, cpu)
        _write_xr(cpu, cpu.sp, w, target="x")
        cpu.set_zn(cpu.x & ((1 << w) - 1), w)
        return None
    if op == "TXY":
        w = _x_width(insn, cpu)
        _write_xr(cpu, cpu.x, w, target="y")
        cpu.set_zn(cpu.y & ((1 << w) - 1), w)
        return None
    if op == "TYX":
        w = _x_width(insn, cpu)
        _write_xr(cpu, cpu.y, w, target="x")
        cpu.set_zn(cpu.x & ((1 << w) - 1), w)
        return None
    if op == "TCD":   # Transfer C (16-bit A+B) to Direct page
        cpu.dp = cpu.a & 0xFFFF
        cpu.set_zn(cpu.dp, 16)
        return None
    if op == "TDC":
        cpu.a = cpu.dp & 0xFFFF
        cpu.set_zn(cpu.a, 16)
        return None
    if op == "TCS":   # Transfer C to Stack pointer (no flag change)
        cpu.sp = cpu.a & 0xFFFF
        return None
    if op == "TSC":
        cpu.a = cpu.sp & 0xFFFF
        cpu.set_zn(cpu.a, 16)
        return None

    # --- M1f: misc stack ---
    if op == "PHB":
        _push8(cpu, mem, cpu.db & 0xFF)
        return None
    if op == "PLB":
        v = _pull8(cpu, mem)
        cpu.db = v & 0xFF
        cpu.set_zn(v, 8)
        return None
    if op == "PHK":
        _push8(cpu, mem, cpu.pb & 0xFF)
        return None
    if op == "PHD":
        # Push high byte then low byte (16-bit always).
        _push8(cpu, mem, (cpu.dp >> 8) & 0xFF)
        _push8(cpu, mem, cpu.dp & 0xFF)
        return None
    if op == "PLD":
        lo = _pull8(cpu, mem)
        hi = _pull8(cpu, mem)
        cpu.dp = ((hi << 8) | lo) & 0xFFFF
        cpu.set_zn(cpu.dp, 16)
        return None
    if op == "PHX":
        w = _x_width(insn, cpu)
        if w == 16:
            _push8(cpu, mem, (cpu.x >> 8) & 0xFF)
            _push8(cpu, mem, cpu.x & 0xFF)
        else:
            _push8(cpu, mem, cpu.x & 0xFF)
        return None
    if op == "PLX":
        w = _x_width(insn, cpu)
        if w == 16:
            lo = _pull8(cpu, mem)
            hi = _pull8(cpu, mem)
            cpu.x = ((hi << 8) | lo) & 0xFFFF
            cpu.set_zn(cpu.x, 16)
        else:
            v = _pull8(cpu, mem)
            cpu.x = (cpu.x & 0xFF00) | v
            cpu.set_zn(v, 8)
        return None
    if op == "PHY":
        w = _x_width(insn, cpu)
        if w == 16:
            _push8(cpu, mem, (cpu.y >> 8) & 0xFF)
            _push8(cpu, mem, cpu.y & 0xFF)
        else:
            _push8(cpu, mem, cpu.y & 0xFF)
        return None
    if op == "PLY":
        w = _x_width(insn, cpu)
        if w == 16:
            lo = _pull8(cpu, mem)
            hi = _pull8(cpu, mem)
            cpu.y = ((hi << 8) | lo) & 0xFFFF
            cpu.set_zn(cpu.y, 16)
        else:
            v = _pull8(cpu, mem)
            cpu.y = (cpu.y & 0xFF00) | v
            cpu.set_zn(v, 8)
        return None
    if op == "PEA":
        # Push the 16-bit immediate operand onto the SNES stack.
        v = insn.operand & 0xFFFF
        _push8(cpu, mem, (v >> 8) & 0xFF)
        _push8(cpu, mem, v & 0xFF)
        return None
    if op == "PEI":
        # Push the 16-bit value at DP+operand.
        addr = (cpu.dp + (insn.operand & 0xFF)) & 0xFFFF
        v = mem.read8(addr) | (mem.read8(addr + 1) << 8)
        _push8(cpu, mem, (v >> 8) & 0xFF)
        _push8(cpu, mem, v & 0xFF)
        return None
    if op == "PER":
        # PER pushes a PC-relative 16-bit literal. The disassembly's LABEL
        # operand resolves to a known absolute, but we don't model PC here
        # at byte granularity. Treat as a no-op push of 0x0000 for now --
        # real game code that consumes PER results is rare and routine-
        # local; flag if it appears.
        _push8(cpu, mem, 0)
        _push8(cpu, mem, 0)
        return None

    # --- M1f: bit ops ---
    if op == "BIT":
        w = _a_width(insn, cpu)
        v = _read_op(insn, cpu, mem, w)
        a_mask = cpu.a & ((1 << w) - 1)
        result = a_mask & v
        cpu._set_flag(FLAG_Z, result == 0)
        if insn.mode is not AddrMode.IMM:
            # Non-immediate form: also copy bits N and V from operand.
            sign_bit = 1 << (w - 1)
            v_bit = 1 << (w - 2)
            cpu._set_flag(FLAG_N, bool(v & sign_bit))
            cpu._set_flag(FLAG_V, bool(v & v_bit))
        return None
    if op == "TRB":
        w = _a_width(insn, cpu)
        ea = _effective_addr(insn, cpu, mem)
        v = mem.read8(ea) if w == 8 else (mem.read8(ea) | (mem.read8(ea + 1) << 8))
        a_mask = cpu.a & ((1 << w) - 1)
        cpu._set_flag(FLAG_Z, (a_mask & v) == 0)
        new_v = v & ~a_mask & ((1 << w) - 1)
        _write_mem(mem, ea, new_v, w)
        return None
    if op == "TSB":
        w = _a_width(insn, cpu)
        ea = _effective_addr(insn, cpu, mem)
        v = mem.read8(ea) if w == 8 else (mem.read8(ea) | (mem.read8(ea + 1) << 8))
        a_mask = cpu.a & ((1 << w) - 1)
        cpu._set_flag(FLAG_Z, (a_mask & v) == 0)
        new_v = v | a_mask
        _write_mem(mem, ea, new_v, w)
        return None

    # --- M1f: branches ---
    if op == "BVC":
        return labels[insn.operand] if not cpu.flag_v else None
    if op == "BVS":
        return labels[insn.operand] if cpu.flag_v else None

    # --- M1f: interrupts ---
    if op == "RTI":
        # Pull P, PCL, PCH, PB (in native mode). Treat as routine unwind:
        # the C call stack handles the actual return; we just restore P.
        # PCL/PCH/PB are pulled but discarded -- real interrupts don't
        # happen in our model. P is the only side-effect we care about.
        cpu.p = _pull8(cpu, mem)
        _pull8(cpu, mem)   # PCL
        _pull8(cpu, mem)   # PCH
        _pull8(cpu, mem)   # PB (native mode only -- we always pull it)
        raise _Halt

    # --- M1g: long jumps ---
    if op == "JML":
        return labels[insn.operand]
    if op == "BRL":
        return labels[insn.operand]

    # --- M1g: block moves ---
    if op in ("MVN", "MVP"):
        src_bank = (insn.operand >> 8) & 0xFF
        dst_bank = insn.operand & 0xFF
        step = 1 if op == "MVN" else -1
        # MVN/MVP update DB to dst_bank.
        cpu.db = dst_bank
        # Loop until A wraps from 0 to 0xFFFF (A + 1 bytes total).
        count = (cpu.a & 0xFFFF) + 1
        for _ in range(count):
            src = (src_bank << 16) | (cpu.x & 0xFFFF)
            dst = (dst_bank << 16) | (cpu.y & 0xFFFF)
            mem.write8(dst & 0xFFFFFF, mem.read8(src & 0xFFFFFF))
            cpu.x = (cpu.x + step) & 0xFFFF
            cpu.y = (cpu.y + step) & 0xFFFF
        cpu.a = 0xFFFF   # post-block-move, A = 0xFFFF
        return None

    # --- M1h: Y register ---
    if op == "LDY":
        w = _x_width(insn, cpu)
        v = _read_op(insn, cpu, mem, w)
        _write_xr(cpu, v, w, target="y")
        cpu.set_zn(v, w)
        return None

    if op == "STY":
        w = _x_width(insn, cpu)
        _write_mem(mem, _effective_addr(insn, cpu, mem), cpu.y, w)
        return None

    # --- M1h: index increments / decrements (Y in addition to X) ---
    if op == "INX":
        w = _x_width(insn, cpu)
        mask = (1 << w) - 1
        v = ((cpu.x & mask) + 1) & mask
        _write_xr(cpu, v, w, target="x")
        cpu.set_zn(v, w)
        return None
    if op == "INY":
        w = _x_width(insn, cpu)
        mask = (1 << w) - 1
        v = ((cpu.y & mask) + 1) & mask
        _write_xr(cpu, v, w, target="y")
        cpu.set_zn(v, w)
        return None
    if op == "DEX":
        w = _x_width(insn, cpu)
        mask = (1 << w) - 1
        v = ((cpu.x & mask) - 1) & mask
        _write_xr(cpu, v, w, target="x")
        cpu.set_zn(v, w)
        return None
    if op == "DEY":
        w = _x_width(insn, cpu)
        mask = (1 << w) - 1
        v = ((cpu.y & mask) - 1) & mask
        _write_xr(cpu, v, w, target="y")
        cpu.set_zn(v, w)
        return None

    # --- M1h: mode-control + misc ---
    if op == "SEI":
        cpu._set_flag(FLAG_I, True)
        return None
    if op == "CLI":
        cpu._set_flag(FLAG_I, False)
        return None
    if op == "CLD":
        cpu._set_flag(FLAG_D, False)
        return None
    if op == "XCE":
        # Exchange C (Carry) and E (Emulation) flags.
        old_c = bool(cpu.p & FLAG_C)
        old_e = bool(cpu.e)
        cpu._set_flag(FLAG_C, old_e)
        cpu.e = 1 if old_c else 0
        # When entering native mode (e=0), force M and X to 1 (8-bit) per WDC spec.
        if cpu.e == 0:
            pass   # M, X stay as set; the SEP/REP that typically follows controls them.
        return None
    if op == "XBA":
        # Swap A and B (low 8 and high 8 of the 16-bit accumulator).
        lo = cpu.a & 0xFF
        hi = (cpu.a >> 8) & 0xFF
        cpu.a = (lo << 8) | hi
        # Set N/Z from the new low byte (the post-swap A) per 65c816 manual.
        cpu.set_zn(cpu.a & 0xFF, 8)
        return None
    if op == "NOP":
        return None

    raise RuntimeError(f"unhandled opcode {op}")


def run(cpu: "CpuState", mem: Memory, insns: list[Instruction],
        labels: dict[str, int],
        routines: dict[str, tuple[list[Instruction], dict[str, int]]] | None = None) -> None:
    """Execute *insns* starting at index 0 until an RTS/RTL unwinds.

    *routines* -- optional cross-routine call table for JSR/JSL targets.
    A target not in the table is treated as a no-op stub. Cross-routine
    calls use the Python call stack (matches the transpiler's C-call-stack
    convention from section 5.1 of the design spec) -- JSR/JSL/RTS/RTL do NOT
    touch the SNES SP.
    """
    cpu.pc = 0
    try:
        while True:
            insn = insns[cpu.pc]
            new_pc = execute(insn, cpu, mem, labels, routines)
            cpu.pc = new_pc if new_pc is not None else cpu.pc + 1
    except _Halt:
        return
