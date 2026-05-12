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
_NO_FALLTHROUGH = {"JMP", "BRA", "RTS", "RTL", "RTI", "JML", "BRL"}
# Conditional branches: push target onto worklist; fallthrough also continues.
_COND_BRANCHES = {"BNE", "BEQ", "BCC", "BCS", "BPL", "BMI", "BVC", "BVS"}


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
    # Defaults when neither M1s inference nor an explicit `.A?/.X?`
    # directive set the entry width:
    #   - a defaults to 8 (M=1 / 8-bit A is the common state through
    #     much of the game; routines that need 16-bit A flip to it
    #     locally via REP $20).
    #   - x defaults to 16 (M1u): the reset vector at CODE_C07F90 ->
    #     CODE_C00088 runs `REP $30` very early, which clears both M
    #     and X. From that point on every routine inherits X=0 unless
    #     it explicitly sets X=1 with SEP $10. Defaulting X to 8 left
    #     CODE_C0F7B6 and every dispatch handler emitting 8-bit INY,
    #     so Y wrapped at $FF, the parser re-read the same bytes
    #     forever, and EOS never fired even after 3.4M dispatches.
    if a0 is None:
        a0 = 8
    if x0 is None:
        x0 = 16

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
                # REP/SEP changed the widths. If we fall through into a label,
                # we must end the block and re-enter via the worklist so the
                # label's block_entry gets the new (a, x) — otherwise a later
                # arrival from elsewhere with different widths would silently
                # overwrite our tags rather than detect the conflict.
                if idx in idx_to_label and idx < len(insns):
                    worklist.append((idx, (a, x)))
                    break
                continue

            # Note: cond branches always push their target onto the worklist,
            # so any label reached via fallthrough from this point will also
            # be entered through that target push. block_entry will be set
            # via the worklist pop, and any future arrival with different
            # widths will hit the conflict check. No mid-stream-label check
            # needed here — unlike the REP/SEP and plain straight-line arms
            # below, where missing the check would silently mask conflicts.
            if op in _COND_BRANCHES:
                # M1i: external branch targets (resolved via the transpiler's
                # forward-declared call-target convention or simply unresolved)
                # are not in the per-routine labels dict; treat as out-of-routine
                # — the branch effectively leaves this routine, no edge to enqueue.
                if ins.operand in labels:
                    worklist.append((labels[ins.operand], (a, x)))
                idx += 1
                continue

            if op in _NO_FALLTHROUGH:
                if op in ("JMP", "BRA", "JML", "BRL"):
                    # M1h: JMP (addr,x) doesn't have a static label target;
                    # treat as plain block-terminator (no edge to enqueue).
                    # M1i: external label targets (not in this routine's labels
                    # dict) are also fine — the jump leaves this routine.
                    if ins.mode is AddrMode.LABEL and ins.operand in labels:
                        worklist.append((labels[ins.operand], (a, x)))
                # End of block.
                break

            # Plain straight-line opcode.
            idx += 1

            # If the next instruction is a known label, end this block and
            # enqueue the label so we can detect future joins from it.
            if idx in idx_to_label and idx < len(insns):
                worklist.append((idx, (a, x)))
                break
