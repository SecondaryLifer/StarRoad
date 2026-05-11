# M1d — M/X Width Tracking and 16-bit Opcode Forms

**Date:** 2026-05-11
**Status:** approved (design)
**Predecessors:** M0 foundation, M1a CPU vertical slice, M1b stack/arith/logic, M1c indexed addressing modes
**Successor candidates:** M1e (JSR/JSL/RTL), M1f (more addressing modes — `(dp),y`, long)

## 1. Goals & Non-Goals

### Goals

- Static M/X width tracking per routine, so the transpiler can emit native-width 8-
  or 16-bit C for every M-/X-sensitive opcode.
- Add the helper-opcode pack required to make a real 16-bit routine end-to-end
  transpilable: `STZ`, `CMP` / `CPX` / `CPY`, `CLC` / `SEC`,
  `BCC` / `BCS` / `BPL` / `BMI`, `ASL` / `LSR`.
- Bit-exact diff vs. the refsim on every new opcode in both width modes, plus a
  real disassembled routine that exercises a mid-flight `REP`/`SEP` width
  transition.

### Non-Goals

- JSR/JSL inter-routine flow analysis (M1e).
- Decimal mode (D=1) and BCD arithmetic.
- Long (24-bit) addressing modes (M1f).
- DBR-tracking for `[dp]` / `[dp],y` indirect-long.
- Caller-driven entry mode inference: every routine declares its own entry mode
  via directive.
- A working interpreter-fallback C shim for routines that fail width analysis.
  For M1d, "fallback" means **skip + log** (see §7 item 8).

## 2. Architecture

```
.asm text  ──►  decoder.parse()              [unchanged role: text → list[Instruction]]
                       │                      [extended: new opcodes + entry directive]
                       ▼
                widths.analyze(routine)      [NEW: tools/refsim/widths.py]
                       │       │
                       │       └─► raises UnprovableWidthsError on conflict
                       ▼
            list[Instruction] now carries
            (a_width, x_width) per insn,
            plus a per-block entry state
                       │
            ┌──────────┴──────────┐
            ▼                     ▼
     refsim/cpu.py          tools/transpile_65c816.py
     reads tagged width     emits native-width C
     when stepping          (8- or 16-bit) per insn
```

### New module — `tools/refsim/widths.py`

Owns the dataflow. Pure function from a parsed routine to the same routine
annotated with widths, or `UnprovableWidthsError`.

### Decoder changes — `tools/refsim/decoder.py`

- Recognises new opcode mnemonics: `REP`, `SEP`, `STZ`, `CMP`, `CPX`, `CPY`,
  `CLC`, `SEC`, `BCC`, `BCS`, `BPL`, `BMI`, `ASL`, `LSR`.
- Recognises the entry directive `.A8` / `.A16` / `.X8` / `.X16` as a new
  `Directive` token attached to the routine head.
- Recognises immediate forms `#$XX` for `REP` / `SEP` (lifts the existing
  immediate-pattern from M1a).
- Recognises the `A` (accumulator) operand for `ASL` / `LSR` — generalisation of
  the implicit-A path already present for `INC` / `DEC`.
- Returns a routine object with `entry_a_width` / `entry_x_width` populated from
  the directives (or `None` if absent). The decoder does **not** validate
  completeness; that's the analyzer's job (§3) — keeps the parser purely
  syntactic.

### Instruction class

Grows two optional fields:

```python
a_width: Literal[8, 16] | None  # None = width-insensitive opcode
x_width: Literal[8, 16] | None
```

`None` means width-insensitive (`JMP`, `BRA`, `RTS`, `CLC`, branches, etc.).
Filled in by the analyzer; left `None` for hand-constructed instructions in
unit tests.

### Refsim cpu

When stepping a width-sensitive opcode:

```python
width = insn.a_width if insn.a_width is not None else (8 if self.state.P & 0x20 else 16)
```

