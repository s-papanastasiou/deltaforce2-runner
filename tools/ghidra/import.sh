#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# (Re)create the Ghidra project from the original game executable.
#
#   tools/ghidra/import.sh [path/to/Df2.exe]
#
# Imports Df2.exe (a Win32 PE built with Visual C++ 6: Ghidra's own Windows
# compiler spec; its section headers are fine, unlike DF1's Watcom ones, so
# no tools/pe_fix.py) into ghidra-project/DeltaForce2.gpr and runs Ghidra's
# auto-analysis. Df2.exe has no relocations, so DF1's DFRecoverCode.java
# (callbacks found through them) does not apply. Refuses to overwrite an
# existing project (it holds hand-made annotations); delete ghidra-project/
# yourself to start over.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
GAME_DIR="${DF_GAME_DIR:-$HOME/.local/share/df2-runner/game}"
EXE="${1:-$GAME_DIR/Df2.exe}"
PROJ_DIR="$ROOT/ghidra-project"
PROJ_NAME="DeltaForce2"

if [[ -e "$PROJ_DIR/$PROJ_NAME.gpr" ]]; then
    echo "Ghidra project already exists: $PROJ_DIR/$PROJ_NAME.gpr" >&2
    echo "Delete $PROJ_DIR to re-import from scratch." >&2
    exit 1
fi

mkdir -p "$PROJ_DIR" "$ROOT/extracted"
cp "$EXE" "$ROOT/extracted/Df2.exe"
"$ROOT/tools/ghidra.sh" --headless "$PROJ_DIR" "$PROJ_NAME" \
    -import "$ROOT/extracted/Df2.exe" \
    -processor x86:LE:32:default -cspec windows \
    -scriptPath "$ROOT/tools/ghidra/scripts" \
    -max-cpu "$(nproc)" \
    -log "$PROJ_DIR/import.log" -scriptlog "$PROJ_DIR/script.log"
echo "Project ready: $PROJ_DIR/$PROJ_NAME.gpr  (open with tools/ghidra.sh)"
