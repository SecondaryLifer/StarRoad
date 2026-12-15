#!/usr/bin/env python3
"""Ahead-of-time optimizing 65c816 -> C static recompiler for SMRPG SA-1 ROM.

Translates hot SA-1 routines from ROM banks C0-FF into dual-tier basic-block C:
  1. Basic-block super-headers: compact 3-compare inline header + out-of-line
     cold budget/interrupt/wake-poll resolution in native.c.
  2. Register-resident scalars & static (M, X) specialization: zero runtime
     MF/XF/E width checks, zero 64-bit stack spills, pure branchless flag math.
  3. Backward dead-flag elimination (N, V, Z, C) across each basic block.
  4. Direct SA-1 memory fast paths: cached I-RAM Direct Page & Stack pointers,
     cached linear BW-RAM ($40-$4F), direct ROM table reads ($C0-$FF), and
     shared L1-cached helpers in native.c for generic 24-bit bus accesses.
  5. Unified multi-bank execution: JSR, JSL, RTS, RTL, JMP, JML, JMP (abs,X),
     and PLP dispatch directly inside native code without returning to run_core.
  6. Dual-tier output in one translation unit:
     - NAT_TIER_FULL (--coverage 0.92): ~95% SA-1 coverage for New 3DS 2 MB L2.
     - NAT_TIER_HOT  (--hot-coverage 0.62): contiguous compact hot-loop tier
       for Old 3DS's 16 KB L1 instruction cache (no L2 cache).

Usage:
    tools/nativize.py --rom user/smrpg.sfc --out source/game/generated/sa1_native.c \\
        [--coverage 0.92] [--hot-coverage 0.62] hist.txt [hist.txt ...]
"""
import argparse
import collections
import hashlib
import sys

# --------------------------------------------------------- 65c816 tables --

PF_C = 0x01
PF_Z = 0x02
PF_I = 0x04
PF_D = 0x08
PF_X = 0x10
PF_M = 0x20
PF_V = 0x40
PF_N = 0x80
PF_NVZC = PF_N | PF_V | PF_Z | PF_C
# Generated-code markers of an instruction that writes memory/IO (it may
# wake a sleeping S-CPU, see NAT_POLL_STORE in native_gen.h).
STORE_MARKERS = ("_WR8", "_WR16", "PUSH", "nat_wr", "cpu_io_write", "nat_blk_move")

LEN = [0] * 256


def _build_len():
    for op in range(256):
        lo = op & 0x0F
        if lo in (0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7):
            n = 2
        elif lo in (0x8, 0xA, 0xB):
            n = 1
        elif lo in (0x9, 0xC, 0xD, 0xE):
            n = 3
        else:
            n = 4
        LEN[op] = n
    fixes = {
        0x20: 3, 0x40: 1, 0x60: 1,
        0x22: 4, 0x62: 3, 0x82: 3,
        0x44: 3, 0x54: 3, 0xF4: 3,
        0x5C: 4,
        0x09: 2, 0x29: 2, 0x49: 2, 0x69: 2, 0x89: 2, 0xA9: 2, 0xC9: 2, 0xE9: 2,
        0xA0: 2, 0xA2: 2, 0xC0: 2, 0xE0: 2,
    }
    for k, v in fixes.items():
        LEN[k] = v


_build_len()

IMM_M = {0x09, 0x29, 0x49, 0x69, 0x89, 0xA9, 0xC9, 0xE9}
IMM_X = {0xA0, 0xA2, 0xC0, 0xE0}
COND_BRANCH = {
    0x10: ("!(p & PF_N)", PF_N),
    0x30: ("(p & PF_N)", PF_N),
    0x50: ("!(p & PF_V)", PF_V),
    0x70: ("(p & PF_V)", PF_V),
    0x90: ("!(p & PF_C)", PF_C),
    0xB0: ("(p & PF_C)", PF_C),
    0xD0: ("!(p & PF_Z)", PF_Z),
    0xF0: ("(p & PF_Z)", PF_Z),
}
BRANCH = set(COND_BRANCH) | {0x80}

# System / rare emulation opcodes left to run_core interpreter.
INTERP_ONLY = {0x00, 0x02, 0x40, 0xCB, 0xDB, 0xFB}

# Opcodes that always end a basic block (control flow, block-move, or mode/DP guard).
BLOCK_END_OPS = (
    BRANCH | INTERP_ONLY |
    {0x82, 0x4C, 0x5C, 0x6C, 0x7C, 0xDC, 0x20, 0x22, 0xFC, 0x60, 0x6B,
     0x28, 0x44, 0x54, 0x58, 0x5B, 0x2B, 0xF8}
)

# Opcodes allowed inside cpu_idle_loop() in source/core/cpu65816.c.
IDLE_ALLOWED_OPS = {
    0xA5, 0xA6, 0xA4, 0x24, 0xC5, 0xE4, 0xC4,
    0xAD, 0xAE, 0xAC, 0x2C, 0xCD, 0xEC, 0xCC,
    0xAF, 0xCF, 0x29, 0x89, 0xC9,
    0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xD0, 0xF0,
}

ALU_ROWS = [
    (0x00, "ora"),
    (0x20, "and"),
    (0x40, "eor"),
    (0x60, "adc"),
    (0x80, "sta"),
    (0xA0, "lda"),
    (0xC0, "cmp"),
    (0xE0, "sbc"),
]
ALU_MODES = {
    0x01: "indx",
    0x03: "sr",
    0x05: "dp",
    0x07: "indl",
    0x09: "imm",
    0x0D: "abs",
    0x0F: "long",
    0x11: "indy",
    0x12: "ind",
    0x13: "sriy",
    0x15: "dpix",
    0x17: "indly",
    0x19: "absy",
    0x1D: "absx",
    0x1F: "longx",
}
ALU_MAP = {}
for _base, _kind in ALU_ROWS:
    for _off, _am in ALU_MODES.items():
        _op = _base | _off
        if _op == 0x89:
            continue
        ALU_MAP[_op] = (_kind, _am)

RMW_MAP = {}
for _kind, _ops in [
    ("asl", (0x0A, 0x06, 0x0E, 0x16, 0x1E)),
    ("rol", (0x2A, 0x26, 0x2E, 0x36, 0x3E)),
    ("lsr", (0x4A, 0x46, 0x4E, 0x56, 0x5E)),
    ("ror", (0x6A, 0x66, 0x6E, 0x76, 0x7E)),
    ("dec", (0x3A, 0xC6, 0xCE, 0xD6, 0xDE)),
    ("inc", (0x1A, 0xE6, 0xEE, 0xF6, 0xFE)),
]:
    for _am, _op in zip(("acc", "dp", "abs", "dpix", "absx"), _ops):
        RMW_MAP[_op] = (_kind, _am)
RMW_MAP[0x04] = ("tsb", "dp")
RMW_MAP[0x0C] = ("tsb", "abs")
RMW_MAP[0x14] = ("trb", "dp")
RMW_MAP[0x1C] = ("trb", "abs")

BIT_MAP = {0x24: "dp", 0x2C: "abs", 0x34: "dpix", 0x3C: "absx"}
STZ_MAP = {0x64: "dp", 0x74: "dpix", 0x9C: "abs", 0x9E: "absx"}
IDX_LOAD_MAP = {
    0xA2: ("ldx", "imm"), 0xA6: ("ldx", "dp"), 0xAE: ("ldx", "abs"),
    0xB6: ("ldx", "dpiy"), 0xBE: ("ldx", "absy"),
    0xA0: ("ldy", "imm"), 0xA4: ("ldy", "dp"), 0xAC: ("ldy", "abs"),
    0xB4: ("ldy", "dpix"), 0xBC: ("ldy", "absx"),
    0xE0: ("cpx", "imm"), 0xE4: ("cpx", "dp"), 0xEC: ("cpx", "abs"),
    0xC0: ("cpy", "imm"), 0xC4: ("cpy", "dp"), 0xCC: ("cpy", "abs"),
}
IDX_STORE_MAP = {
    0x86: ("x", "dp"), 0x8E: ("x", "abs"), 0x96: ("x", "dpiy"),
    0x84: ("y", "dp"), 0x8C: ("y", "abs"), 0x94: ("y", "dpix"),
}


def insn_len(op, mx):
    """mx = (P >> 4) & 3: bit0 = X (8-bit index), bit1 = M (8-bit A)."""
    n = LEN[op]
    if op in IMM_M and not (mx & 2):
        n += 1
    if op in IMM_X and not (mx & 1):
        n += 1
    return n


def may_write_io_ctrl(op, operand):
    """True if an instruction has a static base address in $2000-$23FF that
    could alter SA-1 irq_line ($220A/$220B), window map ($2225), or DMA ($2236/$2237)."""
    is_store = (
        (op in ALU_MAP and ALU_MAP[op][0] == "sta") or
        op in RMW_MAP or op in STZ_MAP or op in IDX_STORE_MAP
    )
    if not is_store or len(operand) < 2:
        return False
    a16 = operand[0] | (operand[1] << 8)
    return 0x2000 <= a16 <= 0x23FF


def is_block_terminator(op, operand):
    if op in BLOCK_END_OPS:
        return True
    if op == 0xC2 and (operand[0] & PF_I):  # REP clearing PF_I can unmask IRQ
        return True
    if op == 0xE2 and (operand[0] & PF_D):  # SEP setting PF_D exits to BCD interp
        return True
    if may_write_io_ctrl(op, operand):
        return True
    return False


def next_seq_state(bank, pc16, op, operand, mx):
    """Straight-line successor (bank, next_pc16, next_mx) for any non-branch/jump op."""
    if op in (BRANCH | INTERP_ONLY | {0x82, 0x4C, 0x5C, 0x6C, 0x7C, 0xDC, 0x20, 0x22, 0xFC, 0x60, 0x6B, 0x28, 0x44, 0x54, 0xF8}):
        return None
    if op == 0xE2 and (operand[0] & PF_D):
        return None
    nxt = (pc16 + insn_len(op, mx)) & 0xFFFF
    if op == 0xC2:
        return (bank, nxt, mx & ~(operand[0] >> 4) & 3)
    if op == 0xE2:
        return (bank, nxt, (mx | (operand[0] >> 4)) & 3)
    return (bank, nxt, mx)


def fallthrough_succ(bank, pc16, op, operand, mx):
    """Single in-block mergeable fallthrough (bank, next_pc16, next_mx) or None."""
    if is_block_terminator(op, operand):
        return None
    return next_seq_state(bank, pc16, op, operand, mx)


def all_static_targets(bank, pc16, op, operand, mx):
    """All statically known control-flow targets (bank, pc16, mx) for leader discovery."""
    n = insn_len(op, mx)
    nxt = (pc16 + n) & 0xFFFF
    if op in INTERP_ONLY:
        return []
    if op == 0xC2:
        return [(bank, nxt, mx & ~(operand[0] >> 4) & 3)]
    if op == 0xE2:
        return [(bank, nxt, (mx | (operand[0] >> 4)) & 3)]
    if op == 0x28:  # PLP: could continue at nxt with any mx
        return [(bank, nxt, m) for m in range(4)]
    if op in BRANCH:
        rel = operand[0] - 256 if operand[0] >= 128 else operand[0]
        tgt = (nxt + rel) & 0xFFFF
        return [(bank, tgt, mx)] if op == 0x80 else [(bank, tgt, mx), (bank, nxt, mx)]
    if op == 0x82:
        rel = operand[0] | (operand[1] << 8)
        return [(bank, (nxt + rel) & 0xFFFF, mx)]
    if op == 0x4C:
        return [(bank, operand[0] | (operand[1] << 8), mx)]
    if op == 0x5C:
        tb = operand[2]
        tpc = operand[0] | (operand[1] << 8)
        return [(tb, tpc, mx)] if tb >= 0xC0 else []
    if op == 0x20:  # JSR: target + return site (at any mx)
        tpc = operand[0] | (operand[1] << 8)
        return [(bank, tpc, mx)] + [(bank, nxt, m) for m in range(4)]
    if op == 0x22:  # JSL: target + return site (at any mx)
        tb = operand[2]
        tpc = operand[0] | (operand[1] << 8)
        res = [(bank, nxt, m) for m in range(4)]
        if tb >= 0xC0:
            res.append((tb, tpc, mx))
        return res
    if op == 0xFC:  # JSR (abs,X): return site
        return [(bank, nxt, m) for m in range(4)]
    if op in (0x60, 0x6B, 0x6C, 0x7C, 0xDC):
        return []
    return [(bank, nxt, mx)]


