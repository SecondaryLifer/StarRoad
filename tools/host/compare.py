#!/usr/bin/env python3
"""Run the port and a reference libretro core to the same frame and diff.

    python3 tools/host/compare.py FRAME [--ref snes9x|bsnes] [--input FILE]
                                  [--out DIR] [--regions SPEC]

Writes ref/ and port/ dumps under DIR (default .cache/cmp/<frame>), a
side-by-side PNG (ref | port | diff), and prints memory differences as
address ranges. bsnes does not expose WRAM/VRAM through libretro, so memory
diffs need --ref snes9x (the default).
"""
import argparse
import os
import struct
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
CACHE = os.path.join(ROOT, '.cache')


def ranges(diffs, gap=8):
    out = []
    for i in diffs:
        if out and i - out[-1][1] <= gap:
            out[-1][1] = i
        else:
            out.append([i, i])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('frame', type=int)
    ap.add_argument('--ref', default='snes9x')
    ap.add_argument('--input', default=os.path.join(CACHE, 'input_newgame.txt'))
    ap.add_argument('--out')
    ap.add_argument('--show', type=int, default=24, help='max ranges per memory')
    args = ap.parse_args()
    f = args.frame
    out = args.out or os.path.join(CACHE, 'cmp', str(f))
    rdir, pdir = os.path.join(out, 'ref'), os.path.join(out, 'port')
    os.makedirs(rdir, exist_ok=True)
    os.makedirs(pdir, exist_ok=True)
    core = os.path.join(CACHE, '%s_libretro.so' % args.ref)
    rom = os.path.join(ROOT, 'user', 'smrpg.sfc')
    inp = ['-i', args.input] if args.input and os.path.exists(args.input) else []
    subprocess.run([os.path.join(CACHE, 'oracle'), core, rom, '-n', str(f), '-e', str(f),
                    '-o', rdir, '-m'] + inp, check=True, stderr=subprocess.DEVNULL)
    subprocess.run([os.path.join(CACHE, 'smrpg_host'), rom, '-n', str(f), '-e', str(f),
                    '-o', pdir, '-m', '-q'] + inp, check=True, stderr=subprocess.DEVNULL)
    tag = '%06d' % f
    rp, pp = os.path.join(rdir, 'frame_%s.ppm' % tag), os.path.join(pdir, 'frame_%s.ppm' % tag)
    side = os.path.join(out, 'side.png')
    diff = os.path.join(out, 'diff.png')
    r = subprocess.run(['magick', 'compare', '-fuzz', '4%', '-metric', 'AE', rp, pp, diff],
                       capture_output=True, text=True)
    print('frame %d: %s pixels differ' % (f, (r.stderr or r.stdout).split()[0]))
    subprocess.run(['magick', rp, pp, diff, '+append', '-filter', 'point', '-resize', '200%', side])
    print('side-by-side:', side)
    for kind in ('wram', 'vram', 'sram'):
        a_p, b_p = os.path.join(rdir, '%s_%s.bin' % (kind, tag)), os.path.join(pdir, '%s_%s.bin' % (kind, tag))
        if not (os.path.exists(a_p) and os.path.exists(b_p)):
            print(kind, ': missing dump')
            continue
        a, b = open(a_p, 'rb').read(), open(b_p, 'rb').read()
        n = min(len(a), len(b))
        d = [i for i in range(n) if a[i] != b[i]]
        rs = ranges(d)
        print('%s: %d bytes differ in %d ranges' % (kind, len(d), len(rs)))
        for lo, hi in rs[:args.show]:
            print('   %05X-%05X ref %s' % (lo, hi, a[lo:min(hi + 1, lo + 16)].hex()))
            print('   %11s port %s' % ('', b[lo:min(hi + 1, lo + 16)].hex()))


if __name__ == '__main__':
    sys.exit(main())
