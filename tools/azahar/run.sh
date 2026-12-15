#!/usr/bin/env bash
# Headless Azahar runner for the SMRPG 3DS build.
#
#   tools/azahar/run.sh [options] [file.3dsx|file.cia]
#
# Boots the app in Azahar on a private Xvfb display with a private, fresh
# config (nothing touches ~/.config/azahar-emu or the user's desktop), takes
# periodic screenshots (full window + cropped/stacked 3DS screens), optionally
# injects key presses, then stops Azahar by PID and prints a summary:
# survival, app debug output (svcOutputDebugString), HW.Memory errors,
# screenshot paths.
#
# Options:
#   -d, --duration SEC    run time before shutdown              (default 20)
#   -i, --interval SEC    screenshot interval                   (default 5)
#   -o, --out DIR         output dir           (default .cache/azahar/<run>)
#   -k, --keys LIST       key schedule "sec:key[:hold],..."  e.g. "5:a,6:start"
#                         keys: a b x y l r zl zr start select home
#                               up down left right (D-pad)
#                               cup cdown cleft cright (Circle Pad)
#                         chords with '+':  "8:start+select"
#                         bottom-screen touch: "12:tap@160/226" (x/y in px)
#   -c, --clock PCT       emulated CPU clock in % (default 100 = 268 MHz;
#                         300 ~ a New 3DS at 804 MHz with perfect IPC)
#       --cia             install + boot the .cia instead of the .3dsx
#       --scale N         seed config.ini scale: 0 = 4:3, 1 = stretch, 2 = 1:1
#       --widescreen      seed config.ini widescreen=1
#       --config K=V      add a config.ini line (repeatable)
#       --sdfile SRC:DST  copy SRC to DST on the emulated SD card (repeatable),
#                         e.g. --sdfile user/smrpg.sfc:3ds/SuperMarioRPG/game.sfc
#       --no-dsp          don't provide dspfirm.cdc (tests the silent path)
#       --o3ds            emulate an Old 3DS (is_new_3ds=false; pair with -c 100)
#       --gdb PORT        enable Azahar's GDB stub on PORT (emulation waits for
#                         a debugger to connect; see tools/azahar/sample.py)
#       --keep            keep the private config/data dirs (default: keep
#                         only log + screenshots)
#   -h, --help
#
# Needs: Xvfb, ImageMagick (import, magick), python3. Key injection uses
# python-xlib (XTEST) if importable, else xdotool.
#
# Default file: SuperMarioRPG.3dsx (or SuperMarioRPG.cia with --cia) in the
# repo root.
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
HERE="$REPO/tools/azahar"
AZAHAR="${AZAHAR:-$HOME/Applications/azahar.AppImage}"
SCREEN_W=820
SCREEN_H=1000
# Crop offsets of the two 3DS screens in a ${SCREEN_W}x${SCREEN_H} Xvfb root
# screenshot (Azahar default layout, resolution factor 1, fresh config).
# Verified visually on 2026-10-14 (see shot-NN.png for the full window).
CROP_TOP="400x240+210+247"
CROP_BOT="320x240+250+487"

DURATION=20
INTERVAL=5
CLOCK=100
OUT=""
KEYS=""
MODE=3dsx
DSP=1
N3DS=true
GDB=""
KEEP=0
SCALE=""
WIDE=0
EXTRA_CFG=""
SDFILES=()
FILE=""

usage() { sed -n '2,39p' "$0" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
    case "$1" in
        -d|--duration) DURATION="$2"; shift 2 ;;
        -c|--clock) CLOCK="$2"; shift 2 ;;
        -i|--interval) INTERVAL="$2"; shift 2 ;;
        -o|--out)      OUT="$2"; shift 2 ;;
        -k|--keys)     KEYS="$2"; shift 2 ;;
        --cia)         MODE=cia; shift ;;
        --scale)       SCALE="$2"; shift 2 ;;
        --widescreen)  WIDE=1; shift ;;
        --config)      EXTRA_CFG="${EXTRA_CFG}$2"$'\n'; shift 2 ;;
        --sdfile)      SDFILES+=("$2"); shift 2 ;;
        --no-dsp)      DSP=0; shift ;;
        --o3ds)        N3DS=false; shift ;;
        --gdb)         GDB="$2"; shift 2 ;;
        --keep)        KEEP=1; shift ;;
        -h|--help)     usage; exit 0 ;;
        -*)            echo "unknown option $1" >&2; usage >&2; exit 2 ;;
        *)             FILE="$1"; shift ;;
    esac
