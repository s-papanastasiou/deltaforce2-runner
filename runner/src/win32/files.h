// SPDX-License-Identifier: GPL-2.0-or-later
// The game's view of the file system.
//
// The game believes it is installed in C:\DF (process.h). Paths under it
// are looked up first in the overlay folder (<user>/drive-c/DF), then in the
// real install, case-insensitively; anything written goes to the overlay
// (a game file opened for writing is copied there first), so the install is
// never changed. Other C:\ paths live only in <user>/drive-c. The CD drive
// D:\ shows the install as well (the GOG version has no CD).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace df::win32 {

// <user> is $XDG_DATA_HOME/df2-runner (or ~/.local/share/df2-runner).
void files_init(const std::string& game_dir);

// The current directory (Windows path, no trailing backslash except "C:\").
const std::string& current_dir();

// Absolute, normalised Windows path ("C:\DF\DATA\X.PFF" style, case kept).
std::string full_path(const std::string& win);

// Host path of an existing file or folder, the overlay first; "" if none.
std::string host_existing(const std::string& win);
// Host path to write `win` to (the overlay; parent folders created). With
// `copy_up`, an existing install file is copied there first.
std::string host_for_write(const std::string& win, bool copy_up);
// Host paths of the folders that make up Windows folder `win` (overlay
// first), for listing.
std::vector<std::string> host_dirs(const std::string& win);

// Bytes changed as the game reads a file (whatever the read's size and
// position): in the game file `win` (full_path form, case ignored), the
// bytes `from` at `offset` read as `to` (same length). Checked when the
// file is opened: an edit whose `from` is not what the file holds there is
// left out (another version of the file), so is any edit when the file is
// opened for writing. Register before the game runs.
void add_read_edit(const std::string& win, uint64_t offset, const std::string& from, const std::string& to,
                   const char* what);

// Windows-style wildcard match, case-insensitive (* and ?).
bool wildcard_match(const std::string& pattern, const std::string& name);

}  // namespace df::win32
