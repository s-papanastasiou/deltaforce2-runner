// SPDX-License-Identifier: GPL-2.0-or-later
// Finding the Delta Force 2 install: a folder with Df2.exe and Df2.pff (any
// letter case), as GOG's installer leaves it.
#pragma once
#include <string>

namespace df {

// True if `dir` holds the game.
bool is_game_dir(const std::string& dir);

// Df2.exe's path in `dir` as it is spelled there, or "".
std::string game_exe_in(const std::string& dir);

// `chosen` if given (even if wrong: the caller reports it), else
// $DF_GAME_DIR, else the runner's own install (installed_game_dir()), else
// the default folders of Heroic, GOG, Lutris and Wine. "" if nothing is
// found.
std::string locate_game_dir(const std::string& chosen);

// The runner's data folder: $XDG_DATA_HOME/df2-runner (~/.local/share/df2-runner).
std::string runner_data_dir();

// Where the launcher installs the game from GOG's installer: <data>/game.
std::string installed_game_dir();

// GOG's Windows installer for Delta Force 2 in ~/Downloads
// (setup_delta_force*.exe; the newest), or "".
std::string find_installer();

}  // namespace df
