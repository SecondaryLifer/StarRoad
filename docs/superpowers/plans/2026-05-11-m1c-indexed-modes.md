# M1c Indexed Addressing Modes Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans.

**Goal:** Add the three most-common indexed addressing modes — **DP,X**, **ABS,X**, and **ABS,Y** — for the opcodes already supported through M1b. After M1c the transpiler can handle table-lookup-style code that dominates real disassembly routines.

**Architecture:** Additive. The decoder gains new operand syntaxes (`$nn,x`, `$nnnn,x`, `$nnnn,y`); the refsim's `_effective_addr` and the transpiler's `_ea()` each gain three new cases. Existing opcode handlers don't change — they already route through these helpers. Diff harness extended with cases that read X-/Y-indexed memory.

**Tech Stack:** Same.

**Scope:** Modes: DP,X / ABS,X / ABS,Y. Opcodes: LDA, STA, LDX, STX, ADC, SBC, AND, ORA, EOR (already in scope from M1a + M1b). 8-bit values only (same M-flag assumption as before). Banking semantics: ABS,X / ABS,Y wrap within the current data bank (65c816 spec).

**Out of scope:** DP,Y / LONG / LONG,X / (DP) / (DP),Y / (DP,X) — each gets its own future plan. DP wrap when DP base is non-zero is honored by the same `& 0xFFFF` mask we already use; no special-casing needed.

---

## File Structure

No new files.

| Path | Change |
| --- | --- |
| `tools/refsim/decoder.py` | Add `DP_X`, `ABS_X`, `ABS_Y` to `AddrMode`; extend `_parse_insn` to recognise `,x` / `,y` operand suffixes |
| `tools/refsim/cpu.py` | Add three cases to `_effective_addr` |
| `tools/transpile_65c816.py` | Add three cases to `_ea()` |
| `tools/tests/test_decoder.py` | Append per-mode decode tests |
| `tools/tests/test_refsim_cpu.py` | Append per-mode execution tests |
| `tools/tests/test_diff_transpile_vs_ref.py` | Append diff cases including a real routine |

---

## Task 1: Decoder — accept the new operand syntaxes (TDD)

- [ ] **Step 1: Append failing tests**

Add to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_decoder.py`:

```python


def test_decode_lda_dp_x(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.b $07,x\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.DP_X, 0x07)


def test_decode_lda_abs_x(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.w $1234,x\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.ABS_X, 0x1234)


