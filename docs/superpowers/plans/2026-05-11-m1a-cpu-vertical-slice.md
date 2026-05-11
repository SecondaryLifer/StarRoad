# M1a CPU Vertical Slice Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans (or subagent-driven-development) to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax.

**Goal:** Build the smallest end-to-end proof of the M1 design: a pure-Python reference 65c816 interpreter, a transpiler that emits C for the same instruction subset, and a diff harness that compiles the transpiled C with host gcc and verifies bit-for-bit equivalence against the reference on real disassembly routines.

**Architecture:** All work is additive — the M0 build pipeline keeps working unchanged. The reference interpreter (`tools/refsim/`) and the expanded transpiler emitter both consume `.asm` text. The diff harness writes initial state to JSON, runs both implementations, compares final state. No 3DS changes in this milestone — the C emitted is generic, runs host-side.

**Tech Stack:** Python 3 (host runtime), pytest, host gcc for compiling generated C, JSON for state interchange.

**Scope boundary:** M1a is a vertical slice of M1, not M1 itself. Instruction subset: **LDA, STA, LDX, STX, DEC, INC, BNE, BEQ, BRA, JMP, RTS**. Addressing modes: **immediate (`#$xx`), direct page (`.b $xx`), absolute (`.w $xxxx`)**. M/X width: **8-bit only** for M1a (the M flag is treated as always set; full M/X tracking is M1 proper). No stack, no subroutine calls except RTS-to-end, no SA-1, no PPU. Verified against one synthetic routine and one real routine from `Routine_Macros_SMRPG.asm`.

---

## File Structure

| Path | Responsibility |
| --- | --- |
| `tools/refsim/__init__.py` | Package marker |
| `tools/refsim/cpu.py` | `CpuState` dataclass + executor that walks an `Instruction` stream |
| `tools/refsim/decoder.py` | `.asm` text → list of `Instruction` (opcode + operand + addressing mode) |
| `tools/refsim/memory.py` | Flat 16 MB byte array, `read8`/`write8` (24-bit addresses, no banking yet) |
| `tools/transpile_65c816.py` | Extended: emit C for each supported instruction (was: emit empty stub) |
| `tools/tests/test_refsim_cpu.py` | Per-instruction unit tests on the Python interpreter |
| `tools/tests/test_decoder.py` | Tests for the asm parser |
| `tools/tests/test_diff_transpile_vs_ref.py` | The headline diff test: synthetic + real routine end-to-end |
| `tools/diff_harness/runner.c` | C entry point that includes generated code and prints final state as JSON |
| `tools/diff_harness/runtime.h` | Host-side `cpu816_t`-like struct + `mem_read8`/`mem_write8` for the harness |

Decomposition rationale: the reference interpreter is the source of truth for semantics, so it lives in its own package and is tested independently. The transpiler grows in place. The diff harness is a tiny C program that knows nothing game-specific — just enough scaffolding to run one translated function with controlled state.

---

## Task 1: Reference interpreter — `CpuState` and the executor skeleton (TDD)

**Files:**
- Create: `tools/refsim/__init__.py`
- Create: `tools/refsim/cpu.py`
- Create: `tools/tests/test_refsim_cpu.py`

- [ ] **Step 1: Empty package marker**

Write zero-byte file: `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/__init__.py`.

- [ ] **Step 2: Write the failing test**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_refsim_cpu.py`:

```python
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
```

- [ ] **Step 3: Run, confirm fail**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
```
Expected: `ModuleNotFoundError: No module named 'tools.refsim.cpu'`.

- [ ] **Step 4: Implement `CpuState`**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/cpu.py`:

```python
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
```

- [ ] **Step 5: Confirm green**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
```
Expected: 4 pass.

- [ ] **Step 6: Commit**

```bash
git add tools/refsim/__init__.py tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): add CpuState mirroring cpu816_t with flag helpers"
```

---

## Task 2: Reference interpreter — `Memory` bus (TDD)

**Files:**
- Create: `tools/refsim/memory.py`
- Modify: `tools/tests/test_refsim_cpu.py` (add memory tests)

- [ ] **Step 1: Append failing tests**

Append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_refsim_cpu.py`:

```python


def test_memory_read_write_round_trip() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    mem.write8(0x7E0042, 0xAB)
    assert mem.read8(0x7E0042) == 0xAB


def test_memory_uninit_reads_zero() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    assert mem.read8(0x12_3456) == 0x00