def may_be_idle_loop(rom, bank, target_pc, branch_pc, mx):
    """Static conservative check of cpu_idle_loop() on [target_pc, branch_pc)."""
    pc = target_pc
    steps = 0
    while pc != branch_pc and steps < 16:
        steps += 1
        if (pc & 0xFFF) > 0xFFC:
            return False
        off = ((bank - 0xC0) << 16) | pc
        op = rom[off]
        if op not in IDLE_ALLOWED_OPS:
            return False
        if op in (0x29, 0x89, 0xC9):
            pc = (pc + (2 if (mx & 2) else 3)) & 0xFFFF
        elif op in COND_BRANCH:
            pc = (pc + 2) & 0xFFFF
        elif op in (0xAF, 0xCF):
            pc = (pc + 4) & 0xFFFF
        elif op in (0xAD, 0xAE, 0xAC, 0x2C, 0xCD, 0xEC, 0xCC):
            pc = (pc + 3) & 0xFFFF
        else:
            pc = (pc + 2) & 0xFFFF
    return pc == branch_pc and steps > 0


# ---------------------------------------------- flag USE/DEF & max cycles --

def flag_use_def(op, operand):
    """Returns (use_mask, def_mask) subset of PF_NVZC."""
    if op in COND_BRANCH:
        return (COND_BRANCH[op][1], 0)
    if op in ALU_MAP:
        kind, _ = ALU_MAP[op]
        if kind in ("ora", "and", "eor", "lda"):
            return (0, PF_N | PF_Z)
        if kind == "sta":
            return (0, 0)
        if kind == "cmp":
            return (0, PF_N | PF_Z | PF_C)
        if kind in ("adc", "sbc"):
            return (PF_C, PF_NVZC)
    if op == 0x89:  # BIT #imm
        return (0, PF_Z)
    if op in BIT_MAP:
        return (0, PF_N | PF_V | PF_Z)
    if op in STZ_MAP or op in IDX_STORE_MAP:
        return (0, 0)
    if op in IDX_LOAD_MAP:
        kind, _ = IDX_LOAD_MAP[op]
        if kind in ("ldx", "ldy"):
            return (0, PF_N | PF_Z)
        return (0, PF_N | PF_Z | PF_C)
    if op in RMW_MAP:
        kind, _ = RMW_MAP[op]
        if kind in ("asl", "lsr"):
            return (0, PF_N | PF_Z | PF_C)
        if kind in ("rol", "ror"):
            return (PF_C, PF_N | PF_Z | PF_C)
        if kind in ("inc", "dec"):
            return (0, PF_N | PF_Z)
        if kind in ("tsb", "trb"):
            return (0, PF_Z)
    if op in (0xE8, 0xC8, 0xCA, 0x88, 0xAA, 0xA8, 0x8A, 0x98, 0x9B, 0xBB,
              0xBA, 0x3B, 0x5B, 0x7B, 0xEB, 0x68, 0xFA, 0x7A, 0xAB, 0x2B):
        return (0, PF_N | PF_Z)
    if op == 0x18 or op == 0x38:
        return (0, PF_C)
    if op == 0xB8:
        return (0, PF_V)
    if op == 0x08:  # PHP
        return (PF_NVZC, 0)
    if op == 0x28:  # PLP
        return (0, PF_NVZC)
    if op in (0xC2, 0xE2):
        return (0, operand[0] & PF_NVZC)
    return (0, 0)


def am_max_cycles(am, width_bytes, xf, is_write):
    """Upper-bound master clocks for addressing mode + data access (excl. opcode/operand fetch)."""
    mem = 4 * width_bytes  # worst-case 4 master clocks/byte (BW-RAM)
    if am == "imm":
        return 0
    if am == "dp":
        return 2 + mem
    if am in ("dpix", "dpiy"):
        return 4 + mem
    if am == "abs":
        return mem
    if am in ("absx", "absy"):
        return 2 + mem
    if am in ("long", "longx"):
        return mem
    if am == "ind":
        return 2 + 8 + mem
    if am == "indx":
        return 4 + 8 + mem
    if am == "indy":
        return 2 + 8 + 2 + mem
    if am in ("indl", "indly"):
        return 2 + 12 + mem
    if am == "sr":
        return 2 + mem
    if am == "sriy":
        return 4 + 8 + mem
    raise ValueError(am)


def insn_max_cycles(op, mx):
    """Upper-bound master clocks for one SA-1 instruction (for block super-header)."""
    mf = 1 if (mx & 2) else 0
    xf = 1 if (mx & 1) else 0
    wb_m = 1 if mf else 2
    wb_x = 1 if xf else 2
    fetch = 2 * insn_len(op, mx)

    if op in ALU_MAP:
        kind, am = ALU_MAP[op]
        return fetch + am_max_cycles(am, wb_m, xf, kind == "sta")
    if op == 0x89:
        return fetch
    if op in BIT_MAP:
        return fetch + am_max_cycles(BIT_MAP[op], wb_m, xf, False)
    if op in STZ_MAP:
        return fetch + am_max_cycles(STZ_MAP[op], wb_m, xf, True)
    if op in IDX_LOAD_MAP:
        _, am = IDX_LOAD_MAP[op]
        return fetch + am_max_cycles(am, wb_x, xf, False)
    if op in IDX_STORE_MAP:
        _, am = IDX_STORE_MAP[op]
        return fetch + am_max_cycles(am, wb_x, xf, True)
    if op in RMW_MAP:
        _, am = RMW_MAP[op]
        if am == "acc":
            return fetch + 2
        return fetch + am_max_cycles(am, wb_m, xf, True) + 2 + 4 * wb_m
    if op in BRANCH:
        return fetch + 2
    if op == 0x82:
        return fetch + 2
    if op in (0x4C, 0x5C, 0x42):
        return fetch
    if op == 0x6C:
        return fetch + 8
    if op == 0x7C:
        return fetch + 2 + 4
    if op == 0xDC:
        return fetch + 12
    if op == 0x20:
        return fetch + 2 + 8
    if op == 0xFC:
        return fetch + 2 + 8 + 4
    if op == 0x22:
        return fetch + 2 + 12
    if op == 0x60:
        return fetch + 6 + 8
    if op == 0x6B:
        return fetch + 4 + 12
    if op in (0x44, 0x54):
        return fetch + 4 + 8
    return fetch + 16


# ----------------------------------------------------------- C codegen ----

def z_bit_expr(val_expr, bits8):
    """Branchless PF_Z (0x02): 2 when val == 0 else 0, zero ternary branches."""
    if bits8:
        return "((((uint32_t)(uint8_t)(%s) - 1u) >> 30) & PF_Z)" % val_expr
    return "((((uint32_t)(uint16_t)(%s) - 1u) >> 30) & PF_Z)" % val_expr


def emit_flags_nz(lines, val_expr, bits8, live):
    ln = live & (PF_N | PF_Z)
    if not ln:
        return
    z_e = z_bit_expr(val_expr, bits8)
    if bits8:
        if ln == (PF_N | PF_Z):
            lines.append("    p = (uint8_t)((p & ~(PF_N | PF_Z)) | ((%s) & 0x80u) | %s);" % (val_expr, z_e))
        elif ln == PF_N:
            lines.append("    p = (uint8_t)((p & ~PF_N) | ((%s) & 0x80u));" % val_expr)
        else:
            lines.append("    p = (uint8_t)((p & ~PF_Z) | %s);" % z_e)
    else:
        if ln == (PF_N | PF_Z):
            lines.append("    p = (uint8_t)((p & ~(PF_N | PF_Z)) | (((%s) >> 8) & 0x80u) | %s);" % (val_expr, z_e))
        elif ln == PF_N:
            lines.append("    p = (uint8_t)((p & ~PF_N) | (((%s) >> 8) & 0x80u));" % val_expr)
        else:
            lines.append("    p = (uint8_t)((p & ~PF_Z) | %s);" % z_e)


def is_iram_abs16(a16, width_bytes):
    limit = 0x0FFF - (width_bytes - 1)
    return a16 <= limit or (0x3000 <= a16 <= (0x3000 + limit))