The fallback to live `P` keeps existing per-opcode unit tests
(`test_refsim_cpu.py`) working unchanged — they construct `Instruction`s
directly and don't go through the analyzer.

### Transpiler

Per opcode, dispatches on `insn.a_width` (or `insn.x_width` for X-sensitive
opcodes) to either the existing 8-bit emitter (M1a–M1c) or the new 16-bit
emitter.

### Macros — `include/cpu_widths.h` (or appended to existing emitter header)

```c
#define LOAD16(addr)        ((uint16_t)((bus_read((addr)+1) << 8) | bus_read((addr))))
#define STORE16(addr, v)    do { uint16_t _v = (v); \
                                 bus_write((addr),     (uint8_t)(_v));      \
                                 bus_write((addr)+1, (uint8_t)(_v >> 8)); } while (0)
```

Wraps two byte accesses through the existing `bus_read` / `bus_write`. Native
65c816 little-endian. Header location is finalised at implementation time
based on the existing emitter runtime header layout.

### Failure path

`UnprovableWidthsError` is caught at the top of the transpiler's per-routine
emit loop. The routine is logged and skipped. The existing M0-era
`smrpg_first_generated_function` alias remains the boot path — no behaviour
regression. A real interpreter shim is M2-era work.

## 3. Width Analyzer Algorithm

### Input / Output

- **Input:** a parsed routine (list of `Instruction`s with labels) and its
  required entry directive.
- **Output:** the same instructions tagged with `(a_width, x_width)`, OR
  `UnprovableWidthsError(message, offending_label_or_pc)`.

### Data structures

```python
BlockEntry: dict[str, tuple[int, int]]   # label → proven (a_width, x_width) at entry
worklist:   list[tuple[str, tuple[int, int]]]   # pending (label, entry_state)
```

### Single forward dataflow pass

```
1. Read entry directive from routine head.
   If absent or partial → UnprovableWidthsError("missing entry width directive").

2. Seed worklist with ((routine_entry_label), (a0, x0)).

3. While worklist not empty:
   a. Pop (label, (a, x)).
   b. If label already in BlockEntry:
        - If BlockEntry[label] == (a, x): skip (already analysed).
        - Else: UnprovableWidthsError("conflicting entry widths at <label>").
      Else: BlockEntry[label] = (a, x).
   c. Walk instructions starting at `label` until the block ends:
        - For each insn, set insn.a_width = a, insn.x_width = x.
        - Block ends on:
            * unconditional control flow (JMP, BRA, RTS) — no fallthrough.
            * conditional branch (BNE, BEQ, BCC, BCS, BPL, BMI) — push branch
              target onto worklist with current (a, x); fallthrough continues
              with (a, x).
            * REP/SEP with const operand — update (a, x), continue same block.
            * REP/SEP with non-const operand → UnprovableWidthsError.
            * label appearing mid-stream — push (label, (a, x)) onto worklist
              for join-point checking, then end the current block.

4. After worklist drains, every reachable insn has a width tag. Done.
```

### Width transition rules

- `REP #imm` clears bits in P:
  - `imm & 0x20` → `a := 16`
  - `imm & 0x10` → `x := 16`
- `SEP #imm` sets bits in P:
  - `imm & 0x20` → `a := 8`
  - `imm & 0x10` → `x := 8`
- Other bits in `imm` (e.g. `0x01` carry) are accepted but ignored — they don't
  affect width.

### Conflict detection

The analyzer is monotone-or-fail by design (per Q2 brainstorming decision).
Two paths into the same label with different widths is a hard error. We do
not attempt phi-style joins. This keeps the analyzer trivial and the emitted
C provably correct in 16-bit mode.

### Unreachable code

Instructions never visited by the worklist are left untagged. If the
transpiler later encounters one with `a_width = None` for an M-sensitive op,
that's a separate "unreachable opcode in transpile" error. In practice
unreachable code is rare in real disassembly and almost always a data-after-
RTS artefact.

## 4. Emitter Changes

### Per-opcode dispatch