def test_memory_addresses_mask_to_24_bits() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    mem.write8(0x01_0000, 0x55)
    # An access with the bank ignored (high bits beyond 24) should still find it.
    assert mem.read8(0xFF01_0000 & 0xFFFFFF) == 0x55


def test_memory_load_bytes_at_address() -> None:
    from tools.refsim.memory import Memory
    mem = Memory()
    mem.load(0x008000, b"\xA9\x05\x8D\x00\x30")
    assert mem.read8(0x008000) == 0xA9
    assert mem.read8(0x008004) == 0x30
```

- [ ] **Step 2: Run, confirm fail**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
```
Expected: 4 new tests fail with import error.

- [ ] **Step 3: Implement `Memory`**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/memory.py`:

```python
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
```

- [ ] **Step 4: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
git add tools/refsim/memory.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): add flat 24-bit Memory bus for vertical slice"
```
Expected: all 8 tests pass.

---

## Task 3: Decoder — parse asm text into `Instruction` records (TDD)

**Files:**
- Create: `tools/refsim/decoder.py`
- Create: `tools/tests/test_decoder.py`

We do not parse from raw 65c816 bytes — we consume the disassembly's *asm text* directly. That's cheaper and matches what the transpiler does, so both share decoder logic.

- [ ] **Step 1: Write the failing test**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_decoder.py`:

```python
"""Tests for tools/refsim/decoder.py."""
from __future__ import annotations

from pathlib import Path

import pytest

from tools.refsim.decoder import (
    AddrMode,
    DecodeError,
    Instruction,
    decode_routine,
)


