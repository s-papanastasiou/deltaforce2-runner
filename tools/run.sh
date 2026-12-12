#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the runner in build/ and start the game.
#   tools/run.sh [runner options] [-- game arguments]
# Without options: the launcher. Options: build/df2-runner --help.
# Environment: DF_GAME_DIR, DF_TRACE=1, DF_SHOTS="secs:file.png;...",
# DF_EXIT_AFTER=secs, DF_COUNT=1, DF_PERF=1 (frame rate report),
# DF_INPUT="secs:click:x,y;secs:key:Name" (scripted runs skip the launcher),
# DF_CRT_SHOTS="secs:prefix" (frame through the CRT filter at 1080p/1440p/4K),
# DF_LAUNCHER_SHOTS=prefix (each launcher tab to prefix-N.png), DF_NO_NATIVE=1
# (all game code emulated), DF_VERIFY=N (check native code against the
# original), DF_DEPTHS=8,16,32 (display depths offered).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[[ -f "$ROOT/build/build.ninja" ]] || cmake -S "$ROOT/runner" -B "$ROOT/build" -G Ninja >/dev/null
ninja -C "$ROOT/build" >/dev/null
exec "$ROOT/build/df2-runner" "$@"
