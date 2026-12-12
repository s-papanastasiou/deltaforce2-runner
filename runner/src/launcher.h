// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher: a window shown when the runner starts without options (a
// double-click, tools/run.sh) or with --launcher. It shows where the game
// is, lets the player change the runner's settings (each one a command-line
// option, shown as the equivalent command), and starts the game or quits.
// Adapted from the Fantasy General runner's launcher.
#pragma once
#include "settings.h"

namespace df {

enum class LauncherResult { Launch, Quit, NoWindow };

// `s` is edited in place; on Launch, s.game_dir is "" (found automatically)
// or the folder the player chose.
LauncherResult run_launcher(Settings& s);

}  // namespace df
