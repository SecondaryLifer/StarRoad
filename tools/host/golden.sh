#!/usr/bin/env bash
# Bit-exact regression check of the core against golden frames.
#
#   tools/host/golden.sh record   # (re)create .cache/golden from the current core
#   tools/host/golden.sh          # rebuild, rerun, compare every frame
#
# Uses the new-game input script (tools/host/inputs/input_newgame.txt): logos, intro,
# file select, name entry, opening cutscene, Bowser's Keep gameplay.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
FRAMES=${FRAMES:-12000}
EVERY=${EVERY:-50}
make -s -C tools/host "$ROOT/.cache/smrpg_host" >/dev/null
if [ "${1:-}" = record ]; then
    mkdir -p .cache/golden
    ./.cache/smrpg_host user/smrpg.sfc -n "$FRAMES" -e "$EVERY" -o .cache/golden -i tools/host/inputs/input_newgame.txt -q
    echo "recorded $(ls .cache/golden/*.ppm | wc -l) golden frames"
    exit 0
fi
OUT=.cache/golden_run
mkdir -p "$OUT"
./.cache/smrpg_host user/smrpg.sfc -n "$FRAMES" -e "$EVERY" -o "$OUT" -i tools/host/inputs/input_newgame.txt -q ${GOLDEN_ARGS:-}
bad=0
for g in .cache/golden/frame_*.ppm; do
    f="$OUT/$(basename "$g")"
    if ! cmp -s "$g" "$f"; then
        [ $bad -lt 10 ] && echo "DIFF $(basename "$g")"
        bad=$((bad + 1))
    fi
done
total=$(ls .cache/golden/frame_*.ppm | wc -l)
echo "golden: $((total - bad))/$total frames identical"
[ $bad -eq 0 ]
