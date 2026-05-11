# M1d M/X Width Tracking Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the transpiler emit native-width 8- or 16-bit C for every M-/X-sensitive opcode by statically tracking M/X bits per routine; ship a real disassembled routine that exercises a mid-flight `REP`/`SEP` width transition.

**Architecture:** A new pure-Python pass (`tools/refsim/widths.py`) performs forward dataflow over a parsed routine, tagging every reachable instruction with its proven `(a_width, x_width)`. The refsim and the transpiler both consume the tags. Conflicts or non-const REP/SEP raise `UnprovableWidthsError`; the transpiler catches it and falls back to skipping the routine while keeping the M0 boot alias alive.

**Tech Stack:** Python 3 (refsim, transpiler, tests via pytest), C99 (emitted code + diff harness, compiled with host gcc).

**Spec:** `docs/superpowers/specs/2026-05-11-m1d-mx-width-tracking-design.md`

**Cumulative test target:** 73 tests today → ~120+ tests after this milestone.

---

## Task Order Rationale

Tasks 1–4 are pure Python, no C compilation, fastest feedback. Task 5 wires width tags into the refsim — needed before any 16-bit code can run for diff comparison. Tasks 6–8 modify the transpiler. Task 9 is a one-shot migration so existing diff fixtures keep passing under the new "directive required" rule. Tasks 10–11 are the new diff cases. Task 12 tags the milestone.

Each task is self-contained and ends with a green pytest run + commit.

---

## File Structure

### New files

| Path | Responsibility |
|---|---|
| `tools/refsim/widths.py` | Width dataflow analyzer; `UnprovableWidthsError`; `analyze(routine)` |
| `tools/tests/test_widths.py` | Analyzer unit tests (Python only, no C) |
| `include/cpu/cpu816_widths.h` | C macros `LOAD16`/`STORE16` for the emitter |

### Modified files

| Path | Reason |
|---|---|
| `tools/refsim/decoder.py` | New mnemonics, REP/SEP, `.A8/.A16/.X8/.X16` directive, mutable `Instruction`, `Routine` return type |
| `tools/refsim/cpu.py` | New 8-bit opcode handlers; width-aware execution for sensitive opcodes; live-`P` fallback for un-tagged insns |
| `tools/transpile_65c816.py` | New 8-bit opcode emission; analyzer integration; 16-bit forms; `UnprovableWidthsError` skip-and-stub |
| `tools/diff_harness/runner.c` | None planned. Will revisit only if 16-bit pushes need a runtime change. |
| `tools/tests/test_decoder.py` | Coverage for new mnemonics + directives |
| `tools/tests/test_refsim_cpu.py` | Per-opcode tests for new handlers (8- and 16-bit) |
| `tools/tests/test_transpile_65c816.py` | Per-opcode emission shape checks |
| `tools/tests/test_diff_transpile_vs_ref.py` | Migrate existing fixtures to `.A8 .X8`; add 16-bit cases; add real routine |

---

## Task 1: Decoder — new mnemonics, REP/SEP, entry directives

**Files:**
- Modify: `tools/refsim/decoder.py`
- Test: `tools/tests/test_decoder.py`

The decoder is text-driven and currently rejects any unsupported mnemonic with `DecodeError`. We need to widen the supported set, recognize the four width directives at the routine head, and surface them on the returned routine.

### Sub-task 1.1: Failing test for new opcode acceptance

- [ ] **Step 1.1.1: Add tests for the new mnemonics**

Append to `tools/tests/test_decoder.py`:

```python
import pytest
import textwrap
from pathlib import Path

from tools.refsim.decoder import (
    AddrMode, DecodeError, Instruction, decode_routine_with_labels,
)


def _write(tmp_path: Path, body: str) -> Path:
    p = tmp_path / "t.asm"
    p.write_text(textwrap.dedent(body).lstrip())
    return p


@pytest.mark.parametrize("mnemonic,addr_mode,operand_text,expect_mode,expect_operand", [
    ("STZ", "DP",      "$10",       AddrMode.DP,    0x10),
    ("STZ", "ABS",     "$1234",     AddrMode.ABS,   0x1234),
    ("CMP", "IMM",     "#$05",      AddrMode.IMM,   0x05),
    ("CMP", "DP",      "$20",       AddrMode.DP,    0x20),
    ("CPX", "IMM",     "#$FF",      AddrMode.IMM,   0xFF),
    ("CPY", "IMM",     "#$01",      AddrMode.IMM,   0x01),
    ("ASL", "IMPLIED", "",          AddrMode.IMPLIED, None),
    ("LSR", "IMPLIED", "",          AddrMode.IMPLIED, None),
    ("ASL", "DP",      "$30",       AddrMode.DP,    0x30),
    ("REP", "IMM",     "#$30",      AddrMode.IMM,   0x30),
    ("SEP", "IMM",     "#$20",      AddrMode.IMM,   0x20),
])
def test_decoder_accepts_new_opcodes(tmp_path, mnemonic, addr_mode, operand_text,
                                      expect_mode, expect_operand):
    suffix = ""
    if expect_mode is AddrMode.DP:    suffix = ".b "
    elif expect_mode is AddrMode.ABS: suffix = ".w "
    elif expect_mode is AddrMode.IMM: suffix = ".b "
    line = f"    {mnemonic}{suffix}{operand_text}".rstrip() if operand_text else f"    {mnemonic}"
    src = _write(tmp_path, f"""
        ENTRY:
        {line}
            RTS
    """)
    insns, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is expect_mode
    assert insns[0].operand == expect_operand


@pytest.mark.parametrize("mnemonic", ["BCC", "BCS", "BPL", "BMI"])
def test_decoder_accepts_new_branches(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            {mnemonic}.b TARGET
        TARGET:
            RTS
    """)
    insns, labels = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.LABEL
    assert insns[0].operand == "TARGET"
    assert labels["TARGET"] == 1


@pytest.mark.parametrize("mnemonic", ["CLC", "SEC"])
def test_decoder_accepts_flag_only_opcodes(tmp_path, mnemonic):
    src = _write(tmp_path, f"""
        ENTRY:
            {mnemonic}
            RTS
    """)
    insns, _ = decode_routine_with_labels(src, "ENTRY")
    assert insns[0].opcode == mnemonic
    assert insns[0].mode is AddrMode.IMPLIED
```

- [ ] **Step 1.1.2: Run the tests; expect failure**

Run: `pytest tools/tests/test_decoder.py -k 'new_opcodes or new_branches or flag_only' -v`

Expected: every parametrized case fails with `DecodeError: unsupported opcode: ...`.

### Sub-task 1.2: Implement decoder support for new opcodes

- [ ] **Step 1.2.1: Add new mnemonics to the supported set**

In `tools/refsim/decoder.py`, replace the `_SUPPORTED`, `_BRANCHES`, and `_IMPLIED_OPS` constants:

```python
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
```

- [ ] **Step 1.2.2: Run the new opcode tests**

Run: `pytest tools/tests/test_decoder.py -k 'new_opcodes or new_branches or flag_only' -v`

Expected: PASS for all cases. The existing parser already handles `.b`/`.w` and immediate / DP / ABS / LABEL forms — the only gating was `_SUPPORTED`. ASL/LSR with no operand fall through to the `IMPLIED` branch.

- [ ] **Step 1.2.3: Run the full decoder test file**

Run: `pytest tools/tests/test_decoder.py -v`

Expected: PASS. Confirms no regression in M1a–M1c parsing.

- [ ] **Step 1.2.4: Commit**

```bash
git add tools/refsim/decoder.py tools/tests/test_decoder.py
git commit -m "feat(refsim): decoder accepts M1d helper opcodes + REP/SEP"
```

### Sub-task 1.3: Failing test for entry directives

- [ ] **Step 1.3.1: Add tests for `.A8` / `.A16` / `.X8` / `.X16`**

Append to `tools/tests/test_decoder.py`:

```python
def test_decoder_captures_entry_a8_x8(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTS
    """)
    routine = decode_routine_with_labels(src, "ENTRY")
    # New return shape: 3-tuple (insns, labels, entry_state).
    insns, labels, entry = routine
    assert entry == {"a": 8, "x": 8}
    assert insns[0].opcode == "RTS"


def test_decoder_captures_entry_a16_x16(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A16
            .X16
            RTS
    """)
    insns, labels, entry = decode_routine_with_labels(src, "ENTRY")
    assert entry == {"a": 16, "x": 16}


def test_decoder_partial_entry_returns_none_for_missing(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            .A16
            RTS
    """)
    insns, labels, entry = decode_routine_with_labels(src, "ENTRY")
    assert entry == {"a": 16, "x": None}


def test_decoder_no_entry_directives_returns_none_pair(tmp_path):
    src = _write(tmp_path, """
        ENTRY:
            RTS
    """)
    insns, labels, entry = decode_routine_with_labels(src, "ENTRY")
    assert entry == {"a": None, "x": None}
```

- [ ] **Step 1.3.2: Run the tests; expect failure**

Run: `pytest tools/tests/test_decoder.py -k 'entry_a8_x8 or entry_a16 or partial_entry or no_entry' -v`

Expected: FAIL — either `DecodeError` on `.A8` parsing or `ValueError: too many values to unpack` because `decode_routine_with_labels` currently returns a 2-tuple.

### Sub-task 1.4: Implement entry-directive parsing

The directives must (a) be recognized as syntactically valid (not raise `DecodeError`), (b) only be honored when they appear before the first instruction, and (c) be returned as part of the routine's metadata.

- [ ] **Step 1.4.1: Add directive regex and update return shape**

