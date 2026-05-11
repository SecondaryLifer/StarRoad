"""End-to-end diff test: transpiled C vs Python reference interpreter.

For each fixture asm:
  1. Decode + run the Python interpreter -> final state.
  2. Transpile to C, compile with host gcc + diff-harness runner.
  3. Pipe the same initial state into the binary -> final state.
  4. Compare the two states. They must match exactly.
"""
from __future__ import annotations

import subprocess
import textwrap
from pathlib import Path

import pytest

from tools.refsim.cpu import CpuState, FLAG_M, FLAG_X, run
from tools.refsim.decoder import decode_routine_with_labels
from tools.refsim.memory import Memory
from tools.refsim.widths import analyze as analyze_widths
from tools.transpile_65c816 import emit_routine


REPO_ROOT = Path(__file__).resolve().parents[2]
HARNESS_DIR = REPO_ROOT / "tools" / "diff_harness"
INCLUDE_DIR = REPO_ROOT / "include"


def _run_reference(asm_path: Path, entry: str,
                   mem_init: dict[int, int]) -> tuple[CpuState, dict[int, int]]:
    """Run the Python interpreter; return final cpu + nonzero memory cells."""
    insns, labels, entry_widths = decode_routine_with_labels(asm_path, entry)
    # Tag instructions with proven (a_width, x_width) just like the transpiler
    # does -- otherwise refsim falls back to live P[M]/P[X], which is wrong
    # for any routine entering with .A16/.X16 since CpuState's default P=0x34.
    analyze_widths(insns, labels, entry_widths)
    cpu = CpuState()
    # Mirror the routine-head widths into P so the C runner (which reads the
    # same initial P over stdin) and refsim agree on starting flag state.
    if entry_widths.get("a") == 16:
        cpu.p &= ~FLAG_M & 0xFF
    if entry_widths.get("x") == 16:
        cpu.p &= ~FLAG_X & 0xFF
    mem = Memory()
    for a, v in mem_init.items():
        mem.write8(a, v)
    run(cpu, mem, insns, labels)
    nz = {i: mem.read8(i) for i in range(0x10000) if mem.read8(i) != 0}
    return cpu, nz


def _run_transpiled(asm_path: Path, entry: str, tmp_path: Path,
                    mem_init: dict[int, int]) -> tuple[dict[str, int], dict[int, int]]:
    """Transpile + host-compile + execute; return final register dict + memory."""
    gen_dir = tmp_path / "gen"
    gen_dir.mkdir()
    c_path, h_path = emit_routine(asm_path, entry, gen_dir)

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
        raise RuntimeError(
            f"gcc failed: {proc.stderr}\n--- emitted C ---\n{c_path.read_text()}"
        )

    # Initial P must reflect the routine's .A?/.X? entry directives so the C
    # runtime's flag-dependent helpers see the same starting state as refsim.
    _, _, entry_widths = decode_routine_with_labels(asm_path, entry)
    p0 = 0x34
    if entry_widths.get("a") == 16:
        p0 &= ~FLAG_M & 0xFF
    if entry_widths.get("x") == 16:
        p0 &= ~FLAG_X & 0xFF

    stdin_lines = ["A 0", "X 0", "Y 0", "SP 1FF", "DP 0", "DB 0", "PB 0",
                   f"P {p0:X}", "E 1"]
    for a, v in mem_init.items():
        stdin_lines.append(f"M {a:X} {v:X}")
    stdin_lines.append("GO")
    stdin = "\n".join(stdin_lines) + "\n"

    proc = subprocess.run([str(bin_path)], input=stdin,
                          capture_output=True, text=True)
    assert proc.returncode == 0, f"runner exited {proc.returncode}: {proc.stderr}"

    regs: dict[str, int] = {}
    mem: dict[int, int] = {}
    for line in proc.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        if parts[0] == "M":
            mem[int(parts[1], 16)] = int(parts[2], 16)
        elif len(parts) == 2:
            regs[parts[0]] = int(parts[1], 16)
    return regs, mem