Every M-/X-sensitive opcode in `transpile_65c816.py` gains a width branch on
its tag:

```python
if insn.a_width == 16:
    emit_16bit_form(insn)
else:
    emit_8bit_form(insn)   # existing M1a–M1c emitter
```

X-sensitive opcodes read `insn.x_width` instead.

### 16-bit emit shapes

| Opcode (16-bit)    | Emitted C                                                                                       |
|--------------------|-------------------------------------------------------------------------------------------------|
| `LDA $1234`        | `cpu->A = LOAD16(0x1234); set_nz16(cpu, cpu->A);`                                               |
| `LDA $1234,X`      | `cpu->A = LOAD16(0x1234 + cpu->X); set_nz16(cpu, cpu->A);`                                      |
| `STA $12`          | `STORE16(0x12, cpu->A);`                                                                        |
| `LDX #$1234`       | `cpu->X = 0x1234; set_nz16(cpu, cpu->X);`                                                       |
| `INC A`            | `cpu->A = cpu->A + 1; set_nz16(cpu, cpu->A);`                                                   |
| `INC $12`          | `{ uint16_t t = LOAD16(0x12) + 1; STORE16(0x12, t); set_nz16(cpu, t); }`                        |
| `ADC $12`          | `adc16(cpu, LOAD16(0x12));` (helper sets N, V, Z, C)                                            |
| `AND #$00FF`       | `cpu->A = cpu->A & 0x00FF; set_nz16(cpu, cpu->A);`                                              |
| `CMP $12`          | `cmp16(cpu, cpu->A, LOAD16(0x12));` (sets N, Z, C; A unchanged)                                 |
| `ASL A`            | `{ uint32_t t = (uint32_t)cpu->A << 1; if (t & 0x10000) cpu->P |= 0x01; else cpu->P &= ~0x01; cpu->A = (uint16_t)t; set_nz16(cpu, cpu->A); }` |
| `STZ $12`          | `STORE16(0x12, 0);`                                                                             |
| `PHA`              | `push16(cpu, cpu->A);`                                                                          |
| `PLA`              | `cpu->A = pull16(cpu); set_nz16(cpu, cpu->A);`                                                  |

### REP/SEP emission

The width tags do the real work; emitted C just keeps `P` in sync so live-`P`
inspection still matches what an interpreter would observe:

```c
cpu->P &= ~0x20;   // REP #$20
cpu->P |=  0x20;   // SEP #$20
```

### New runtime helpers (alongside `set_nz8` / `adc8` / `sbc8`)

- `set_nz16(cpu, v)`
- `adc16(cpu, op)`, `sbc16(cpu, op)` — D=1 still unsupported; assert/abort if reached.
- `cmp16(cpu, lhs, rhs)`
- `push16(cpu, v)`, `pull16(cpu)` — write/read two bytes through the existing
  native-mode 16-bit SP path.

### Width-insensitive opcodes

`JMP`, `BRA`, `RTS`, `BNE`, `BEQ`, `BCC`, `BCS`, `BPL`, `BMI`, `CLC`, `SEC`
emit identical C regardless of width tag.

## 5. Refsim Changes

Smaller surface than the emitter. Most M-sensitive handlers already exist in
8-bit form — they just need width branching.

### `tools/refsim/cpu.py`

Each step handler that's M-sensitive gains a width branch. The pattern is
identical across handlers:

```python
width = insn.a_width if insn.a_width is not None else (8 if self.state.P & 0x20 else 16)
```

Affected handlers: `_op_lda`, `_op_sta`, `_op_adc`, `_op_sbc`, `_op_and`,
`_op_ora`, `_op_eor`, `_op_inc`, `_op_dec`, `_op_pha`, `_op_pla`, plus the
new `_op_cmp`, `_op_asl`, `_op_lsr`, `_op_stz`.

