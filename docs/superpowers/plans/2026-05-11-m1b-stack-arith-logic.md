# M1b Stack + Arithmetic + Logic Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement task-by-task.

**Goal:** Extend the M1a vertical slice with the next layer of opcodes that real SMRPG routines need: stack push/pull, arithmetic (carry-aware), and bitwise logic. Diff-harness must continue to pass bit-for-bit against the reference interpreter on every new opcode plus at least one real disassembly routine that uses them.

**Architecture:** Pure addition — both `tools/refsim/cpu.py` and `tools/transpile_65c816.py` grow new opcode handlers; no existing M1a code is rewritten. The reference interpreter remains the source of truth; new transpiler emitters are gated by diff-harness equality.

**Tech Stack:** Same as M1a — Python 3, pytest, host gcc, devkitPro toolchain unchanged.

**Scope:** 9 new opcodes: **PHA, PLA, PHP, PLP, ADC, SBC, AND, ORA, EOR**. 8-bit operand width only (consistent with M1a's "M flag always set" assumption). BCD mode (D=1) explicitly unsupported — raise at decode/execute. Stack lives in bank 0 with a 16-bit SP, behaving as native-mode 65c816 (matches what real SMRPG code expects). No new addressing modes — same IMM/DP/ABS as M1a.

**Out of scope:** JSR/JSL/RTL (need return-address handling on stack — needs full M/X tracking to know push width), PHB/PLB/PHD/PLD (bank/direct-page stack ops — defer to M1c), BCD arithmetic, 16-bit accumulator ops.

---

## File Structure

No new files. Modifications only:

| Path | Change |
| --- | --- |
| `tools/refsim/decoder.py` | Add 9 opcodes to `_SUPPORTED`; PHA/PLA/PHP/PLP take no operand (IMPLIED); ADC/SBC/AND/ORA/EOR take IMM or DP or ABS |
| `tools/refsim/cpu.py` | Add `_push8`/`_pull8` helpers + 9 new executor branches; add `FLAG_D` check that raises on D=1 |
| `tools/transpile_65c816.py` | Add 9 emitter cases in `_emit_insn` mirroring the refsim semantics in C |
| `tools/tests/test_refsim_cpu.py` | Append per-opcode unit tests (~12 new) |
| `tools/tests/test_decoder.py` | Append a couple of decode cases for the new opcodes |
| `tools/tests/test_diff_transpile_vs_ref.py` | Add 3+ parametrised diff cases — stack-only, arith with carry, logic, plus one real routine |

---

## Task 1: Decoder — accept the new opcodes (TDD)

**Files:** `tools/refsim/decoder.py`, `tools/tests/test_decoder.py`

- [ ] **Step 1: Append failing tests**

Add to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_decoder.py`:

```python


def test_decode_pha_implied(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    PHA\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("PHA", AddrMode.IMPLIED, None)


def test_decode_adc_immediate(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    ADC.b #$10\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("ADC", AddrMode.IMM, 0x10)


def test_decode_and_absolute(tmp_path: Path) -> None:
    src = tmp_path / "t.asm"
    src.write_text("ENTRY:\n    AND.w $1234\n    RTS\n")
    insns = decode_routine(src, "ENTRY")
    assert insns[0] == Instruction("AND", AddrMode.ABS, 0x1234)
```

- [ ] **Step 2: Run, confirm fail (unsupported opcode errors)**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_decoder.py -v
```

- [ ] **Step 3: Extend `_SUPPORTED` in decoder**

Edit `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/decoder.py`. Replace:

```python
_SUPPORTED = {
    "LDA", "STA", "LDX", "STX",
    "INC", "DEC",
    "BNE", "BEQ", "BRA", "JMP", "RTS",
}
```

with:

```python
_SUPPORTED = {
    "LDA", "STA", "LDX", "STX",
    "INC", "DEC",
    "BNE", "BEQ", "BRA", "JMP", "RTS",
    # M1b: stack
    "PHA", "PLA", "PHP", "PLP",
    # M1b: arithmetic + logic
    "ADC", "SBC", "AND", "ORA", "EOR",
}
```

Also extend `_parse_insn` so PHA/PLA/PHP/PLP are treated as IMPLIED. Replace the trailing-IMPLIED fallback:

```python
    if opcode == "RTS" or opcode in {"INC", "DEC"}:
        return Instruction(opcode, AddrMode.IMPLIED, None)
    return None
```

with:

```python
    _IMPLIED_OPS = {"RTS", "INC", "DEC", "PHA", "PLA", "PHP", "PLP"}
    if opcode in _IMPLIED_OPS:
        return Instruction(opcode, AddrMode.IMPLIED, None)
    return None
```

(Or hoist `_IMPLIED_OPS` to module scope — engineer's call.)

- [ ] **Step 4: Run, confirm green**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_decoder.py -v
```
Expected: 8 pass (5 old + 3 new).

- [ ] **Step 5: Commit**

```bash
git add tools/refsim/decoder.py tools/tests/test_decoder.py
git commit -m "feat(refsim): decoder accepts M1b opcodes (stack + arith + logic)"
```

---

## Task 2: Reference interpreter — stack helpers + PHA/PLA/PHP/PLP (TDD)

**Files:** `tools/refsim/cpu.py`, `tools/tests/test_refsim_cpu.py`

- [ ] **Step 1: Append failing tests**

Add to `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/tests/test_refsim_cpu.py`:

```python


def test_run_pha_pla_round_trip() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    sp0 = cpu.sp
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0x55),
        Instruction("PHA", AddrMode.IMPLIED, None),
        Instruction("LDA", AddrMode.IMM, 0x00),
        Instruction("PLA", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.a == 0x55
    assert cpu.sp == sp0   # balanced push/pull


def test_run_pha_decrements_sp_and_writes_stack() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState()
    mem = Memory()
    sp0 = cpu.sp
    run(cpu, mem, [
        Instruction("LDA", AddrMode.IMM, 0xAB),
        Instruction("PHA", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert mem.read8(sp0) == 0xAB
    assert cpu.sp == (sp0 - 1) & 0xFFFF


def test_run_php_plp_round_trip() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(p=0x80)   # N=1, all else 0
    mem = Memory()
    run(cpu, mem, [
        Instruction("PHP", AddrMode.IMPLIED, None),
        # clobber P
        Instruction("LDA", AddrMode.IMM, 0x00),   # sets Z=1
        Instruction("PLP", AddrMode.IMPLIED, None),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], {})
    assert cpu.p == 0x80
```

- [ ] **Step 2: Run, confirm fail (unhandled opcode)**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
```

- [ ] **Step 3: Add stack helpers and 4 executor branches**

Edit `/home/nekomian/ClaudeProjects/SuperMarioRPG/tools/refsim/cpu.py`. Add these helpers **above** the `execute` function:

```python
def _push8(cpu: "CpuState", mem: Memory, val: int) -> None:
    mem.write8(cpu.sp & 0xFFFF, val & 0xFF)
    cpu.sp = (cpu.sp - 1) & 0xFFFF


def _pull8(cpu: "CpuState", mem: Memory) -> int:
    cpu.sp = (cpu.sp + 1) & 0xFFFF
    return mem.read8(cpu.sp & 0xFFFF)
```

Then **inside** `execute`, before the `RTS` branch, insert:

```python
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
```

- [ ] **Step 4: Run, confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): implement PHA/PLA/PHP/PLP with 8-bit native-mode stack"
```

---

## Task 3: Reference interpreter — ADC/SBC with carry + overflow (TDD)

**Files:** same.

- [ ] **Step 1: Append failing tests**

Add to test_refsim_cpu.py:

```python


def _run_one(insns, *, initial_a=0, initial_p=0x34):
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    cpu = CpuState(a=initial_a, p=initial_p)
    mem = Memory()
    run(cpu, mem, insns, {})
    return cpu


def test_run_adc_simple_no_carry() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 5 + 3 = 8, no carry, no overflow.
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x05),
        Instruction("ADC", AddrMode.IMM, 0x03),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x08
    assert cpu.flag_c is False
    assert cpu.flag_v is False
    assert cpu.flag_z is False


def test_run_adc_sets_carry_on_overflow_unsigned() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0xFF),
        Instruction("ADC", AddrMode.IMM, 0x01),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x00
    assert cpu.flag_c is True
    assert cpu.flag_z is True


def test_run_adc_sets_v_on_signed_overflow() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 0x50 + 0x50 = 0xA0; both positive operands, negative result -> V set.
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x50),
        Instruction("ADC", AddrMode.IMM, 0x50),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0xA0
    assert cpu.flag_v is True
    assert cpu.flag_n is True


def test_run_sbc_simple_with_initial_carry_set() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 65c816 SBC requires C pre-set for a "clean" subtract.
    # 10 - 3 = 7 (C stays set, indicating no borrow).
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x0A),
        Instruction("SBC", AddrMode.IMM, 0x03),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], initial_p=0x35)  # C=1
    assert cpu.a == 0x07
    assert cpu.flag_c is True