def emit_mem_read(lines, dst, am, operand, width_bytes, xf, rom, max_rom_bank, last_fetch):
    """Emits load of 8-bit or 16-bit value into `dst`."""
    b8 = (width_bytes == 1)

    if am == "dp":
        o = operand[0]
        lines.append("    %s(%s, 0x%02Xu);" % ("NAT_DP_RD8" if b8 else "NAT_DP_RD16", dst, o))
        return
    if am in ("dpix", "dpiy"):
        o = operand[0]
        idx = "x" if am == "dpix" else "y"
        lines.append("    budget -= 2;")
        if xf:
            lines.append("    %s(%s, 0x%02Xu + %s);" % ("NAT_DP_RD8" if b8 else "NAT_DP_RD16", dst, o, idx))
        else:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
            if b8:
                lines.append("    NAT_RD8(%s, (uint16_t)(d + 0x%02Xu + %s));" % (dst, o, idx))
            else:
                lines.append("    NAT_RD16(%s, (uint16_t)(d + 0x%02Xu + %s), 1);" % (dst, o, idx))
        return
    if am == "long":
        a24 = operand[0] | (operand[1] << 8) | (operand[2] << 16)
        bk = operand[2]
        if 0xC0 <= bk <= max_rom_bank and ((a24 - 0xC00000) + width_bytes <= ((max_rom_bank - 0xBF) << 16)):
            roff = a24 - 0xC00000
            if b8:
                val = rom[roff]
                lines.append("    budget -= 2; %s = 0x%02Xu; mdr = 0x%02Xu;" % (dst, val, val))
            else:
                val = rom[roff] | (rom[roff + 1] << 8)
                lines.append("    budget -= 4; %s = 0x%04Xu; mdr = 0x%02Xu;" % (dst, val, rom[roff + 1]))
            return
        if 0x40 <= bk <= 0x4F:
            lines.append("    %s(%s, 0x%06Xu);" % ("NAT_BW_RD8" if b8 else "NAT_BW_RD16", dst, a24))
            return
        lines.append("    mdr = 0x%02Xu;" % last_fetch)
        if b8:
            lines.append("    NAT_RD8(%s, 0x%06Xu);" % (dst, a24))
        else:
            lines.append("    NAT_RD16(%s, 0x%06Xu, 0);" % (dst, a24))
        return
    if am == "longx":
        a24 = operand[0] | (operand[1] << 8) | (operand[2] << 16)
        bk = operand[2]
        max_x = 0xFF if xf else 0xFFFF
        rom_lim = 0xC00000 + ((max_rom_bank - 0xBF) << 16)
        if 0xC0 <= bk <= max_rom_bank and (a24 + max_x + width_bytes <= rom_lim):
            roff = a24 - 0xC00000
            if b8:
                lines.append("    budget -= 2; %s = cpu_native_rom[0x%06Xu + x]; mdr = %s;" % (dst, roff, dst))
            else:
                lines.append("    budget -= 4; memcpy(&%s, cpu_native_rom + 0x%06Xu + x, 2); mdr = (uint8_t)(%s >> 8);" % (dst, roff, dst))
            return
        if 0x40 <= bk <= 0x4F and (a24 + max_x + width_bytes <= 0x500000):
            lines.append("    %s(%s, 0x%06Xu + x);" % ("NAT_BW_RD8" if b8 else "NAT_BW_RD16", dst, a24))
            return
        lines.append("    mdr = 0x%02Xu;" % last_fetch)
        if b8:
            lines.append("    NAT_RD8(%s, (0x%06Xu + x) & 0xFFFFFFu);" % (dst, a24))
        else:
            lines.append("    NAT_RD16(%s, (0x%06Xu + x) & 0xFFFFFFu, 0);" % (dst, a24))
        return

    lines.append("    mdr = 0x%02Xu;" % last_fetch)
    if am == "abs":
        a16 = operand[0] | (operand[1] << 8)
        if is_iram_abs16(a16, width_bytes):
            lines.append("    %s(%s, 0x%04Xu);" % ("NAT_IRAM_ABS_RD8" if b8 else "NAT_IRAM_ABS_RD16", dst, a16))
        elif b8:
            lines.append("    NAT_RD8(%s, ((uint32_t)db << 16) | 0x%04Xu);" % (dst, a16))
        else:
            lines.append("    NAT_RD16(%s, ((uint32_t)db << 16) | 0x%04Xu, 0);" % (dst, a16))
        return
    if am in ("absx", "absy"):
        a16 = operand[0] | (operand[1] << 8)
        idx = "x" if am == "absx" else "y"
        if not xf:
            lines.append("    budget -= 2;")
        else:
            lines.append("    budget -= (((0x%02Xu + (uint32_t)%s) >> 7) & 2u);" % (a16 & 0xFF, idx))
        if xf and is_iram_abs16(a16, width_bytes) and is_iram_abs16(a16 + 0xFF, width_bytes):
            lines.append("    %s(%s, 0x%04Xu + %s);" % ("NAT_IRAM_ABS_RD8" if b8 else "NAT_IRAM_ABS_RD16", dst, a16, idx))
        elif b8:
            lines.append("    NAT_RD8(%s, ((((uint32_t)db << 16) | 0x%04Xu) + %s) & 0xFFFFFFu);" % (dst, a16, idx))
        else:
            lines.append("    NAT_RD16(%s, ((((uint32_t)db << 16) | 0x%04Xu) + %s) & 0xFFFFFFu, 0);" % (dst, a16, idx))
        return
    if am == "ind":
        o = operand[0]
        lines.append("    { uint16_t base_; NAT_DP_RD16(base_, 0x%02Xu);" % o)
        if b8:
            lines.append("      NAT_RD8(%s, ((uint32_t)db << 16) | base_); }" % dst)
        else:
            lines.append("      NAT_RD16(%s, ((uint32_t)db << 16) | base_, 0); }" % dst)
        return
    if am == "indx":
        o = operand[0]
        lines.append("    budget -= 2;")
        if xf:
            lines.append("    { uint16_t base_; NAT_DP_RD16(base_, 0x%02Xu + x);" % o)
        else:
            lines.append("    { uint16_t base_; NAT_RD16(base_, (uint16_t)(d + 0x%02Xu + x), 1);" % o)
        if b8:
            lines.append("      NAT_RD8(%s, ((uint32_t)db << 16) | base_); }" % dst)
        else:
            lines.append("      NAT_RD16(%s, ((uint32_t)db << 16) | base_, 0); }" % dst)
        return
    if am == "indy":
        o = operand[0]
        lines.append("    { uint16_t base_; NAT_DP_RD16(base_, 0x%02Xu);" % o)
        if not xf:
            lines.append("      budget -= 2;")
        else:
            lines.append("      budget -= ((((base_ & 0xFFu) + y) >> 7) & 2u);")
        if b8:
            lines.append("      NAT_RD8(%s, ((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu); }" % dst)
        else:
            lines.append("      NAT_RD16(%s, ((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu, 0); }" % dst)
        return
    if am == "indl":
        o = operand[0]
        lines.append("    { uint32_t ea_; NAT_DP_PTR24(ea_, 0x%02Xu);" % o)
        if b8:
            lines.append("      NAT_RD8(%s, ea_); }" % dst)
        else:
            lines.append("      NAT_RD16(%s, ea_, 0); }" % dst)
        return
    if am == "indly":
        o = operand[0]
        lines.append("    { uint32_t ea_; NAT_DP_PTR24(ea_, 0x%02Xu); ea_ = (ea_ + y) & 0xFFFFFFu;" % o)
        if b8:
            lines.append("      NAT_RD8(%s, ea_); }" % dst)
        else:
            lines.append("      NAT_RD16(%s, ea_, 0); }" % dst)
        return
    if am == "sr":
        o = operand[0]
        lines.append("    budget -= 2;")
        if b8:
            lines.append("    NAT_RD8(%s, (uint16_t)(s + 0x%02Xu));" % (dst, o))
        else:
            lines.append("    NAT_RD16(%s, (uint16_t)(s + 0x%02Xu), 1);" % (dst, o))
        return
    if am == "sriy":
        o = operand[0]
        lines.append("    budget -= 2;")
        lines.append("    { uint16_t base_; NAT_RD16(base_, (uint16_t)(s + 0x%02Xu), 1); budget -= 2;" % o)
        if b8:
            lines.append("      NAT_RD8(%s, ((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu); }" % dst)
        else:
            lines.append("      NAT_RD16(%s, ((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu, 0); }" % dst)
        return
    raise ValueError(am)


def emit_mem_write(lines, val_expr, am, operand, width_bytes, xf, last_fetch):
    """Emits store of 8-bit or 16-bit `val_expr`."""
    b8 = (width_bytes == 1)

    if am == "dp":
        o = operand[0]
        lines.append("    %s(0x%02Xu, %s);" % ("NAT_DP_WR8" if b8 else "NAT_DP_WR16", o, val_expr))
        return
    if am in ("dpix", "dpiy"):
        o = operand[0]
        idx = "x" if am == "dpix" else "y"
        lines.append("    budget -= 2;")
        if xf:
            lines.append("    %s(0x%02Xu + %s, %s);" % ("NAT_DP_WR8" if b8 else "NAT_DP_WR16", o, idx, val_expr))
        else:
            if b8:
                lines.append("    NAT_WR8((uint16_t)(d + 0x%02Xu + %s), %s);" % (o, idx, val_expr))
            else:
                lines.append("    NAT_WR16((uint16_t)(d + 0x%02Xu + %s), %s, 1);" % (o, idx, val_expr))
        return
    if am == "abs":
        a16 = operand[0] | (operand[1] << 8)
        if is_iram_abs16(a16, width_bytes):
            lines.append("    %s(0x%04Xu, %s);" % ("NAT_IRAM_ABS_WR8" if b8 else "NAT_IRAM_ABS_WR16", a16, val_expr))
        elif b8:
            lines.append("    NAT_WR8(((uint32_t)db << 16) | 0x%04Xu, %s);" % (a16, val_expr))
        else:
            lines.append("    NAT_WR16(((uint32_t)db << 16) | 0x%04Xu, %s, 0);" % (a16, val_expr))
        return
    if am in ("absx", "absy"):
        a16 = operand[0] | (operand[1] << 8)
        idx = "x" if am == "absx" else "y"
        lines.append("    budget -= 2;")
        if xf and is_iram_abs16(a16, width_bytes) and is_iram_abs16(a16 + 0xFF, width_bytes):
            lines.append("    %s(0x%04Xu + %s, %s);" % ("NAT_IRAM_ABS_WR8" if b8 else "NAT_IRAM_ABS_WR16", a16, idx, val_expr))
        elif b8:
            lines.append("    NAT_WR8(((((uint32_t)db << 16) | 0x%04Xu) + %s) & 0xFFFFFFu, %s);" % (a16, idx, val_expr))
        else:
            lines.append("    NAT_WR16(((((uint32_t)db << 16) | 0x%04Xu) + %s) & 0xFFFFFFu, %s, 0);" % (a16, idx, val_expr))
        return
    if am == "long":
        a24 = operand[0] | (operand[1] << 8) | (operand[2] << 16)
        bk = operand[2]
        if 0x40 <= bk <= 0x4F:
            lines.append("    %s(0x%06Xu, %s);" % ("NAT_BW_WR8" if b8 else "NAT_BW_WR16", a24, val_expr))
        elif b8:
            lines.append("    NAT_WR8(0x%06Xu, %s);" % (a24, val_expr))
        else:
            lines.append("    NAT_WR16(0x%06Xu, %s, 0);" % (a24, val_expr))
        return
    if am == "longx":
        a24 = operand[0] | (operand[1] << 8) | (operand[2] << 16)
        bk = operand[2]
        max_x = 0xFF if xf else 0xFFFF
        if 0x40 <= bk <= 0x4F and (a24 + max_x + width_bytes <= 0x500000):
            lines.append("    %s(0x%06Xu + x, %s);" % ("NAT_BW_WR8" if b8 else "NAT_BW_WR16", a24, val_expr))
        elif b8:
            lines.append("    NAT_WR8((0x%06Xu + x) & 0xFFFFFFu, %s);" % (a24, val_expr))
        else:
            lines.append("    NAT_WR16((0x%06Xu + x) & 0xFFFFFFu, %s, 0);" % (a24, val_expr))
        return
    lines.append("    mdr = 0x%02Xu;" % last_fetch)
    if am == "ind":
        o = operand[0]
        lines.append("    { uint16_t base_; NAT_DP_RD16(base_, 0x%02Xu);" % o)
        if b8:
            lines.append("      NAT_WR8(((uint32_t)db << 16) | base_, %s); }" % val_expr)
        else:
            lines.append("      NAT_WR16(((uint32_t)db << 16) | base_, %s, 0); }" % val_expr)
        return
    if am == "indx":
        o = operand[0]
        lines.append("    budget -= 2;")
        if xf:
            lines.append("    { uint16_t base_; NAT_DP_RD16(base_, 0x%02Xu + x);" % o)
        else:
            lines.append("    { uint16_t base_; NAT_RD16(base_, (uint16_t)(d + 0x%02Xu + x), 1);" % o)
        if b8:
            lines.append("      NAT_WR8(((uint32_t)db << 16) | base_, %s); }" % val_expr)
        else:
            lines.append("      NAT_WR16(((uint32_t)db << 16) | base_, %s, 0); }" % val_expr)
        return
    if am == "indy":
        o = operand[0]
        lines.append("    { uint16_t base_; NAT_DP_RD16(base_, 0x%02Xu); budget -= 2;" % o)
        if b8:
            lines.append("      NAT_WR8(((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu, %s); }" % val_expr)
        else:
            lines.append("      NAT_WR16(((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu, %s, 0); }" % val_expr)
        return
    if am == "indl":
        o = operand[0]
        lines.append("    { uint32_t ea_; NAT_DP_PTR24(ea_, 0x%02Xu);" % o)
        if b8:
            lines.append("      NAT_WR8(ea_, %s); }" % val_expr)
        else:
            lines.append("      NAT_WR16(ea_, %s, 0); }" % val_expr)
        return
    if am == "indly":
        o = operand[0]
        lines.append("    { uint32_t ea_; NAT_DP_PTR24(ea_, 0x%02Xu); ea_ = (ea_ + y) & 0xFFFFFFu;" % o)
        if b8:
            lines.append("      NAT_WR8(ea_, %s); }" % val_expr)
        else:
            lines.append("      NAT_WR16(ea_, %s, 0); }" % val_expr)
        return
    if am == "sr":
        o = operand[0]
        lines.append("    budget -= 2;")
        if b8:
            lines.append("    NAT_WR8((uint16_t)(s + 0x%02Xu), %s);" % (o, val_expr))
        else:
            lines.append("    NAT_WR16((uint16_t)(s + 0x%02Xu), %s, 1);" % (o, val_expr))
        return
    if am == "sriy":
        o = operand[0]
        lines.append("    budget -= 2;")
        lines.append("    { uint16_t base_; NAT_RD16(base_, (uint16_t)(s + 0x%02Xu), 1); budget -= 2;" % o)
        if b8:
            lines.append("      NAT_WR8(((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu, %s); }" % val_expr)
        else:
            lines.append("      NAT_WR16(((((uint32_t)db << 16) | base_) + y) & 0xFFFFFFu, %s, 0); }" % val_expr)
        return
    raise ValueError(am)