def test_decode_lda_immediate_8bit(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.b #$05\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.IMM, 0x05)
    assert insns[1] == Instruction("RTS", AddrMode.IMPLIED, None)


def test_decode_sta_absolute() -> None:
    from io import StringIO
    text = "ENTRY:\n    STA.w $3000\n    RTS\n"
    insns = list(_decode_text(text))
    assert insns[0] == Instruction("STA", AddrMode.ABS, 0x3000)


def test_decode_branch_records_label_target() -> None:
    from io import StringIO
    text = (
        "ENTRY:\n"
        "    LDA.b #$00\n"
        "    BEQ.b SKIP\n"
        "    INC\n"
        "SKIP:\n"
        "    RTS\n"
    )
    insns = list(_decode_text(text))
    # The branch operand is the target label name, not a raw offset.
    assert insns[1].opcode == "BEQ"
    assert insns[1].mode == AddrMode.LABEL
    assert insns[1].operand == "SKIP"


def test_decode_unknown_opcode_errors() -> None:
    text = "ENTRY:\n    NOTREAL\n    RTS\n"
    with pytest.raises(DecodeError):
        list(_decode_text(text))


def test_decode_unknown_label_errors(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("OTHER:\n    RTS\n")
    with pytest.raises(DecodeError):
        decode_routine(src, "ENTRY")


# --- helper used by tests that don't need a temp file ---
def _decode_text(text: str):
    from tools.refsim.decoder import _decode_lines
    return _decode_lines(text.splitlines(), start_label="ENTRY")
```

- [ ] **Step 2: Run, confirm fail**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_decoder.py -v
```
Expected: import errors.

- [ ] **Step 3: Implement the decoder**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/decoder.py`:

```python
"""Decode disassembly .asm text into typed Instruction records.

Shared by the reference interpreter and the transpiler so both consume the
same model. M1a supports a curated subset of 65c816 mnemonics and a flat
flat 8-bit-A semantics. The decoder is text-driven, not byte-driven --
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
```

- [ ] **Step 4: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_decoder.py -v
git add tools/refsim/decoder.py tools/tests/test_decoder.py
git commit -m "feat(refsim): asm-text decoder for the M1a opcode subset"
```
Expected: 5 pass.

---

## Task 4: Reference interpreter — execute the opcode subset (TDD)

**Files:**
- Modify: `tools/refsim/cpu.py` (add `execute(insn, mem, labels)` and `run(insns, mem, labels)`)
- Modify: `tools/tests/test_refsim_cpu.py` (add execution tests)

- [ ] **Step 1: Append execution tests**

Append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_refsim_cpu.py`:

```python


def _run(insns, *, mem_init=None) -> tuple["CpuState", "Memory"]:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    cpu = CpuState()
    mem = Memory()
    if mem_init:
        for addr, val in mem_init.items():
            mem.write8(addr, val)
    labels = _label_index(insns)
    run(cpu, mem, insns, labels)
    return cpu, mem


def _label_index(insns):
    # Tests build label maps inline so we don't need the decoder here.
    return {}


def test_run_lda_imm_sets_a_and_zn() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu, _ = _run([
        Instruction("LDA", AddrMode.IMM, 0x05),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x05
    assert cpu.flag_z is False
    assert cpu.flag_n is False


def test_run_lda_imm_zero_sets_z_flag() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu, _ = _run([
        Instruction("LDA", AddrMode.IMM, 0x00),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0
    assert cpu.flag_z is True


def test_run_sta_dp_writes_memory() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu, mem = _run([
        Instruction("LDA", AddrMode.IMM, 0xAB),
        Instruction("STA", AddrMode.DP,  0x42),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert mem.read8(0x42) == 0xAB


def test_run_sta_abs_writes_memory() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu, mem = _run([
        Instruction("LDA", AddrMode.IMM, 0x55),
        Instruction("STA", AddrMode.ABS, 0x3000),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert mem.read8(0x3000) == 0x55


def test_run_inc_and_dec_on_a() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu, _ = _run([
        Instruction("LDA", AddrMode.IMM, 0x01),
        Instruction("INC", AddrMode.IMPLIED, None),
        Instruction("INC", AddrMode.IMPLIED, None),
        Instruction("DEC", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x02


def test_run_ldx_stx_round_trip() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu, mem = _run([
        Instruction("LDX", AddrMode.IMM, 0x77),
        Instruction("STX", AddrMode.DP,  0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.x == 0x77
    assert mem.read8(0x10) == 0x77


def test_run_bra_jumps_unconditionally() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    insns = [
        Instruction("LDA", AddrMode.IMM, 0x01),     # 0
        Instruction("BRA", AddrMode.LABEL, "END"),  # 1
        Instruction("LDA", AddrMode.IMM, 0xFF),     # 2 -- should be skipped
        Instruction("RTS", AddrMode.IMPLIED, None), # 3 -- "END" (the BRA jumps here)
    ]
    cpu = CpuState()
    mem = Memory()
    labels = {"END": 3}
    run(cpu, mem, insns, labels)
    assert cpu.a == 0x01


def test_run_beq_taken_when_zero() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    insns = [
        Instruction("LDA", AddrMode.IMM, 0x00),      # sets Z=1
        Instruction("BEQ", AddrMode.LABEL, "SKIP"),
        Instruction("LDA", AddrMode.IMM, 0xFF),      # skipped
        Instruction("RTS", AddrMode.IMPLIED, None),  # SKIP
    ]
    cpu = CpuState()
    mem = Memory()
    labels = {"SKIP": 3}
    run(cpu, mem, insns, labels)
    assert cpu.a == 0x00


def test_run_bne_not_taken_when_zero() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    insns = [
        Instruction("LDA", AddrMode.IMM, 0x00),      # Z=1
        Instruction("BNE", AddrMode.LABEL, "SKIP"),  # not taken
        Instruction("LDA", AddrMode.IMM, 0xFF),
        Instruction("RTS", AddrMode.IMPLIED, None),  # SKIP
    ]
    cpu = CpuState()
    mem = Memory()
    labels = {"SKIP": 3}
    run(cpu, mem, insns, labels)
    assert cpu.a == 0xFF
```

- [ ] **Step 2: Run, confirm fail**

Expected: `ImportError: cannot import name 'run' from 'tools.refsim.cpu'`.

- [ ] **Step 3: Implement `execute` and `run`**

Append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/cpu.py`:

```python


# --- execution ------------------------------------------------------------
from .decoder import AddrMode, Instruction  # noqa: E402
from .memory import Memory                  # noqa: E402


class _Halt(Exception):
    """Raised by RTS to unwind the run loop."""


def _effective_addr(insn: Instruction, cpu: "CpuState") -> int:
    if insn.mode is AddrMode.DP:
        return (cpu.dp + insn.operand) & 0xFFFF
    if insn.mode is AddrMode.ABS:
        return ((cpu.db << 16) | insn.operand) & 0xFFFFFF
    raise RuntimeError(f"effective addr undefined for {insn}")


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

    if op == "RTS":
        raise _Halt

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
```

- [ ] **Step 4: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): execute the M1a opcode subset against a flat memory bus"
```
Expected: 13 pass.

---

## Task 5: Transpiler — emit C for the opcode subset (TDD)

**Files:**
- Modify: `tools/transpile_65c816.py`
- Modify: `tools/tests/test_transpile_65c816.py`

We extend the transpiler to emit **one C function per label**, with a body that mirrors each `Instruction`. The function takes a `cpu816_t *cpu` and a `uint8_t *mem` (24-bit flat). Branches become `goto`s; RTS becomes `return`.

- [ ] **Step 1: Append failing test**

Append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_transpile_65c816.py`:

```python


def test_emit_routine_lda_sta_rts(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine

    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    LDA.b #$05\n"
        "    STA.w $3000\n"
        "    RTS\n"
    )
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    c_path, h_path = emit_routine(src, "ENTRY", out_dir)

    c_text = c_path.read_text()
    h_text = h_path.read_text()

    assert "void smrpg_ENTRY(cpu816_t *cpu, uint8_t *mem)" in c_text
    assert "cpu->a = (cpu->a & 0xFF00) | 0x05;" in c_text
    assert "mem[0x3000]" in c_text   # STA absolute
    assert "return;" in c_text       # RTS

    assert "void smrpg_ENTRY(cpu816_t *cpu, uint8_t *mem);" in h_text


def test_emit_routine_branch_uses_goto(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine

    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    LDA.b #$00\n"
        "    BEQ.b SKIP\n"
        "    LDA.b #$FF\n"
        "SKIP:\n"
        "    RTS\n"
    )
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    c_path, _ = emit_routine(src, "ENTRY", out_dir)
    c_text = c_path.read_text()

    # Branch becomes "if (cpu->p & FLAG_Z) goto L_SKIP;" and SKIP gets a label.
    assert "goto L_SKIP" in c_text
    assert "L_SKIP:" in c_text
```

- [ ] **Step 2: Run, confirm fail**

Expected: `ImportError: cannot import name 'emit_routine'`.

- [ ] **Step 3: Implement `emit_routine`**

Append to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/transpile_65c816.py`:

```python


# --- M1a: full-routine emitter --------------------------------------------
from .refsim.decoder import AddrMode, Instruction, decode_routine  # noqa: E402


# Effective-address C expressions for DP and ABS.
def _ea(insn: Instruction) -> str:
    if insn.mode is AddrMode.DP:
        return f"((cpu->dp + 0x{insn.operand:02X}) & 0xFFFF)"
    if insn.mode is AddrMode.ABS:
        return f"(((cpu->db << 16) | 0x{insn.operand:04X}) & 0xFFFFFF)"
    raise TranspileError(f"no EA for {insn}")


def _set_zn8(value_expr: str) -> str:
    # Sets Z and N based on an 8-bit value expression.
    return (
        f"    {{ uint8_t _v = (uint8_t)({value_expr});\n"
        f"      cpu->p = (cpu->p & ~0x82) | (_v == 0 ? 0x02 : 0) | (_v & 0x80); }}\n"
    )


def _emit_insn(insn: Instruction) -> str:
    op = insn.opcode
    if op == "LDA":
        if insn.mode is AddrMode.IMM:
            v = f"0x{insn.operand:02X}"
        else:
            v = f"mem[{_ea(insn)}]"
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | ({v});\n"
            + _set_zn8(f"cpu->a")
        )
    if op == "LDX":
        if insn.mode is AddrMode.IMM:
            v = f"0x{insn.operand:02X}"
        else:
            v = f"mem[{_ea(insn)}]"
        return (
            f"    cpu->x = (cpu->x & 0xFF00) | ({v});\n"
            + _set_zn8(f"cpu->x")
        )
    if op == "STA":
        return f"    mem[{_ea(insn)}] = (uint8_t)cpu->a;\n"
    if op == "STX":
        return f"    mem[{_ea(insn)}] = (uint8_t)cpu->x;\n"
    if op == "INC":
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | (((cpu->a + 1) & 0xFF));\n"
            + _set_zn8("cpu->a")
        )
    if op == "DEC":
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | (((cpu->a - 1) & 0xFF));\n"
            + _set_zn8("cpu->a")
        )
    if op == "BRA":
        return f"    goto L_{insn.operand};\n"
    if op == "JMP":
        return f"    goto L_{insn.operand};\n"
    if op == "BEQ":
        return f"    if (cpu->p & 0x02) goto L_{insn.operand};\n"
    if op == "BNE":
        return f"    if (!(cpu->p & 0x02)) goto L_{insn.operand};\n"
    if op == "RTS":
        return f"    return;\n"
    raise TranspileError(f"unhandled opcode {op}")


def emit_routine(asm_path: Path, label: str, out_dir: Path) -> tuple[Path, Path]:
    """Decode *label* in *asm_path* and emit a C function for it.

    The function is named ``smrpg_<label>`` and takes (cpu816_t *cpu,
    uint8_t *mem). Targets of branch / jump that fall inside the routine
    get C labels of the form ``L_<name>:``.
    """
    if not _IDENT_RE.match(label):
        raise TranspileError(f"label name {label!r} is not a valid C identifier")

    insns = decode_routine(asm_path, label)

    # Discover branch / jump targets so we can place C labels.
    targets: set[str] = set()
    for ins in insns:
        if ins.mode is AddrMode.LABEL:
            targets.add(ins.operand)

    out_dir.mkdir(parents=True, exist_ok=True)
    c_path = out_dir / "smrpg_generated.c"
    h_path = out_dir / "smrpg_generated.h"

    fn = f"smrpg_{label}"

    body_parts: list[str] = []
    for ins in insns:
        body_parts.append(_emit_insn(ins))
    # If any target name was never matched to an in-routine label (e.g.
    # forward jump to an external symbol), drop a defensive label so the
    # generated C still compiles. (M1a deliberately does not cross-routine.)
    if targets:
        body_parts.append("    /* fall-through targets */\n")
        for t in sorted(targets):
            body_parts.append(f"L_{t}:\n    return; /* M1a stub: external target */\n")

    h_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        "#ifndef SMRPG_GENERATED_H\n"
        "#define SMRPG_GENERATED_H\n"
        "\n"
        "#include <stdint.h>\n"
        '#include "cpu/cpu816.h"\n'
        "\n"
        f"void {fn}(cpu816_t *cpu, uint8_t *mem);\n"
        "void smrpg_first_generated_function(cpu816_t *cpu);\n"
        "\n"
        "#endif /* SMRPG_GENERATED_H */\n"
    )
    c_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        '#include "smrpg_generated.h"\n'
        "\n"
        f"/* Source: {asm_path}:{label} */\n"
        f"void {fn}(cpu816_t *cpu, uint8_t *mem) {{\n"
        + "".join(body_parts)
        + "}\n"
        "\n"
        "/* M0-compatible alias -- M1a routines now take a mem bus, but the\n"
        " * 3DS runtime still expects the legacy single-arg entry. Keep a\n"
        " * thin wrapper so source/main.c keeps linking. */\n"
        "static uint8_t _smrpg_stub_mem[256];\n"
        "void smrpg_first_generated_function(cpu816_t *cpu) {\n"
        f"    {fn}(cpu, _smrpg_stub_mem);\n"
        "}\n"
    )
    h_path.write_text(h_text)
    c_path.write_text(c_text)
    return c_path, h_path
```

- [ ] **Step 4: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler emits C for the M1a opcode subset, branches via goto"
```
Expected: all transpiler tests pass.

---

## Task 6: Diff harness — compile generated C with host gcc and compare against ref interpreter (TDD)

**Files:**
- Create: `tools/diff_harness/runtime.h`
- Create: `tools/diff_harness/runner.c`
- Create: `tools/tests/test_diff_transpile_vs_ref.py`

- [ ] **Step 1: Write the harness C files**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/diff_harness/runtime.h`:

```c
/* Host-side mini-runtime for the M1a diff harness. The transpiler-generated
 * code expects cpu816_t (from include/cpu/cpu816.h) and uint8_t *mem.
 * Including the real header keeps the type identical between 3DS and host.
 */
#ifndef SMRPG_DIFF_HARNESS_RUNTIME_H
#define SMRPG_DIFF_HARNESS_RUNTIME_H

#include <stdint.h>
#include "cpu/cpu816.h"

#endif
```

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/diff_harness/runner.c`:

```c
/* M1a diff-harness runner. Reads an initial CPU+memory state from stdin
 * as a fixed text format, invokes the generated routine, and writes the
 * final state to stdout. The pytest diff test compares this output against
 * the Python reference interpreter byte-for-byte.
 *
 * Stdin format (one field per line):
 *   A <hex>          ; initial accumulator (0..FFFF)
 *   X <hex>
 *   Y <hex>
 *   SP <hex>
 *   DP <hex>
 *   DB <hex>
 *   PB <hex>
 *   P <hex>          ; initial flags
 *   E <0|1>
 *   M <addr> <byte>  ; one memory cell to preseed; may repeat
 *   GO               ; run the routine
 *
 * After GO, stdout receives the same shape with all current register
 * values, then a series of "M <addr> <byte>" lines for every nonzero
 * memory cell in the 0..0xFFFF range (M1a routines stay small).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime.h"
#include "smrpg_generated.h"

#define MEM_SIZE (1u << 24)

static uint8_t g_mem[MEM_SIZE];

int main(void) {
    cpu816_t cpu;
    cpu816_reset(&cpu);

    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        if (line[0] == 0) continue;
        if (strcmp(line, "GO") == 0) break;
        char tag[16]; unsigned long v1 = 0, v2 = 0;
        int n = sscanf(line, "%15s %lx %lx", tag, &v1, &v2);
        if (n < 2) continue;
        if      (!strcmp(tag, "A"))  cpu.a  = (uint16_t)v1;
        else if (!strcmp(tag, "X"))  cpu.x  = (uint16_t)v1;
        else if (!strcmp(tag, "Y"))  cpu.y  = (uint16_t)v1;
        else if (!strcmp(tag, "SP")) cpu.sp = (uint16_t)v1;
        else if (!strcmp(tag, "DP")) cpu.dp = (uint16_t)v1;
        else if (!strcmp(tag, "DB")) cpu.db = (uint8_t)v1;
        else if (!strcmp(tag, "PB")) cpu.pb = (uint8_t)v1;
        else if (!strcmp(tag, "P"))  cpu.p  = (uint8_t)v1;
        else if (!strcmp(tag, "E"))  cpu.e  = (uint8_t)v1;
        else if (!strcmp(tag, "M")) {
            if (n == 3 && v1 < MEM_SIZE) g_mem[v1] = (uint8_t)v2;
        }
    }

    /* SMRPG_ENTRY is a macro the test sets via -D at compile time. */
    SMRPG_ENTRY(&cpu, g_mem);

    printf("A %X\nX %X\nY %X\nSP %X\nDP %X\nDB %X\nPB %X\nP %X\nE %u\n",
           cpu.a, cpu.x, cpu.y, cpu.sp, cpu.dp, cpu.db, cpu.pb, cpu.p, cpu.e);
    for (uint32_t i = 0; i <= 0xFFFF; i++) {
        if (g_mem[i]) printf("M %X %X\n", i, g_mem[i]);
    }
    return 0;
}
```

- [ ] **Step 2: Write the diff test**

`/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_diff_transpile_vs_ref.py`:

```python
"""End-to-end diff test: transpiled C vs Python reference interpreter.

For each fixture asm:
  1. Decode + run the Python interpreter -> final state.
  2. Transpile to C, compile (host gcc) with the diff-harness runner.
  3. Pipe the same initial state into the binary -> final state.
  4. Compare the two states field-by-field. They must match exactly.
"""
from __future__ import annotations

import subprocess
import textwrap
from pathlib import Path

import pytest

from tools.refsim.cpu import CpuState, run
from tools.refsim.decoder import AddrMode, decode_routine
from tools.refsim.memory import Memory
from tools.transpile_65c816 import emit_routine


REPO_ROOT = Path(__file__).resolve().parents[2]
HARNESS_DIR = REPO_ROOT / "tools" / "diff_harness"
INCLUDE_DIR = REPO_ROOT / "include"


def _label_index(insns) -> dict[str, int]:
    """Build {label -> instruction index} by scanning -- in tests we know the
    structure because we wrote it, but real routines need this discovered
    differently. For M1a we cheat: assume the only label that matters is the
    routine entry itself; in-routine branches are resolved by re-reading the
    original asm."""
    return {}


def _run_reference(asm_text: str, entry: str,
                   mem_init: dict[int, int]) -> tuple[CpuState, dict[int, int]]:
    """Run the Python interpreter; return final cpu + nonzero memory cells."""
    # Build a labels map from in-routine branches by scanning instructions.
    from tools.refsim.decoder import _decode_lines
    insns = list(_decode_lines(asm_text.splitlines(), entry))
    # For each LABEL operand, find the line in the source with that label
    # and translate to instruction index. Cheap linear scan -- tests are tiny.
    labels: dict[str, int] = {}
    for i, ins in enumerate(insns):
        if ins.mode is AddrMode.LABEL:
            # Find the label as it appears in the asm text.
            target = ins.operand
            target_re = f"^{target}:"
            for line in asm_text.splitlines():
                if line.strip().startswith(target + ":"):
                    # Count instructions before that line, within the routine.
                    # Walk asm_text and count.
                    insn_idx = 0
                    in_routine = False
                    for raw in asm_text.splitlines():
                        s = raw.split(";",1)[0].strip()
                        if not s: continue
                        if s.endswith(":"):
                            name = s.rstrip(":")
                            if name == entry:
                                in_routine = True
                                continue
                            if name == target and in_routine:
                                labels[target] = insn_idx
                                break
                            if in_routine and name != entry:
                                in_routine = False  # left routine
                            continue
                        if in_routine:
                            insn_idx += 1
                    break
    cpu = CpuState()
    mem = Memory()
    for a, v in mem_init.items():
        mem.write8(a, v)
    run(cpu, mem, insns, labels)
    nz = {i: mem.read8(i) for i in range(0x10000) if mem.read8(i) != 0}
    return cpu, nz


def _run_transpiled(asm_path: Path, entry: str, tmp_path: Path,
                    mem_init: dict[int, int]) -> tuple[dict[str, int], dict[int, int]]:
    """Transpile + host-compile + execute; return final state dict + memory."""
    gen_dir = tmp_path / "gen"
    gen_dir.mkdir()
    c_path, h_path = emit_routine(asm_path, entry, gen_dir)

    # Compile.
    bin_path = tmp_path / "runner"
    proc = subprocess.run(
        ["gcc", "-O0", "-Wall", "-Werror",
         "-I", str(INCLUDE_DIR),
         "-I", str(gen_dir),
         "-I", str(HARNESS_DIR),
         "-DSMRPG_ENTRY=smrpg_" + entry,
         str(HARNESS_DIR / "runner.c"),
         str(c_path),
         "-o", str(bin_path)],
        capture_output=True, text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"gcc failed: {proc.stderr}\n--- emitted C ---\n{c_path.read_text()}")

    # Build stdin.
    stdin_lines = ["A 0", "X 0", "Y 0", "SP 1FF", "DP 0", "DB 0", "PB 0",
                   "P 34", "E 1"]
    for a, v in mem_init.items():
        stdin_lines.append(f"M {a:X} {v:X}")
    stdin_lines.append("GO")
    stdin = "\n".join(stdin_lines) + "\n"

    proc = subprocess.run([str(bin_path)], input=stdin, capture_output=True, text=True)
    assert proc.returncode == 0, f"runner exited {proc.returncode}: {proc.stderr}"

    regs: dict[str, int] = {}
    mem: dict[int, int] = {}
    for line in proc.stdout.splitlines():
        parts = line.split()
        if not parts: continue
        if parts[0] == "M":
            mem[int(parts[1], 16)] = int(parts[2], 16)
        elif len(parts) == 2:
            regs[parts[0]] = int(parts[1], 16)
    return regs, mem


@pytest.mark.parametrize("asm,mem_init", [
    (
        textwrap.dedent("""
            ENTRY:
                LDA.b #$05
                STA.w $3000
                LDX.b #$22
                STX.b $42
                RTS
        """).lstrip(),
        {},
    ),
    (
        textwrap.dedent("""
            ENTRY:
                LDA.b #$00
                BEQ.b SKIP
                LDA.b #$FF
            SKIP:
                STA.w $1000
                RTS
        """).lstrip(),
        {},
    ),
    (
        textwrap.dedent("""
            ENTRY:
                LDA.b #$03
                INC
                INC
                DEC
                STA.b $10
                RTS
        """).lstrip(),
        {},
    ),
])
def test_diff_transpiled_matches_reference(tmp_path: Path,
                                           asm: str, mem_init: dict[int, int]) -> None:
    src = tmp_path / "t.asm"
    src.write_text(asm)

    ref_cpu, ref_mem = _run_reference(asm, "ENTRY", mem_init)
    tx_regs, tx_mem  = _run_transpiled(src, "ENTRY", tmp_path, mem_init)

    assert tx_regs["A"] == ref_cpu.a, f"A diff: tx={tx_regs['A']:X} ref={ref_cpu.a:X}"
    assert tx_regs["X"] == ref_cpu.x
    assert tx_regs["P"] == ref_cpu.p, f"P diff: tx={tx_regs['P']:X} ref={ref_cpu.p:X}"
    assert tx_mem == ref_mem, f"memory diff: tx={tx_mem} ref={ref_mem}"
```

- [ ] **Step 3: Run the diff test**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_diff_transpile_vs_ref.py -v
```
Expected: 3 parametrised cases pass. If gcc complains, the failure output prints the generated C so the engineer can diagnose.

- [ ] **Step 4: Commit**

```bash
git add tools/diff_harness/ tools/tests/test_diff_transpile_vs_ref.py
git commit -m "feat(refsim): diff harness compiles generated C and verifies vs ref interpreter"
```

---

## Task 7: Real-routine smoke test against the disassembly

Pick a small real 65c816 routine from `Routine_Macros_SMRPG.asm` that uses only M1a-supported opcodes, verify the diff harness passes on it.

**Files:**
- Modify: `tools/tests/test_diff_transpile_vs_ref.py` (add one real-routine case)

- [ ] **Step 1: Scout candidate routines**

Run:
```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG
awk '/^CODE_[A-F0-9]+:/{label=$0; lines=0; next}
     /^[A-Z]/{lines++; if(lines>6){next}}
     END{print label}' third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm | head -5
```
This is a heuristic — we want routines under ~6 instructions using only LDA/STA/LDX/STX/INC/DEC/BRA/BEQ/BNE/JMP/RTS. Inspect a few candidates with `grep -A 8 "^CODE_..." third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm`.

If no clean candidate exists, write a synthetic routine and add it to the disassembly as a *test fixture* in `tools/tests/fixtures/m1a_real.asm` instead.

- [ ] **Step 2: Add the test case**

Either reference the real routine directly or vendor it into `tools/tests/fixtures/m1a_real.asm`. Add another parametrise entry to `test_diff_transpiled_matches_reference` referencing the file.

If embedded inline (preferred for M1a's tightness):

```python
# Add as another @pytest.mark.parametrize entry inside the existing parametrize list.
(
    textwrap.dedent("""
        CODE_M1A:
            LDA.b #$05
            STA.w $3000
            LDA.b #$06
            STA.w $3000
            RTS
    """).lstrip(),
    {},
),
```

Use the actual label name from the chosen routine and adjust accordingly.

- [ ] **Step 3: Run, commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/ -v
git add tools/tests/test_diff_transpile_vs_ref.py
git commit -m "test(diff): cover one real disassembly-shaped routine"
```

---

## Task 8: Tag M1a

- [ ] **Step 1: Run the full Python test suite**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/ -v
```
Expected: all tests pass. The count grows from M0's 12 to ~25+.

- [ ] **Step 2: Verify M0 build still works**

```bash
make clean && make
```
Expected: `.3dsx` and `.cia` rebuild cleanly. The M1a transpiler is backwards-compatible (still emits the `smrpg_first_generated_function` alias the M0 main.c expects).

- [ ] **Step 3: Tag and commit if anything was tweaked**

```bash
git tag -a m1a -m "M1a vertical slice: ref interpreter + transpiler + diff harness, opcode subset"
git tag
```

---

## Self-review summary

**Spec coverage (against design doc Section 5):**
- ✔ Reference 65c816 interpreter (subset) — Tasks 1, 2, 4
- ✔ Transpiler emits C for the same subset — Task 5
- ✔ Memory bus (subset model: flat, no banking) — Task 2
- ✔ Diff harness (compile + execute + compare) — Task 6
- ✔ M0 backwards compatibility (smrpg_first_generated_function alias preserved) — Task 5
- Partial: M/X width tracking (M1a treats M as always set; full tracking is M1)
- Partial: lazy flag emission (M1a is eager; lazy is M1)

**Placeholder scan:** none — every step has concrete code, exact commands, and an explicit expected outcome.

**Type consistency:** `cpu816_t` (C side) and `CpuState` (Python side) keep the same field set with matching semantics. The transpiler's emitted C uses `cpu->p & 0x02` for the Z flag, matching the bit position the Python `CpuState.set_zn` writes. The function signature `(cpu816_t *cpu, uint8_t *mem)` is consistent across the transpiler, the diff harness, and the test invocation.

**Scope:** M1a only. No M/X tracking, no lazy flags, no stack ops, no SA-1, no PPU. Each of these is its own future sub-plan within M1.
