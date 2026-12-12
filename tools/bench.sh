#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Speed and correctness runs of the runner without a person: the same
# scripted walk every time (title clicked away, Quick Mission, the first
# mission accepted and started, hold Up from 45 s to 75 s), offscreen, no
# sound.
#
#   tools/bench.sh fps  [label]          frames/s, mean of the last 8 perf lines (1024x768)
#   tools/bench.sh cpu  [label]          CPU seconds of the run (640x480): steadier than frames/s
#   tools/bench.sh instr [label]         instructions executed in user mode (perf stat, 640x480):
#                                        hardly changes with other load on the machine, so the
#                                        one to compare builds with (only at the frame cap)
#   tools/bench.sh prof [label]          perf samples 50-70 s, top host symbols (1024x768)
#   tools/bench.sh verify NAMES [label]  DF_VERIFY=3 on the given natives (comma list), report
#
# Environment: BIN (runner, default build/df2-runner), RES (game_res: 4
# 640x480, 5 800x600, 6 1024x768), EXTRA (more VAR=value for the runner),
# OUT (logs and perf data, default ${TMPDIR:-/tmp}/df2-bench), GAME (game
# folder), N (prof lines). Compare builds with BIN=other/df2-runner.
#
# The runs keep their own data folder ($OUT/data: settings, saves, log),
# seeded once from yours (~/.local/share/df2-runner/drive-c/DF2), so your
# settings and saves are never touched.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
BIN=${BIN:-build/df2-runner}
OUT=${OUT:-${TMPDIR:-/tmp}/df2-bench}
GAME=${GAME:-$HOME/.local/share/df2-runner/game}
DATA="$OUT/data"
DRIVE="$DATA/df2-runner/drive-c/DF2"
LOG="$DATA/df2-runner/df2-runner.log"
# Each screen is up within a second or two of the click before it; the
# mission is running well before 45 s.
WALK="15:click:315,438;20:click:319,89;25:click:329,438;30:click:320,438;45:down:Up;75:up:Up"
END=76

mode=${1:-}
[ -n "$mode" ] || { sed -n '3,22p' "$0"; exit 1; }
shift

mkdir -p "$DRIVE"
if [ ! -f "$DRIVE/df2.cfg" ]; then
    src="$HOME/.local/share/df2-runner/drive-c/DF2"
    [ -f "$src/df2.cfg" ] || { echo "no $src/df2.cfg: run the game once first" >&2; exit 1; }
    cp "$src"/df2.cfg "$src"/df2plyrs.sav "$DRIVE"/ 2>/dev/null || true
fi

set_res() { sed -i "s/^game_res .*/game_res         = $1/" "$DRIVE/df2.cfg"; }

# run label [VAR=value..]: the walk; the runner's log copied to $OUT/label.log
run() {
    local label=$1
    shift
    env XDG_DATA_HOME="$DATA" SDL_VIDEO_DRIVER=offscreen SDL_AUDIO_DRIVER=dummy DF_PERF=1 ${EXTRA:-} "$@" \
        DF_INPUT="$WALK" DF_EXIT_AFTER=${AFTER:-$END} timeout -s KILL 900 \
        ${WRAP:-} "$BIN" --game-dir "$GAME" > /dev/null 2>&1 || true
    cp "$LOG" "$OUT/$label.log"
}

fps_of() {  # fps_of log lines
    grep -a "perf: [0-9]" "$1" | tail -"$2" | awk '{s+=$3} END {printf "%.1f", NR ? s/NR : 0}'
}

case "$mode" in
fps)
    label=${1:-fps}
    set_res "${RES:-6}"
    run "$label"
    grep -a "perf: [0-9]" "$OUT/$label.log" | tail -8 |
        awk -v l="$label" '{s+=$3; v=v $3 " "} END {printf "%-10s %s| mean %.1f frames/s\n", l, v, s/NR}'
    ;;
cpu)
    label=${1:-cpu}
    set_res "${RES:-4}"
    WRAP="/usr/bin/time -f %U,%S -o $OUT/$label.time" run "$label"
    awk -F, -v f="$(fps_of "$OUT/$label.log" 12)" -v l="$label" \
        '{printf "%-10s cpu %.1f s  (frames/s, last 24 s: %s)\n", l, $1+$2, f}' "$OUT/$label.time"
    ;;
instr)
    label=${1:-instr}
    command -v perf >/dev/null || { echo "needs perf" >&2; exit 1; }
    set_res "${RES:-4}"
    WRAP="perf stat -e instructions:u,task-clock -x, -o $OUT/$label.stat --" run "$label"
    fps=$(fps_of "$OUT/$label.log" 12)
    awk -F, -v f="$fps" -v l="$label" '/instructions/ {i=$1} /task-clock/ {c=$1}
        END {printf "%-10s %.2fG instructions  cpu %.1f s  (frames/s, last 24 s: %s)\n", l, i/1e9, c/1000, f}' \
        "$OUT/$label.stat"
    # The walk does the same work only at the frame cap.
    if awk -v f="$fps" 'BEGIN {exit !(f < 60)}'; then echo "$label: below the frame cap: not comparable" >&2; fi
    ;;
prof)
    label=${1:-prof}
    command -v perf >/dev/null || { echo "needs perf" >&2; exit 1; }
    set_res "${RES:-6}"
    run "$label" &
    sleep 50
    pid=$(pgrep -nx df2-runner) || { echo "the runner is not running" >&2; exit 1; }
    perf record -F 2000 -p "$pid" -o "$OUT/$label.data" -- sleep 20 >/dev/null 2>&1 || true
    wait
    perf report -i "$OUT/$label.data" --no-children --sort symbol -F overhead,sample,sym 2>/dev/null |
        grep -v '^#' | grep -v '^$' | head -"${N:-10}" | cut -c1-120
    echo "(perf report/annotate -i $OUT/$label.data)"
    ;;
verify)
    names=${1:?which natives (comma list, e.g. terrain_rays,present_copy)}
    label=${2:-verify}
    set_res "${RES:-4}"
    AFTER=85 run "$label" DF_VERIFY=3 DF_VERIFY_ONLY="$names"
    if grep -a -i -q "differ\|fatal" "$OUT/$label.log"; then
        grep -a -i "differ\|fatal" "$OUT/$label.log" | head -5
        echo "$label: DIFFERENT (see $OUT/$label.log)"
        exit 1
    fi
    counts=$(grep -a "^\[df\] verify " "$OUT/$label.log" | awk '{print $3, $4}' |
        awk -F: '{if ($2+0 > n[$1]) n[$1] = $2+0} END {for (k in n) printf "%s %d+ calls  ", k, n[k]}' || true)
    if [ -z "$counts" ]; then
        echo "$label: nothing verified: names are those in DF_NATIVE(addr, name), e.g. terrain_rays" >&2
        exit 1
    fi
    echo "$counts"
    echo "$label: identical"
    ;;
*)
    sed -n '3,22p' "$0"
    exit 1
    ;;
esac