def emit_rmw_transform(lines, kind, var, b8, live):
    if kind == "asl":
        if live & PF_C:
            sh = 7 if b8 else 15
            lines.append("      p = (uint8_t)((p & ~PF_C) | (%s >> %d));" % (var, sh))
        lines.append("      %s = (%s)(%s << 1);" % (var, "uint8_t" if b8 else "uint16_t", var))
        emit_flags_nz(lines, var, b8, live)
    elif kind == "lsr":
        if live & PF_C:
            lines.append("      p = (uint8_t)((p & ~PF_C) | (%s & 1u));" % var)
        lines.append("      %s >>= 1;" % var)
        emit_flags_nz(lines, var, b8, live)
    elif kind == "rol":
        sh = 7 if b8 else 15
        tp = "uint8_t" if b8 else "uint16_t"
        lines.append("      { %s cin_ = p & PF_C;" % tp)
        if live & PF_C:
            lines.append("        p = (uint8_t)((p & ~PF_C) | (%s >> %d));" % (var, sh))
        lines.append("        %s = (%s)((%s << 1) | cin_); }" % (var, tp, var))
        emit_flags_nz(lines, var, b8, live)
    elif kind == "ror":
        sh = 7 if b8 else 15
        tp = "uint8_t" if b8 else "uint16_t"
        lines.append("      { %s cin_ = (%s)((p & PF_C) << %d);" % (tp, tp, sh))
        if live & PF_C:
            lines.append("        p = (uint8_t)((p & ~PF_C) | (%s & 1u));" % var)
        lines.append("        %s = (%s)((%s >> 1) | cin_); }" % (var, tp, var))
        emit_flags_nz(lines, var, b8, live)
    elif kind == "inc":
        lines.append("      %s++;" % var)
        emit_flags_nz(lines, var, b8, live)
    elif kind == "dec":
        lines.append("      %s--;" % var)
        emit_flags_nz(lines, var, b8, live)
    elif kind == "tsb":
        if live & PF_Z:
            mask = "(a & 0xFFu)" if b8 else "a"
            lines.append("      p = (uint8_t)((p & ~PF_Z) | %s);" % z_bit_expr("%s & %s" % (var, mask), b8))
        lines.append("      %s = (%s)(%s | a);" % (var, "uint8_t" if b8 else "uint16_t", var))
    elif kind == "trb":
        if live & PF_Z:
            mask = "(a & 0xFFu)" if b8 else "a"
            lines.append("      p = (uint8_t)((p & ~PF_Z) | %s);" % z_bit_expr("%s & %s" % (var, mask), b8))
        lines.append("      %s = (%s)(%s & ~a);" % (var, "uint8_t" if b8 else "uint16_t", var))
    else:
        raise ValueError(kind)


def emit_alu_op(lines, kind, val_expr, mf, live):
    b8 = bool(mf)
    if kind == "ora":
        if b8:
            lines.append("      a = (uint16_t)(a | (%s));" % val_expr)
            emit_flags_nz(lines, "(uint8_t)a", True, live)
        else:
            lines.append("      a |= (%s);" % val_expr)
            emit_flags_nz(lines, "a", False, live)
    elif kind == "and":
        if b8:
            lines.append("      a = (uint16_t)(a & (0xFF00u | (%s)));" % val_expr)
            emit_flags_nz(lines, "(uint8_t)a", True, live)
        else:
            lines.append("      a &= (%s);" % val_expr)
            emit_flags_nz(lines, "a", False, live)
    elif kind == "eor":
        if b8:
            lines.append("      a = (uint16_t)(a ^ (%s));" % val_expr)
            emit_flags_nz(lines, "(uint8_t)a", True, live)
        else:
            lines.append("      a ^= (%s);" % val_expr)
            emit_flags_nz(lines, "a", False, live)
    elif kind == "lda":
        if b8:
            lines.append("      a = (uint16_t)((a & 0xFF00u) | (%s));" % val_expr)
            emit_flags_nz(lines, "(uint8_t)a", True, live)
        else:
            lines.append("      a = (%s);" % val_expr)
            emit_flags_nz(lines, "a", False, live)
    elif kind == "cmp":
        if not (live & (PF_N | PF_Z | PF_C)):
            lines.append("      (void)(%s);" % val_expr)
            return
        if b8:
            lines.append("      { uint32_t r_ = (uint32_t)(a & 0xFFu) - (uint32_t)(uint8_t)(%s);" % val_expr)
            if live & PF_C:
                lines.append("        p = (uint8_t)((p & ~PF_C) | ((~r_) >> 31));")
            emit_flags_nz(lines, "(uint8_t)r_", True, live)
            lines.append("      }")
        else:
            lines.append("      { uint32_t r_ = (uint32_t)a - (uint32_t)(uint16_t)(%s);" % val_expr)
            if live & PF_C:
                lines.append("        p = (uint8_t)((p & ~PF_C) | ((~r_) >> 31));")
            emit_flags_nz(lines, "(uint16_t)r_", False, live)
            lines.append("      }")
    elif kind in ("adc", "sbc"):
        is_sbc = (kind == "sbc")
        if b8:
            lines.append("      { uint32_t d_ = %s;" % (
                "((uint32_t)(uint8_t)(%s) ^ 0xFFu)" % val_expr if is_sbc else "(uint32_t)(uint8_t)(%s)" % val_expr))
            lines.append("        uint32_t a0_ = a & 0xFFu;")
            lines.append("        uint32_t r_ = a0_ + d_ + (p & PF_C);")
            clr = live & PF_NVZC
            if clr:
                parts = []
                if live & PF_V:
                    parts.append("(((~(a0_ ^ d_) & (a0_ ^ r_)) & 0x80u) >> 1)")
                if live & PF_C:
                    parts.append("(r_ >> 8)")
                if live & PF_N:
                    parts.append("(r_ & 0x80u)")
                if live & PF_Z:
                    parts.append(z_bit_expr("r_ & 0xFFu", True))
                lines.append("        p = (uint8_t)((p & ~0x%02Xu) | %s);" % (clr, " | ".join(parts)))
            lines.append("        a = (uint16_t)((a & 0xFF00u) | (r_ & 0xFFu)); }")
        else:
            lines.append("      { uint32_t d_ = %s;" % (
                "((uint32_t)(uint16_t)(%s) ^ 0xFFFFu)" % val_expr if is_sbc else "(uint32_t)(uint16_t)(%s)" % val_expr))
            lines.append("        uint32_t a0_ = a;")
            lines.append("        uint32_t r_ = a0_ + d_ + (p & PF_C);")
            clr = live & PF_NVZC
            if clr:
                parts = []
                if live & PF_V:
                    parts.append("(((~(a0_ ^ d_) & (a0_ ^ r_)) & 0x8000u) >> 9)")
                if live & PF_C:
                    parts.append("(r_ >> 16)")
                if live & PF_N:
                    parts.append("((r_ >> 8) & 0x80u)")
                if live & PF_Z:
                    parts.append(z_bit_expr("r_ & 0xFFFFu", False))
                lines.append("        p = (uint8_t)((p & ~0x%02Xu) | %s);" % (clr, " | ".join(parts)))
            lines.append("        a = (uint16_t)r_; }")
    else:
        raise ValueError(kind)


def label_name(lbl_prefix, bank, pc16, mx):
    return "%s_%02X_%04X_%d" % (lbl_prefix, bank, pc16, mx)


def emit_goto_or_exit(lbl_prefix, bank, pc16, mx, local_leaders, all_leaders, cold_leaders=None):
    if (bank, pc16, mx) in local_leaders:
        return "goto %s;" % label_name(lbl_prefix, bank, pc16, mx)
    if (bank, pc16, mx) in all_leaders:
        return "pb = 0x%02Xu; pc = 0x%04Xu; goto nat_cross_exit;" % (bank, pc16)
    if cold_leaders and (bank, pc16, mx) in cold_leaders:
        return "pb = 0x%02Xu; pc = 0x%04Xu; goto nat_cold_exit;" % (bank, pc16)
    return "pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit;" % (bank, pc16)