def test_decode_lda_abs_y(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    LDA.w $5678,y\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("LDA", AddrMode.ABS_Y, 0x5678)
```

- [ ] **Step 2: Extend AddrMode + parser**

Edit `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/decoder.py`. Replace the `AddrMode` class with:

```python
class AddrMode(enum.Enum):
    IMPLIED  = "implied"     # RTS, INC (no operand)
    IMM      = "immediate"   # #$nn
    DP       = "direct"      # .b $nn        (direct page)
    ABS      = "absolute"    # .w $nnnn      (16-bit address)
    DP_X     = "direct_x"    # .b $nn,x      (direct page + X)
    ABS_X    = "absolute_x"  # .w $nnnn,x    (absolute + X, wraps in bank)
    ABS_Y    = "absolute_y"  # .w $nnnn,y    (absolute + Y, wraps in bank)
    LABEL    = "label"       # branch / jump target name
```

Replace the `_INSN_RE` regex and `_parse_insn` body. The new regex captures an optional `,x` or `,y` suffix:

```python
_INSN_RE  = re.compile(
    r"^\s+([A-Z]+)(?:\.([bwl]))?\s*"          # opcode + optional size suffix
    r"(?:(?:\#\$([0-9A-Fa-f]+))"              # #$nn  -> immediate
    r"|(?:\$([0-9A-Fa-f]+)(?:,([xXyY]))?)"    # $nnn  with optional ",x" / ",y"
    r"|([A-Za-z_][A-Za-z0-9_]*))?\s*$"        # label -> branch/jump
)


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
        is_abs = (size == "w") or (size is None and v >= 0x100)
        if idx is None:
            mode = AddrMode.DP if is_dp else AddrMode.ABS
        elif idx.lower() == "x":
            mode = AddrMode.DP_X if is_dp else AddrMode.ABS_X
        elif idx.lower() == "y":
            # DP_Y is deferred; only ABS_Y supported in M1c.
            if is_dp:
                raise DecodeError(f"DP,Y not supported in M1c: {line!r}")
            mode = AddrMode.ABS_Y
        else:
            raise DecodeError(f"unknown index register {idx!r}")
        return Instruction(opcode, mode, v)
    if opcode in _IMPLIED_OPS:
        return Instruction(opcode, AddrMode.IMPLIED, None)
    return None
```

- [ ] **Step 3: Confirm tests green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_decoder.py -v
git add tools/refsim/decoder.py tools/tests/test_decoder.py
git commit -m "feat(refsim): decoder recognises DP,X / ABS,X / ABS,Y operand syntax"
```

---

## Task 2: Refsim — effective-address handling for indexed modes (TDD)

- [ ] **Step 1: Append failing tests**

Add to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_refsim_cpu.py`:

```python


def test_run_lda_dp_x_reads_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(x=0x03)
    mem = Memory()
    mem.write8(0x0010 + 0x03, 0x99)   # dp base = 0; LDA.b $10,x -> read [0x13]
    run(cpu, mem, [
        Instruction("LDA", AddrMode.DP_X, 0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert (cpu.a & 0xFF) == 0x99


def test_run_lda_abs_x_reads_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(x=0x10)
    mem = Memory()
    mem.write8(0x2000 + 0x10, 0xAA)
    run(cpu, mem, [
        Instruction("LDA", AddrMode.ABS_X, 0x2000),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert (cpu.a & 0xFF) == 0xAA


def test_run_lda_abs_y_reads_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(y=0x05)
    mem = Memory()
    mem.write8(0x3000 + 0x05, 0xBB)
    run(cpu, mem, [
        Instruction("LDA", AddrMode.ABS_Y, 0x3000),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert (cpu.a & 0xFF) == 0xBB


def test_run_sta_dp_x_writes_indexed() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(x=0x02)
    mem = Memory()
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x77),
        Instruction("STA", AddrMode.DP_X, 0x40),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert mem.read8(0x40 + 0x02) == 0x77
```

- [ ] **Step 2: Extend `_effective_addr`**

In `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/cpu.py`, replace:

```python
def _effective_addr(insn: Instruction, cpu: "CpuState") -> int:
    if insn.mode is AddrMode.DP:
        return (cpu.dp + insn.operand) & 0xFFFF
    if insn.mode is AddrMode.ABS:
        return ((cpu.db << 16) | insn.operand) & 0xFFFFFF
    raise RuntimeError(f"effective addr undefined for {insn}")
```

with:

```python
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
```

- [ ] **Step 3: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): _effective_addr handles DP,X / ABS,X / ABS,Y"
```

---

## Task 3: Transpiler — emit C for indexed modes (TDD)

- [ ] **Step 1: Append failing test**

Add to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_transpile_65c816.py`:

```python


def test_emit_routine_with_indexed_modes(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    LDA.b $07,x\n"
        "    STA.w $3000,y\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    # DP,X effective addr: (dp + 0x07 + x) & 0xFFFF
    assert "cpu->x" in c_text
    # ABS,Y effective addr: (db << 16) | ((0x3000 + y) & 0xFFFF)
    assert "cpu->y" in c_text
    assert "(db << 16)" in c_text or "(cpu->db << 16)" in c_text
```

- [ ] **Step 2: Extend `_ea()`**

In `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/transpile_65c816.py`, replace `_ea`:

```python
def _ea(insn: Instruction) -> str:
    """Effective-address C expression."""
    if insn.mode is AddrMode.DP:
        return f"((cpu->dp + 0x{insn.operand:02X}) & 0xFFFF)"
    if insn.mode is AddrMode.ABS:
        return f"(((cpu->db << 16) | 0x{insn.operand:04X}) & 0xFFFFFF)"
    if insn.mode is AddrMode.DP_X:
        return f"((cpu->dp + 0x{insn.operand:02X} + cpu->x) & 0xFFFF)"
    if insn.mode is AddrMode.ABS_X:
        return f"((cpu->db << 16) | ((0x{insn.operand:04X} + cpu->x) & 0xFFFF))"
    if insn.mode is AddrMode.ABS_Y:
        return f"((cpu->db << 16) | ((0x{insn.operand:04X} + cpu->y) & 0xFFFF))"
    raise TranspileError(f"no EA for {insn}")
```

Also: all M1b opcode handlers (LDA/LDX/STA/STX/ADC/SBC/AND/ORA/EOR) currently branch as:

```python
v = f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM else f"mem[{_ea(insn)}]"
```

This already handles the new modes correctly since `_ea(insn)` now covers them. **No changes needed in the opcode emitter cases** — they auto-pick up the new modes.

- [ ] **Step 3: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler emits C effective-addr for indexed modes"
```

---

## Task 4: Diff harness — cover indexed modes + a real routine

- [ ] **Step 1: Append diff cases**

Add to the parametrise list in `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_diff_transpile_vs_ref.py`:

```python
    # M1c: DP,X load + store. X=3 so we touch [0x10..0x13] and [0x20..0x23].
    (
        textwrap.dedent("""
            ENTRY:
                LDX.b #$03
                LDA.b $10,x
                STA.b $20,x
                RTS
        """).lstrip(),
        {0x13: 0xC3},
    ),
    # M1c: ABS,X table-style read.
    (
        textwrap.dedent("""
            ENTRY:
                LDX.b #$04
                LDA.w $2000,x
                STA.b $30
                RTS
        """).lstrip(),
        {0x2004: 0xD4},
    ),
```

- [ ] **Step 2: Find a real M1c routine and add it**

Use the same scout script as M1b but with M1c opcodes added to SUPPORTED, and require at least one DP_X / ABS_X / ABS_Y usage. Pick a short candidate, add it as another parametrise entry with the relevant memory pre-seeded.

- [ ] **Step 3: Confirm all diff tests pass + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_diff_transpile_vs_ref.py -v
git add tools/tests/test_diff_transpile_vs_ref.py
git commit -m "test(diff): cover M1c indexed modes + one real routine"
```

---

## Task 5: Tag m1c

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && \
  .venv/bin/pytest tools/tests/ -q && \
  docker run --rm -v "$(pwd)":/work -w /work devkitpro/devkitarm:latest rm -rf build SuperMarioRPG.3dsx SuperMarioRPG.elf SuperMarioRPG.smdh SuperMarioRPG.cia && \
  make -j4 && \
  ls -la SuperMarioRPG.3dsx SuperMarioRPG.cia && \
  git tag -a m1c -m "M1c: indexed addressing (DP,X / ABS,X / ABS,Y) for all M1b opcodes"
```

---

## Self-review

**Spec coverage:** ✔ DP,X / ABS,X / ABS,Y for LDA/STA/LDX/STX/ADC/SBC/AND/ORA/EOR. Defer: DP,Y / LONG / (DP) / (DP),Y / (DP,X) to future M1c.1/M1c.2.

**Placeholder scan:** none.

**Type consistency:** all addressing modes route through `_effective_addr` (refsim) and `_ea()` (transpiler) — both functions handle the same enum set with parallel semantics. The 65c816 "ABS,X wraps within the data bank" rule is enforced identically in both: `(db << 16) | ((operand + x) & 0xFFFF)`.

**Scope:** session-sized. Roughly 30–40 minutes by the M1b pace.
