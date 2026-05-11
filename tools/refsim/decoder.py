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


# --- M1h/M1i: symbol table -----------------------------------------------
def _load_symbols() -> dict[str, int]:
    """Parse !-prefixed equates from the disassembly into a symbol table.

    Scans the hardware-register files plus the project-wide symbol files.
    Returns dict mapping name (without the leading '!') to int. Returns
    empty dict if the disassembly submodule isn't present.

    Only matches the `$hex` form. Equates that resolve to other equates,
    expressions, or decimal numbers are intentionally skipped -- those would
    need a full assembler-equivalent symbol resolver. The transpiler
    doesn't need them for current scope; unresolved !XXX names will fail
    to parse, which is the desired "loud failure" behavior for unsupported
    symbols.
    """
    repo_root = Path(__file__).resolve().parents[2]
    table: dict[str, int] = {}
    eq_re = re.compile(r"^!(\w+)\s*=\s*\$([0-9A-Fa-f]+)\s*$")
    candidates = [
        repo_root / "third_party" / "disassembly" / "Global" / "HardwareRegisters" / "SNES.asm",
        repo_root / "third_party" / "disassembly" / "Global" / "HardwareRegisters" / "SA1.asm",
        repo_root / "third_party" / "disassembly" / "Global" / "Global_Definitions.asm",
        repo_root / "third_party" / "disassembly" / "SMRPG" / "Misc_Defines_SMRPG.asm",
    ]
    for p in candidates:
        if not p.is_file():
            continue
        for raw in p.read_text(encoding="utf-8", errors="replace").splitlines():
            line = raw.split(";", 1)[0].strip()
            m = eq_re.match(line)
            if m:
                # Don't let later files clobber earlier ones for the same name.
                table.setdefault(m.group(1), int(m.group(2), 16))
    return table


# Populated lazily on first use to avoid import-time cost in test harnesses
# that construct fake routines without touching the disassembly.
_SYMBOLS: dict[str, int] | None = None


def _get_symbols() -> dict[str, int]:
    global _SYMBOLS
    if _SYMBOLS is None:
        _SYMBOLS = _load_symbols()
    return _SYMBOLS


def _substitute_register_symbols(line: str) -> str:
    """Replace any !SymbolName with its equated $hex value, if known.

    Truncates to the low 16 bits so that ``STA.w !REGISTER_X`` becomes
    ``STA.w $XXXX``; the data-bank register supplies the bank at runtime.
    Unknown !-names are left alone -- they'll fail later in _parse_insn.
    """
    syms = _get_symbols()
    if not syms or "!" not in line:
        return line
    def repl(m):
        name = m.group(1)
        if name in syms:
            return f"${syms[name] & 0xFFFF:04X}"
        return m.group(0)   # leave unknown !Name alone
    return re.sub(r"!(\w+)", repl, line)


# --- M1o: self-describing label address resolver -------------------------
# Yoshifanatic1's disassembly names every routine and data block with its
# own 24-bit ROM address baked into the label: `CODE_C07F90` lives at
# $C07F90, `DATA_FF0248` at $FF0248, etc. Audited 2026-05-11: every single
# one of the 550 unique `#(DATA|CODE|LABEL)_*` immediate-label operands in
# the SMRPG disassembly matches the `<KIND>_<6 hex>$` shape, so we don't
# need an asar `org`-tracking pass to resolve them.
_SELF_DESCRIBING_LABEL_RE = re.compile(r"^(?:DATA|CODE|LABEL)_([0-9A-Fa-f]{6})$")


def _resolve_label_address(name: str) -> int | None:
    """Resolve a label name to its 24-bit ROM address, or None if unknown.

    Used by the immediate-label parser and the expression evaluator so
    `LDA #DATA_FF0248` and `LDA.b #DATA_FF0248>>16` both produce real
    pointer bytes instead of zero placeholders.
    """
    m = _SELF_DESCRIBING_LABEL_RE.match(name)
    if m:
        return int(m.group(1), 16)
    return None


# --- M1j: operand expression evaluator -----------------------------------
# Handles operands like `$003050>>16`, `DATA_FFXX+$02`, `LABEL-$01`,
# `$7E0000|$2000`. Tokens are `$hex` integers, bare labels (resolved via
# `_resolve_label_address`, see M1o), or known `!`-equates. Operators
# evaluate left-to-right with no precedence — sufficient for the shapes
# that appear in the real disassembly.
_EXPR_TERM_RE = re.compile(r"\s*(\$[0-9A-Fa-f][0-9A-Fa-f_]*|[A-Za-z_][A-Za-z0-9_]*|[0-9]+)\s*")
_EXPR_OP_RE   = re.compile(r"\s*(>>|<<|\+|\-|\||\&)\s*")