In `tools/refsim/decoder.py`, near the other regexes:

```python
_DIRECTIVE_RE = re.compile(r"^\s+\.(A8|A16|X8|X16)\s*$")
```

Change `_decode_with_labels` to also collect entry state. Replace the function with:

```python
def _decode_with_labels(
    lines: Iterable[str], start_label: str
) -> tuple[list[Instruction], dict[str, int], dict[str, int | None]]:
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
        d = _DIRECTIVE_RE.match(line)
        if d:
            if seen_first_insn:
                # Mid-routine directive: ignored. Only routine-head ones count.
                continue
            tag = d.group(1)
            if tag == "A8":   entry["a"] = 8
            elif tag == "A16": entry["a"] = 16
            elif tag == "X8":  entry["x"] = 8
            elif tag == "X16": entry["x"] = 16
            continue
        insn = _parse_insn(line)
        if insn is None:
            raise DecodeError(f"could not parse: {line!r}")
        insns.append(insn)
        seen_first_insn = True
        if insn.opcode == "RTS":
            break
    if not saw_any:
        raise DecodeError(f"label {start_label!r} not found")
    return insns, labels, entry
```

- [ ] **Step 1.4.2: Update the public 2-tuple wrapper to a 3-tuple**

Replace `decode_routine_with_labels`'s docstring/signature in the same file:

```python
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
```

And update `decode_routine` (the 1-tuple convenience wrapper):

```python
def decode_routine(path: Path, start_label: str) -> list[Instruction]:
    """Return only the instruction body; for callers that don't need labels."""
    insns, _, _ = decode_routine_with_labels(path, start_label)
    return insns
```

- [ ] **Step 1.4.3: Run the entry-directive tests**

Run: `pytest tools/tests/test_decoder.py -k 'entry_a8 or entry_a16 or partial_entry or no_entry' -v`

Expected: PASS.

- [ ] **Step 1.4.4: Run the full test suite to find broken callers**

Run: `pytest tools/tests/ -v`

Expected: FAILURES in `test_diff_transpile_vs_ref.py` and `test_transpile_65c816.py` and `test_refsim_cpu.py` wherever `decode_routine_with_labels` is unpacked as a 2-tuple. Note the failing call sites — we'll fix them in step 1.4.5.

- [ ] **Step 1.4.5: Update existing callers to ignore the new entry tuple element**

In `tools/transpile_65c816.py`, find the call inside `emit_routine`:

```python
insns, internal_labels = decode_routine_with_labels(asm_path, label)
```

Replace with:

```python
insns, internal_labels, _entry = decode_routine_with_labels(asm_path, label)
```

In `tools/tests/test_diff_transpile_vs_ref.py`, in `_run_reference`:

```python
insns, labels = decode_routine_with_labels(asm_path, entry)
```

Replace with:

```python
insns, labels, _entry = decode_routine_with_labels(asm_path, entry)
```

Grep for any other call sites:

```bash
grep -rn 'decode_routine_with_labels' tools/
```

Update each to unpack 3 values. The trailing `_entry` is intentionally unused at the call site (the width analyzer will be wired in later tasks).

- [ ] **Step 1.4.6: Re-run the full test suite**

Run: `pytest tools/tests/ -v`

Expected: PASS.

- [ ] **Step 1.4.7: Commit**

```bash
git add tools/refsim/decoder.py tools/transpile_65c816.py tools/tests/
git commit -m "feat(refsim): decoder captures .A8/.A16/.X8/.X16 entry directives"
```

---

## Task 2: Make `Instruction` mutable; add width fields

**Files:**
- Modify: `tools/refsim/decoder.py`
- Test: covered transitively by later tasks; no new tests here.

The width analyzer needs to mutate parsed instructions in place. `Instruction` is currently `frozen=True`; the cheapest fix is to drop the freeze and add two optional fields.

- [ ] **Step 2.1: Drop `frozen` and add width fields**

In `tools/refsim/decoder.py`, replace the `Instruction` dataclass:

```python
@dataclass
class Instruction:
    opcode: str
    mode: AddrMode
    operand: object  # int for IMM/DP/ABS, str for LABEL, None for IMPLIED
    a_width: int | None = None  # 8 or 16; None = width-insensitive or untagged
    x_width: int | None = None  # 8 or 16; None = width-insensitive or untagged
```

- [ ] **Step 2.2: Run the full test suite**

Run: `pytest tools/tests/ -v`

Expected: PASS. `frozen=True` was not load-bearing — no existing code relied on hashability or immutability of `Instruction`.

- [ ] **Step 2.3: Commit**

```bash
git add tools/refsim/decoder.py
git commit -m "refactor(refsim): Instruction is mutable; gains a_width/x_width fields"
```

---

## Task 3: Refsim — 8-bit handlers for new opcodes (no width branching yet)

**Files:**
- Modify: `tools/refsim/cpu.py`
- Test: `tools/tests/test_refsim_cpu.py`

Add 8-bit semantics for STZ, CMP/CPX/CPY, CLC/SEC, BCC/BCS/BPL/BMI, ASL/LSR, REP/SEP. No width tags are involved yet — these are straight 8-bit-mode handlers that will get a width branch in Task 5.

### Sub-task 3.1: Failing tests for new opcodes (8-bit)

- [ ] **Step 3.1.1: Add tests in `test_refsim_cpu.py`**

Append (the existing test file already imports `CpuState`, `Memory`, `Instruction`, `AddrMode`, `execute`, `run`; reuse those):

```python
def _make_cpu(p=0x34):
    cpu = CpuState()
    cpu.p = p
    return cpu


def _exec_one(insn, cpu, mem=None, labels=None):
    """Execute one instruction; convenience for the cumulative test style."""
    mem = mem or Memory()
    labels = labels or {}
    execute(insn, cpu, mem, labels)
    return cpu, mem


# --- STZ ---
def test_refsim_stz_dp_writes_zero():
    cpu = _make_cpu()
    mem = Memory(); mem.write8(0x10, 0xAB)
    _exec_one(Instruction("STZ", AddrMode.DP, 0x10), cpu, mem)
    assert mem.read8(0x10) == 0


def test_refsim_stz_abs_writes_zero():
    cpu = _make_cpu()
    mem = Memory(); mem.write8(0x1234, 0xFF)
    _exec_one(Instruction("STZ", AddrMode.ABS, 0x1234), cpu, mem)
    assert mem.read8(0x1234) == 0


# --- CMP / CPX / CPY (8-bit) ---
@pytest.mark.parametrize("a,op,exp_z,exp_n,exp_c", [
    (0x10, 0x10, True,  False, True),    # equal
    (0x10, 0x05, False, False, True),    # a > op
    (0x05, 0x10, False, True,  False),   # a < op (borrow → C clear, result negative)
    (0x80, 0x01, False, True,  True),    # large vs small (sign cross-up)
])
def test_refsim_cmp_imm_sets_flags(a, op, exp_z, exp_n, exp_c):
    cpu = _make_cpu()
    cpu.a = a
    _exec_one(Instruction("CMP", AddrMode.IMM, op), cpu)
    assert cpu.flag_z is exp_z
    assert cpu.flag_n is exp_n
    assert cpu.flag_c is exp_c
    assert cpu.a == a   # CMP must not modify A


def test_refsim_cpx_imm_sets_flags():
    cpu = _make_cpu()
    cpu.x = 0x42
    _exec_one(Instruction("CPX", AddrMode.IMM, 0x42), cpu)
    assert cpu.flag_z is True and cpu.flag_c is True


def test_refsim_cpy_imm_sets_flags():
    cpu = _make_cpu()
    cpu.y = 0x10
    _exec_one(Instruction("CPY", AddrMode.IMM, 0x20), cpu)
    assert cpu.flag_z is False and cpu.flag_c is False


# --- CLC / SEC ---
def test_refsim_clc_clears_carry():
    cpu = _make_cpu(p=0x35)   # C=1
    _exec_one(Instruction("CLC", AddrMode.IMPLIED, None), cpu)
    assert cpu.flag_c is False


def test_refsim_sec_sets_carry():
    cpu = _make_cpu(p=0x34)   # C=0
    _exec_one(Instruction("SEC", AddrMode.IMPLIED, None), cpu)
    assert cpu.flag_c is True


# --- BCC / BCS / BPL / BMI ---
@pytest.mark.parametrize("opcode,p_in,should_branch", [
    ("BCC", 0x34, True),    # C=0
    ("BCC", 0x35, False),
    ("BCS", 0x35, True),    # C=1
    ("BCS", 0x34, False),
    ("BPL", 0x34, True),    # N=0
    ("BPL", 0xB4, False),
    ("BMI", 0xB4, True),    # N=1
    ("BMI", 0x34, False),
])
def test_refsim_new_branches(opcode, p_in, should_branch):
    cpu = _make_cpu(p=p_in)
    insn = Instruction(opcode, AddrMode.LABEL, "TGT")
    new_pc = execute(insn, cpu, Memory(), {"TGT": 42})
    if should_branch:
        assert new_pc == 42
    else:
        assert new_pc is None


# --- ASL / LSR (8-bit, accumulator) ---
@pytest.mark.parametrize("a_in,exp_a,exp_c", [
    (0x01, 0x02, False),
    (0x80, 0x00, True),    # carry out, A becomes zero (also Z=1)
    (0xFF, 0xFE, True),
])
def test_refsim_asl_a_8bit(a_in, exp_a, exp_c):
    cpu = _make_cpu()
    cpu.a = a_in
    _exec_one(Instruction("ASL", AddrMode.IMPLIED, None), cpu)
    assert cpu.a & 0xFF == exp_a
    assert cpu.flag_c is exp_c


@pytest.mark.parametrize("a_in,exp_a,exp_c", [
    (0x02, 0x01, False),
    (0x01, 0x00, True),    # carry out
    (0xFF, 0x7F, True),
])
def test_refsim_lsr_a_8bit(a_in, exp_a, exp_c):
    cpu = _make_cpu()
    cpu.a = a_in
    _exec_one(Instruction("LSR", AddrMode.IMPLIED, None), cpu)
    assert cpu.a & 0xFF == exp_a
    assert cpu.flag_c is exp_c


# --- REP / SEP ---
def test_refsim_rep_clears_status_bits():
    cpu = _make_cpu(p=0x34)   # M=1, X=1
    _exec_one(Instruction("REP", AddrMode.IMM, 0x30), cpu)
    assert cpu.p & 0x30 == 0   # both M and X cleared


def test_refsim_sep_sets_status_bits():
    cpu = _make_cpu(p=0x04)   # nothing set besides I
    _exec_one(Instruction("SEP", AddrMode.IMM, 0x20), cpu)
    assert cpu.p & 0x20 == 0x20
```