def test_run_sbc_clears_carry_on_borrow() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    # 0x05 - 0x10 with C=1: result = 0xF5, C cleared (borrow occurred).
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x05),
        Instruction("SBC", AddrMode.IMM, 0x10),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ], initial_p=0x35)
    assert cpu.a == 0xF5
    assert cpu.flag_c is False


def test_run_adc_with_d_flag_set_raises() -> None:
    from tools.refsim.cpu import CpuState, run
    from tools.refsim.memory import Memory
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = CpuState(p=0x3C)   # D=1 + I=1 + M=1 + X=1
    mem = Memory()
    with pytest.raises(RuntimeError):
        run(cpu, mem, [
            Instruction("LDA", AddrMode.IMM, 0x05),
            Instruction("ADC", AddrMode.IMM, 0x03),
            Instruction("RTS", AddrMode.IMPLIED, None),
        ], {})
```

The test file imports `pytest` already at the top? Let me check — yes, the existing test file does **not** import pytest. Add this near the top, after the existing imports:

```python
import pytest
```

- [ ] **Step 2: Run, confirm fail**

- [ ] **Step 3: Implement ADC/SBC**

Append to `cpu.py` (above the existing executor branches, near the other helpers):

```python
def _adc8(cpu: "CpuState", operand: int) -> None:
    if cpu.p & FLAG_D:
        raise RuntimeError("BCD arithmetic (D=1) is not supported in M1b")
    a = cpu.a & 0xFF
    c = 1 if cpu.flag_c else 0
    r = a + (operand & 0xFF) + c
    cpu._set_flag(FLAG_C, r > 0xFF)
    r8 = r & 0xFF
    # Signed overflow: signs of A and operand match, but differ from result sign.
    cpu._set_flag(FLAG_V, bool((a ^ r8) & ((operand & 0xFF) ^ r8) & 0x80))
    cpu.a = (cpu.a & 0xFF00) | r8
    cpu.set_zn(r8, 8)