def _try_eval_operand_expr(text: str) -> int | None:
    """Evaluate operand expressions like '$003050>>16' or 'DATA_X+$02'.

    Returns the integer value, or None if the text isn't a recognised
    expression form. M1o: self-describing labels resolve to their real
    24-bit address; unknown bare labels still fall back to 0.
    """
    syms = _get_symbols()
    text = text.strip()

    def parse_term(s: str, pos: int) -> tuple[int, int] | None:
        m = _EXPR_TERM_RE.match(s, pos)
        if not m:
            return None
        tok = m.group(1)
        if tok.startswith("$"):
            try:
                return int(tok[1:].replace("_", ""), 16), m.end()
            except ValueError:
                return None
        # Pure decimal (e.g. shift amount like `16`)
        if tok.isdigit():
            return int(tok), m.end()
        if tok in syms:
            return syms[tok], m.end()
        resolved = _resolve_label_address(tok)
        if resolved is not None:
            return resolved, m.end()
        # Unknown label — keep the historical 0-placeholder fallback.
        return 0, m.end()

    first = parse_term(text, 0)
    if first is None:
        return None
    value, pos = first

    while pos < len(text):
        op_m = _EXPR_OP_RE.match(text, pos)
        if not op_m:
            return None
        op = op_m.group(1)
        rhs = parse_term(text, op_m.end())
        if rhs is None:
            return None
        rhs_v, pos = rhs
        if   op == "+":  value = value + rhs_v
        elif op == "-":  value = value - rhs_v
        elif op == ">>": value = value >> rhs_v
        elif op == "<<": value = value << rhs_v
        elif op == "|":  value = value | rhs_v
        elif op == "&":  value = value & rhs_v
        else:
            return None

    return value & 0xFFFFFF


# Match an expression operand: a term followed by at least one operator+term.
# Used to find expressions inside an instruction line and replace them with
# their evaluated $hex form before the main parser runs.
_EXPR_OPERAND_RE = re.compile(
    r"(\$[0-9A-Fa-f][0-9A-Fa-f_]*|[A-Za-z_][A-Za-z0-9_]*)"
    r"(?:\s*(?:>>|<<|\+|\-|\||\&)\s*"
    r"(?:\$[0-9A-Fa-f][0-9A-Fa-f_]*|[A-Za-z_][A-Za-z0-9_]*|[0-9]+))+"
)


def _substitute_operand_expressions(line: str) -> str:
    """Replace operand expressions with their evaluated $hex form.

    e.g. `LDA.b #$7E2200>>16` becomes `LDA.b #$7E`.
         `MVN $003050>>16,$7F8000>>16` becomes `MVN $00,$7F`.
    Leaves the rest of the line unchanged. Quick-reject filter avoids
    touching simple lines (so e.g. `MVN $7E,$00` stays untouched).
    """
    if not any(op in line for op in (">>", "<<", "+$", "-$", "|$", "&$")):
        # Quick reject: no expression operators that we care about.
        # `+`/`-` alone could appear in labels, so we only trigger on
        # operator-followed-by-`$` patterns (the real shapes in the disasm).
        return line

    def repl(m):
        try:
            v = _try_eval_operand_expr(m.group(0))
            if v is None:
                return m.group(0)
            return f"${v & 0xFFFFFF:X}"
        except Exception:
            return m.group(0)

    return _EXPR_OPERAND_RE.sub(repl, line)