def emit_insn(lines, lbl_prefix, rom, max_rom_bank, bank, pc16, mx, op, operand, live_out, is_last, local_leaders, all_leaders, local_dyn_mxs, cold_leaders=None):
    """Emits cycle-exact C statements for one 65c816 instruction on SA-1."""
    mf = 1 if (mx & 2) else 0
    xf = 1 if (mx & 1) else 0
    wb_m = 1 if mf else 2
    wb_x = 1 if xf else 2
    n = insn_len(op, mx)
    nxt = (pc16 + n) & 0xFFFF
    off = ((bank - 0xC0) << 16) | pc16
    last_fetch = rom[off + n - 1]
    sc = 2 * n

    # 1. Main ALU + STA group
    if op in ALU_MAP:
        kind, am = ALU_MAP[op]
        lines.append("    budget -= %d;" % sc)
        if kind == "sta":
            val_expr = "(uint8_t)a" if mf else "a"
            emit_mem_write(lines, val_expr, am, operand, wb_m, xf, last_fetch)
            return
        if am == "imm":
            imm = operand[0] if mf else (operand[0] | (operand[1] << 8))
            if is_last:
                lines.append("    mdr = 0x%02Xu;" % last_fetch)
            lines.append("    {")
            emit_alu_op(lines, kind, "0x%Xu" % imm, mf, live_out)
            lines.append("    }")
            return
        tp = "uint8_t" if mf else "uint16_t"
        lines.append("    { %s v_;" % tp)
        emit_mem_read(lines, "v_", am, operand, wb_m, xf, rom, max_rom_bank, last_fetch)
        emit_alu_op(lines, kind, "v_", mf, live_out)
        lines.append("    }")
        return

    # 2. BIT #imm (0x89) and BIT mem
    if op == 0x89:
        lines.append("    budget -= %d;" % sc)
        imm = operand[0] if mf else (operand[0] | (operand[1] << 8))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        if live_out & PF_Z:
            mask = "(a & 0x%02Xu)" % imm if mf else "(a & 0x%04Xu)" % imm
            lines.append("    p = (uint8_t)((p & ~PF_Z) | %s);" % z_bit_expr(mask, bool(mf)))
        return

    if op in BIT_MAP:
        am = BIT_MAP[op]
        tp = "uint8_t" if mf else "uint16_t"
        lines.append("    budget -= %d;" % sc)
        lines.append("    { %s v_;" % tp)
        emit_mem_read(lines, "v_", am, operand, wb_m, xf, rom, max_rom_bank, last_fetch)
        lb = live_out & (PF_N | PF_V | PF_Z)
        if lb:
            parts = []
            if mf:
                if lb & (PF_N | PF_V):
                    parts.append("(v_ & 0x%02Xu)" % (lb & 0xC0))
                if lb & PF_Z:
                    parts.append(z_bit_expr("(a & 0xFFu) & v_", True))
            else:
                if lb & (PF_N | PF_V):
                    parts.append("((v_ >> 8) & 0x%02Xu)" % (lb & 0xC0))
                if lb & PF_Z:
                    parts.append(z_bit_expr("a & v_", False))
            lines.append("      p = (uint8_t)((p & ~0x%02Xu) | %s);" % (lb, " | ".join(parts)))
        else:
            lines.append("      (void)v_;")
        lines.append("    }")
        return

    # 3. STZ
    if op in STZ_MAP:
        lines.append("    budget -= %d;" % sc)
        emit_mem_write(lines, "0u", STZ_MAP[op], operand, wb_m, xf, last_fetch)
        return

    # 4. LDX, LDY, CPX, CPY
    if op in IDX_LOAD_MAP:
        kind, am = IDX_LOAD_MAP[op]
        b8 = bool(xf)
        lines.append("    budget -= %d;" % sc)
        if am == "imm":
            imm = operand[0] if b8 else (operand[0] | (operand[1] << 8))
            if is_last:
                lines.append("    mdr = 0x%02Xu;" % last_fetch)
            if kind in ("ldx", "ldy"):
                reg = "x" if kind == "ldx" else "y"
                lines.append("    %s = 0x%Xu;" % (reg, imm))
                emit_flags_nz(lines, reg, b8, live_out)
            else:
                reg = "x" if kind == "cpx" else "y"
                if live_out & (PF_N | PF_Z | PF_C):
                    lines.append("    { uint32_t r_ = (uint32_t)%s - 0x%Xu;" % (reg, imm))
                    if live_out & PF_C:
                        lines.append("      p = (uint8_t)((p & ~PF_C) | ((~r_) >> 31));")
                    emit_flags_nz(lines, "(%s)r_" % ("uint8_t" if b8 else "uint16_t"), b8, live_out)
                    lines.append("    }")
            return
        tp = "uint8_t" if b8 else "uint16_t"
        lines.append("    { %s v_;" % tp)
        emit_mem_read(lines, "v_", am, operand, wb_x, xf, rom, max_rom_bank, last_fetch)
        if kind in ("ldx", "ldy"):
            reg = "x" if kind == "ldx" else "y"
            lines.append("      %s = v_;" % reg)
            emit_flags_nz(lines, "v_", b8, live_out)
        else:
            reg = "x" if kind == "cpx" else "y"
            if live_out & (PF_N | PF_Z | PF_C):
                lines.append("      uint32_t r_ = (uint32_t)%s - (uint32_t)v_;" % reg)
                if live_out & PF_C:
                    lines.append("      p = (uint8_t)((p & ~PF_C) | ((~r_) >> 31));")
                emit_flags_nz(lines, "(%s)r_" % tp, b8, live_out)
            else:
                lines.append("      (void)v_;")
        lines.append("    }")
        return

    # 5. STX, STY
    if op in IDX_STORE_MAP:
        reg, am = IDX_STORE_MAP[op]
        val_expr = "(uint8_t)%s" % reg if xf else reg
        lines.append("    budget -= %d;" % sc)
        emit_mem_write(lines, val_expr, am, operand, wb_x, xf, last_fetch)
        return

    # 6. RMW + TSB/TRB
    if op in RMW_MAP:
        kind, am = RMW_MAP[op]
        b8 = bool(mf)
        tp = "uint8_t" if b8 else "uint16_t"
        if am == "acc":
            lines.append("    budget -= %d;" % (sc + 2))
            if is_last:
                lines.append("    mdr = 0x%02Xu;" % last_fetch)
            lines.append("    { %s v_ = (%s)a;" % (tp, tp))
            emit_rmw_transform(lines, kind, "v_", b8, live_out)
            if b8:
                lines.append("      a = (uint16_t)((a & 0xFF00u) | v_); }")
            else:
                lines.append("      a = v_; }")
            return
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        lines.append("    { %s v_;" % tp)
        if am == "dp":
            o = operand[0]
            lines.append("      %s(v_, 0x%02Xu); budget -= 2;" % ("NAT_DP_RD8" if b8 else "NAT_DP_RD16", o))
            emit_rmw_transform(lines, kind, "v_", b8, live_out)
            lines.append("      %s(0x%02Xu, v_); }" % ("NAT_DP_WR8" if b8 else "NAT_DP_WR16_RMW", o))
            return
        if am == "dpix":
            o = operand[0]
            lines.append("      budget -= 2;")
            if xf:
                lines.append("      %s(v_, 0x%02Xu + x); budget -= 2;" % ("NAT_DP_RD8" if b8 else "NAT_DP_RD16", o))
                emit_rmw_transform(lines, kind, "v_", b8, live_out)
                lines.append("      %s(0x%02Xu + x, v_); }" % ("NAT_DP_WR8" if b8 else "NAT_DP_WR16_RMW", o))
            else:
                lines.append("      uint16_t ea_ = (uint16_t)(d + 0x%02Xu + x);" % o)
                lines.append("      %s; budget -= 2;" % ("NAT_RD8(v_, ea_)" if b8 else "NAT_RD16(v_, ea_, 1)"))
                emit_rmw_transform(lines, kind, "v_", b8, live_out)
                lines.append("      %s; }" % ("NAT_WR8(ea_, v_)" if b8 else "NAT_WR16_RMW(ea_, v_, 1)"))
            return
        if am == "abs":
            a16 = operand[0] | (operand[1] << 8)
            if is_iram_abs16(a16, wb_m):
                lines.append("      %s(v_, 0x%04Xu); budget -= 2;" % ("NAT_IRAM_ABS_RD8" if b8 else "NAT_IRAM_ABS_RD16", a16))
                emit_rmw_transform(lines, kind, "v_", b8, live_out)
                lines.append("      %s(0x%04Xu, v_); }" % ("NAT_IRAM_ABS_WR8" if b8 else "NAT_IRAM_ABS_WR16_RMW", a16))
            else:
                lines.append("      uint32_t ea_ = ((uint32_t)db << 16) | 0x%04Xu;" % a16)
                lines.append("      %s; budget -= 2;" % ("NAT_RD8(v_, ea_)" if b8 else "NAT_RD16(v_, ea_, 0)"))
                emit_rmw_transform(lines, kind, "v_", b8, live_out)
                lines.append("      %s; }" % ("NAT_WR8(ea_, v_)" if b8 else "NAT_WR16_RMW(ea_, v_, 0)"))
            return
        if am == "absx":
            a16 = operand[0] | (operand[1] << 8)
            lines.append("      budget -= 2;")
            if xf and is_iram_abs16(a16, wb_m) and is_iram_abs16(a16 + 0xFF, wb_m):
                lines.append("      uint16_t o16_ = (uint16_t)(0x%04Xu + x);" % a16)
                lines.append("      %s(v_, o16_); budget -= 2;" % ("NAT_IRAM_ABS_RD8" if b8 else "NAT_IRAM_ABS_RD16"))
                emit_rmw_transform(lines, kind, "v_", b8, live_out)
                lines.append("      %s(o16_, v_); }" % ("NAT_IRAM_ABS_WR8" if b8 else "NAT_IRAM_ABS_WR16_RMW"))
            else:
                lines.append("      uint32_t ea_ = ((((uint32_t)db << 16) | 0x%04Xu) + x) & 0xFFFFFFu;" % a16)
                lines.append("      %s; budget -= 2;" % ("NAT_RD8(v_, ea_)" if b8 else "NAT_RD16(v_, ea_, 0)"))
                emit_rmw_transform(lines, kind, "v_", b8, live_out)
                lines.append("      %s; }" % ("NAT_WR8(ea_, v_)" if b8 else "NAT_WR16_RMW(ea_, v_, 0)"))
            return
        raise ValueError(am)

    # 7. Implied index / transfer / flag / stack ops
    if op in (0xE8, 0xC8, 0xCA, 0x88):  # INX, INY, DEX, DEY
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        reg = "x" if op in (0xE8, 0xCA) else "y"
        delta = "+ 1u" if op in (0xE8, 0xC8) else "- 1u"
        if xf:
            lines.append("    %s = (%s %s) & 0xFFu;" % (reg, reg, delta))
        else:
            lines.append("    %s = (uint16_t)(%s %s);" % (reg, reg, delta))
        emit_flags_nz(lines, reg, bool(xf), live_out)
        return

    if op in (0xAA, 0xA8):  # TAX, TAY
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        reg = "x" if op == 0xAA else "y"
        lines.append("    %s = %s;" % (reg, "(a & 0xFFu)" if xf else "a"))
        emit_flags_nz(lines, reg, bool(xf), live_out)
        return

    if op in (0x8A, 0x98):  # TXA, TYA
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        src = "x" if op == 0x8A else "y"
        if mf:
            lines.append("    a = (uint16_t)((a & 0xFF00u) | (%s & 0xFFu));" % src)
            emit_flags_nz(lines, "(uint8_t)a", True, live_out)
        else:
            lines.append("    a = %s;" % src)
            emit_flags_nz(lines, "a", False, live_out)
        return

    if op in (0x9B, 0xBB):  # TXY, TYX
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        dst, src = ("y", "x") if op == 0x9B else ("x", "y")
        lines.append("    %s = %s;" % (dst, "(%s & 0xFFu)" % src if xf else src))
        emit_flags_nz(lines, dst, bool(xf), live_out)
        return

    if op == 0x9A:  # TXS
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    s = x;")
        return

    if op == 0xBA:  # TSX
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    x = %s;" % ("(s & 0xFFu)" if xf else "s"))
        emit_flags_nz(lines, "x", bool(xf), live_out)
        return

    if op == 0x1B:  # TCS
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    s = a;")
        return

    if op == 0x3B:  # TSC
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    a = s;")
        emit_flags_nz(lines, "a", False, live_out)
        return

    if op == 0x5B:  # TCD (block terminator)
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 2, last_fetch))
        lines.append("    d = a;")
        emit_flags_nz(lines, "d", False, live_out)
        lines.append("    if (__builtin_expect(!NAT_DP_FAST_OK(d), 0)) { pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit; }" % (bank, nxt))
        lines.append("    dp_fast = iram + (d & 0xFFFu);")
        return

    if op == 0x7B:  # TDC
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    a = d;")
        emit_flags_nz(lines, "a", False, live_out)
        return

    if op == 0xEB:  # XBA
        lines.append("    budget -= %d;" % (sc + 4))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    a = (uint16_t)((a >> 8) | (a << 8));")
        emit_flags_nz(lines, "(uint8_t)a", True, live_out)
        return

    if op in (0x18, 0x38, 0x58, 0x78, 0xB8, 0xD8, 0xF8):
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        if op == 0x18 and (live_out & PF_C):
            lines.append("    p &= (uint8_t)~PF_C;")
        elif op == 0x38 and (live_out & PF_C):
            lines.append("    p |= PF_C;")
        elif op == 0x58:
            lines.append("    p &= (uint8_t)~PF_I;")
        elif op == 0x78:
            lines.append("    p |= PF_I;")
        elif op == 0xB8 and (live_out & PF_V):
            lines.append("    p &= (uint8_t)~PF_V;")
        elif op == 0xD8:
            lines.append("    p &= (uint8_t)~PF_D;")
        elif op == 0xF8:
            lines.append("    p |= PF_D; pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit;" % (bank, nxt))
        return

    if op == 0xC2:  # REP
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    p &= (uint8_t)~0x%02Xu;" % operand[0])
        return

    if op == 0xE2:  # SEP
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        lines.append("    p |= 0x%02Xu;" % operand[0])
        if operand[0] & PF_X:
            lines.append("    x &= 0xFFu; y &= 0xFFu;")
        if operand[0] & PF_D:
            lines.append("    pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit;" % (bank, nxt))
        return

    if op == 0xEA:  # NOP
        lines.append("    budget -= %d;" % (sc + 2))
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        return

    if op == 0x42:  # WDM
        lines.append("    budget -= %d;" % sc)
        if is_last:
            lines.append("    mdr = 0x%02Xu;" % last_fetch)
        return

    # Stack push/pull
    if op == 0x48:  # PHA
        lines.append("    budget -= %d; %s;" % (sc + 2, "NAT_PUSH8(a)" if mf else "NAT_PUSH16(a)"))
        return
    if op == 0x68:  # PLA
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 4, last_fetch))
        if mf:
            lines.append("    { uint8_t v_; NAT_PULL8(v_); a = (uint16_t)((a & 0xFF00u) | v_);")
            emit_flags_nz(lines, "v_", True, live_out)
            lines.append("    }")
        else:
            lines.append("    NAT_PULL16(a);")
            emit_flags_nz(lines, "a", False, live_out)
        return
    if op in (0xDA, 0x5A):  # PHX, PHY
        reg = "x" if op == 0xDA else "y"
        lines.append("    budget -= %d; %s;" % (sc + 2, "NAT_PUSH8(%s)" % reg if xf else "NAT_PUSH16(%s)" % reg))
        return
    if op in (0xFA, 0x7A):  # PLX, PLY
        reg = "x" if op == 0xFA else "y"
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 4, last_fetch))
        if xf:
            lines.append("    { uint8_t v_; NAT_PULL8(v_); %s = v_; }" % reg)
        else:
            lines.append("    NAT_PULL16(%s);" % reg)
        emit_flags_nz(lines, reg, bool(xf), live_out)
        return
    if op == 0x08:  # PHP
        lines.append("    budget -= %d; NAT_PUSH8(p);" % (sc + 2))
        return
    if op == 0x28:  # PLP (block terminator)
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 4, last_fetch))
        lines.append("    NAT_PULL8(p);")
        lines.append("    if (p & PF_X) { x &= 0xFFu; y &= 0xFFu; }")
        lines.append("    if (__builtin_expect((p & PF_D) != 0, 0)) { pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit; }" % (bank, nxt))
        reach = all_leaders | (cold_leaders if cold_leaders else set())
        cases = [m for m in range(4) if (bank, nxt, m) in reach]
        if cases:
            lines.append("    switch ((p >> 4) & 3u) {")
            for m in cases:
                lines.append("    case %d: %s" % (m, emit_goto_or_exit(lbl_prefix, bank, nxt, m, local_leaders, all_leaders, cold_leaders)))
            lines.append("    default: pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit;" % (bank, nxt))
            lines.append("    }")
        else:
            lines.append("    pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit;" % (bank, nxt))
        return
    if op == 0x8B:  # PHB
        lines.append("    budget -= %d; NAT_PUSH8(db);" % (sc + 2))
        return
    if op == 0xAB:  # PLB
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 4, last_fetch))
        lines.append("    NAT_PULL8(db);")
        emit_flags_nz(lines, "db", True, live_out)
        return
    if op == 0x0B:  # PHD
        lines.append("    budget -= %d; NAT_PUSH16(d);" % (sc + 2))
        return
    if op == 0x2B:  # PLD (block terminator)
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 4, last_fetch))
        lines.append("    NAT_PULL16(d);")
        emit_flags_nz(lines, "d", False, live_out)
        lines.append("    if (__builtin_expect(!NAT_DP_FAST_OK(d), 0)) { pb = 0x%02Xu; pc = 0x%04Xu; goto nat_step_exit; }" % (bank, nxt))
        lines.append("    dp_fast = iram + (d & 0xFFFu);")
        return
    if op == 0x4B:  # PHK
        lines.append("    budget -= %d; NAT_PUSH8(0x%02Xu);" % (sc + 2, bank))
        return
    if op == 0xF4:  # PEA
        imm = operand[0] | (operand[1] << 8)
        lines.append("    budget -= %d; NAT_PUSH16(0x%04Xu);" % (sc, imm))
        return
    if op == 0xD4:  # PEI
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        lines.append("    { uint16_t v_; NAT_DP_RD16(v_, 0x%02Xu); NAT_PUSH16(v_); }" % operand[0])
        return
    if op == 0x62:  # PER
        rel = operand[0] | (operand[1] << 8)
        lines.append("    budget -= %d; NAT_PUSH16(0x%04Xu);" % (sc + 2, (nxt + rel) & 0xFFFF))
        return

    # MVN / MVP (block terminator)
    if op in (0x44, 0x54):
        dst, src = operand[0], operand[1]
        is_mvp = 1 if op == 0x54 else 0
        lines.append("    budget -= %d; db = 0x%02Xu; m->pb = 0x%02Xu; m->a = a; m->x = x; m->y = y;" % (sc, dst, bank))
        lines.append("    { uint32_t fl_ = 0x%04Xu | ((uint32_t)p << 16) | 0x%Xu;" % (
            dst | (src << 8), (xf << 24) | (is_mvp << 25)))
        lines.append("      int done_ = nat_blk_move(m, budget, fl_, 0x%04Xu);" % nxt)
        lines.append("      a = m->a; x = m->x; y = m->y; mdr = m->mdr; budget = (int32_t)(cpu_native_until - m->clock);")
        lines.append("      if (!done_) { pb = 0x%02Xu; pc = 0x%04Xu; goto nat_exit; } }" % (bank, pc16))
        lines.append("    " + emit_goto_or_exit(lbl_prefix, bank, nxt, mx, local_leaders, all_leaders, cold_leaders))
        return

    # Branches (block terminators)
    if op in BRANCH:
        rel = operand[0] - 256 if operand[0] >= 128 else operand[0]
        tgt = (nxt + rel) & 0xFFFF
        idle_chk = (-10 <= rel < 0) and may_be_idle_loop(rom, bank, tgt, pc16, mx)
        if op == 0x80:  # BRA
            lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 2, last_fetch))
            if idle_chk:
                lines.append("    NAT_IDLE_CHECK(0x%02Xu, 0x%04Xu, 0x%04Xu);" % (bank, tgt, pc16))
            lines.append("    " + emit_goto_or_exit(lbl_prefix, bank, tgt, mx, local_leaders, all_leaders, cold_leaders))
            return
        cond_expr = COND_BRANCH[op][0]
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        lines.append("    if (%s) {" % cond_expr)
        lines.append("      budget -= 2;")
        if idle_chk:
            lines.append("      NAT_IDLE_CHECK(0x%02Xu, 0x%04Xu, 0x%04Xu);" % (bank, tgt, pc16))
        lines.append("      " + emit_goto_or_exit(lbl_prefix, bank, tgt, mx, local_leaders, all_leaders, cold_leaders))
        lines.append("    }")
        lines.append("    " + emit_goto_or_exit(lbl_prefix, bank, nxt, mx, local_leaders, all_leaders, cold_leaders))
        return

    # Jumps / Calls / Returns (block terminators)
    if op == 0x82:  # BRL
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc + 2, last_fetch))
        rel = operand[0] | (operand[1] << 8)
        tgt = (nxt + rel) & 0xFFFF
        lines.append("    " + emit_goto_or_exit(lbl_prefix, bank, tgt, mx, local_leaders, all_leaders, cold_leaders))
        return

    if op == 0x4C:  # JMP abs
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        tgt = operand[0] | (operand[1] << 8)
        lines.append("    " + emit_goto_or_exit(lbl_prefix, bank, tgt, mx, local_leaders, all_leaders, cold_leaders))
        return

    if op == 0x5C:  # JML long
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        tpc = operand[0] | (operand[1] << 8)
        tb = operand[2]
        lines.append("    " + emit_goto_or_exit(lbl_prefix, tb, tpc, mx, local_leaders, all_leaders, cold_leaders))
        return

    if op == 0x6C:  # JMP (abs)
        p16 = operand[0] | (operand[1] << 8)
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        lines.append("    NAT_RD16(pc, 0x%04Xu, 1);" % p16)
        lines.append("    pb = 0x%02Xu; goto nat_cross_exit;" % bank)
        return

    if op == 0x7C:  # JMP (abs,X) -- reads from current ROM bank `bank`!
        p16 = operand[0] | (operand[1] << 8)
        rom_base = (bank - 0xC0) << 16
        lines.append("    budget -= %d;" % (sc + 6))
        lines.append("    { uint16_t ptr_ = (uint16_t)(0x%04Xu + x);" % p16)
        lines.append("      uint8_t lo_ = cpu_native_rom[0x%06Xu + ptr_];" % rom_base)
        lines.append("      uint8_t hi_ = cpu_native_rom[0x%06Xu + (uint16_t)(ptr_ + 1u)];" % rom_base)
        lines.append("      pc = (uint16_t)(lo_ | ((uint16_t)hi_ << 8)); mdr = hi_; }")
        jt_tgts = sorted({
            rom[rom_base + ((p16 + 2 * k) & 0xFFFF)] |
            (rom[rom_base + ((p16 + 2 * k + 1) & 0xFFFF)] << 8)
            for k in range(64)
        })
        jt_local = [t for t in jt_tgts if (bank, t, mx) in local_leaders]
        if 1 <= len(jt_local) <= 32:
            lines.append("    switch (pc) {")
            for t in jt_local:
                lines.append("    case 0x%04Xu: goto %s;" % (t, label_name(lbl_prefix, bank, t, mx)))
            lines.append("    default: pb = 0x%02Xu; goto nat_cross_exit;" % bank)
            lines.append("    }")
        else:
            lines.append("    pb = 0x%02Xu; goto nat_cross_exit;" % bank)
        return

    if op == 0xDC:  # JML [abs]
        p16 = operand[0] | (operand[1] << 8)
        lines.append("    budget -= %d; mdr = 0x%02Xu;" % (sc, last_fetch))
        lines.append("    NAT_RD16(pc, 0x%04Xu, 1);" % p16)
        lines.append("    NAT_RD8(pb, 0x%04Xu);" % ((p16 + 2) & 0xFFFF))
        lines.append("    if (pb >= 0xC0u) goto nat_cross_exit;")
        lines.append("    goto nat_step_exit;")
        return

    if op == 0x20:  # JSR abs
        tgt = operand[0] | (operand[1] << 8)
        lines.append("    budget -= %d; NAT_PUSH16(0x%04Xu);" % (sc + 2, (nxt - 1) & 0xFFFF))
        lines.append("    " + emit_goto_or_exit(lbl_prefix, bank, tgt, mx, local_leaders, all_leaders, cold_leaders))
        return

    if op == 0xFC:  # JSR (abs,X)
        p16 = operand[0] | (operand[1] << 8)
        rom_base = (bank - 0xC0) << 16
        lines.append("    budget -= %d; NAT_PUSH16(0x%04Xu); budget -= 6;" % (sc, (nxt - 1) & 0xFFFF))
        lines.append("    { uint16_t ptr_ = (uint16_t)(0x%04Xu + x);" % p16)
        lines.append("      uint8_t lo_ = cpu_native_rom[0x%06Xu + ptr_];" % rom_base)
        lines.append("      uint8_t hi_ = cpu_native_rom[0x%06Xu + (uint16_t)(ptr_ + 1u)];" % rom_base)
        lines.append("      pc = (uint16_t)(lo_ | ((uint16_t)hi_ << 8)); mdr = hi_; }")
        jt_tgts = sorted({
            rom[rom_base + ((p16 + 2 * k) & 0xFFFF)] |
            (rom[rom_base + ((p16 + 2 * k + 1) & 0xFFFF)] << 8)
            for k in range(64)
        })
        jt_local = [t for t in jt_tgts if (bank, t, mx) in local_leaders]
        if 1 <= len(jt_local) <= 32:
            lines.append("    switch (pc) {")
            for t in jt_local:
                lines.append("    case 0x%04Xu: goto %s;" % (t, label_name(lbl_prefix, bank, t, mx)))
            lines.append("    default: pb = 0x%02Xu; goto nat_cross_exit;" % bank)
            lines.append("    }")
        else:
            lines.append("    pb = 0x%02Xu; goto nat_cross_exit;" % bank)
        return

    if op == 0x22:  # JSL long
        tpc = operand[0] | (operand[1] << 8)
        tb = operand[2]
        lines.append("    budget -= 6; NAT_PUSH8(0x%02Xu);" % bank)
        lines.append("    budget -= 4; NAT_PUSH16(0x%04Xu);" % ((nxt - 1) & 0xFFFF))
        lines.append("    " + emit_goto_or_exit(lbl_prefix, tb, tpc, mx, local_leaders, all_leaders, cold_leaders))
        return

    if op == 0x60:  # RTS
        lines.append("    budget -= 6; mdr = 0x%02Xu;" % last_fetch)
        lines.append("    NAT_PULL16(pc); pc++; budget -= 2;")
        if mx in local_dyn_mxs:
            lines.append("    goto rts_local_%d;" % mx)
        else:
            lines.append("    pb = 0x%02Xu; goto nat_cross_exit;" % bank)
        return

    if op == 0x6B:  # RTL
        lines.append("    budget -= 6; mdr = 0x%02Xu;" % last_fetch)
        lines.append("    NAT_PULL16(pc); pc++;")
        lines.append("    NAT_PULL8(pb);")
        lines.append("    if (pb >= 0xC0u) goto nat_cross_exit;")
        lines.append("    goto nat_step_exit;")
        return

    raise ValueError("Unhandled opcode 0x%02X" % op)


