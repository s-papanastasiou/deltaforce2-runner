// SPDX-License-Identifier: GPL-2.0-or-later
// The game's own settings file, df2.cfg (C:\DF2, so in the overlay:
// win32/files.h), made ready before the game starts.
#pragma once

namespace df {

// The renderer from the runner's settings goes into video_type (2
// hardware: Hw_d3d.dll; 1 software), so the launcher's choice wins over
// the game's Settings > Driver of the last run. Software keeps the
// game's own windowed/software choice (0 or 1). Without a df2.cfg yet
// (before the game first quits), one is made: that and 800x600 (game_res
// 5; the game's own default is 640x480); the game fills in the rest.
// After win32::files_init.
void prepare_game_config(bool hardware);

}  // namespace df