class AddrMode(enum.Enum):
    IMPLIED = "implied"     # RTS, INC (no operand)
    IMM     = "immediate"   # #$nn
    DP      = "direct"      # .b $nn        (direct page)
    ABS     = "absolute"    # .w $nnnn      (16-bit address)
    DP_X    = "direct_x"    # .b $nn,x      (direct page + X)
    ABS_X   = "absolute_x"  # .w $nnnn,x    (absolute + X, wraps in bank)
    ABS_Y   = "absolute_y"  # .w $nnnn,y    (absolute + Y, wraps in bank)
    LABEL   = "label"       # branch / jump target name
    # M1g additions:
    DP_IND        = "direct_indirect"        # (dp)      -- 16-bit ptr at DP
    DP_IND_Y      = "direct_indirect_y"      # (dp),y    -- ptr + Y
    DP_X_IND      = "direct_x_indirect"      # (dp,x)    -- DP + X is a ptr
    DP_IND_LONG   = "direct_indirect_long"   # [dp]      -- 24-bit ptr at DP
    DP_IND_LONG_Y = "direct_indirect_long_y" # [dp],y    -- 24-bit ptr + Y
    ABS_LONG      = "absolute_long"          # $nnnnnn
    ABS_LONG_X    = "absolute_long_x"        # $nnnnnn,x
    BLOCK_MOVE    = "block_move"             # MVN/MVP   -- two bank bytes
    # M1h: indexed indirect for jump tables
    ABS_IND_X     = "absolute_indexed_indirect"   # JMP (addr,x)


@dataclass
class Instruction:
    opcode: str
    mode: AddrMode
    operand: object  # int for IMM/DP/ABS, str for LABEL, None for IMPLIED
    a_width: int | None = None  # 8 or 16; None = width-insensitive or untagged
    x_width: int | None = None  # 8 or 16; None = width-insensitive or untagged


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
    # M1e: subroutine calls
    "JSR", "JSL", "RTL",
    # M1f: transfers
    "TXA", "TAX", "TYA", "TAY", "TXS", "TSX",
    "TCD", "TDC", "TCS", "TSC", "TXY", "TYX",
    # M1f: misc stack
    "PHB", "PLB", "PHD", "PLD", "PHK",
    "PHX", "PLX", "PHY", "PLY",
    "PEA", "PEI", "PER",
    # M1f: bit ops
    "BIT", "TRB", "TSB",
    # M1f: branches
    "BVC", "BVS",
    # M1f: interrupts
    "RTI",
    # M1g: long jumps + block moves
    "JML", "BRL",
    "MVN", "MVP",
    # M1h: Y register + index incs + mode control + misc
    "LDY", "STY",
    "INX", "INY", "DEX", "DEY",
    "SEI", "CLD", "CLI", "XCE",
    "XBA", "NOP",
    # M1j: rotate-through-carry
    "ROR", "ROL",
}

_BRANCHES = {"BNE", "BEQ", "BRA", "JMP", "BCC", "BCS", "BPL", "BMI",
             "JSR", "JSL", "BVC", "BVS", "PER",
             "JML", "BRL"}   # M1g

# M1i: Opcodes that unconditionally end the current routine's instruction
# stream. After one of these, the disassembly typically emits data
# (`db`/`dw`/`dl`) or starts a new `CODE_*:` label. JMP/BRA/JML/BRL are
# excluded because they may branch BACKWARD within the same routine
# (loops); data tolerance below handles the post-jump case.
_ROUTINE_TERMINATORS = {"RTS", "RTL", "RTI"}

# M1i: data directives that mark the silent end of a routine's instruction
# stream once we've seen at least one instruction.
_DATA_LINE_RE = re.compile(r"^\s+d[bwlx]\s+", re.IGNORECASE)
_IMPLIED_OPS = {
    "RTS", "INC", "DEC",
    "PHA", "PLA", "PHP", "PLP",
    "CLC", "SEC",
    "ASL", "LSR",   # accumulator-implicit forms (operand = None)
    "RTL",   # M1e
    # M1f
    "TXA", "TAX", "TYA", "TAY", "TXS", "TSX",
    "TCD", "TDC", "TCS", "TSC", "TXY", "TYX",
    "PHB", "PLB", "PHD", "PLD", "PHK",
    "PHX", "PLX", "PHY", "PLY",
    "RTI",
    # M1h
    "INX", "INY", "DEX", "DEY",
    "SEI", "CLD", "CLI", "XCE", "XBA", "NOP",
    # M1j
    "ROR", "ROL",   # accumulator-implicit rotate
}

_LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*:")
_DIRECTIVE_RE = re.compile(r"^\s+\.(A8|A16|X8|X16)\s*$")
# Lines like "    LDA.b #$05" or "    STA.w $3000" or "    LDA.b $07,x" or
# "    BEQ.b SKIP" or "    RTS".
_INSN_RE  = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s*"          # opcode + optional size suffix
    r"(?:(?:\#\$([0-9A-Fa-f]+))"              # #$nn  -> immediate
    r"|(?:\$([0-9A-Fa-f]+)(?:,([xXyY]))?)"    # $nnn  with optional ",x"/",y"
    r"|([A-Za-z_][A-Za-z0-9_]*))?\s*$"        # label -> branch/jump
)