# ------------------------------------------------------- tier builder ----

MAX_BLOCK_INSNS = 10
MAX_BLOCK_CYCLES = 64
MAX_BLOCKS_PER_FN = 240


def select_nodes(rom, counts, per_hist, mxmask, cov_target):
    """Selects hot PCs up to `cov_target` and completes mid-stream blocks."""
    chosen = {}
    for hc in per_hist + [counts]:
        htot = sum(hc.values())
        acc = 0
        for pc, n in hc.most_common():
            if cov_target < 1.0 and acc >= cov_target * htot:
                break
            acc += n
            bank = pc >> 16
            if bank < 0xC0 or (mxmask[pc] & 0x10):
                continue
            off = ((bank - 0xC0) << 16) | (pc & 0xFFFF)
            if off >= len(rom) or rom[off] in INTERP_ONLY:
                continue
            mxs = [mx for mx in range(4) if mxmask[pc] & (1 << mx)]
            if mxs:
                chosen.setdefault(pc, set()).update(mxs)

    extra_nodes = []
    for pc, mxs in list(chosen.items()):
        bank, pc16 = pc >> 16, pc & 0xFFFF
        c0 = counts[pc]
        for mx in list(mxs):
            cur_b, cur_pc, cur_mx = bank, pc16, mx
            for _ in range(MAX_BLOCK_INSNS):
                off = ((cur_b - 0xC0) << 16) | cur_pc
                op = rom[off]
                ln = insn_len(op, cur_mx)
                oper = rom[off + 1:off + ln]
                ft = fallthrough_succ(cur_b, cur_pc, op, oper, cur_mx)
                if ft is None:
                    break
                nb, npc, nmx = ft
                npc24 = (nb << 16) | npc
                noff = ((nb - 0xC0) << 16) | npc
                if (noff >= len(rom) or rom[noff] in INTERP_ONLY or
                        (mxmask[npc24] & 0x10) or not (mxmask[npc24] & (1 << nmx)) or
                        counts[npc24] < 0.9 * c0):
                    break
                extra_nodes.append((npc24, nmx))
                cur_b, cur_pc, cur_mx = nb, npc, nmx
    for npc24, nmx in extra_nodes:
        chosen.setdefault(npc24, set()).add(nmx)

    covered = sum(counts[pc] for pc in chosen)
    nodes = {}
    for pc, mxs in chosen.items():
        bank, pc16 = pc >> 16, pc & 0xFFFF
        off = ((bank - 0xC0) << 16) | pc16
        for mx in sorted(mxs):
            op = rom[off]
            ln = insn_len(op, mx)
            nodes[(bank, pc16, mx)] = (op, bytes(rom[off + 1:off + ln]))
    return covered, nodes


