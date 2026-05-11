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
    DP      = "direct"      # .b $nn        (direct page, single byte)
    ABS     = "absolute"    # .w $nnnn      (16-bit address)
    LABEL   = "label"       # branch / jump target name


@dataclass(frozen=True)
class Instruction:
    opcode: str
    mode: AddrMode
    operand: object  # int for IMM/DP/ABS, str for LABEL, None for IMPLIED


# Opcodes M1a supports. Any other mnemonic raises DecodeError.
_SUPPORTED = {
    "LDA", "STA", "LDX", "STX",
    "INC", "DEC",
    "BNE", "BEQ", "BRA", "JMP", "RTS",
}

_BRANCHES = {"BNE", "BEQ", "BRA", "JMP"}

_LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*:")
# Lines like "    LDA.b #$05" or "    STA.w $3000" or "    BEQ.b SKIP" or "    RTS".
_INSN_RE  = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s*"          # opcode + optional size suffix
    r"(?:(?:\#\$([0-9A-Fa-f]+))"              # #$nn  -> immediate
    r"|(?:\$([0-9A-Fa-f]+))"                  # $nnnn -> dp or abs (disambiguated by suffix)
    r"|([A-Za-z_][A-Za-z0-9_]*))?\s*$"        # label -> branch/jump
)


def decode_routine(path: Path, start_label: str) -> list[Instruction]:
    """Decode the instruction body of *start_label* in *path*.

    Stops at the next label OR at the first terminating RTS, whichever
    comes first (M1a routines are short).
    """
    if not path.is_file():
        raise DecodeError(f"asm source not found: {path}")
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return list(_decode_lines(lines, start_label))


def _decode_lines(lines: Iterable[str], start_label: str) -> Iterator[Instruction]:
    in_routine = False
    saw_any = False
    for raw in lines:
        # Strip line comments (everything after a ';').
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
                return  # hit next label -- routine ends
            continue
        if not in_routine:
            continue
        insn = _parse_insn(line)
        if insn is None:
            raise DecodeError(f"could not parse: {line!r}")
        yield insn
        if insn.opcode == "RTS":
            return
    if not saw_any:
        raise DecodeError(f"label {start_label!r} not found")


def _parse_insn(line: str) -> Instruction | None:
    m = _INSN_RE.match(line)
    if not m:
        return None
    opcode, size, imm_hex, mem_hex, label = m.groups()
    if opcode not in _SUPPORTED:
        raise DecodeError(f"unsupported opcode: {opcode!r}")

    if imm_hex is not None:
        return Instruction(opcode, AddrMode.IMM, int(imm_hex, 16))
    if label is not None and opcode in _BRANCHES:
        return Instruction(opcode, AddrMode.LABEL, label)
    if mem_hex is not None:
        if size == "b":
            return Instruction(opcode, AddrMode.DP, int(mem_hex, 16))
        if size == "w":
            return Instruction(opcode, AddrMode.ABS, int(mem_hex, 16))
        # No suffix: infer by hex digits.
        v = int(mem_hex, 16)
        return Instruction(opcode, AddrMode.DP if v < 0x100 else AddrMode.ABS, v)
    if opcode == "RTS" or opcode in {"INC", "DEC"}:
        return Instruction(opcode, AddrMode.IMPLIED, None)
    return None
