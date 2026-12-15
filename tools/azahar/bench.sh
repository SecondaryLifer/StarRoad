#!/usr/bin/env bash
# Old-3DS speed benchmark in Azahar: boots the current build with no input
# (logos, intro, Bowser's Keep flyover) and averages the per-frame core-0
# profile over the [prof] seconds whose frame counter lies in a window.
#
#   tools/azahar/bench.sh [--n3ds] [--interp] [lo hi]   (default window 2100-2600)
#   --interp: translated SA-1 code off (pure interpreter) for A/B runs
set -uo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ARGS=(--o3ds -c 100)
if [ "${1:-}" = --n3ds ]; then ARGS=(-c 300); shift; fi
if [ "${1:-}" = --interp ]; then ARGS+=(--config native=0); shift; fi
LO=${1:-2100}; HI=${2:-2600}
OUT="$(mktemp -d)"
"$REPO/tools/azahar/run.sh" -d 75 -i 75 "${ARGS[@]}" -o "$OUT" > "$OUT/run.txt" 2>&1
python3 - "$OUT/run.txt" "$LO" "$HI" <<'PY'
import re, sys
lo, hi = int(sys.argv[2]), int(sys.argv[3])
frame = None; rows = []; speeds = []
for line in open(sys.argv[1], errors="replace"):
    m = re.search(r"\[stat\] frame=(\d+).*?speed=(\d+)%", line)
    if m:
        frame = int(m.group(1))
        if lo <= frame <= hi: speeds.append(int(m.group(2)))
        continue
    m = re.search(r"\[prof\] per frame: total=([\d.]+)ms ppu=([\d.]+)ms apu=([\d.]+)ms cpu\+bus=([\d.]+)ms", line)
    if m and frame is not None and lo <= frame <= hi:
        rows.append([float(x) for x in m.groups()])
if not rows:
    print("no samples in window", lo, hi, "- last frame", frame); sys.exit(1)
n = len(rows)
avg = [sum(r[i] for r in rows) / n for i in range(4)]
print(f"frames {lo}-{hi}: {n} s  core0 total={avg[0]:.2f}ms apu={avg[2]:.2f}ms cpu+bus={avg[3]:.2f}ms"
      f"  speed avg {sum(speeds)/max(1,len(speeds)):.0f}%")
PY
rm -rf "$OUT"
