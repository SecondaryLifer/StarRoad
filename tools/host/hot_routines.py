#!/usr/bin/env python3
"""Roll a PC histogram (smrpg_host -H) up into routines.

A routine starts at every JSR/JSL target in the disassembly (plus any label
the histogram lands on before the first target in a bank). Each executed
PC is credited to the closest routine start at or below it in the same
bank. Prints the hottest routines per CPU with their share of that CPU's
instructions and the cumulative share.

    python3 tools/host/hot_routines.py hist.txt [hist2.txt ...] [--cpu sa1] [--top 40]
"""
import argparse
import bisect
import collections
import re
import sys

ASM = "third_party/disassembly/SMRPG/Routine_Macros_SMRPG.asm"


def call_targets():
    labels = set()
    pat = re.compile(r"\b(?:JSR|JSL)\.[wl]\s+(CODE_([0-9A-F]{6}))\b")
    for line in open(ASM, errors="replace"):
        m = pat.search(line)
        if m:
            labels.add(int(m.group(2), 16))
    return sorted(labels)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("hist", nargs="+")
    ap.add_argument("--cpu", default="sa1")
    ap.add_argument("--top", type=int, default=40)
    a = ap.parse_args()

    starts = call_targets()
    pcs = collections.Counter()
    for path in a.hist:
        for line in open(path):
            cpu, pc, n = line.split()[:3]
            if cpu == a.cpu:
                pcs[int(pc, 16)] += int(n)
    total = sum(pcs.values())
    per = collections.Counter()
    for pc, n in pcs.items():
        i = bisect.bisect_right(starts, pc) - 1
        if i >= 0 and starts[i] >> 16 == pc >> 16:
            per[starts[i]] += n
        else:
            per[("ram" if (pc >> 16) in (0x7E, 0x7F) or (pc & 0xFFFF) < 0x8000 else "nostart", pc >> 16)] += n
    acc = 0
    print(f"{a.cpu}: {total} instructions, {len(per)} routines")
    for key, n in per.most_common(a.top):
        acc += n
        name = f"CODE_{key:06X}" if isinstance(key, int) else f"{key[0]} bank {key[1]:02X}"
        print(f"{100.0 * n / total:6.2f}%  cum {100.0 * acc / total:6.2f}%  {name}")


if __name__ == "__main__":
    main()
