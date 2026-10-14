#!/usr/bin/env python3
"""Fetch a subset of SingleStepTests/65816 for tools/host/test_cpu.c.

Downloads the first ~150 KB of each of the 512 per-opcode JSON files
(about 290 tests each), cuts at the last complete test and converts to the
line format test_cpu.c reads, in .cache/sst/<op>.<n|e>.txt.

    python3 tools/host/fetch_sst.py [outdir]

MVN/MVP (44/54) tests snapshot the CPU mid-move after a fixed cycle budget,
so their state never matches a run-one-instruction harness; ignore them.
"""
import concurrent.futures
import json
import os
import sys
import urllib.request

BASE = 'https://raw.githubusercontent.com/SingleStepTests/65816/main/v1/%s.json'


def regs(r):
    return ' '.join(str(r[k]) for k in ('pc', 's', 'p', 'a', 'x', 'y', 'dbr', 'd', 'pbr', 'e'))


def fetch(outdir, name):
    data = None
    for _ in range(3):
        try:
            req = urllib.request.Request(BASE % name, headers={'Range': 'bytes=0-150000'})
            data = urllib.request.urlopen(req, timeout=60).read().decode()
            break
        except OSError:
            continue
    if data is None:
        return name, 0
    cut = data.rfind('\n{ "name"')
    tests = json.loads(data[:cut].rstrip().rstrip(',') + ']')
    out = []
    for t in tests:
        i, f = t['initial'], t['final']
        out.append('T %s\nI %s %d %s\nF %s %d %s\nC %d\n' % (
            t['name'].replace(' ', '_'),
            regs(i), len(i['ram']), ' '.join('%d %d' % (a, v) for a, v in i['ram']),
            regs(f), len(f['ram']), ' '.join('%d %d' % (a, v) for a, v in f['ram']),
            len(t['cycles'])))
    with open(os.path.join(outdir, name + '.txt'), 'w') as fh:
        fh.write(''.join(out))
    return name, len(tests)


def main():
    outdir = sys.argv[1] if len(sys.argv) > 1 else '.cache/sst'
    os.makedirs(outdir, exist_ok=True)
    names = ['%02x.%s' % (o, m) for o in range(256) for m in ('n', 'e')]
    with concurrent.futures.ThreadPoolExecutor(16) as ex:
        res = list(ex.map(lambda n: fetch(outdir, n), names))
    bad = [n for n, c in res if c == 0]
    print('files', len(res), 'tests', sum(c for _, c in res), 'failed', bad)


if __name__ == '__main__':
    main()
