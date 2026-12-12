// SPDX-License-Identifier: GPL-2.0-or-later
// The game's intro video (a Bink file the original plays with binkplay.exe):
// decoded by the ffmpeg program (no build dependency; without it there is
// no intro, as before) and shown in the runner's window with its sound.
#pragma once
#include <string>

namespace df {

// Plays the video at `path` (a host path) to its end, or until Escape,
// Space, Return or a mouse button (or the window is closed: the quit is
// passed on to the game). False if it could not be played at all.
bool movie_play(const std::string& path);

// Whether the ffmpeg program is there (DF_FFMPEG, else on the PATH).
bool movie_available();

}  // namespace df
