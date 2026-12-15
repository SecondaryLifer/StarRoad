#!/usr/bin/env python3
"""Fail if build outputs contain pieces of the ROM.

    tools/check_no_rom.py ROM FILE_OR_DIR [...]

Samples a few hundred 32-byte windows of the ROM (skipping flat or
low-variety ones, which could appear anywhere by chance) and looks for
each in the given files (directories are searched recursively). Used by
`make dist` so a public build can't ship the game by accident.
"""
import os
import random
import sys


def files(paths):
    for p in paths:
        if os.path.isdir(p):
            for root, _, names in os.walk(p):
                for n in names:
                    yield os.path.join(root, n)
        elif os.path.exists(p):
            yield p


def main():
    rom = open(sys.argv[1], "rb").read()
    rnd = random.Random(1234)
    windows = []
    while len(windows) < 400:
        o = rnd.randrange(0, len(rom) - 32)
        w = rom[o:o + 32]
        if len(set(w)) >= 12:
            windows.append(w)
    bad = 0
    for f in files(sys.argv[2:]):
        data = open(f, "rb").read()
        hits = sum(1 for w in windows if w in data)
        print("check_no_rom: %-40s %8d bytes, %d/%d ROM samples found" % (os.path.basename(f), len(data), hits, len(windows)))
        if hits > 2:
            bad += 1
    if bad:
        print("check_no_rom: FAIL -- ROM data in the build", file=sys.stderr)
        return 1
    print("check_no_rom: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