- [ ] **Step 3.1.2: Run the new tests; expect failure**

Run: `pytest tools/tests/test_refsim_cpu.py -k 'stz or cmp or cpx or cpy or clc_clears or sec_sets or new_branches or asl_a_8bit or lsr_a_8bit or rep_clears or sep_sets' -v`

Expected: every case raises `RuntimeError("unhandled opcode ...")`.

### Sub-task 3.2: Implement the new 8-bit handlers

- [ ] **Step 3.2.1: Add CMP helper**

Insert into `tools/refsim/cpu.py` after `_sbc8`:

```python
def _cmp(cpu: "CpuState", lhs: int, rhs: int, width: int) -> None:
    """Compare lhs vs rhs at *width* bits; sets N, Z, C; lhs unchanged."""
    mask = (1 << width) - 1
    a = lhs & mask
    b = rhs & mask
    diff = (a - b) & mask
    cpu._set_flag(FLAG_C, a >= b)
    cpu.set_zn(diff, width)
```

- [ ] **Step 3.2.2: Add the new opcode branches in `execute()`**

Append to the body of `execute()` (before the final `raise RuntimeError(f"unhandled opcode {op}")`):

```python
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
```

- [ ] **Step 3.2.3: Run the new tests**

Run: `pytest tools/tests/test_refsim_cpu.py -k 'stz or cmp or cpx or cpy or clc_clears or sec_sets or new_branches or asl_a_8bit or lsr_a_8bit or rep_clears or sep_sets' -v`

Expected: PASS.

- [ ] **Step 3.2.4: Run the full refsim test file**

Run: `pytest tools/tests/test_refsim_cpu.py -v`

Expected: PASS. No regressions in M1a–M1c handlers.

- [ ] **Step 3.2.5: Commit**

```bash
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): 8-bit handlers for STZ/CMP/CPX/CPY/CLC/SEC/BCC/BCS/BPL/BMI/ASL/LSR/REP/SEP"
```

---

## Task 4: Width analyzer module

**Files:**
- Create: `tools/refsim/widths.py`
- Create: `tools/tests/test_widths.py`

Pure-Python dataflow pass. No C compilation. This is the largest single piece of new code in the milestone.

### Sub-task 4.1: Write failing tests

- [ ] **Step 4.1.1: Create `tools/tests/test_widths.py`**

```python
"""Unit tests for the M/X width dataflow analyzer."""
from __future__ import annotations

import textwrap
from pathlib import Path

import pytest

from tools.refsim.decoder import decode_routine_with_labels
from tools.refsim.widths import analyze, UnprovableWidthsError


def _decode(tmp_path: Path, body: str):
    p = tmp_path / "t.asm"
    p.write_text(textwrap.dedent(body).lstrip())
    return decode_routine_with_labels(p, "ENTRY")


def test_widths_linear_a8(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$05
            STA.b $10
            RTS
    """)
    analyze(insns, labels, entry)
    assert all(i.a_width == 8 and i.x_width == 8 for i in insns)


def test_widths_rep_flips_a_to_16(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$05
            REP.b #$20
            LDA.b #$00
            RTS
    """)
    analyze(insns, labels, entry)
    # Indices: 0 LDA(8), 1 REP(8), 2 LDA(16), 3 RTS(16)
    assert insns[0].a_width == 8
    assert insns[1].a_width == 8   # REP itself runs *before* the flip in our model
    assert insns[2].a_width == 16
    assert insns[3].a_width == 16


def test_widths_sep_flips_a_to_8(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A16
            .X16
            LDA.w #$1234
            SEP.b #$20
            LDA.b #$05
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 16
    assert insns[2].a_width == 8


def test_widths_branch_join_consistent(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$00
            BEQ.b TGT
            LDA.b #$01
        TGT:
            STA.b $10
            RTS
    """)
    analyze(insns, labels, entry)
    # Every reachable insn has a_width=8.
    for ins in insns:
        assert ins.a_width == 8


def test_widths_branch_join_conflicting_raises(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            LDA.b #$00
            BEQ.b TGT
            REP.b #$20
        TGT:
            STA.b $10
            RTS
    """)
    with pytest.raises(UnprovableWidthsError, match="TGT"):
        analyze(insns, labels, entry)


def test_widths_missing_directive_raises(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            LDA.b #$05
            RTS
    """)
    with pytest.raises(UnprovableWidthsError, match="entry"):
        analyze(insns, labels, entry)


def test_widths_partial_directive_raises(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            LDA.b #$05
            RTS
    """)
    with pytest.raises(UnprovableWidthsError, match="entry"):
        analyze(insns, labels, entry)


def test_widths_rep_30_flips_both(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            REP.b #$30
            LDA.b #$00
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[1].a_width == 16
    assert insns[1].x_width == 16


def test_widths_sep_with_carry_bit_ignored(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A16
            .X16
            SEP.b #$11
            LDA.w #$0000
            RTS
    """)
    analyze(insns, labels, entry)
    # Only X bit (0x10) was set; A unchanged. Carry bit (0x01) ignored.
    assert insns[1].a_width == 16
    assert insns[1].x_width == 8


def test_widths_unreachable_after_rts_left_untagged(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            RTS
    """)
    # The decoder stops at RTS so this is implicitly satisfied; for completeness
    # we directly check that the analyzer doesn't fail and tags the RTS.
    analyze(insns, labels, entry)
    assert insns[0].a_width == 8


def test_widths_mixed_a16_x8_entry(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A16
            .X8
            LDA.w #$1234
            LDX.b #$05
            RTS
    """)
    analyze(insns, labels, entry)
    assert insns[0].a_width == 16
    assert insns[0].x_width == 8


def test_widths_jmp_terminates_block(tmp_path):
    insns, labels, entry = _decode(tmp_path, """
        ENTRY:
            .A8
            .X8
            JMP.w TGT
        TGT:
            LDA.b #$00
            RTS
    """)
    analyze(insns, labels, entry)
    # Instruction at TGT (index 1) should be tagged via the JMP edge.
    assert insns[1].a_width == 8
```

- [ ] **Step 4.1.2: Run the tests; expect all to fail**

Run: `pytest tools/tests/test_widths.py -v`

Expected: every test fails with `ModuleNotFoundError: No module named 'tools.refsim.widths'`.

### Sub-task 4.2: Implement the analyzer

- [ ] **Step 4.2.1: Create `tools/refsim/widths.py`**

```python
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
```

- [ ] **Step 4.2.2: Run the analyzer tests**

Run: `pytest tools/tests/test_widths.py -v`

Expected: PASS for all 12 cases.

- [ ] **Step 4.2.3: Run the full test suite**

Run: `pytest tools/tests/ -v`

Expected: PASS. No regressions; analyzer isn't wired into anything yet.

- [ ] **Step 4.2.4: Commit**

```bash
git add tools/refsim/widths.py tools/tests/test_widths.py
git commit -m "feat(refsim): width dataflow analyzer + tests"
```

---

## Task 5: Refsim — width-aware execution

**Files:**
- Modify: `tools/refsim/cpu.py`
- Test: `tools/tests/test_refsim_cpu.py`

Each M-/X-sensitive handler reads `insn.a_width` (or `insn.x_width`); if the tag is `None`, fall back to the live `P` register. This keeps existing per-opcode tests (which construct Instructions directly) unchanged.

### Sub-task 5.1: Width helpers

- [ ] **Step 5.1.1: Add width-resolution helpers**

In `tools/refsim/cpu.py`, after the `_cmp` helper, add:

```python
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
    ea = _effective_addr(insn, cpu)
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
        if target == "x": cpu.x = (cpu.x & 0xFF00) | val
        else:             cpu.y = (cpu.y & 0xFF00) | val
    else:
        if target == "x": cpu.x = val
        else:             cpu.y = val


def _write_mem(mem: Memory, addr: int, value: int, width: int) -> None:
    mem.write8(addr, value & 0xFF)
    if width == 16:
        mem.write8(addr + 1, (value >> 8) & 0xFF)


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
```

- [ ] **Step 5.1.2: Update `_effective_addr` to honour x_width**

Replace the function so DP,X / ABS,X / ABS,Y use the full-width index when the analyzer says X/Y is 16-bit:

```python
def _effective_addr(insn: Instruction, cpu: "CpuState") -> int:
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
        return (cpu.db << 16) | ((insn.operand + x_off) & 0xFFFF)
    if insn.mode is AddrMode.ABS_Y:
        return (cpu.db << 16) | ((insn.operand + y_off) & 0xFFFF)
    raise RuntimeError(f"effective addr undefined for {insn}")
```

