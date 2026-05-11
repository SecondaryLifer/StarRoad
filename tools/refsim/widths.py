"""M/X width dataflow analyzer (M1d).

Forward dataflow over a parsed routine. Tags every reachable instruction
with its proven (a_width, x_width) at the point of execution. Conflicts
or non-const REP/SEP raise UnprovableWidthsError.

The analyzer is monotone-or-fail by design: it does not attempt to
reconcile differing widths at a join point. The transpiler catches the
error and falls back to skipping the routine.
"""
from __future__ import annotations

from .decoder import AddrMode, Instruction


class UnprovableWidthsError(RuntimeError):
    """Raised when the analyzer cannot assign a single (a, x) width per insn."""


# Block-terminating opcodes that do not fall through.
_NO_FALLTHROUGH = {"JMP", "BRA", "RTS"}
# Conditional branches: push target onto worklist; fallthrough also continues.
_COND_BRANCHES = {"BNE", "BEQ", "BCC", "BCS", "BPL", "BMI"}


def analyze(insns: list[Instruction],
            labels: dict[str, int],
            entry: dict[str, int | None]) -> None:
    """Tag *insns* in place with (a_width, x_width).

    *labels* maps in-routine label name -> instruction index.
    *entry* is the {"a": ..., "x": ...} dict from the decoder.

    Raises UnprovableWidthsError if the routine is missing entry directives,
    contains a non-immediate REP/SEP operand, or has a join point where two
    paths arrive with different widths.
    """
    a0, x0 = entry.get("a"), entry.get("x")
    if a0 is None or x0 is None:
        raise UnprovableWidthsError(
            f"missing entry width directive (got a={a0}, x={x0})"
        )

    # Reverse-index labels by instruction index for join detection.
    idx_to_label = {idx: name for name, idx in labels.items()}

    block_entry: dict[int, tuple[int, int]] = {}
    worklist: list[tuple[int, tuple[int, int]]] = [(0, (a0, x0))]

    while worklist:
        start_idx, (a, x) = worklist.pop()

        if start_idx in block_entry:
            if block_entry[start_idx] == (a, x):
                continue
            label_name = idx_to_label.get(start_idx, f"idx={start_idx}")
            existing = block_entry[start_idx]
            raise UnprovableWidthsError(
                f"conflicting entry widths at {label_name}: "
                f"already analyzed as {existing}, also reached as {(a, x)}"
            )
        block_entry[start_idx] = (a, x)

        idx = start_idx
        while idx < len(insns):
            ins = insns[idx]
            ins.a_width = a
            ins.x_width = x

            op = ins.opcode

            if op in ("REP", "SEP"):
                if ins.mode is not AddrMode.IMM:
                    raise UnprovableWidthsError(
                        f"non-const {op} at insn index {idx} "
                        f"(mode={ins.mode.name})"
                    )
                imm = int(ins.operand) & 0xFF
                if op == "REP":
                    if imm & 0x20: a = 16
                    if imm & 0x10: x = 16
                else:  # SEP
                    if imm & 0x20: a = 8
                    if imm & 0x10: x = 8
                idx += 1
                if idx in idx_to_label and idx < len(insns):
                    worklist.append((idx, (a, x)))
                    break
                continue

            if op in _COND_BRANCHES:
                target = labels[ins.operand]
                worklist.append((target, (a, x)))
                idx += 1
                continue

            if op in _NO_FALLTHROUGH:
                if op in ("JMP", "BRA"):
                    target = labels[ins.operand]
                    worklist.append((target, (a, x)))
                # End of block.
                break

            # Plain straight-line opcode.
            idx += 1

            # If the next instruction is a known label, end this block and
            # enqueue the label so we can detect future joins from it.
            if idx in idx_to_label and idx < len(insns):
                worklist.append((idx, (a, x)))
                break