X-sensitive handlers get the same treatment with `insn.x_width`: `_op_ldx`,
`_op_stx`, `_op_inx`, `_op_dex`, `_op_cpx`, `_op_cpy`, plus the indexed-mode
effective-address computation in `_effective_addr`. When X/Y is 16-bit, use
the full 16-bit value as the offset; when 8-bit, mask to low byte.

### New 16-bit ALU semantics

- **ADC / SBC 16:** identical C/V logic to 8-bit but on `uint16_t`. V derived
  from `((~(a ^ op)) & (a ^ result)) & 0x8000`.
- **AND / ORA / EOR 16:** trivial bitwise.
- **CMP / CPX / CPY:** subtract-and-discard. N from MSB of result, Z from
  `result == 0`, C from `lhs >= rhs`. Width depends on M-bit (CMP) or X-bit
  (CPX/CPY).
- **ASL / LSR 16:** shift `uint16_t`; C from the shifted-out bit.
- **INC / DEC 16:** trivial; flags from result.
- **STZ 16:** write two zero bytes through the bus.
- **PHA / PLA 16:** native-mode SP already exists from M1b; push/pull two
  bytes (low first, high second on push; reverse on pull).

### New flag-only opcodes (width-neutral)

- **CLC:** `P &= ~0x01;`
- **SEC:** `P |=  0x01;`

### New branches (width-neutral)

`BCC` (C clear), `BCS` (C set), `BPL` (N clear), `BMI` (N set). Mirror the
existing `BNE` / `BEQ` shape.

### Why the live-`P` fallback matters

Two distinct refsim usage workflows must coexist:

1. **Width-tagged path** (the M1d production path): tags drive everything;
   `P` is bookkeeping kept in sync for compatibility.
2. **Hand-written-instruction path** (existing per-opcode tests in
   `test_refsim_cpu.py`): tests construct `Instruction`s directly, set
   `cpu.state.P` to whatever they want, and call `step()`. No analyzer
   in the loop.

Same source of truth, two entry points.

## 6. Testing

Three concentric layers; each layer's failure is a clear signal about what's
wrong.

### Layer 0 — Static smoke tests (run first)