@pytest.mark.parametrize("asm,mem_init", [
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
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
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
                .A8
                .X8
                LDA.b #$03
                INC
                INC
                DEC
                STA.b $10
                RTS
        """).lstrip(),
        {},
    ),
    # Real routine from third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm
    # (CODE_C02F67, line 6605). Renamed to ENTRY so we can reuse the harness.
    # Writes $CA to $3022 then $04 to $3000 -- both SA-1 IO ports in SMRPG.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.b #$CA
                STA.w $3022
                LDA.b #$04
                STA.w $3000
                RTS
        """).lstrip(),
        {},
    ),
    # M1b: stack round-trip.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.b #$AB
                PHA
                LDA.b #$00
                PLA
                STA.w $2000
                RTS
        """).lstrip(),
        {},
    ),
    # M1b: ADC produces signed overflow (V flag) -- spot-checks carry math.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.b #$50
                ADC.b #$50
                STA.b $20
                RTS
        """).lstrip(),
        {},
    ),
    # M1b: AND + ORA in sequence; verifies bit-twiddling parity.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.b #$F0
                AND.b #$3F
                ORA.b #$01
                STA.w $4000
                RTS
        """).lstrip(),
        {},
    ),
    # Real M1b routine: CODE_C08370 from Routine_Macros_SMRPG.asm.
    # Reads $2301 (a SNES IO register region) and masks to the low nibble.
    # Pre-seeded with a deterministic value so both the ref and the
    # transpiled C see the same memory and produce the same A / Z / N.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDA.w $2301
                AND.b #$0F
                RTS
        """).lstrip(),
        {0x2301: 0xA7},
    ),
    # M1c: DP,X round-trip; X=3 picks the byte at [0x13] and writes it to [0x23].
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDX.b #$03
                LDA.b $10,x
                STA.b $20,x
                RTS
        """).lstrip(),
        {0x13: 0xC3},
    ),
    # M1c: ABS,X table-style read; X=4 -> read [0x2004] then store to dp.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDX.b #$04
                LDA.w $2000,x
                STA.b $30
                RTS
        """).lstrip(),
        {0x2004: 0xD4},
    ),
    # Real M1c routine: CODE_C016BF -- read-modify-write that sets bit 0x10
    # in an indexed game-state byte. LDX preload first so the indexed
    # operand resolves to a known address.
    (
        textwrap.dedent("""
            ENTRY:
                .A8
                .X8
                LDX.b #$02
                LDA.b $07,x
                ORA.b #$10
                STA.b $07,x
                RTS
        """).lstrip(),
        {0x09: 0x21},   # pre-state at $07 + X(=2) = $09; expect 0x31 after
    ),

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

    # Real M1d routine: CODE_C12DBB from Routine_Macros_SMRPG.asm (line 42461).
    # Initialises a block of state vars: SEP to 8-bit-A, STZ several bytes,
    # store $11 to one var, STZ a few more, then REP to 16-bit-A and STA
    # 16-bit $00FF to two ABS cells. Exercises both halves of the dataflow
    # analyzer's split (8-bit half, then 16-bit half) on a real routine.
    # Entry mode: A and X never read before the SEP/REP, so the routine is
    # well-defined regardless; we tag .A16 .X16 to match the calling
    # convention implied by the trailing REP #$30.
    (
        textwrap.dedent("""
            ENTRY:
                .A16
                .X16
                SEP.b #$20
                STZ.w $0B13
                STZ.w $0B14
                STZ.w $0B1A
                LDA.b #$11
                STA.w $0B1C
                STZ.w $0B1D
                STZ.w $0B1E
                STZ.w $0B21
                REP.b #$30
                LDA.w #$00FF
                STA.w $0B16
                STA.w $0B18
                RTS
        """).lstrip(),
        {},
    ),
])
def test_diff_transpiled_matches_reference(tmp_path: Path,
                                           asm: str, mem_init: dict[int, int]) -> None:
    src = tmp_path / "t.asm"
    src.write_text(asm)

    ref_cpu, ref_mem = _run_reference(src, "ENTRY", mem_init)
    tx_regs, tx_mem  = _run_transpiled(src, "ENTRY", tmp_path, mem_init)

    assert tx_regs["A"] == ref_cpu.a, f"A diff: tx={tx_regs['A']:X} ref={ref_cpu.a:X}"
    assert tx_regs["X"] == ref_cpu.x
    assert tx_regs["P"] == ref_cpu.p, f"P diff: tx={tx_regs['P']:X} ref={ref_cpu.p:X}"
    assert tx_mem == ref_mem, f"memory diff: tx={tx_mem} ref={ref_mem}"
