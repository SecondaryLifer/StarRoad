#!/usr/bin/env bash
# How far the port's picture is from bsnes, frame by frame, over both input
# scripts. bsnes' colour output differs slightly everywhere (constant per
# scene), so absolute counts aren't the point: record a baseline with a
# known-good core, then compare a change against it.
#
#   tools/host/vs_bsnes.sh save NAME [smrpg_host args]   # record counts as NAME
#   tools/host/vs_bsnes.sh check NAME [smrpg_host args]  # compare with NAME
#
# Reference frames (made once, ~6 min):
#   .cache/oracle .cache/bsnes_libretro.so user/smrpg.sfc -n 12000 -e 50  -o .cache/bref/newgame -i tools/host/inputs/input_newgame.txt
#   .cache/oracle .cache/bsnes_libretro.so user/smrpg.sfc -n 24000 -e 100 -o .cache/bref/menu    -i tools/host/inputs/input_menu_full.txt
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
mode=$1; name=$2; shift 2
make -s -C tools/host "$ROOT/.cache/smrpg_host" >/dev/null
mkdir -p .cache/vsb
counts=.cache/vsb/$mode-$name.txt
: > "$counts"
for spec in newgame:12000:50:input_newgame menu:24000:100:input_menu_full; do
    IFS=: read -r scr n every inp <<<"$spec"
    out=.cache/vsb/run_$scr
    rm -rf "$out"; mkdir -p "$out"
    ./.cache/smrpg_host user/smrpg.sfc -n "$n" -e "$every" -o "$out" -i "tools/host/inputs/$inp.txt" -q "$@" 2>/dev/null
    python3 - "$out" ".cache/bref/$scr" "$scr" >> "$counts" <<'PY'
import os, sys
port, ref, scr = sys.argv[1:4]
def load(p):
    return open(p, 'rb').read().split(b'\n', 3)[3]
for f in sorted(os.listdir(ref)):
    if not f.endswith('.ppm') or not os.path.exists(os.path.join(port, f)): continue
    a, b = load(os.path.join(ref, f)), load(os.path.join(port, f))
    n = min(len(a), len(b))
    d = sum(1 for i in range(0, n, 3) if max(abs(a[i]-b[i]), abs(a[i+1]-b[i+1]), abs(a[i+2]-b[i+2])) > 10)
    print(scr, f[6:12], d)
PY
done
if [ "$mode" = save ]; then cp "$counts" ".cache/vsb/base-$name.txt"; echo "saved baseline $name ($(wc -l < "$counts") frames)"; exit 0; fi
python3 - ".cache/vsb/base-$name.txt" "$counts" <<'PY'
import sys
base = {tuple(l.split()[:2]): int(l.split()[2]) for l in open(sys.argv[1])}
new = {tuple(l.split()[:2]): int(l.split()[2]) for l in open(sys.argv[2])}
same = worse = better = 0; worst = []
for k, b in base.items():
    n = new.get(k)
    if n is None: continue
    if abs(n - b) <= 100: same += 1
    elif n > b: worse += 1; worst.append((n - b, k, b, n))
    else: better += 1
worst.sort(reverse=True)
print("vs baseline: %d same (+-100 px), %d closer to bsnes, %d further" % (same, better, worse))
for d, k, b, n in worst[:12]:
    print("   further: %s frame %s  base %d -> %d" % (k[0], k[1], b, n))
PY