def build_blocks_from_nodes(nodes, counts):
    """Partitions `nodes` into basic blocks and returns (blocks, leader_set, bank_fn_chunks)."""
    leaders = set()
    ft_succ = {}
    ft_preds = collections.defaultdict(list)
    explicit_targets = set()

    for node, (op, oper) in nodes.items():
        b, pc16, mx = node
        ft = fallthrough_succ(b, pc16, op, oper, mx)
        if ft is not None and ft in nodes:
            ft_succ[node] = ft
            ft_preds[ft].append(node)
        else:
            ft_succ[node] = None
        for t in all_static_targets(b, pc16, op, oper, mx):
            if t != ft and t in nodes:
                explicit_targets.add(t)

    for node in nodes:
        if node in explicit_targets or len(ft_preds[node]) != 1:
            leaders.add(node)
        else:
            pred = ft_preds[node][0]
            if counts[(node[0] << 16) | node[1]] != counts[(pred[0] << 16) | pred[1]]:
                leaders.add(node)

    visited = set()
    blocks = []
    queue = collections.deque(sorted(leaders))
    while True:
        while queue:
            ldr = queue.popleft()
            if ldr in visited:
                continue
            leaders.add(ldr)
            blk = [ldr]
            visited.add(ldr)
            cur = ldr
            blk_cycs = insn_max_cycles(nodes[ldr][0], ldr[2])
            while len(blk) < MAX_BLOCK_INSNS:
                nxt = ft_succ[cur]
                if nxt is None or nxt in leaders or nxt in visited:
                    break
                nc = insn_max_cycles(nodes[nxt][0], nxt[2])
                if blk_cycs + nc > MAX_BLOCK_CYCLES:
                    break
                blk.append(nxt)
                visited.add(nxt)
                cur = nxt
                blk_cycs += nc
            nxt = ft_succ[cur]
            if nxt is not None and nxt not in leaders:
                leaders.add(nxt)
                queue.append(nxt)
            blocks.append(blk)
        rem = [n for n in sorted(nodes) if n not in visited]
        if not rem:
            break
        queue.append(rem[0])

    blocks.sort(key=lambda b: b[0])
    leader_set = {b[0] for b in blocks}
    return blocks, leader_set


def chunk_blocks_by_bank(blocks, fn_prefix):
    banks_sorted = sorted({b[0][0] for b in blocks})
    blocks_by_bank = collections.defaultdict(list)
    for blk in blocks:
        blocks_by_bank[blk[0][0]].append(blk)

    bank_fn_chunks = collections.defaultdict(list)
    for bank in banks_sorted:
        b_blocks = sorted(blocks_by_bank[bank], key=lambda b: (b[0][1], b[0][2]))
        if len(b_blocks) <= MAX_BLOCKS_PER_FN:
            bank_fn_chunks[bank].append(("%s_%02X_0" % (fn_prefix, bank), 0, 0x10000, b_blocks))
        else:
            n_chunks = (len(b_blocks) + MAX_BLOCKS_PER_FN - 1) // MAX_BLOCKS_PER_FN
            target_sz = (len(b_blocks) + n_chunks - 1) // n_chunks
            start = 0
            c_idx = 0
            pc_lo = 0
            while start < len(b_blocks):
                end = min(len(b_blocks), start + target_sz)
                while end < len(b_blocks) and b_blocks[end][0][1] == b_blocks[end - 1][0][1]:
                    end += 1
                pc_hi = b_blocks[end][0][1] if end < len(b_blocks) else 0x10000
                bank_fn_chunks[bank].append(("%s_%02X_%d" % (fn_prefix, bank, c_idx), pc_lo, pc_hi, b_blocks[start:end]))
                pc_lo = pc_hi
                start = end
                c_idx += 1
    return banks_sorted, bank_fn_chunks


def emit_chunk_functions(out, rom, max_rom_bank, nodes, banks_sorted, bank_fn_chunks, lbl_prefix, tier_leaders, cold_leaders=None):
    w = out.append
    total_dfe_saved = 0
    total_dfe_defs = 0

    for bank in banks_sorted:
        rom_bank_base = (bank - 0xC0) << 16
        for (fn_name, pc_lo, pc_hi, c_blocks) in bank_fn_chunks[bank]:
            local_leaders = {blk[0] for blk in c_blocks}
            rts_mx_pcs = collections.defaultdict(list)
            for blk in c_blocks:
                _, pc0, mx0 = blk[0]
                prev3 = (pc0 - 3) & 0xFFFF
                if rom[rom_bank_base + prev3] in (0x20, 0xFC):
                    rts_mx_pcs[mx0].append(pc0)
            has_rts_mxs = {
                blk[-1][2] for blk in c_blocks if nodes[blk[-1]][0] == 0x60
            }
            local_dyn_mxs = {mx for mx in has_rts_mxs if mx in rts_mx_pcs}

            b_has_cross = bool(local_dyn_mxs)
            b_has_cold = False
            blk_chunks = []
            for idx_b, blk in enumerate(c_blocks):
                b0, pc0, mx0 = blk[0]
                k = len(blk)
                live = PF_NVZC
                live_outs = [0] * k
                max_cycs = [0] * k
                first_store = k
                for i in range(k - 1):
                    bi, pci, mxi = blk[i]
                    opi, operi = nodes[blk[i]]
                    tmp = []
                    emit_insn(tmp, lbl_prefix, rom, max_rom_bank, bi, pci, mxi, opi, operi, PF_NVZC, False,
                              local_leaders, tier_leaders, local_dyn_mxs, cold_leaders)
                    if any(t in ln for ln in tmp for t in STORE_MARKERS):
                        first_store = i
                        break
                for i in range(k - 1, -1, -1):
                    bi, pci, mxi = blk[i]
                    opi, operi = nodes[blk[i]]
                    if i >= first_store and i < k - 1:
                        live = PF_NVZC
                    live_outs[i] = live
                    use_m, def_m = flag_use_def(opi, operi)
                    if def_m:
                        total_dfe_defs += 1
                        if (def_m & live) == 0:
                            total_dfe_saved += 1
                    live = (live & ~def_m) | use_m
                    max_cycs[i] = insn_max_cycles(opi, mxi)

                max_pre = sum(max_cycs[:-1])
                max_all = sum(max_cycs)
                chunk = [
                    "%s:" % label_name(lbl_prefix, b0, pc0, mx0),
                    "    NAT_HEAD(0x%02Xu, 0x%04Xu, %d, %d);" % (b0, pc0, max_pre, max_all),
                    "    n_ += %du;" % k,
                ]
                for i, node in enumerate(blk):
                    bi, pci, mxi = node
                    opi, operi = nodes[node]
                    is_last = (i == k - 1)
                    if i > 0:
                        if i > first_store:
                            chunk.append("    NAT_POLL_STORE(0x%02Xu, 0x%04Xu, %du);" % (bi, pci, k - i))
                        else:
                            chunk.append("    NAT_POLL_FAST();")
                    mdr_live = is_last or (i >= first_store)
                    emit_insn(
                        chunk, lbl_prefix, rom, max_rom_bank, bi, pci, mxi,
                        opi, operi, live_outs[i], mdr_live,
                        local_leaders, tier_leaders, local_dyn_mxs, cold_leaders
                    )
                bl, pcl, mxl = blk[-1]
                opl, operl = nodes[blk[-1]]
                ns = next_seq_state(bl, pcl, opl, operl, mxl)
                if ns is not None:
                    if idx_b + 1 < len(c_blocks) and c_blocks[idx_b + 1][0] == ns:
                        pass
                    else:
                        chunk.append("    " + emit_goto_or_exit(lbl_prefix, ns[0], ns[1], ns[2], local_leaders, tier_leaders, cold_leaders))
                for ln_s in chunk:
                    if "nat_cross_exit" in ln_s:
                        b_has_cross = True
                    if "nat_cold_exit" in ln_s:
                        b_has_cold = True
                blk_chunks.append(chunk)

            b_has_idle = any("NAT_IDLE_CHECK" in ln_s for ch in blk_chunks for ln_s in ch)

            w("static __attribute__((noinline)) int %s(" % fn_name)
            w("    cpu65816_t *m, int32_t *poll_io, int32_t wake_poll, uint32_t bwram_mask)")
            w("{")
            w("    uint8_t * const iram = m->rpage[0];")
            w("    uint8_t * const bwram = m->rpage[0x400];")
            w("    (void)bwram; (void)bwram_mask; (void)wake_poll;")
            w("    uint16_t a = m->a, x = m->x, y = m->y, s = m->s, d = m->d, pc = m->pc;")
            w("    uint8_t db = m->db, pb = 0x%02Xu, p = m->p, mdr = m->mdr;" % bank)
            w("    int32_t budget = (int32_t)(cpu_native_until - m->clock);")
            w("    int32_t poll_at = *poll_io;")
            w("    uint32_t n_ = 0;")
            w("    int rc_;")
            w("    uint8_t *dp_fast = iram + (d & 0xFFFu);")
            w("    (void)dp_fast;")
            w("")
            w("    switch (((uint32_t)pc << 2) | ((p >> 4) & 3u)) {")
            for blk in c_blocks:
                _, pc0, mx0 = blk[0]
                w("    case 0x%05Xu: goto %s;" % ((pc0 << 2) | mx0, label_name(lbl_prefix, bank, pc0, mx0)))
            w("    default: return NAT_RC_DECLINE;")
            w("    }")
            w("")

            for mx in sorted(local_dyn_mxs):
                w("rts_local_%d:" % mx)
                w("    switch (pc) {")
                for pc16 in sorted(rts_mx_pcs[mx]):
                    w("    case 0x%04Xu: goto %s;" % (pc16, label_name(lbl_prefix, bank, pc16, mx)))
                w("    default: pb = 0x%02Xu; goto nat_cross_exit;" % bank)
                w("    }")
                w("")

            for chunk in blk_chunks:
                out.extend(chunk)
                w("")

            if b_has_cross:
                w("nat_cross_exit:")
                w("    rc_ = NAT_RC_CROSS; goto nat_store_out;")
            if b_has_cold:
                w("nat_cold_exit:")
                w("    rc_ = NAT_RC_COLD; goto nat_store_out;")
            if b_has_idle:
                w("nat_idle_exit:")
                w("    rc_ = NAT_RC_IDLE; goto nat_store_out;")
            w("nat_step_exit:")
            w("    if (!n_) return NAT_RC_STEP;")
            w("    rc_ = NAT_RC_STEP; goto nat_store_out;")
            w("nat_exit:")
            w("    if (!n_) return NAT_RC_DECLINE;")
            w("    rc_ = NAT_RC_STOP;")
            w("nat_store_out:")
            w("    m->a = a; m->x = x; m->y = y; m->s = s; m->d = d; m->pc = pc;")
            w("    m->db = db; m->pb = pb; m->p = p; m->mdr = mdr;")
            w("    m->clock = cpu_native_until - budget;")
            w("    m->insns += n_;")
            w("    *poll_io = poll_at;")
            w("    return rc_;")
            w("}")
            w("")

    return total_dfe_saved, total_dfe_defs