def _sbc8(cpu: "CpuState", operand: int) -> None:
    # SBC = ADC with operand inverted (1's complement). Carry semantics
    # carry over unchanged: C=1 means "no borrow", C=0 means "borrow".
    _adc8(cpu, (operand & 0xFF) ^ 0xFF)
```

Add executor branches inside `execute()` (alongside the existing arithmetic ops):

```python
    if op == "ADC":
        if insn.mode is AddrMode.IMM:
            v = insn.operand & 0xFF
        else:
            v = mem.read8(_effective_addr(insn, cpu))
        _adc8(cpu, v)
        return None
    if op == "SBC":
        if insn.mode is AddrMode.IMM:
            v = insn.operand & 0xFF
        else:
            v = mem.read8(_effective_addr(insn, cpu))
        _sbc8(cpu, v)
        return None
```

- [ ] **Step 4: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): implement ADC/SBC with C/V flags (D=1 unsupported)"
```

---

## Task 4: Reference interpreter — AND/ORA/EOR (TDD)

**Files:** same.

- [ ] **Step 1: Append tests**

```python


def test_run_and_clears_bits() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0xFF),
        Instruction("AND", AddrMode.IMM, 0x0F),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x0F
    assert cpu.flag_z is False
    assert cpu.flag_n is False


def test_run_ora_sets_bits() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0x10),
        Instruction("ORA", AddrMode.IMM, 0x80),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x90
    assert cpu.flag_n is True


def test_run_eor_inverts_with_ff() -> None:
    from tools.refsim.decoder import AddrMode, Instruction
    cpu = _run_one([
        Instruction("LDA", AddrMode.IMM, 0xAA),
        Instruction("EOR", AddrMode.IMM, 0xFF),
        Instruction("RTS", AddrMode.IMPLIED, None),
    ])
    assert cpu.a == 0x55
```