done

if [ -z "$FILE" ]; then
    if [ "$MODE" = cia ]; then FILE="$REPO/SuperMarioRPG.cia"; else FILE="$REPO/SuperMarioRPG.3dsx"; fi
fi
case "$FILE" in *.cia) MODE=cia ;; esac
FILE="$(realpath "$FILE")"
[ -f "$FILE" ]    || { echo "error: $FILE not found" >&2; exit 2; }
[ -x "$AZAHAR" ]  || { echo "error: Azahar AppImage not executable: $AZAHAR" >&2; exit 2; }
for tool in Xvfb import magick python3; do
    command -v "$tool" >/dev/null || { echo "error: $tool not installed" >&2; exit 2; }
done

RUN_ID="$(date +%Y%m%d-%H%M%S)-$$"
RUN_DIR="$REPO/.cache/azahar/$RUN_ID"
[ -n "$OUT" ] || OUT="$RUN_DIR"
mkdir -p "$RUN_DIR" "$OUT"
OUT="$(realpath "$OUT")"
export XDG_CONFIG_HOME="$RUN_DIR/config"
export XDG_DATA_HOME="$RUN_DIR/data"
export XDG_CACHE_HOME="$RUN_DIR/cache"
mkdir -p "$XDG_CONFIG_HOME/azahar-emu" "$XDG_DATA_HOME/azahar-emu" "$XDG_CACHE_HOME"
LOG="$XDG_DATA_HOME/azahar-emu/log/azahar_log.txt"
SDMC="$XDG_DATA_HOME/azahar-emu/sdmc"

# ---------------------------------------------------------------- config --
# Every Qt setting has a "key\default" companion; default=true makes Azahar
# ignore the value, so always write both.
kb() { printf 'code$0%d$1engine$0keyboard' "$1"; }      # escaped for analog
btn() { printf '"code:%d,engine:keyboard"' "$1"; }
# Qt key codes == ASCII upper-case for letters/digits.
# Must match KEYMAP in inject_keys.py.
{
cat <<EOF
[Audio]
output_type=1
output_type\\default=false
volume=0
volume\\default=false

[Controls]
profile=0
profile\\default=false
profiles\\1\\name=Harness
profiles\\1\\name\\default=false
EOF
while read -r name code; do
    printf 'profiles\\1\\%s=%s\nprofiles\\1\\%s\\default=false\n' "$name" "$(btn "$code")" "$name"
done <<EOF
button_a 65
button_b 66
button_x 88
button_y 89
button_l 81
button_r 87
button_zl 49
button_zr 50
button_start 83
button_select 69
button_home 72
button_up 73
button_down 75
button_left 74
button_right 76
button_power 48
button_debug 57
button_gpio14 56
EOF
printf 'profiles\\1\\circle_pad="down:%s,engine:analog_from_button,left:%s,modifier:%s,modifier_scale:0.500000,right:%s,up:%s"\n' \
    "$(kb 71)" "$(kb 70)" "$(kb 77)" "$(kb 86)" "$(kb 84)"
printf 'profiles\\1\\circle_pad\\default=false\n'
printf 'profiles\\1\\c_stick="down:%s,engine:analog_from_button,left:%s,modifier:%s,modifier_scale:0.500000,right:%s,up:%s"\n' \
    "$(kb 52)" "$(kb 53)" "$(kb 55)" "$(kb 54)" "$(kb 51)"
printf 'profiles\\1\\c_stick\\default=false\n'
cat <<EOF
profiles\\size=1

[Debugging]
use_gdbstub=$([ -n "$GDB" ] && echo true || echo false)
use_gdbstub\\default=false
gdbstub_port=${GDB:-24689}
gdbstub_port\\default=false

[Layout]
layout_option=0
layout_option\\default=false
swap_screen=false
swap_screen\\default=false
upright_screen=false
upright_screen\\default=false

[Core]
cpu_clock_percentage=$CLOCK
cpu_clock_percentage\\default=false

[Miscellaneous]
check_for_update_on_start=false
check_for_update_on_start\\default=false
log_filter=*:Info Debug.Emulated:Trace Kernel.SVC:Warning
log_filter\\default=false

[Renderer]
graphics_api=1
graphics_api\\default=false
resolution_factor=1
resolution_factor\\default=false

[System]
is_new_3ds=$N3DS
is_new_3ds\\default=false

[UI]
Updater\\check_for_update_on_start=false
Updater\\check_for_update_on_start\\default=false
check_for_update_on_start=false
check_for_update_on_start\\default=false
confirmClose=false
confirmClose\\default=false
firstStart=false
firstStart\\default=false
fullscreen=false
fullscreen\\default=false
pauseWhenInBackground=false
pauseWhenInBackground\\default=false
muteWhenInBackground=false
muteWhenInBackground\\default=false
singleWindowMode=true
singleWindowMode\\default=false
showStatusBar=true
showStatusBar\\default=false

[WebService]
enable_telemetry=false
enable_telemetry\\default=false
EOF
} > "$XDG_CONFIG_HOME/azahar-emu/qt-config.ini"