def decode_routine(path: Path, start_label: str) -> list[Instruction]:
    """Return only the instruction body; for callers that don't need labels."""
    insns, _, _ = decode_routine_with_labels(path, start_label)
    return insns


def decode_routine_with_labels(
    path: Path, start_label: str
) -> tuple[list[Instruction], dict[str, int], dict[str, int | None]]:
    """Decode *start_label* in *path* and return (insns, label_index, entry).

    *entry* is a dict ``{"a": 8|16|None, "x": 8|16|None}`` reflecting the
    `.A8`/`.A16`/`.X8`/`.X16` directives at the routine head. Missing
    directives leave the corresponding key as None; the width analyzer
    (M1d) treats None as a hard error at analysis time.
    """
    if not path.is_file():
        raise DecodeError(f"asm source not found: {path}")
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return _decode_with_labels(lines, start_label)


def _decode_lines(lines: Iterable[str], start_label: str) -> Iterator[Instruction]:
    """Backwards-compatible iterator API -- yields instructions only."""
    insns, _, _ = _decode_with_labels(lines, start_label)
    yield from insns


_IMM_SIZE_HINT_RE = re.compile(
    r"^\s+(LDA|LDX|LDY|CMP|CPX|CPY|AND|ORA|EOR|ADC|SBC|BIT)\.([bwl])\s+\#"
)


def _decode_with_labels(
    lines: Iterable[str], start_label: str
) -> tuple[list[Instruction], dict[str, int], dict[str, int | None]]:
    # M1s: infer entry widths from `.b`/`.w` immediate-operand suffixes
    # when the routine head has no explicit `.A8/.A16/.X8/.X16` directive.
    # asar refuses to assemble `LDA.w #$1234` unless M=0 at that point and
    # `LDY.w #$0001` unless X=0, so these suffixes carry reliable width
    # information that would otherwise be lost. Apply only to the early
    # part of the routine before any REP/SEP changes width, so we don't
    # mistake a post-mode-switch hint for the entry state.
    seen_width_change = False
    inferred_a: int | None = None
    inferred_x: int | None = None
    in_routine = False
    saw_any = False
    seen_first_insn = False
    insns: list[Instruction] = []
    labels: dict[str, int] = {}
    entry: dict[str, int | None] = {"a": None, "x": None}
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
                labels[name] = len(insns)
                continue
            continue
        if not in_routine:
            continue
        # M1i: data directive after we've started seeing instructions —
        # treat as silent end of routine (disassembly intermixes data and
        # code; routines often end with `db` tables after the last insn).
        if seen_first_insn and _DATA_LINE_RE.match(line):
            break
        d = _DIRECTIVE_RE.match(line)
        if d:
            if seen_first_insn:
                # Mid-routine directive: ignored. Only routine-head ones count.
                continue
            tag = d.group(1)
            if tag == "A8":
                entry["a"] = 8
            elif tag == "A16":
                entry["a"] = 16
            elif tag == "X8":
                entry["x"] = 8
            elif tag == "X16":
                entry["x"] = 16
            continue
        # M1s width-hint inference: capture .b/.w on immediate operands
        # before any REP/SEP changes mode. Track A and X hints separately
        # since the relevant width differs per opcode.
        if not seen_width_change:
            hint = _IMM_SIZE_HINT_RE.match(line)
            if hint:
                op, sz = hint.group(1), hint.group(2)
                op_uses_x = op in ("LDX", "LDY", "CPX", "CPY")
                target = "x" if op_uses_x else "a"
                w = 8 if sz == "b" else 16
                if target == "a" and inferred_a is None:
                    inferred_a = w
                elif target == "x" and inferred_x is None:
                    inferred_x = w
        insn = _parse_insn(line)
        if insn is None:
            raise DecodeError(f"could not parse: {line!r}")
        if insn.opcode in ("REP", "SEP"):
            seen_width_change = True
        insns.append(insn)
        seen_first_insn = True
        if insn.opcode in _ROUTINE_TERMINATORS:
            break
    if not saw_any:
        raise DecodeError(f"label {start_label!r} not found")
    # M1s: apply inferred entry widths only where an explicit directive
    # didn't set them. Explicit directives always win.
    if entry["a"] is None and inferred_a is not None:
        entry["a"] = inferred_a
    if entry["x"] is None and inferred_x is not None:
        entry["x"] = inferred_x
    return insns, labels, entry