### Sub-task 5.2: Failing tests for 16-bit semantics

- [ ] **Step 5.2.1: Add 16-bit unit tests**

Append to `test_refsim_cpu.py`:

```python
def _make_a16_x16():
    cpu = CpuState()
    cpu.p = 0x04   # I=1, M=0, X=0  (16-bit A and X)
    return cpu


def _tag(insn, *, a=None, x=None):
    insn.a_width = a
    insn.x_width = x
    return insn


def test_refsim_lda_imm_16bit_via_tag():
    cpu = _make_a16_x16()
    ins = _tag(Instruction("LDA", AddrMode.IMM, 0x1234), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x1234


def test_refsim_lda_dp_16bit_via_tag():
    cpu = _make_a16_x16()
    mem = Memory(); mem.write8(0x10, 0x34); mem.write8(0x11, 0x12)
    ins = _tag(Instruction("LDA", AddrMode.DP, 0x10), a=16)
    _exec_one(ins, cpu, mem)
    assert cpu.a == 0x1234


def test_refsim_sta_dp_16bit_writes_two_bytes():
    cpu = _make_a16_x16(); cpu.a = 0xBEEF
    mem = Memory()
    ins = _tag(Instruction("STA", AddrMode.DP, 0x20), a=16)
    _exec_one(ins, cpu, mem)
    assert mem.read8(0x20) == 0xEF
    assert mem.read8(0x21) == 0xBE


def test_refsim_inc_a_16bit():
    cpu = _make_a16_x16(); cpu.a = 0x00FF
    ins = _tag(Instruction("INC", AddrMode.IMPLIED, None), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0100   # no truncation to 8-bit


def test_refsim_adc_imm_16bit_carries_correctly():
    cpu = _make_a16_x16(); cpu.a = 0x00FF
    ins = _tag(Instruction("ADC", AddrMode.IMM, 0x0001), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0100
    assert cpu.flag_c is False


def test_refsim_adc_imm_16bit_overflow_to_carry():
    cpu = _make_a16_x16(); cpu.a = 0xFFFF
    ins = _tag(Instruction("ADC", AddrMode.IMM, 0x0001), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0000
    assert cpu.flag_c is True


def test_refsim_cmp_imm_16bit():
    cpu = _make_a16_x16(); cpu.a = 0x1234
    ins = _tag(Instruction("CMP", AddrMode.IMM, 0x1234), a=16)
    _exec_one(ins, cpu)
    assert cpu.flag_z is True and cpu.flag_c is True
    assert cpu.a == 0x1234   # unchanged


def test_refsim_asl_a_16bit_carries_msb():
    cpu = _make_a16_x16(); cpu.a = 0x8000
    ins = _tag(Instruction("ASL", AddrMode.IMPLIED, None), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0000
    assert cpu.flag_c is True


def test_refsim_lsr_a_16bit_carries_lsb():
    cpu = _make_a16_x16(); cpu.a = 0x0001
    ins = _tag(Instruction("LSR", AddrMode.IMPLIED, None), a=16)
    _exec_one(ins, cpu)
    assert cpu.a == 0x0000
    assert cpu.flag_c is True


def test_refsim_pha_pla_16bit_round_trip():
    cpu = _make_a16_x16(); cpu.a = 0xCAFE
    mem = Memory()
    push = _tag(Instruction("PHA", AddrMode.IMPLIED, None), a=16)
    pull = _tag(Instruction("PLA", AddrMode.IMPLIED, None), a=16)
    _exec_one(push, cpu, mem)
    cpu.a = 0   # clobber to prove pull restores
    _exec_one(pull, cpu, mem)
    assert cpu.a == 0xCAFE


def test_refsim_stz_16bit_writes_two_zero_bytes():
    cpu = _make_a16_x16()
    mem = Memory(); mem.write8(0x10, 0xFF); mem.write8(0x11, 0xFF)
    ins = _tag(Instruction("STZ", AddrMode.DP, 0x10), a=16)
    _exec_one(ins, cpu, mem)
    assert mem.read8(0x10) == 0
    assert mem.read8(0x11) == 0


def test_refsim_indexed_dpx_with_16bit_x():
    cpu = _make_a16_x16(); cpu.x = 0x0100
    mem = Memory(); mem.write8(0x0102, 0x42)
    # DP=0x00, operand=0x02; with X=0x100 (16-bit), EA = 0+2+0x100 = 0x102.
    ins = _tag(Instruction("LDA", AddrMode.DP_X, 0x02), a=16, x=16)
    # Memory now needs two bytes for 16-bit LDA: 0x0102 and 0x0103.
    mem.write8(0x0103, 0x00)
    _exec_one(ins, cpu, mem)
    assert cpu.a == 0x0042
```

- [ ] **Step 5.2.2: Run the new tests; expect failure**

Run: `pytest tools/tests/test_refsim_cpu.py -k '16bit' -v`

Expected: failures — handlers still hard-code 8-bit reads/writes.

### Sub-task 5.3: Wire width-aware paths into existing handlers

- [ ] **Step 5.3.1: Replace existing M-sensitive handlers in `execute()`**

In `tools/refsim/cpu.py`, **replace** the LDA, LDX, STA, STX, INC, DEC, ADC, SBC, AND, ORA, EOR, PHA, PLA blocks (the M1a–M1b code) with:

```python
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
        _write_mem(mem, _effective_addr(insn, cpu), cpu.a, w)
        return None

    if op == "STX":
        w = _x_width(insn, cpu)
        _write_mem(mem, _effective_addr(insn, cpu), cpu.x, w)
        return None

    if op == "INC":
        w = _a_width(insn, cpu)
        if insn.mode is AddrMode.IMPLIED:
            mask = (1 << w) - 1
            v = ((cpu.a & mask) + 1) & mask
            _write_a(cpu, v, w)
            cpu.set_zn(v, w)
        else:
            ea = _effective_addr(insn, cpu)
            cur = mem.read8(ea) if w == 8 else (mem.read8(ea) | (mem.read8(ea + 1) << 8))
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
            ea = _effective_addr(insn, cpu)
            cur = mem.read8(ea) if w == 8 else (mem.read8(ea) | (mem.read8(ea + 1) << 8))
            mask = (1 << w) - 1
            v = (cur - 1) & mask
            _write_mem(mem, ea, v, w)
            cpu.set_zn(v, w)
        return None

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
```

The PHP/PLP handlers don't change — they push the literal `P` byte regardless of M/X.

Also delete the now-unused `_adc8` and `_sbc8` helpers (the new `_adc` / `_sbc` cover both widths). Update the only remaining caller (the SBC operand-flip note in step 3.2.1's CMP block — none, since `_cmp` doesn't call the old helpers).

- [ ] **Step 5.3.2: Update STZ/CMP/CPX/CPY/ASL/LSR to honour width tags**

**Replace** the STZ, CMP, CPX, CPY, ASL, LSR blocks added in Task 3 with:

```python
    if op == "STZ":
        w = _a_width(insn, cpu)
        _write_mem(mem, _effective_addr(insn, cpu), 0, w)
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
            ea = _effective_addr(insn, cpu)
            v = mem.read8(ea) if w == 8 else (mem.read8(ea) | (mem.read8(ea + 1) << 8))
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
            ea = _effective_addr(insn, cpu)
            v = mem.read8(ea) if w == 8 else (mem.read8(ea) | (mem.read8(ea + 1) << 8))
            r = v >> 1
            cpu._set_flag(FLAG_C, bool(v & 0x01))
            _write_mem(mem, ea, r, w)
            cpu.set_zn(r, w)
        return None
```

- [ ] **Step 5.3.3: Run the new 16-bit tests**

Run: `pytest tools/tests/test_refsim_cpu.py -k '16bit' -v`

Expected: PASS.

- [ ] **Step 5.3.4: Run the full refsim test file**

Run: `pytest tools/tests/test_refsim_cpu.py -v`

Expected: PASS for everything. The live-`P` fallback ensures every existing 8-bit hand-constructed test keeps working — those tests set `cpu.p` directly with `M=1`, and the new code's `_a_width(insn, cpu)` returns 8 for un-tagged insns under that `P`.

- [ ] **Step 5.3.5: Run the entire test suite**

Run: `pytest tools/tests/ -v`