- [ ] **Step 2: Add executor branches**

Inside `execute()`:

```python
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
```

- [ ] **Step 3: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_refsim_cpu.py -v
git add tools/refsim/cpu.py tools/tests/test_refsim_cpu.py
git commit -m "feat(refsim): implement AND/ORA/EOR bitwise ops"
```

---

## Task 5: Transpiler — emit C for all 9 new opcodes

**Files:** `tools/transpile_65c816.py`, `tools/tests/test_transpile_65c816.py`

We extend `_emit_insn` with new branches. Add stack helpers as inline C macros (or just inline the push/pull) — keep it simple: inline the operations.

- [ ] **Step 1: Add tests**

Append to `tools/tests/test_transpile_65c816.py`:

```python


def test_emit_routine_with_pha_pla(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    LDA.b #$AB\n"
        "    PHA\n"
        "    LDA.b #$00\n"
        "    PLA\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    assert "mem[cpu->sp" in c_text  # push writes via sp
    assert "cpu->sp = (cpu->sp - 1)" in c_text  # decrement after PHA
    assert "cpu->sp = (cpu->sp + 1)" in c_text  # increment before PLA


def test_emit_routine_with_adc(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    LDA.b #$05\n"
        "    ADC.b #$03\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    # ADC should reference the C flag and update C / V / Z / N.
    assert "cpu->p & 0x01" in c_text   # carry-in read
    assert "0x40" in c_text             # V flag bit referenced somewhere


def test_emit_routine_with_and(tmp_path: Path) -> None:
    from tools.transpile_65c816 import emit_routine
    src = tmp_path / "r.asm"
    src.write_text(
        "ENTRY:\n"
        "    LDA.b #$FF\n"
        "    AND.b #$0F\n"
        "    RTS\n"
    )
    c_path, _ = emit_routine(src, "ENTRY", tmp_path / "out")
    c_text = c_path.read_text()
    assert "& 0x0F" in c_text
```

- [ ] **Step 2: Add emitter cases**

Inside `_emit_insn` in `tools/transpile_65c816.py`, add these branches (place them with the other ops, order doesn't matter):

```python
    if op == "PHA":
        return (
            "    mem[cpu->sp & 0xFFFF] = (uint8_t)cpu->a;\n"
            "    cpu->sp = (cpu->sp - 1) & 0xFFFF;\n"
        )
    if op == "PLA":
        return (
            "    cpu->sp = (cpu->sp + 1) & 0xFFFF;\n"
            "    { uint8_t _v = mem[cpu->sp & 0xFFFF];\n"
            "      cpu->a = (cpu->a & 0xFF00) | _v;\n"
            "      cpu->p = (cpu->p & ~0x82) | (_v == 0 ? 0x02 : 0) | (_v & 0x80); }\n"
        )
    if op == "PHP":
        return (
            "    mem[cpu->sp & 0xFFFF] = cpu->p;\n"
            "    cpu->sp = (cpu->sp - 1) & 0xFFFF;\n"
        )
    if op == "PLP":
        return (
            "    cpu->sp = (cpu->sp + 1) & 0xFFFF;\n"
            "    cpu->p = mem[cpu->sp & 0xFFFF];\n"
        )
    if op in ("ADC", "SBC"):
        v_expr = (f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM
                  else f"mem[{_ea(insn)}]")
        # SBC = ADC with operand inverted.
        if op == "SBC":
            v_expr = f"((uint8_t)({v_expr}) ^ 0xFF)"
        return (
            "    {\n"
            f"      uint8_t _a = (uint8_t)cpu->a;\n"
            f"      uint8_t _op = (uint8_t)({v_expr});\n"
            f"      uint8_t _ci = (cpu->p & 0x01) ? 1 : 0;\n"
            f"      uint16_t _r = (uint16_t)_a + (uint16_t)_op + _ci;\n"
            f"      uint8_t _r8 = (uint8_t)_r;\n"
            f"      cpu->p = (cpu->p & ~0xC3)\n"   # clear N V Z C
            f"             | (_r > 0xFF ? 0x01 : 0)\n"
            f"             | (((_a ^ _r8) & (_op ^ _r8) & 0x80) ? 0x40 : 0)\n"
            f"             | (_r8 == 0 ? 0x02 : 0)\n"
            f"             | (_r8 & 0x80);\n"
            f"      cpu->a = (cpu->a & 0xFF00) | _r8;\n"
            "    }\n"
        )
    if op in ("AND", "ORA", "EOR"):
        v_expr = (f"0x{insn.operand:02X}" if insn.mode is AddrMode.IMM
                  else f"mem[{_ea(insn)}]")
        c_op = {"AND": "&", "ORA": "|", "EOR": "^"}[op]
        return (
            f"    cpu->a = (cpu->a & 0xFF00) | (((uint8_t)cpu->a) {c_op} ((uint8_t)({v_expr})));\n"
            + _set_zn8("cpu->a")
        )
```

- [ ] **Step 3: Confirm green + commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/test_transpile_65c816.py -v
git add tools/transpile_65c816.py tools/tests/test_transpile_65c816.py
git commit -m "feat(tools): transpiler emits C for PHA/PLA/PHP/PLP/ADC/SBC/AND/ORA/EOR"
```

---

## Task 6: Diff harness — cover new opcodes (and one real routine)

**Files:** `tools/tests/test_diff_transpile_vs_ref.py`

- [ ] **Step 1: Append diff cases**

Add to the existing `@pytest.mark.parametrize` list:

```python
    # M1b: stack round-trip.
    (
        textwrap.dedent("""
            ENTRY:
                LDA.b #$AB
                PHA
                LDA.b #$00
                PLA
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),
    # M1b: carry-aware arithmetic.
    (
        textwrap.dedent("""
            ENTRY:
                LDA.b #$50
                ADC.b #$50
                STA.b $20
                RTS
        """).lstrip(),
        {},
    ),
    # M1b: logic + arithmetic combo.
    (
        textwrap.dedent("""
            ENTRY:
                LDA.b #$F0
                AND.b #$3F
                ORA.b #$01
                STA.w $4000
                RTS
        """).lstrip(),
        {},
    ),
```

- [ ] **Step 2: Find a real M1a+M1b-only routine and add it**

Run the scout script (adapt from M1a):

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/python3 <<'EOF'
import re
from pathlib import Path
SUPPORTED = {"LDA","STA","LDX","STX","INC","DEC","BNE","BEQ","BRA","JMP","RTS",
             "PHA","PLA","PHP","PLP","ADC","SBC","AND","ORA","EOR"}
asm = Path("third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm").read_text(errors="replace")
lines = asm.splitlines()
i = 0
found = []
while i < len(lines):
    m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*):\s*$", lines[i])
    if not m: i += 1; continue
    label = m.group(1); body = []; j = i + 1
    while j < len(lines):
        line = lines[j].split(";",1)[0].rstrip()
        if not line.strip(): j += 1; continue
        if re.match(r"^([A-Za-z_][A-Za-z0-9_]*):\s*$", line): break
        body.append(line)
        opf = line.strip().split(".",1)[0]
        opf = opf.split()[0] if opf.split() else ""
        if opf in {"RTS","RTL"}: break
        j += 1
    insns = []
    ok = True
    has_m1b = False
    for b in body:
        mm = re.match(r"^\s+([A-Z]+)", b)
        if not mm: continue
        op = mm.group(1)
        insns.append(op)
        if op not in SUPPORTED: ok = False; break
        if op in {"PHA","PLA","PHP","PLP","ADC","SBC","AND","ORA","EOR"}: has_m1b = True
    if ok and has_m1b and 3 <= len(insns) <= 8 and insns and insns[-1] == "RTS":
        found.append((label, body))
    i = j
print(f"Found {len(found)} candidates")
for label, body in found[:5]:
    print(f"\n=== {label} ===")
    for b in body: print(b)
EOF
```

Pick one and add as another parametrise case (inline the asm text in the test).

- [ ] **Step 3: Run, commit**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/ -v
git add tools/tests/test_diff_transpile_vs_ref.py
git commit -m "test(diff): cover M1b stack/arith/logic + one real routine"
```

---

## Task 7: Verify M0 still boots + tag m1b

- [ ] **Step 1: Full Python test suite**

```bash
cd /home/nekomian/ClaudeProjects/SuperMarioRPG && .venv/bin/pytest tools/tests/ -q
```
Expected: all pass; count grows from 40 to ~55+.

- [ ] **Step 2: Rebuild .3dsx + .cia**

```bash
docker run --rm -v "$(pwd)":/work -w /work devkitpro/devkitarm:latest rm -rf build SuperMarioRPG.3dsx SuperMarioRPG.elf SuperMarioRPG.smdh SuperMarioRPG.cia
make -j4
ls -la SuperMarioRPG.3dsx SuperMarioRPG.cia
```
Expected: both rebuild cleanly. M1b is opcode-additive — the M0 splash app's transpiled function (SPC700_Engine first label) is parsed under the same rules as before. The 3DS binary should boot identically.

- [ ] **Step 3: Tag**

```bash
git tag -a m1b -m "M1b: stack + arithmetic + logic opcodes added, diff-verified"
git tag
```

---

## Self-review summary

**Spec coverage (against design doc Section 5):**
- ✔ Stack ops in interpreter + transpiler (PHA/PLA/PHP/PLP) — Tasks 2, 5
- ✔ Arithmetic with C/V flags (ADC/SBC) — Tasks 3, 5
- ✔ Logic ops (AND/ORA/EOR) — Tasks 4, 5
- ✔ Diff-harness coverage for new opcodes — Task 6
- ✔ Real-disassembly routine verified — Task 6
- Defer: JSR/JSL/RTL (needs M/X width for return-address push width) → M1c or later
- Defer: PHB/PLB/PHD/PLD (bank/direct stack) → M1c
- Defer: BCD (D=1) — explicitly errors

**Placeholder scan:** none.

**Type consistency:** SP is the same field (`cpu->sp` / `cpu.sp`) on both sides, treated as 16-bit. C carry / overflow bits use the same masks (0x01, 0x40) the M1a `_set_zn8` uses for Z/N — flag-bit layout is consistent throughout.

**Scope:** 9 opcodes only. No M/X width tracking. No JSR/RTL. No BCD. Each is its own future plan.