def _parse_insn(line: str) -> Instruction | None:
    # M1h: substitute !REGISTER_* names before any other parsing.
    line = _substitute_register_symbols(line)
    # M1j: collapse operand expressions like `$003050>>16` or `LABEL+$02`
    # into their evaluated $hex form. Symbol substitution runs first so that
    # `!REGISTER_FOO+$02` becomes `$2100+$02` → `$2102`.
    line = _substitute_operand_expressions(line)

    # M1j: NOP can take an unused operand (e.g. `NOP #3`). Strip it.
    nop_m = re.match(r"^(\s+)NOP(?:\.[bwl])?\s+\#?\$?[0-9A-Fa-f]+\s*$", line)
    if nop_m:
        return Instruction("NOP", AddrMode.IMPLIED, None)

    # M1j: DMA[$NN].FieldName assembler-struct stub.
    insn = _try_parse_dma_struct(line)
    if insn is not None:
        return insn

    # M1h: try immediate-label form (e.g. "LDA.w #DATA_FF0248").
    insn = _try_parse_imm_label(line)
    if insn is not None:
        return insn

    # First try the new M1g complex forms (they don't fit _INSN_RE cleanly).
    insn = _try_parse_m1g(line)
    if insn is not None:
        return insn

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


# --- M1h: immediate-label form (e.g. "LDA.w #DATA_FF0248") -------------
_IMM_LABEL_RE = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s+\#([A-Za-z_][A-Za-z0-9_]*)\s*$"
)


def _try_parse_imm_label(line: str) -> Instruction | None:
    m = _IMM_LABEL_RE.match(line)
    if not m:
        return None
    opcode, _size, label = m.groups()
    if opcode not in _SUPPORTED:
        raise DecodeError(f"unsupported opcode: {opcode!r}")
    # M1o: self-describing labels (CODE_/DATA_/LABEL_ + 6 hex) resolve to
    # their real 24-bit ROM address. Other named labels fall back to the
    # historical 0-placeholder.
    value = _resolve_label_address(label) or 0
    return Instruction(opcode, AddrMode.IMM, value)


# --- M1h: JMP (addr,x) absolute-indexed-indirect ----------------------
_JMP_ABS_IND_X_RE = re.compile(
    r"^\s+(JMP)(?:\.([bwl]))?\s+\(\$?([0-9A-Fa-f]+|[A-Za-z_][A-Za-z0-9_]*),[xX]\)\s*$"
)


# --- M1g: complex addressing forms not handled by _INSN_RE ---
_INDIRECT_RE = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s+\((\$)([0-9A-Fa-f]+)(,[xX])?\)(,[yY])?\s*$"
)
_INDIRECT_LONG_RE = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s+\[(\$)([0-9A-Fa-f]+)\](,[yY])?\s*$"
)
_LONG_MEM_RE = re.compile(
    r"^\s+([A-Z]+)\.l\s+\$([0-9A-Fa-f]+)(,[xX])?\s*$"
)
# M1k: label form for long/absolute addressing. e.g. `LDA.l DATA_X,x`,
# `LDA.w DATA_X,y`. Operand resolves to 0 placeholder (same convention as
# #DATA_xxxx — real address resolution requires org-directive parsing).
_LABEL_MEM_RE = re.compile(
    r"^\s+([A-Z]+)\.([wl])\s+([A-Za-z_][A-Za-z0-9_]*)(?:,([xXyY]))?\s*$"
)
_BLOCK_MOVE_RE = re.compile(
    r"^\s+(MVN|MVP)\s+\$([0-9A-Fa-f]+),\$([0-9A-Fa-f]+)\s*$"
)