Expected: PASS. (The transpiler diff tests still emit only the existing 8-bit C; they don't depend on width tags yet.)

- [ ] **Step 5.3.6: Commit**

```bash
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): width-aware execution for M-/X-sensitive opcodes"
```

---

## Task 6: Transpiler — emit new 8-bit opcodes (no width branching yet)

**Files:**
- Modify: `tools/transpile_65c816.py`
- Test: `tools/tests/test_transpile_65c816.py`

### Sub-task 6.1: Failing tests for new opcode emission

- [ ] **Step 6.1.1: Add tests in `test_transpile_65c816.py`**

Append:

```python
import textwrap
from pathlib import Path

from tools.transpile_65c816 import emit_routine


def _emit(tmp_path: Path, body: str) -> str:
    src = tmp_path / "t.asm"
    src.write_text(textwrap.dedent(body).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    c_path, _ = emit_routine(src, "ENTRY", out)
    return c_path.read_text()


def test_emit_stz_dp(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            STZ.b $10
            RTS
    """)
    assert "mem[((cpu->dp + 0x10) & 0xFFFF)] = 0;" in c


def test_emit_cmp_imm(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            CMP.b #$05
            RTS
    """)
    # Spot-check: emitted C should compare A to 0x05 and set N/Z/C.
    assert "0x01" in c   # carry bit
    assert "0x05" in c
    assert "cpu->a" in c.lower() or "cpu->A" in c


def test_emit_clc_sec(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            CLC
            SEC
            RTS
    """)
    assert "cpu->p &= ~0x01" in c
    assert "cpu->p |= 0x01" in c


def test_emit_branches(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            BCC.b T1
            BCS.b T2
            BPL.b T3
            BMI.b T4
        T1: T2: T3: T4:
            RTS
    """)
    # Each branch emits a goto on the appropriate flag.
    assert "if (!(cpu->p & 0x01)) goto L_T1" in c   # BCC
    assert "if (cpu->p & 0x01) goto L_T2" in c       # BCS
    assert "if (!(cpu->p & 0x80)) goto L_T3" in c    # BPL
    assert "if (cpu->p & 0x80) goto L_T4" in c       # BMI


def test_emit_asl_a(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            ASL
            RTS
    """)
    assert "cpu->a" in c.lower()


def test_emit_rep_sep(tmp_path):
    c = _emit(tmp_path, """
        ENTRY:
            .A8
            .X8
            REP.b #$30
            SEP.b #$20
            RTS
    """)
    assert "cpu->p &= ~0x30" in c
    assert "cpu->p |= 0x20" in c
```

(Note: the per-line label syntax `T1: T2: T3: T4:` is tightened in step 6.1.2 if the decoder rejects it. If it does, split each label onto its own line.)

- [ ] **Step 6.1.2: Run the tests; expect failure**

Run: `pytest tools/tests/test_transpile_65c816.py -k 'emit_stz or emit_cmp or emit_clc or emit_branches or emit_asl or emit_rep' -v`

Expected: failures with `TranspileError: unhandled opcode ...`. If `T1: T2: T3:` style stacked labels fail decoding, split them in the test source:

```
T1:
T2:
T3:
T4:
            RTS
```

### Sub-task 6.2: Implement 8-bit emission for the new opcodes

- [ ] **Step 6.2.1: Add new branches to `_emit_insn`**

In `tools/transpile_65c816.py`, append these branches inside `_emit_insn` (before the final `raise TranspileError(...)`):

```python
    # --- M1d helpers (8-bit emission only; 16-bit gating added in Task 7) ---
    if op == "STZ":
        return f"    mem[{_ea(insn)}] = 0;\n"

    if op in ("CMP", "CPX", "CPY"):
        reg = {"CMP": "cpu->a", "CPX": "cpu->x", "CPY": "cpu->y"}[op]
        v_expr = (f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM
                  else f"mem[{_ea(insn)}]")
        return (
            "    {\n"
            f"      uint8_t _a = (uint8_t)({reg});\n"
            f"      uint8_t _b = (uint8_t)({v_expr});\n"
            "      uint8_t _r = (uint8_t)(_a - _b);\n"
            "      cpu->p = (cpu->p & ~0x83)\n"   # clear N Z C
            "             | (_a >= _b ? 0x01 : 0)\n"
            "             | (_r == 0 ? 0x02 : 0)\n"
            "             | (_r & 0x80);\n"
            "    }\n"
        )

    if op == "CLC":
        return "    cpu->p &= ~0x01;\n"
    if op == "SEC":
        return "    cpu->p |= 0x01;\n"

    if op == "BCC":
        return f"    if (!(cpu->p & 0x01)) goto L_{insn.operand};\n"
    if op == "BCS":
        return f"    if (cpu->p & 0x01) goto L_{insn.operand};\n"
    if op == "BPL":
        return f"    if (!(cpu->p & 0x80)) goto L_{insn.operand};\n"
    if op == "BMI":
        return f"    if (cpu->p & 0x80) goto L_{insn.operand};\n"

    if op == "ASL":
        if insn.mode is AddrMode.IMPLIED:
            return (
                "    {\n"
                "      uint8_t _v = (uint8_t)cpu->a;\n"
                "      uint8_t _r = (uint8_t)(_v << 1);\n"
                "      cpu->p = (cpu->p & ~0x83)\n"
                "             | ((_v & 0x80) ? 0x01 : 0)\n"
                "             | (_r == 0 ? 0x02 : 0)\n"
                "             | (_r & 0x80);\n"
                "      cpu->a = (cpu->a & 0xFF00) | _r;\n"
                "    }\n"
            )
        return (
            "    {\n"
            f"      uint16_t _ea = {_ea(insn)};\n"
            "      uint8_t _v = mem[_ea];\n"
            "      uint8_t _r = (uint8_t)(_v << 1);\n"
            "      cpu->p = (cpu->p & ~0x83)\n"
            "             | ((_v & 0x80) ? 0x01 : 0)\n"
            "             | (_r == 0 ? 0x02 : 0)\n"
            "             | (_r & 0x80);\n"
            "      mem[_ea] = _r;\n"
            "    }\n"
        )
    if op == "LSR":
        if insn.mode is AddrMode.IMPLIED:
            return (
                "    {\n"
                "      uint8_t _v = (uint8_t)cpu->a;\n"
                "      uint8_t _r = (uint8_t)(_v >> 1);\n"
                "      cpu->p = (cpu->p & ~0x83)\n"
                "             | ((_v & 0x01) ? 0x01 : 0)\n"
                "             | (_r == 0 ? 0x02 : 0);\n"
                "      cpu->a = (cpu->a & 0xFF00) | _r;\n"
                "    }\n"
            )
        return (
            "    {\n"
            f"      uint16_t _ea = {_ea(insn)};\n"
            "      uint8_t _v = mem[_ea];\n"
            "      uint8_t _r = (uint8_t)(_v >> 1);\n"
            "      cpu->p = (cpu->p & ~0x83)\n"
            "             | ((_v & 0x01) ? 0x01 : 0)\n"
            "             | (_r == 0 ? 0x02 : 0);\n"
            "      mem[_ea] = _r;\n"
            "    }\n"
        )

    if op == "REP":
        return f"    cpu->p &= ~0x{insn.operand & 0xFF:02X};\n"
    if op == "SEP":
        return f"    cpu->p |= 0x{insn.operand & 0xFF:02X};\n"
```

- [ ] **Step 6.2.2: Run the new emission tests**

Run: `pytest tools/tests/test_transpile_65c816.py -k 'emit_stz or emit_cmp or emit_clc or emit_branches or emit_asl or emit_rep' -v`

Expected: PASS.

- [ ] **Step 6.2.3: Run the full transpile test file**

Run: `pytest tools/tests/test_transpile_65c816.py -v`

Expected: PASS.

- [ ] **Step 6.2.4: Commit**

```bash
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler emits 8-bit C for M1d helper opcodes + REP/SEP"
```

---

## Task 7: Width macros header + transpiler 16-bit emission

**Files:**
- Create: `include/cpu/cpu816_widths.h`
- Modify: `tools/transpile_65c816.py`
- Modify: `tools/tests/test_transpile_65c816.py` (smoke checks for 16-bit shape)

The 16-bit emission is gated on `insn.a_width == 16` / `insn.x_width == 16`. Until Task 8 wires the analyzer into `emit_routine`, all production routines still see `a_width=None` and fall through to 8-bit emission. The new code path is exercised first in Task 7 via direct unit tests, then end-to-end in Task 10.

### Sub-task 7.1: Create the macros header

- [ ] **Step 7.1.1: Write `include/cpu/cpu816_widths.h`**

```c
/* Width-aware memory access helpers for transpiled M1d code.
 *
 * 65c816 little-endian. LOAD16 reads two consecutive bytes; STORE16 writes
 * them. Both go through the existing flat byte bus so any future SA-1 / IO
 * wrappers around bus_read/bus_write apply uniformly.
 */
#ifndef SMRPG_CPU_CPU816_WIDTHS_H
#define SMRPG_CPU_CPU816_WIDTHS_H

#include <stdint.h>

#define LOAD16(mem, addr) \
    ((uint16_t)((uint16_t)(mem)[(addr)] | ((uint16_t)(mem)[(addr) + 1] << 8)))

#define STORE16(mem, addr, v)            \
    do {                                  \
        uint16_t _v16 = (uint16_t)(v);    \
        (mem)[(addr)]     = (uint8_t)_v16;        \
        (mem)[(addr) + 1] = (uint8_t)(_v16 >> 8); \
    } while (0)

#endif /* SMRPG_CPU_CPU816_WIDTHS_H */
```

### Sub-task 7.2: Failing test for 16-bit emission shape

- [ ] **Step 7.2.1: Add a unit test that pre-tags an instruction list and emits**

Append to `tools/tests/test_transpile_65c816.py`:

```python
from tools.refsim.decoder import AddrMode, Instruction
from tools.transpile_65c816 import _emit_insn


def test_emit_lda_imm_16bit_when_tagged():
    ins = Instruction("LDA", AddrMode.IMM, 0x1234, a_width=16)
    c = _emit_insn(ins)
    # Loads the literal as 16-bit.
    assert "0x1234" in c
    # Writes the full A register, not just the low byte.
    assert "cpu->a = 0x1234" in c or "cpu->a = (uint16_t)0x1234" in c


def test_emit_sta_dp_16bit_uses_store16():
    ins = Instruction("STA", AddrMode.DP, 0x10, a_width=16)
    c = _emit_insn(ins)
    assert "STORE16" in c


def test_emit_lda_dp_16bit_uses_load16():
    ins = Instruction("LDA", AddrMode.DP, 0x10, a_width=16)
    c = _emit_insn(ins)
    assert "LOAD16" in c


def test_emit_inc_a_16bit():
    ins = Instruction("INC", AddrMode.IMPLIED, None, a_width=16)
    c = _emit_insn(ins)
    # 16-bit INC should not mask down to 8 bits.
    assert "0xFFFF" in c
```

- [ ] **Step 7.2.2: Run the tests; expect failure**

Run: `pytest tools/tests/test_transpile_65c816.py -k 'lda_imm_16bit or sta_dp_16bit or lda_dp_16bit or inc_a_16bit' -v`

Expected: failure — emitter ignores `a_width` and still emits 8-bit shape.

### Sub-task 7.3: Add 16-bit emission paths

- [ ] **Step 7.3.1: Add a `_set_zn16` Python helper for emitter shape**

Insert in `tools/transpile_65c816.py`, near `_set_zn8`:

```python
def _set_zn16(value_expr: str) -> str:
    """Inline C that updates Z and N flags based on a 16-bit value."""
    return (
        f"    {{ uint16_t _v = (uint16_t)({value_expr});\n"
        f"      cpu->p = (cpu->p & ~0x82) | (_v == 0 ? 0x02 : 0)\n"
        f"             | ((_v & 0x8000) ? 0x80 : 0); }}\n"
    )
```

- [ ] **Step 7.3.2: Refactor sensitive opcode emitters to dispatch on width tag**

Replace each existing M-sensitive op block in `_emit_insn` with a width branch. Example for LDA:

```python
    if op == "LDA":
        if insn.a_width == 16:
            v = (f"0x{insn.operand:04X}" if insn.mode is AddrMode.IMM
                 else f"LOAD16(mem, {_ea(insn)})")
            return (
                f"    cpu->a = (uint16_t)({v});\n"
                + _set_zn16("cpu->a")
            )
        v = f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM else f"mem[{_ea(insn)}]"
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | ({v});\n"
            + _set_zn8("cpu->a")
        )
```

Apply the same pattern to LDX, STA, STX, INC, DEC, ADC/SBC, AND/ORA/EOR, PHA/PLA, STZ, CMP/CPX/CPY, ASL, LSR. Concrete shapes per opcode below — keep these verbatim.

**LDX** (gated on `insn.x_width`):

```python
    if op == "LDX":
        if insn.x_width == 16:
            v = (f"0x{insn.operand:04X}" if insn.mode is AddrMode.IMM
                 else f"LOAD16(mem, {_ea(insn)})")
            return (
                f"    cpu->x = (uint16_t)({v});\n"
                + _set_zn16("cpu->x")
            )
        v = f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM else f"mem[{_ea(insn)}]"
        return (
            f"    cpu->x = (cpu->x & 0xFF00) | ({v});\n"
            + _set_zn8("cpu->x")
        )
```

**STA**:

```python
    if op == "STA":
        if insn.a_width == 16:
            return f"    STORE16(mem, {_ea(insn)}, cpu->a);\n"
        return f"    mem[{_ea(insn)}] = (uint8_t)cpu->a;\n"
```

**STX**:

```python
    if op == "STX":
        if insn.x_width == 16:
            return f"    STORE16(mem, {_ea(insn)}, cpu->x);\n"
        return f"    mem[{_ea(insn)}] = (uint8_t)cpu->x;\n"
```

**INC** (operand-implicit):

```python
    if op == "INC":
        if insn.a_width == 16:
            return (
                "    cpu->a = (uint16_t)(cpu->a + 1);\n"
                + _set_zn16("cpu->a")
            )
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | (((cpu->a + 1) & 0xFF));\n"
            + _set_zn8("cpu->a")
        )
```

(Note: existing M1a INC/DEC are accumulator-only; memory forms are not yet in scope. The spec leaves DP/ABS forms of INC/DEC for a later slice.)

**DEC**: mirror INC.

**ADC / SBC** — keep the existing 8-bit block and add a 16-bit path before it:

```python
    if op in ("ADC", "SBC"):
        if insn.a_width == 16:
            v_expr = (f"0x{insn.operand:04X}" if insn.mode is AddrMode.IMM
                      else f"LOAD16(mem, {_ea(insn)})")
            if op == "SBC":
                v_expr = f"((uint16_t)({v_expr}) ^ 0xFFFF)"
            return (
                "    {\n"
                "      uint16_t _a = cpu->a;\n"
                f"      uint16_t _op = (uint16_t)({v_expr});\n"
                "      uint16_t _ci = (cpu->p & 0x01) ? 1 : 0;\n"
                "      uint32_t _r = (uint32_t)_a + (uint32_t)_op + _ci;\n"
                "      uint16_t _r16 = (uint16_t)_r;\n"
                "      cpu->p = (cpu->p & ~0xC3)\n"
                "             | (_r > 0xFFFF ? 0x01 : 0)\n"
                "             | (((_a ^ _r16) & (_op ^ _r16) & 0x8000) ? 0x40 : 0)\n"
                "             | (_r16 == 0 ? 0x02 : 0)\n"
                "             | ((_r16 & 0x8000) ? 0x80 : 0);\n"
                "      cpu->a = _r16;\n"
                "    }\n"
            )
        # fall through to existing 8-bit ADC/SBC block (keep verbatim)
```

**AND / ORA / EOR**:

```python
    if op in ("AND", "ORA", "EOR"):
        c_op = {"AND": "&", "ORA": "|", "EOR": "^"}[op]
        if insn.a_width == 16:
            v_expr = (f"0x{insn.operand:04X}" if insn.mode is AddrMode.IMM
                      else f"LOAD16(mem, {_ea(insn)})")
            return (
                f"    cpu->a = (uint16_t)(cpu->a {c_op} ((uint16_t)({v_expr})));\n"
                + _set_zn16("cpu->a")
            )
        v_expr = (f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM
                  else f"mem[{_ea(insn)}]")
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | (((uint8_t)cpu->a) {c_op} ((uint8_t)({v_expr})));\n"
            + _set_zn8("cpu->a")
        )
```

**PHA / PLA**:

```python
    if op == "PHA":
        if insn.a_width == 16:
            return (
                "    mem[cpu->sp & 0xFFFF] = (uint8_t)(cpu->a >> 8);\n"
                "    cpu->sp = (cpu->sp - 1) & 0xFFFF;\n"
                "    mem[cpu->sp & 0xFFFF] = (uint8_t)cpu->a;\n"
                "    cpu->sp = (cpu->sp - 1) & 0xFFFF;\n"
            )
        return (
            "    mem[cpu->sp & 0xFFFF] = (uint8_t)cpu->a;\n"
            "    cpu->sp = (cpu->sp - 1) & 0xFFFF;\n"
        )
    if op == "PLA":
        if insn.a_width == 16:
            return (
                "    cpu->sp = (cpu->sp + 1) & 0xFFFF;\n"
                "    { uint8_t _lo = mem[cpu->sp & 0xFFFF];\n"
                "      cpu->sp = (cpu->sp + 1) & 0xFFFF;\n"
                "      uint8_t _hi = mem[cpu->sp & 0xFFFF];\n"
                "      uint16_t _v = ((uint16_t)_hi << 8) | _lo;\n"
                "      cpu->a = _v;\n"
                "      cpu->p = (cpu->p & ~0x82) | (_v == 0 ? 0x02 : 0)\n"
                "             | ((_v & 0x8000) ? 0x80 : 0); }\n"
            )
        return (
            "    cpu->sp = (cpu->sp + 1) & 0xFFFF;\n"
            "    { uint8_t _v = mem[cpu->sp & 0xFFFF];\n"
            "      cpu->a = (cpu->a & 0xFF00) | _v;\n"
            "      cpu->p = (cpu->p & ~0x82) | (_v == 0 ? 0x02 : 0) | (_v & 0x80); }\n"
        )
```

**STZ**:

```python
    if op == "STZ":
        if insn.a_width == 16:
            return f"    STORE16(mem, {_ea(insn)}, 0);\n"
        return f"    mem[{_ea(insn)}] = 0;\n"
```

**CMP / CPX / CPY**:

```python
    if op in ("CMP", "CPX", "CPY"):
        reg = {"CMP": "cpu->a", "CPX": "cpu->x", "CPY": "cpu->y"}[op]
        width_field = "a_width" if op == "CMP" else "x_width"
        if getattr(insn, width_field) == 16:
            v_expr = (f"0x{insn.operand:04X}" if insn.mode is AddrMode.IMM
                      else f"LOAD16(mem, {_ea(insn)})")
            return (
                "    {\n"
                f"      uint16_t _a = (uint16_t)({reg});\n"
                f"      uint16_t _b = (uint16_t)({v_expr});\n"
                "      uint16_t _r = (uint16_t)(_a - _b);\n"
                "      cpu->p = (cpu->p & ~0x83)\n"
                "             | (_a >= _b ? 0x01 : 0)\n"
                "             | (_r == 0 ? 0x02 : 0)\n"
                "             | ((_r & 0x8000) ? 0x80 : 0);\n"
                "    }\n"
            )
        # 8-bit fall-through (existing CMP code from Task 6)
```

**ASL / LSR** (16-bit, accumulator and DP/ABS):

```python
    if op == "ASL":
        if insn.a_width == 16:
            if insn.mode is AddrMode.IMPLIED:
                return (
                    "    {\n"
                    "      uint32_t _t = (uint32_t)cpu->a << 1;\n"
                    "      cpu->p = (cpu->p & ~0x83)\n"
                    "             | ((_t & 0x10000) ? 0x01 : 0)\n"
                    "             | (((uint16_t)_t) == 0 ? 0x02 : 0)\n"
                    "             | (((uint16_t)_t & 0x8000) ? 0x80 : 0);\n"
                    "      cpu->a = (uint16_t)_t;\n"
                    "    }\n"
                )
            return (
                "    {\n"
                f"      uint32_t _ea = {_ea(insn)};\n"
                "      uint16_t _v = LOAD16(mem, _ea);\n"
                "      uint32_t _t = (uint32_t)_v << 1;\n"
                "      cpu->p = (cpu->p & ~0x83)\n"
                "             | ((_t & 0x10000) ? 0x01 : 0)\n"
                "             | (((uint16_t)_t) == 0 ? 0x02 : 0)\n"
                "             | (((uint16_t)_t & 0x8000) ? 0x80 : 0);\n"
                "      STORE16(mem, _ea, (uint16_t)_t);\n"
                "    }\n"
            )
        # 8-bit fall-through (existing ASL code from Task 6)

    if op == "LSR":
        if insn.a_width == 16:
            if insn.mode is AddrMode.IMPLIED:
                return (
                    "    {\n"
                    "      uint16_t _v = cpu->a;\n"
                    "      uint16_t _r = _v >> 1;\n"
                    "      cpu->p = (cpu->p & ~0x83)\n"
                    "             | ((_v & 0x01) ? 0x01 : 0)\n"
                    "             | (_r == 0 ? 0x02 : 0);\n"
                    "      cpu->a = _r;\n"
                    "    }\n"
                )
            return (
                "    {\n"
                f"      uint32_t _ea = {_ea(insn)};\n"
                "      uint16_t _v = LOAD16(mem, _ea);\n"
                "      uint16_t _r = _v >> 1;\n"
                "      cpu->p = (cpu->p & ~0x83)\n"
                "             | ((_v & 0x01) ? 0x01 : 0)\n"
                "             | (_r == 0 ? 0x02 : 0);\n"
                "      STORE16(mem, _ea, _r);\n"
                "    }\n"
            )
        # 8-bit fall-through (existing LSR code from Task 6)
```

- [ ] **Step 7.3.3: Make `emit_routine` include the widths header**

In `emit_routine`, in the `h_text` string, replace the existing `#include` line with both:

```python
    h_text = (
        "/* Auto-generated by tools/transpile_65c816.py. DO NOT EDIT. */\n"
        "#ifndef SMRPG_GENERATED_H\n"
        "#define SMRPG_GENERATED_H\n"
        "\n"
        "#include <stdint.h>\n"
        '#include "cpu/cpu816.h"\n'
        '#include "cpu/cpu816_widths.h"\n'
        "\n"
        f"void {fn}(cpu816_t *cpu, uint8_t *mem);\n"
        "void smrpg_first_generated_function(cpu816_t *cpu);\n"
        "\n"
        "#endif /* SMRPG_GENERATED_H */\n"
    )
```

- [ ] **Step 7.3.4: Run the new emission tests**

Run: `pytest tools/tests/test_transpile_65c816.py -k '_16bit' -v`

Expected: PASS.

- [ ] **Step 7.3.5: Run the full transpile + decoder test files**

Run: `pytest tools/tests/test_transpile_65c816.py tools/tests/test_decoder.py tools/tests/test_widths.py tools/tests/test_refsim_cpu.py -v`

Expected: PASS.

- [ ] **Step 7.3.6: Commit**

```bash
git add include/cpu/cpu816_widths.h tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler emits 16-bit C gated on width tags"
```

---

## Task 8: Transpiler — wire in the analyzer

**Files:**
- Modify: `tools/transpile_65c816.py`
- Test: `tools/tests/test_transpile_65c816.py`

`emit_routine` calls `widths.analyze(...)`. On `UnprovableWidthsError`, the routine is skipped: emit a pure stub C function that mirrors the M0 `smrpg_first_generated_function` shape so the linker is happy and the 3DS app keeps booting. Log to stderr.

### Sub-task 8.1: Failing test for the skip-and-stub path

- [ ] **Step 8.1.1: Add a test where width analysis is bound to fail**

Append to `tools/tests/test_transpile_65c816.py`:

```python
def test_emit_routine_without_directives_emits_stub(tmp_path, capsys):
    src = tmp_path / "t.asm"
    src.write_text(textwrap.dedent("""
        ENTRY:
            LDA.b #$05
            RTS
    """).lstrip())
    out = tmp_path / "out"
    out.mkdir()
    c_path, h_path = emit_routine(src, "ENTRY", out)
    c_text = c_path.read_text()
    # Body should be empty / stub-shaped, not contain the LDA emission.
    assert "0x05" not in c_text
    assert "smrpg_ENTRY" in c_text   # function still declared
    # stderr (or some channel) should mention the skipped routine.
    captured = capsys.readouterr()
    assert "ENTRY" in (captured.err + captured.out)
```

- [ ] **Step 8.1.2: Run the test; expect failure**

Run: `pytest tools/tests/test_transpile_65c816.py -k 'without_directives_emits_stub' -v`

Expected: failure — `emit_routine` currently emits the LDA opcode regardless.

### Sub-task 8.2: Implement the integration

- [ ] **Step 8.2.1: Wire `widths.analyze` into `emit_routine`**

In `tools/transpile_65c816.py`, modify `emit_routine`. Replace:

```python
    insns, internal_labels, _entry = decode_routine_with_labels(asm_path, label)
```

with:

```python
    from .refsim.widths import analyze as analyze_widths, UnprovableWidthsError

    insns, internal_labels, entry = decode_routine_with_labels(asm_path, label)
    skipped_reason: str | None = None
    try:
        analyze_widths(insns, internal_labels, entry)
    except UnprovableWidthsError as e:
        skipped_reason = str(e)
        sys.stderr.write(f"transpile: skipping {label!r} ({e})\n")
```

Then change the body-building loop to either build the normal body or a stub when `skipped_reason` is set:

```python
    if skipped_reason is None:
        # ... existing pos_to_label + body_parts construction ...
        body_parts: list[str] = []
        pos_to_label = {idx: name for name, idx in internal_labels.items()}
        for idx, ins in enumerate(insns):
            if idx in pos_to_label:
                body_parts.append(f"L_{pos_to_label[idx]}:\n")
            body_parts.append(_emit_insn(ins))
        external = referenced - set(internal_labels)
        for t in sorted(external):
            body_parts.append(f"L_{t}:\n    return; /* M1a stub: external target */\n")
    else:
        body_parts = [
            f"    /* M1d skip: {skipped_reason} */\n",
            "    (void)cpu; (void)mem;\n",
        ]
```

Watch the ordering: `referenced` is computed from `insns` at the top of the function and is only used by the non-skip branch, so leave that block untouched.

(Note: the import lives inside the function deliberately — top-of-file imports already pull from `.refsim.decoder`; adding `widths` at module-load time is fine but the function-local import keeps the change blast-radius minimal and avoids any circular-import surprises.)

- [ ] **Step 8.2.2: Run the new test**

Run: `pytest tools/tests/test_transpile_65c816.py -k 'without_directives_emits_stub' -v`

Expected: PASS.

- [ ] **Step 8.2.3: Run the entire test suite**

Run: `pytest tools/tests/ -v`

Expected: failures in `test_diff_transpile_vs_ref.py` — every existing fixture is missing entry directives and now generates a stub instead of the expected LDA/STA/etc., so the diff comparison fails.

This is the expected hand-off point to Task 9, which migrates the fixtures.

- [ ] **Step 8.2.4: Commit**

```bash
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler runs width analyzer; skips + stubs on failure"
```

---

## Task 9: Migrate existing diff-test fixtures to declare entry mode

**Files:**
- Modify: `tools/tests/test_diff_transpile_vs_ref.py`

Every existing parametrize case is in implicit 8-bit mode. Add `.A8 .X8` to each routine head so the analyzer is satisfied.

- [ ] **Step 9.1: Update each fixture to add `.A8` and `.X8`**

In `tools/tests/test_diff_transpile_vs_ref.py`, edit the parametrize list. For each `textwrap.dedent("""...""")`, insert `.A8` and `.X8` directives after the `ENTRY:` label. Example transformation:

```python
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.b #$05
                STA.w $3000
                LDX.b #$22
                STX.b $42
                RTS
        """).lstrip(),
        {},
    ),
```

Apply to every existing fixture in the parametrize list (there are ~11 of them as of M1c).

- [ ] **Step 9.2: Run the diff test file**

Run: `pytest tools/tests/test_diff_transpile_vs_ref.py -v`

Expected: PASS for all migrated cases. The analyzer tags every insn with `(8, 8)`; the transpiler's width branch sees `a_width == 8` and falls through to the existing 8-bit emitter (byte-for-byte identical output to before).

- [ ] **Step 9.3: Run the entire test suite**

Run: `pytest tools/tests/ -v`

Expected: PASS.

- [ ] **Step 9.4: Commit**

```bash
git add tools/tests/test_diff_transpile_vs_ref.py
git commit -m "test(diff): annotate existing fixtures with .A8/.X8 entry directives"
```

---

## Task 10: Per-opcode 16-bit diff tests

**Files:**
- Modify: `tools/tests/test_diff_transpile_vs_ref.py`

Add new parametrize cases that exercise 16-bit forms and the new helper opcodes end-to-end. Each case is a small fragment that starts with `.A16 .X16` (or a mix), runs a single opcode of interest, and stores the result somewhere observable (RAM cell or register).

- [ ] **Step 10.1: Add the new diff cases**

Append the following cases to the existing parametrize list (drop them inside the same `@pytest.mark.parametrize` block):

```python
    # --- M1d 16-bit cases ---

    # 16-bit LDA immediate + 16-bit STA to abs (writes 2 bytes).
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDA.w #$1234
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit ADC carries from low to high byte.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                CLC
                LDA.w #$00FF
                ADC.w #$0001
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit ADC overflows to carry; V also set on signed overflow.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                CLC
                LDA.w #$7FFF
                ADC.w #$0001
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit AND masks both bytes.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDA.w #$F0F0
                AND.w #$0FFF
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit ASL accumulator: carry from MSB.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDA.w #$8000
                ASL
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit STZ writes two zero bytes (preseed shows them being cleared).
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                STZ.w $2000
                RTS
        """).lstrip(),
        {0x2000: 0xAB, 0x2001: 0xCD},
    ),

    # 16-bit CMP equality + BCS taken.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDA.w #$1234
                CMP.w #$1234
                BCS.b TAKEN
                LDA.w #$DEAD
            TAKEN:
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit PHA / PLA round-trip.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDA.w #$CAFE
                PHA
                LDA.w #$0000
                PLA
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),

    # 16-bit DP,X with 16-bit X scale (X=0x0100 reaches past page 0).
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDX.w #$0100
                LDA.b $02,x
                STA.w $2000
                RTS
        """).lstrip(),
        {0x0102: 0x42, 0x0103: 0x00},
    ),

    # Mid-routine SEP flips A to 8-bit; both halves must compute correctly.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                LDA.w #$1234
                STA.w $2000
                SEP.b #$20
                LDA.b #$AA
                STA.b $30
                RTS
        """).lstrip(),
        {},
    ),

    # Mid-routine REP flips A to 16-bit.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.b #$11
                STA.b $30
                REP.b #$20
                LDA.w #$BEEF
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),
```

- [ ] **Step 10.2: Run the diff test file**

Run: `pytest tools/tests/test_diff_transpile_vs_ref.py -v`

Expected: PASS for all cases (existing + new 16-bit). Each case forks: refsim executes the routine in Python, transpiled+compiled C executes the same routine, both end states match byte-for-byte.

If any case fails, the failure mode is informative — the test compares register-by-register and prints the full memory diff. Most likely failure modes:

- Off-by-one in `LOAD16` / `STORE16` byte ordering → memory comparison surfaces it.
- 16-bit ADC C/V flag mismatch → assertion on `tx_regs["P"] == ref_cpu.p` fires.
- `_effective_addr` not honouring `x_width` for indexed-mode 16-bit X → wrong RAM cell read.

- [ ] **Step 10.3: Commit**

```bash
git add tools/tests/test_diff_transpile_vs_ref.py
git commit -m "test(diff): cover M1d 16-bit forms + helper opcodes + REP/SEP transitions"
```

---

## Task 11: Real-routine diff test

**Files:**
- Modify: `tools/tests/test_diff_transpile_vs_ref.py` (add one parametrize case)

Pick a real routine from `third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm` that:

1. Uses only opcodes from our cumulative set (M1a + M1b + M1c + M1d helpers).
2. Has at least one mid-routine `REP` or `SEP`.
3. Is ≤ 50 lines and has no `JSR` / `JSL` / `BRL` to outside-routine targets.

- [ ] **Step 11.1: Search for candidates**

Run: `grep -n 'CODE_C[0-9A-F]\{5\}:' third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm | head -50`

Then for each promising label, inspect the 30-50 lines after it and check the opcode set.

Likely candidates (from prior scanning during the spec phase):

- The `CODE_C016D9` block uses `DEC`, `STA`, `STZ`, `REP #$20`, `LDA`, `BEQ`, `BMI`, `LSR`, `SEC`, `SBC`, `CLC`, `ADC`, `BCS`, `CMP`, `BCC`, `BRA` — fits, but it's an interior block of a longer routine, so we'd only diff a fragment with hand-set initial state.

- `CODE_C08073` is a complete routine but uses `CLI` (out of scope).

If no complete real routine fits, the spec explicitly allows surfacing this and bringing it back to the user. Don't fabricate.

- [ ] **Step 11.2: Add the chosen routine as a parametrize case**

Inline the routine body (renamed to `ENTRY:`) into a new parametrize case. Include `.A8 .X8` (or the routine's actual entry mode) as the first directives. Provide `mem_init` for any RAM cells the routine reads. Comment the case with the original label.

Example skeleton (replace body once chosen):

```python
    # Real M1d routine: <CODE_LABEL> from Routine_Macros_SMRPG.asm.
    # <one-line description of what the routine does>.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                ; ... routine body, transcribed verbatim ...
                RTS
        """).lstrip(),
        {0xADDR: 0xVAL, ...},
    ),
```

- [ ] **Step 11.3: Run the diff test**

Run: `pytest tools/tests/test_diff_transpile_vs_ref.py -v`

Expected: PASS.

- [ ] **Step 11.4: Commit**

```bash
git add tools/tests/test_diff_transpile_vs_ref.py
git commit -m "test(diff): cover real M1d routine <CODE_LABEL> with mid-flight REP/SEP"
```

If no real routine fits the constraints, instead of committing a fabricated case, stop and surface the gap to the user. Do not add a synthetic-looking case under the "real routine" comment.

---

## Task 12: Tag the milestone

- [ ] **Step 12.1: Run the entire test suite one last time**

Run: `pytest tools/tests/ -v`

Expected: PASS, with the cumulative count substantially higher than M1c's 73 (target: ~120+ depending on parametrize expansion).

- [ ] **Step 12.2: Confirm the 3DS build still works**

Run: `make -j$(nproc) 2>&1 | tail -20`

Expected: SuperMarioRPG.3dsx + SuperMarioRPG.cia regenerate without error. The transpiler hardcoded target is still `SMRPG/SPC700/Engine.asm`; routines without entry directives in that file now produce stub bodies (M0 alias path), which keeps the boot chain alive.

- [ ] **Step 12.3: Tag**

```bash
git tag m1d -m "M1d: M/X width tracking + 16-bit forms + helper opcodes"
git tag --list | tail -5
```

Expected: `m0`, `m1a`, `m1b`, `m1c`, `m1d`.

- [ ] **Step 12.4: Update memory**

Append a one-line update to `/home/nekomian/.claude/projects/-home-nekomian-ClaudeProjects-SuperMarioRPG/memory/project_smrpg_3ds_port.md` under the "Tags as of …" line listing m1d alongside m1a/m1b/m1c, and add a one-line description matching the existing pattern. Bump the date stamp at the top of the file from 2026-05-11 to today's date.

---

## Self-Review

Pre-commit checklist applied to this plan against the spec:

**Spec coverage**

| Spec section | Implementing task(s) |
|---|---|
| §1 Goals — static M/X tracking | Task 4 |
| §1 Goals — helper opcode pack | Tasks 1, 3, 6 |
| §1 Goals — bit-exact diff in both widths | Task 10 |
| §1 Goals — real routine with mid-flight REP/SEP | Task 11 |
| §2 New module `widths.py` | Task 4 |
| §2 Decoder gains opcodes + directive | Task 1 |
| §2 `Instruction` width fields | Task 2 |
| §2 Refsim live-`P` fallback | Task 5 (`_a_width`/`_x_width` helpers) |
| §2 Transpiler width-dispatch | Task 7 |
| §2 `LOAD16`/`STORE16` macros | Task 7 |
| §2 Failure path skip+stub+alias | Task 8 |
| §3 Width analyzer algorithm | Task 4 |
| §3 Width transition rules | Task 4 (REP/SEP imm-bit handling) |
| §3 Conflict detection | Task 4 (worklist join check) |
| §4 Per-opcode emit dispatch | Task 7 |
| §4 16-bit emit shapes table | Task 7 (concrete C verbatim) |
| §4 REP/SEP emission | Task 6 |
| §4 New runtime helpers | Inlined at emission per existing pattern (note: spec described named helpers; we kept inline emission for consistency with `_set_zn8` style — same observable output, fewer files) |
| §5 Refsim handler width branches | Task 5 |
| §5 New 16-bit ALU semantics | Task 5 |
| §5 New flag-only opcodes | Task 3 |
| §5 New branches | Task 3 |
| §6 Layer 0 smoke + cumulative tests | Task 9, Task 12 |
| §6 Layer 1 analyzer unit tests | Task 4 |
| §6 Layer 2 per-opcode diff | Task 10 |
| §6 Layer 3 real-routine diff | Task 11 |
| §7 Open implementation choices | Resolved inline as encountered; 8/16 helper inlining chosen (see §4 row above) |

**Placeholder scan:** No "TBD" / "TODO" / "implement later" inside step bodies. The only forward-pointers are the explicit "(existing 8-bit fall-through)" notes in Task 7 — they reference code blocks defined verbatim in Task 6.

**Type consistency:** `Instruction.a_width` / `Instruction.x_width` used consistently as `int | None`. `entry` dict uses string keys `"a"` / `"x"` consistently across decoder, analyzer, and tests. Helper names (`_a_width`, `_x_width`, `_read_op`, `_write_a`, `_write_xr`, `_write_mem`, `_adc`, `_sbc`, `_cmp`) used consistently.

**Spec deviation flagged:** Spec §4 said "New runtime helpers (alongside `set_nz8` / `adc8` / `sbc8`)" but the codebase has no such C helpers — the existing emitter inlines flag-update C. Plan keeps that style. The observable C output matches what the spec was describing; only the internal organization differs.

---

Plan complete and saved to `docs/superpowers/plans/2026-05-11-m1d-mx-width-tracking.md`. Two execution options:

**1. Subagent-Driven (recommended)** — I dispatch a fresh subagent per task, review between tasks, fast iteration

**2. Inline Execution** — Execute tasks in this session using executing-plans, batch execution with checkpoints

Which approach?