def emit_chunk_call_lines(w, indent, fchunks):
    if len(fchunks) == 1:
        w("%src = %s(m, &poll_val, wake_poll, bwram_mask);" % (indent, fchunks[0][0]))
    else:
        for idx_c, (fn_name, _, pc_hi, _) in enumerate(fchunks):
            if idx_c == 0:
                w("%sif (cur_pc < 0x%04Xu) rc = %s(m, &poll_val, wake_poll, bwram_mask);" % (indent, pc_hi, fn_name))
            elif idx_c < len(fchunks) - 1:
                w("%selse if (cur_pc < 0x%04Xu) rc = %s(m, &poll_val, wake_poll, bwram_mask);" % (indent, pc_hi, fn_name))
            else:
                w("%selse rc = %s(m, &poll_val, wake_poll, bwram_mask);" % (indent, fn_name))


def emit_bitmaps(w, banks_sorted, leader_set, bits_prefix, bits_sym):
    for b in banks_sorted:
        bits = bytearray(8192)
        for (lb, lpc, _) in leader_set:
            if lb == b:
                bits[lpc >> 3] |= 1 << (lpc & 7)
        w("static const uint8_t %s_%02X[8192] = {" % (bits_prefix, b))
        for i in range(0, 8192, 32):
            w("    " + ",".join("%d" % x for x in bits[i:i + 32]) + ",")
        w("};")
    w("const uint8_t *const %s[256] = {" % bits_sym)
    for b in banks_sorted:
        w("    [0x%02X] = %s_%02X," % (b, bits_prefix, b))
    w("};")
    w("")


def emit_entry_prologue(w, entry_name, superbanks, rom_len):
    w("static int %s(cpu65816_t *m, int64_t until, int32_t poll_at)" % entry_name)
    w("{")
    w("    if (__builtin_expect(until <= m->clock || m->e != 0 || (m->p & PF_D) != 0 || !NAT_DP_FAST_OK(m->d), 0)) return NAT_RC_DECLINE;")
    for sb in superbanks:
        pg = sb << 4
        rom_off = ((sb - 0xC0) << 16) & (rom_len - 1)
        w("    if (__builtin_expect(m->rpage[0x%03Xu] != cpu_native_rom + 0x%06Xu, 0)) return NAT_RC_DECLINE;" % (
            pg, rom_off))
    w("    if (__builtin_expect(!m->rpage[0], 0)) return NAT_RC_DECLINE;")
    w("    if (__builtin_expect(m->wake_watch != NULL && !cpu_sleeping(m->wake_watch), 0)) return NAT_RC_DECLINE;")
    w("    uint8_t * const bwram = m->rpage[0x400];")
    w("    uint32_t bwram_mask = 0;")
    w("    if (bwram && m->rpage[0x401] == bwram + 0x1000) {")
    w("        bwram_mask = 0x3FFFFu;")
    w("        for (unsigned k_ = 1; k_ < 64; k_ <<= 1) {")
    w("            if (m->rpage[0x400 + k_] == bwram) { bwram_mask = (k_ << 12) - 1u; break; }")
    w("        }")
    w("    }")
    w("    if (__builtin_expect(!bwram_mask, 0)) return NAT_RC_DECLINE;")
    w("    int32_t poll_val = m->wake_watch ? poll_at : INT32_MIN;")
    w("    const int32_t wake_poll = m->wake_poll ? m->wake_poll : NAT_WAKE_POLL;")
    w("    int64_t prev_until = cpu_native_until;")
    w("    cpu_native_until = until;")
    w("    int64_t clock0 = m->clock;")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rom", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--coverage", type=float, default=0.92)
    ap.add_argument("--hot-coverage", type=float, default=0.72)
    ap.add_argument("hist", nargs="+")
    a = ap.parse_args()

    rom = open(a.rom, "rb").read()
    counts = collections.Counter()
    per_hist = []
    mxmask = collections.defaultdict(int)
    for path in a.hist:
        hc = collections.Counter()
        for line in open(path):
            f = line.split()
            if not f or f[0] != "sa1":
                continue
            pc = int(f[1], 16)
            cnt = int(f[2])
            counts[pc] += cnt
            hc[pc] += cnt
            if len(f) > 3:
                mxmask[pc] |= int(f[3], 16)
        if hc:
            per_hist.append(hc)
    total = sum(counts.values())

    hot_cov = min(a.hot_coverage, a.coverage)
    hot_covered, hot_nodes = select_nodes(rom, counts, per_hist, mxmask, hot_cov)
    full_covered, full_nodes = select_nodes(rom, counts, per_hist, mxmask, a.coverage)
    # Ensure full_nodes is a strict superset of hot_nodes so deduplication is exact.
    for nd, val in hot_nodes.items():
        if nd not in full_nodes:
            full_nodes[nd] = val
    full_pcs = {(nd[0] << 16) | nd[1] for nd in full_nodes}
    full_covered = sum(counts[pc] for pc in full_pcs)

    hot_blocks, hot_leaders = build_blocks_from_nodes(hot_nodes, counts)
    cold_nodes = {nd: val for nd, val in full_nodes.items() if nd not in hot_nodes}
    cold_blocks, cold_leaders = build_blocks_from_nodes(cold_nodes, counts)
    all_full_leaders = hot_leaders | cold_leaders

    hot_banks, hot_chunks = chunk_blocks_by_bank(hot_blocks, "nat_hot")
    cold_banks, cold_chunks = chunk_blocks_by_bank(cold_blocks, "nat_cold")
    full_banks = sorted(set(hot_banks) | set(cold_banks))

    superbanks = sorted({b & 0xF0 for b in full_banks})
    max_rom_bank = 0xCF if 0xC0 in superbanks else 0xBF
    if 0xC0 in superbanks and 0xD0 in superbanks:
        max_rom_bank = 0xDF
        if 0xE0 in superbanks:
            max_rom_bank = 0xEF
            if 0xF0 in superbanks:
                max_rom_bank = 0xFF

    body = []
    w = body.append

    # 1. Emit NAT_TIER_HOT functions & bitmaps first so all Old-3DS hot-tier
    # code is packed contiguously at the beginning of .text without cold blocks.
    dfe_s1, dfe_d1 = emit_chunk_functions(
        body, rom, max_rom_bank, hot_nodes, hot_banks, hot_chunks,
        "H", hot_leaders, cold_leaders
    )
    emit_bitmaps(w, hot_banks, hot_leaders, "nat_hot_bits", "sa1_native_hot_bits")

    emit_entry_prologue(w, "sa1_native_hot_entry", superbanks, len(rom))
    w("    for (;;) {")
    w("        int rc;")
    w("        uint16_t cur_pc = m->pc;")
    w("        (void)cur_pc;")
    w("        switch (m->pb) {")
    for b in hot_banks:
        w("        case 0x%02Xu:" % b)
        emit_chunk_call_lines(w, "            ", hot_chunks[b])
        w("            break;")
    w("        default:")
    w("            rc = (m->clock != clock0) ? NAT_RC_STEP : NAT_RC_DECLINE;")
    w("            break;")
    w("        }")
    w("        if (rc == NAT_RC_CROSS) continue;")
    w("        if (rc == NAT_RC_STEP || rc == NAT_RC_COLD || (rc == NAT_RC_DECLINE && m->clock != clock0)) {")
    w("            if (!m->wake_watch) {")
    w("                cpu_native_until = prev_until;")
    w("                return (m->clock != clock0) ? NAT_RC_STOP : NAT_RC_DECLINE;")
    w("            }")
    w("            rc = cpu_native_step_interp(m, until, &poll_val);")
    w("            if (rc == NAT_RC_CROSS) continue;")
    w("        }")
    w("        cpu_native_until = prev_until;")
    w("        return rc;")
    w("    }")
    w("}")
    w("")

    w("const cpu_native_bank_t sa1_native_hot_banks[] = {")
    for b in hot_banks:
        w("    { 0x%02Xu, sa1_native_hot_entry }," % b)
    w("    { 0, 0 }")
    w("};")
    w("")

    # 2. Emit non-overlapping cold extension blocks for NAT_TIER_FULL (reusing
    # nat_hot_* for hot leaders so hot blocks are never duplicated in .text!).
    dfe_s2, dfe_d2 = emit_chunk_functions(
        body, rom, max_rom_bank, cold_nodes, cold_banks, cold_chunks,
        "C", all_full_leaders, None
    )
    emit_bitmaps(w, full_banks, all_full_leaders, "nat_bits", "sa1_native_bits")

    emit_entry_prologue(w, "sa1_native_entry", superbanks, len(rom))
    w("    for (;;) {")
    w("        int rc = NAT_RC_DECLINE;")
    w("        int64_t cprev = m->clock;")
    w("        uint16_t cur_pc = m->pc;")
    w("        (void)cprev; (void)cur_pc;")
    w("        switch (m->pb) {")
    for b in full_banks:
        w("        case 0x%02Xu:" % b)
        if b in hot_chunks and b in cold_chunks:
            w("            if ((nat_hot_bits_%02X[cur_pc >> 3] >> (cur_pc & 7)) & 1u) {" % b)
            emit_chunk_call_lines(w, "                ", hot_chunks[b])
            w("                if (rc != NAT_RC_DECLINE || m->clock != cprev) break;")
            w("            }")
            emit_chunk_call_lines(w, "            ", cold_chunks[b])
        elif b in hot_chunks:
            emit_chunk_call_lines(w, "            ", hot_chunks[b])
        else:
            emit_chunk_call_lines(w, "            ", cold_chunks[b])
        w("            break;")
    w("        default:")
    w("            rc = (m->clock != clock0) ? NAT_RC_STEP : NAT_RC_DECLINE;")
    w("            break;")
    w("        }")
    w("        if (rc == NAT_RC_CROSS || rc == NAT_RC_COLD) continue;")
    w("        if (rc == NAT_RC_STEP || (rc == NAT_RC_DECLINE && m->clock != clock0)) {")
    w("            if (!m->wake_watch) {")
    w("                cpu_native_until = prev_until;")
    w("                return (m->clock != clock0) ? NAT_RC_STOP : NAT_RC_DECLINE;")
    w("            }")
    w("            rc = cpu_native_step_interp(m, until, &poll_val);")
    w("            if (rc == NAT_RC_CROSS) continue;")
    w("        }")
    w("        cpu_native_until = prev_until;")
    w("        return rc;")
    w("    }")
    w("}")
    w("")

    w("const cpu_native_bank_t sa1_native_banks[] = {")
    for b in full_banks:
        w("    { 0x%02Xu, sa1_native_entry }," % b)
    w("    { 0, 0 }")
    w("};")
    w("")

    total_blocks = len(hot_blocks) + len(cold_blocks)
    dfe_saved = dfe_s1 + dfe_s2
    dfe_defs = dfe_d1 + dfe_d2

    out = [
        "/* Generated by tools/nativize.py from the user's ROM -- do not edit,",
        " * do not commit (contains ROM bytes).",
        " * Full tier: %d insns in %d blocks (%d banks), %.1f%% of SA-1 insns." % (
            len(full_nodes), total_blocks, len(full_banks),
            100.0 * full_covered / max(1, total)),
        " * Hot tier:  %d insns in %d blocks (%d banks), %.1f%% of SA-1 insns." % (
            len(hot_nodes), len(hot_blocks), len(hot_banks),
            100.0 * hot_covered / max(1, total)),
        " * ROM sha1 %s. */" % hashlib.sha1(rom).hexdigest(),
        '#include "core/native_gen.h"',
        "",
    ]
    out.extend(body)

    h = 2166136261
    for byte in rom:
        h = ((h ^ byte) * 16777619) & 0xFFFFFFFF
    out.append("const uint32_t sa1_native_rom_fnv = 0x%08Xu;" % h)
    out.append("const uint32_t sa1_native_rom_size = %du;" % len(rom))

    open(a.out, "w").write("\n".join(out) + "\n")
    print(
        "nativize: full=%d insns/%d blks (%.1f%%), hot=%d insns/%d blks (%.1f%%) of %d SA-1 insns, "
        "DFE %d/%d -> %s" % (
            len(full_nodes), total_blocks, 100.0 * full_covered / max(1, total),
            len(hot_nodes), len(hot_blocks), 100.0 * hot_covered / max(1, total),
            total, dfe_saved, dfe_defs, a.out),
        file=sys.stderr,
    )


if __name__ == "__main__":
    main()