def _try_parse_m1g(line: str) -> Instruction | None:
    # M1h: JMP (addr,x) -- numeric or label form.
    # M1q: label form now resolves via _resolve_label_address (M1o)
    # so the bulk emitter can pick the dispatch table out of the asm.
    m = _JMP_ABS_IND_X_RE.match(line)
    if m:
        op, _size, target = m.groups()
        if all(c in "0123456789ABCDEFabcdef" for c in target):
            return Instruction(op, AddrMode.ABS_IND_X, int(target, 16))
        resolved = _resolve_label_address(target)
        return Instruction(op, AddrMode.ABS_IND_X, resolved if resolved is not None else 0)

    m = _BLOCK_MOVE_RE.match(line)
    if m:
        op, src_hex, dst_hex = m.groups()
        return Instruction(
            op,
            AddrMode.BLOCK_MOVE,
            ((int(src_hex, 16) & 0xFF) << 8) | (int(dst_hex, 16) & 0xFF),
        )

    m = _INDIRECT_LONG_RE.match(line)
    if m:
        op, _size, _dollar, hex_, idx_y = m.groups()
        if op not in _SUPPORTED:
            raise DecodeError(f"unsupported opcode: {op!r}")
        v = int(hex_, 16)
        mode = AddrMode.DP_IND_LONG_Y if idx_y else AddrMode.DP_IND_LONG
        return Instruction(op, mode, v)

    m = _INDIRECT_RE.match(line)
    if m:
        op, _size, _dollar, hex_, idx_x, idx_y = m.groups()
        if op not in _SUPPORTED:
            raise DecodeError(f"unsupported opcode: {op!r}")
        v = int(hex_, 16)
        if idx_x and idx_y:
            raise DecodeError(f"bad addressing mode: {line!r}")
        if idx_x:
            mode = AddrMode.DP_X_IND
        elif idx_y:
            mode = AddrMode.DP_IND_Y
        else:
            mode = AddrMode.DP_IND
        return Instruction(op, mode, v)

    m = _LONG_MEM_RE.match(line)
    if m:
        op, hex_, idx_x = m.groups()
        if op not in _SUPPORTED:
            raise DecodeError(f"unsupported opcode: {op!r}")
        if op == "JML":
            raise DecodeError(
                f"JML.l with numeric operand not supported; use a label: {line!r}"
            )
        v = int(hex_, 16)
        mode = AddrMode.ABS_LONG_X if idx_x else AddrMode.ABS_LONG
        return Instruction(op, mode, v)

    # M1k: label-form long/absolute addressing (e.g. `LDA.l DATA_X,x`).
    # M1o: self-describing labels resolve to their real address; unknown
    # labels still fall back to the 0-placeholder. JMP/JSR/JSL/JML/BRL/
    # branches are excluded (they route through _BRANCHES via _INSN_RE
    # for label targets).
    m = _LABEL_MEM_RE.match(line)
    if m:
        op, size, label, idx = m.groups()
        if op not in _SUPPORTED:
            raise DecodeError(f"unsupported opcode: {op!r}")
        if op in _BRANCHES:
            return None   # let _INSN_RE handle it as a LABEL operand
        resolved = _resolve_label_address(label)
        if size == "l":
            mode = AddrMode.ABS_LONG_X if idx and idx.lower() == "x" else AddrMode.ABS_LONG
            value = resolved & 0xFFFFFF if resolved is not None else 0
        else:  # .w — store low 16 bits; DBR supplies bank at runtime.
            if idx is None:
                mode = AddrMode.ABS
            elif idx.lower() == "x":
                mode = AddrMode.ABS_X
            else:
                mode = AddrMode.ABS_Y
            value = resolved & 0xFFFF if resolved is not None else 0
        return Instruction(op, mode, value)

    return None


# --- M1j: DMA[$NN].FieldName assembler-struct stub --------------------
# The disassembly uses `DMA[$00].Parameters`-style accesses to address the
# $43xN DMA channel registers. Full resolution would require a (channel,
# field) → register table; for M1j we accept the syntax and emit operand=0.
_DMA_STRUCT_RE = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s+DMA\[\$([0-9A-Fa-f]+)\]\.(\w+)\s*(?:,([xXyY]))?\s*$"
)


def _try_parse_dma_struct(line: str) -> Instruction | None:
    m = _DMA_STRUCT_RE.match(line)
    if not m:
        return None
    opcode, _size, _channel, _field, idx = m.groups()
    if opcode not in _SUPPORTED:
        raise DecodeError(f"unsupported opcode: {opcode!r}")
    if idx is None:
        return Instruction(opcode, AddrMode.ABS, 0)
    if idx.lower() == "x":
        return Instruction(opcode, AddrMode.ABS_X, 0)
    return Instruction(opcode, AddrMode.ABS_Y, 0)
