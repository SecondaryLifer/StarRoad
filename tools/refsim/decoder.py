"""Decode disassembly .asm text into typed Instruction records.

Shared by the reference interpreter and the transpiler so both consume the
same model. M1a supports a curated subset of 65c816 mnemonics and a flat
8-bit-A semantics. The decoder is text-driven, not byte-driven --
we trust the disassembly's mnemonics.
"""
from __future__ import annotations

import enum
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Iterator


class DecodeError(RuntimeError):
    pass


class AddrMode(enum.Enum):
    IMPLIED = "implied"     # RTS, INC (no operand)
    IMM     = "immediate"   # #$nn
    DP      = "direct"      # .b $nn        (direct page)
    ABS     = "absolute"    # .w $nnnn      (16-bit address)
    DP_X    = "direct_x"    # .b $nn,x      (direct page + X)
    ABS_X   = "absolute_x"  # .w $nnnn,x    (absolute + X, wraps in bank)
    ABS_Y   = "absolute_y"  # .w $nnnn,y    (absolute + Y, wraps in bank)
    LABEL   = "label"       # branch / jump target name


@dataclass(frozen=True)
class Instruction:
    opcode: str
    mode: AddrMode
    operand: object  # int for IMM/DP/ABS, str for LABEL, None for IMPLIED


# Opcodes the decoder accepts. Any other mnemonic raises DecodeError.
_SUPPORTED = {
    "LDA", "STA", "LDX", "STX",
    "INC", "DEC",
    "BNE", "BEQ", "BRA", "JMP", "RTS",
    # M1b: stack
    "PHA", "PLA", "PHP", "PLP",
    # M1b: arithmetic + logic
    "ADC", "SBC", "AND", "ORA", "EOR",
    # M1d: helpers + width
    "STZ", "CMP", "CPX", "CPY",
    "CLC", "SEC",
    "BCC", "BCS", "BPL", "BMI",
    "ASL", "LSR",
    "REP", "SEP",
}

_BRANCHES = {"BNE", "BEQ", "BRA", "JMP", "BCC", "BCS", "BPL", "BMI"}
_IMPLIED_OPS = {
    "RTS", "INC", "DEC",
    "PHA", "PLA", "PHP", "PLP",
    "CLC", "SEC",
    "ASL", "LSR",   # accumulator-implicit forms (operand = None)
}

_LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*:")
# Lines like "    LDA.b #$05" or "    STA.w $3000" or "    LDA.b $07,x" or
# "    BEQ.b SKIP" or "    RTS".
_INSN_RE  = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s*"          # opcode + optional size suffix
    r"(?:(?:\#\$([0-9A-Fa-f]+))"              # #$nn  -> immediate
    r"|(?:\$([0-9A-Fa-f]+)(?:,([xXyY]))?)"    # $nnn  with optional ",x"/",y"
    r"|([A-Za-z_][A-Za-z0-9_]*))?\s*$"        # label -> branch/jump
)


def decode_routine(path: Path, start_label: str) -> list[Instruction]:
    """Decode the instruction body of *start_label* in *path*.

    Convenience wrapper that returns just the instruction list. Use
    `decode_routine_with_labels` if you also need the in-routine label
    index (branch / jump targets).
    """
    insns, _ = decode_routine_with_labels(path, start_label)
    return insns


def decode_routine_with_labels(
    path: Path, start_label: str
) -> tuple[list[Instruction], dict[str, int]]:
    """Decode *start_label* in *path* and return (insns, label_index).

    Routine ends at the terminating RTS (M1a routines are RTS-terminated
    and short). Internal labels (branch / jump targets within the routine)
    are recorded in the returned dict as instruction indices.
    """
    if not path.is_file():
        raise DecodeError(f"asm source not found: {path}")
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return _decode_with_labels(lines, start_label)


def _decode_lines(lines: Iterable[str], start_label: str) -> Iterator[Instruction]:
    """Backwards-compatible iterator API -- yields instructions only."""
    insns, _ = _decode_with_labels(lines, start_label)
    yield from insns


def _decode_with_labels(
    lines: Iterable[str], start_label: str
) -> tuple[list[Instruction], dict[str, int]]:
    in_routine = False
    saw_any = False
    insns: list[Instruction] = []
    labels: dict[str, int] = {}
    for raw in lines:
        line = raw.split(";", 1)[0].rstrip()
        if not line.strip():
            continue
        m = _LABEL_RE.match(line.lstrip())
        if m:
            name = m.group(1)
            if name == start_label:
                in_routine = True
                saw_any = True
                continue
            if in_routine:
                # Internal label -- record its position and keep going.
                labels[name] = len(insns)
                continue
            continue
        if not in_routine:
            continue
        insn = _parse_insn(line)
        if insn is None:
            raise DecodeError(f"could not parse: {line!r}")
        insns.append(insn)
        if insn.opcode == "RTS":
            break
    if not saw_any:
        raise DecodeError(f"label {start_label!r} not found")
    return insns, labels


def _parse_insn(line: str) -> Instruction | None:
    m = _INSN_RE.match(line)
    if not m:
        return None
    opcode, size, imm_hex, mem_hex, idx, label = m.groups()
    if opcode not in _SUPPORTED:
        raise DecodeError(f"unsupported opcode: {opcode!r}")

    if imm_hex is not None:
        return Instruction(opcode, AddrMode.IMM, int(imm_hex, 16))
    if label is not None and opcode in _BRANCHES:
        return Instruction(opcode, AddrMode.LABEL, label)
    if mem_hex is not None:
        v = int(mem_hex, 16)
        is_dp = (size == "b") or (size is None and v < 0x100)
        if idx is None:
            mode = AddrMode.DP if is_dp else AddrMode.ABS
        elif idx.lower() == "x":
            mode = AddrMode.DP_X if is_dp else AddrMode.ABS_X
        elif idx.lower() == "y":
            if is_dp:
                raise DecodeError(f"DP,Y not supported in M1c: {line!r}")
            mode = AddrMode.ABS_Y
        else:
            raise DecodeError(f"unknown index register {idx!r}")
        return Instruction(opcode, mode, v)
    if opcode in _IMPLIED_OPS:
        return Instruction(opcode, AddrMode.IMPLIED, None)
    return None