# libctru's ndspInit loads sdmc:/3ds/dspfirm.cdc. Use the user's own dump if
# there is one (never committed; private run dir only).
DSPFIRM=""
for c in "$HOME/.config/azahar-emu/sysdata/dspfirm.cdc" "$HOME/.local/share/azahar-emu/sysdata/dspfirm.cdc"; do
    [ -f "$c" ] && { DSPFIRM="$c"; break; }
done
if [ -n "$SCALE" ] || [ "$WIDE" = 1 ] || [ -n "$EXTRA_CFG" ]; then
    mkdir -p "$SDMC/3ds/SuperMarioRPG"
    { [ -n "$SCALE" ] && printf "scale=%d\n" "$SCALE"; printf "widescreen=%d\n" "$WIDE"; printf "%s" "$EXTRA_CFG"; } \
        > "$SDMC/3ds/SuperMarioRPG/config.ini"
fi
for spec in "${SDFILES[@]}"; do
    src="${spec%%:*}"; dst="${spec#*:}"
    mkdir -p "$SDMC/$(dirname "$dst")"
    cp "$src" "$SDMC/$dst"
done
if [ "$DSP" = 1 ] && [ -n "$DSPFIRM" ]; then
    mkdir -p "$SDMC/3ds"
    cp "$DSPFIRM" "$SDMC/3ds/dspfirm.cdc"
fi

# ------------------------------------------------------------------ Xvfb --
DNUM=90
while [ -e "/tmp/.X11-unix/X$DNUM" ] || [ -e "/tmp/.X$DNUM-lock" ]; do DNUM=$((DNUM + 1)); done
Xvfb ":$DNUM" -screen 0 "${SCREEN_W}x${SCREEN_H}x24" -nolisten tcp >/dev/null 2>&1 &
XVFB_PID=$!
for _ in $(seq 50); do [ -e "/tmp/.X11-unix/X$DNUM" ] && break; sleep 0.1; done
kill -0 "$XVFB_PID" 2>/dev/null || { echo "error: Xvfb :$DNUM failed to start" >&2; exit 1; }
export DISPLAY=":$DNUM"
unset WAYLAND_DISPLAY
export QT_QPA_PLATFORM=xcb

AZ_PID=""
INJ_PID=""
cleanup() {
    [ -n "$INJ_PID" ] && kill "$INJ_PID" 2>/dev/null
    stop_azahar
    kill "$XVFB_PID" 2>/dev/null
    wait "$XVFB_PID" 2>/dev/null
}