- The cumulative test suite from M1a–M1c stays green (pre-flight gate).
- Transpiled `SMRPG/SPC700/Engine.asm` still produces the M0-compatible
  `smrpg_first_generated_function` alias and the 3DS app still builds.
  (Existing Makefile-level invariant; we just don't break it.)

### Layer 1 — Analyzer unit tests (`tools/tests/test_widths.py`, new)

Pure-Python tests on the analyzer; no C compilation involved.

| Case                                                    | Expected                                               |
|---------------------------------------------------------|--------------------------------------------------------|
| Linear `.A8` routine, no REP/SEP                        | every insn tagged `a_width=8`                          |
| `.A16` entry with mid-routine `SEP #$20`                | insns before flip tagged 16, after flip tagged 8      |
| Two branches into a join label, both with same widths   | join tagged consistently                               |
| Two branches into a join label, conflicting widths      | `UnprovableWidthsError` mentions the join label        |
| Routine missing entry directive                         | `UnprovableWidthsError("missing entry width directive")` |
| `REP` with non-immediate operand                        | `UnprovableWidthsError("non-const REP")`               |
| `REP #$30` (both bits)                                  | both `a` and `x` flip to 16                            |
| `SEP #$11` (low + carry bit)                            | only `x` flips to 8; carry bit ignored                 |
| Unreachable code after `RTS`                            | left untagged, no error                                |
| `.A16 .X8` mixed entry                                  | analyzer respects independent bits                     |

### Layer 2 — Per-opcode diff tests (`tools/tests/test_diff_transpile_vs_ref.py`, extended)

For every newly width-aware opcode: two diff cases — one in 8-bit mode, one in
16-bit mode. Same harness as M1a/b/c diff cases: refsim executes the parsed
routine, transpiler emits C that gets compiled and run, the two final CPU
states must match byte-for-byte.

| Opcode group                          | 8-bit case            | 16-bit case                                              |
|---------------------------------------|-----------------------|----------------------------------------------------------|
| LDA / STA + DP / ABS / IMM            | existing M1a tests    | new                                                      |
| LDX / STX / LDY / STY                 | existing              | new                                                      |
| INC / DEC + DP / ABS / A              | existing              | new                                                      |
| ADC / SBC                             | existing M1b          | new (incl. C and V boundary cases)                       |
| AND / ORA / EOR                       | existing M1b          | new                                                      |
| PHA / PLA                             | existing M1b          | new (16-bit SP push/pull)                                |
| Indexed `DP,X` / `ABS,X` / `ABS,Y`    | existing M1c          | new (16-bit X scale)                                     |
| **STZ**                               | new                   | new                                                      |
| **CMP / CPX / CPY**                   | new                   | new (incl. equality, ordering, sign-cross cases)         |
| **CLC / SEC**                         | new                   | n/a (width-neutral)                                      |
| **BCC / BCS / BPL / BMI**             | new                   | n/a                                                      |
| **ASL / LSR**                         | new                   | new (incl. carry-out from MSB/LSB)                       |
| **REP / SEP**                         | new                   | new (verifies P updates emitted correctly)               |

For each group, at least one boundary value: `0x00`, `0xFF` / `0xFFFF`,
`0x7F` / `0x7FFF` (sign), `0x80` / `0x8000`.

### Layer 3 — Real-routine end-to-end diff

One new test in the same file. The real routine is picked during
implementation, with these constraints:

- Has explicit `.A?/.X?` entry directive (or one can be attached safely if
  the disassembly omits it).
- Self-contained: only uses our cumulative opcode set, no `JSR` / `JSL` /
  `BRL` to out-of-routine targets.
- Contains at least one mid-routine `REP` or `SEP` so the dataflow is
  exercised, not just the linear-tag path.
- ≤ 50 lines.

Diff harness drives both refsim and compiled-C with identical initial RAM
and registers, runs to `RTS`, asserts identical final CPU state and modified
RAM bytes.

If no real routine fits the constraints, this is surfaced immediately and
the cadence question comes back to the user rather than being silently
dropped.

## 7. Open Implementation Choices

These are deferred from the spec to the plan / coding phase, listed here so
they're not surprises.

1. **Real-routine label** — picked during implementation per §6 constraints.
   If nothing fits, stop and ask.
2. **Macro location** — `include/cpu_widths.h` is the default. If there's
   already a single emitter runtime header, the new symbols
   (`LOAD16`, `STORE16`, `set_nz16`, `adc16`, `cmp16`, etc.) live alongside
   the existing 8-bit ones, not in a parallel file. Resolved on first read
   of the existing header.
3. **`set_nz16` placement vs. `set_nz8`** — likely the same file, possibly
   with a generic helper. Pure code-shape decision.
4. **Branch-target push order in the worklist** — DFS vs. BFS doesn't
   affect correctness, only the line number that appears in conflict error
   messages. Default DFS; switch to BFS only if a real conflict surfaces
   with a confusing message.
5. **`Directive` token shape** — attached to the next `Instruction` vs.
   carried on the routine header. Whichever yields cleaner
   `parse_routine()` wins. No semantic difference.
6. **Refsim live-`P` fallback longevity** — stays for M1d to keep existing
   tests green. May be removed in a later slice once all opcode-level
   tests are migrated to go through the analyzer. Not an M1d concern.
7. **Naming of the analyzer error class** — working name
   `UnprovableWidthsError`. `WidthAnalysisError` is shorter. Bikeshed-grade.
8. **Fallback-to-interpreter wiring** — for M1d, "fallback" means: the
   transpiler logs the routine, skips emission, and the existing M0-era
   `smrpg_first_generated_function` alias keeps the boot path alive. No
   real C-side interpreter shim is built in this slice — that's M2-era
   work. The spec is explicit about this downscoping (see §1 Non-Goals
   and §2 Failure path).