# Stop by PID only (never pkill -f: it matches this script). The AppImage
# runtime execs the real binary as AppRun.wrapped -- normally in the PID we
# launched (its FUSE helper daemonizes separately), but depending on the
# runtime it can also be a child, so cover both. Azahar ignores SIGTERM.
azahar_pids() {
    [ -n "$AZ_PID" ] || return 0
    kill -0 "$AZ_PID" 2>/dev/null && echo "$AZ_PID"
    pgrep -x AppRun.wrapped -P "$AZ_PID" 2>/dev/null
}
wait_gone() {   # wait_gone <tenths> <pids...>: 0 once all are gone
    local tries="$1"; shift
    for _ in $(seq "$tries"); do
        local alive=0
        for p in "$@"; do kill -0 "$p" 2>/dev/null && alive=1; done
        [ $alive = 0 ] && return 0
        sleep 0.1
    done
    return 1
}
STOP_HOW=""
stop_azahar() {
    [ -n "$AZ_PID" ] || return 0
    local targets
    targets="$(azahar_pids)"
    # 1. Close the window: clean Qt shutdown flushes Azahar's buffered log
    #    (signals lose every Debug line since the last Error-level line).
    STOP_HOW="window close"
    python3 "$HERE/xclose.py" 2>/dev/null
    if ! wait_gone 50 $targets; then
        # 2. SIGINT, 5 s grace. 3. SIGKILL.
        STOP_HOW="SIGINT"
        for p in $targets; do kill -INT "$p" 2>/dev/null; done
        if ! wait_gone 50 $targets; then
            STOP_HOW="SIGKILL"
            for p in $targets; do kill -KILL "$p" 2>/dev/null; done
        fi
    fi
    wait "$AZ_PID" 2>/dev/null
    AZ_PID=""
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# Azahar switches to "portable mode" when a ./user directory exists in its
# CWD (the repo has one: user/smrpg.sfc!) and then ignores XDG_* entirely,
# writing config/log/sdmc into it. Always launch from the private run dir.
cd "$RUN_DIR" || exit 1

AZ_ENV=(env -u WAYLAND_DISPLAY QT_QPA_PLATFORM=xcb DISPLAY="$DISPLAY"
        XDG_CONFIG_HOME="$XDG_CONFIG_HOME" XDG_DATA_HOME="$XDG_DATA_HOME"
        XDG_CACHE_HOME="$XDG_CACHE_HOME")

# ------------------------------------------------------------ CIA install --
BOOT="$FILE"
if [ "$MODE" = cia ]; then
    echo "[run] installing $(basename "$FILE")"
    INSTALL_OUT="$("${AZ_ENV[@]}" "$AZAHAR" -i "$FILE" 2>&1)"
    if ! grep -q "Installed CIA successfully" <<<"$INSTALL_OUT"; then
        echo "$INSTALL_OUT" | tail -20
        echo "[run] FAIL: CIA install did not report success" >&2
        exit 1
    fi
    echo "[run] Installed CIA successfully."
    # <sdmc>/Nintendo 3DS/<id0>/<id1>/title/00040000/<tid lo>/content/<cid>.app
    # tid lo = RSF UniqueId << 8 (0xFF330 -> 0ff33000); the .app is named by
    # its content ID (random per build, not 00000000). Boot content 0 = the
    # largest .app.
    BOOT="$(find "$SDMC/Nintendo 3DS" -path '*/title/00040000/*/content/*.app' -printf '%s\t%p\n' 2>/dev/null \
            | sort -rn | head -1 | cut -f2-)"
    [ -n "$BOOT" ] || { echo "[run] FAIL: installed title not found under $SDMC" >&2; exit 1; }
    echo "[run] boot: ${BOOT#"$SDMC/"}"
fi

# ----------------------------------------------------------------- boot --
echo "[run] display :$DNUM  run dir $RUN_DIR"
echo "[run] booting $(basename "$FILE") for ${DURATION}s"
T0="$(date +%s.%N)"
"${AZ_ENV[@]}" "$AZAHAR" -w "$BOOT" >"$RUN_DIR/azahar_stdout.txt" 2>&1 &
AZ_PID=$!

# xdotool fallback when python-xlib is missing. Same schedule format and
# key letters as inject_keys.py (KEYMAP there == profile above).
inject_xdotool() {
    declare -A km=([a]=a [b]=b [x]=x [y]=y [l]=q [r]=w [zl]=1 [zr]=2
        [start]=s [select]=e [home]=h [up]=i [down]=k [left]=j [right]=l
        [cup]=t [cdown]=g [cleft]=f [cright]=v)
    local item t names hold
    for item in $(tr ',' '\n' <<<"$1" | sort -t: -k1,1n); do
        IFS=: read -r t names hold <<<"$item"
        hold="${hold:-0.2}"
        local now; now="$(date +%s.%N)"
        local d; d="$(python3 -c "print(max(0.0, $T0 + $t - $now))")"
        sleep "$d"
        local w; w="$(xdotool search --onlyvisible --name azahar 2>/dev/null | head -1)"
        [ -n "$w" ] && { xdotool mousemove --window "$w" 200 300; xdotool windowfocus "$w"; } 2>/dev/null
        local keys=() k
        for k in $(tr '+' ' ' <<<"$names"); do keys+=("${km[$k]}"); done
        xdotool keydown "${keys[@]}"; sleep "$hold"; xdotool keyup "${keys[@]}"
        echo "[inject/xdotool] t=$t $names (hold ${hold}s)"
    done
}

if [ -n "$KEYS" ]; then
    if python3 -c 'import Xlib' 2>/dev/null; then
        python3 "$HERE/inject_keys.py" "$T0" "$KEYS" >"$RUN_DIR/inject.txt" 2>&1 &
        INJ_PID=$!
    elif command -v xdotool >/dev/null; then
        inject_xdotool "$KEYS" >"$RUN_DIR/inject.txt" 2>&1 &
        INJ_PID=$!
    else
        echo "[run] WARNING: no python-xlib and no xdotool -- keys not injected" >&2
    fi
fi

shot() {
    local n; n="$(printf '%02d' "$1")"
    local full="$OUT/shot-$n.png"
    import -display "$DISPLAY" -window root "$full" 2>/dev/null || return
    magick "$full" -crop "$CROP_TOP" +repage "$OUT/.top.png"
    magick "$full" -crop "$CROP_BOT" +repage "$OUT/.bot.png"
    magick "$OUT/.top.png" \( "$OUT/.bot.png" -background black -gravity center -extent 400x240 \) \
        -append "$OUT/screen-$n.png"
    rm -f "$OUT/.top.png" "$OUT/.bot.png"
    SHOTS+=("$OUT/screen-$n.png")
}

SHOTS=()
SURVIVED=1
RUN_PID="$AZ_PID"
n=0
elapsed=0
next_shot="$INTERVAL"
START_S=$SECONDS
while :; do
    sleep 0.25
    elapsed=$((SECONDS - START_S))
    if ! kill -0 "$AZ_PID" 2>/dev/null; then SURVIVED=0; break; fi
    if [ "$elapsed" -ge "$next_shot" ]; then
        n=$((n + 1)); shot "$n"; next_shot=$((next_shot + INTERVAL))
    fi
    [ "$elapsed" -ge "$DURATION" ] && break
done
# "survived" = the Azahar process is still running at the end of the run.
EMU_COMM="$(ps -o comm= -p "$AZ_PID" 2>/dev/null)"
[ -n "$INJ_PID" ] && wait "$INJ_PID" 2>/dev/null
INJ_PID=""
stop_azahar

# --------------------------------------------------------------- summary --
cp "$LOG" "$OUT/azahar_log.txt" 2>/dev/null
[ -f "$SDMC/3ds/SuperMarioRPG/save.srm" ] && cp "$SDMC/3ds/SuperMarioRPG/save.srm" "$OUT/save.srm"
echo
echo "================ SUMMARY ================"
if [ $SURVIVED = 1 ]; then
    echo "process: SURVIVED ${DURATION}s (no crash; pid $RUN_PID ${EMU_COMM:-?})"
else
    echo "process: DIED after ~${elapsed}s (crash or exit)"
fi
[ -n "$STOP_HOW" ] && echo "shutdown: $STOP_HOW"
if [ -f "$LOG" ]; then
    echo "--- app debug output (svcOutputDebugString) ---"
    grep -a 'Debug.Emulated' "$LOG" \
        | sed -E 's/^(\[[^]]*\]) Debug\.Emulated <[A-Za-z]+> [^ ]*:[0-9]+: ?/\1 /' | tail -60
    echo "--- HW.Memory errors ---"
    MEMERR="$(grep -a 'HW.Memory' "$LOG")"
    if [ -n "$MEMERR" ]; then
        echo "$(wc -l <<<"$MEMERR") line(s):"
        head -20 <<<"$MEMERR"
    else
        echo "none"
    fi
    echo "--- errors/criticals (other) ---"
    grep -a -E '<(Error|Critical)>' "$LOG" | grep -v 'HW.Memory' | head -15
else
    echo "no log at $LOG"
fi
if [ -s "$RUN_DIR/inject.txt" ]; then
    echo "--- key injection ---"
    cat "$RUN_DIR/inject.txt"
fi
echo "--- screenshots ---"
for s in "${SHOTS[@]}"; do echo "$s"; done
echo "full log: $OUT/azahar_log.txt"
if [ "$KEEP" = 0 ]; then
    rm -rf "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$XDG_DATA_HOME/azahar-emu/sdmc" \
           "$XDG_DATA_HOME/azahar-emu/nand" "$XDG_DATA_HOME/azahar-emu/shaders" 2>/dev/null
fi
[ $SURVIVED = 1 ]
