// SPDX-License-Identifier: GPL-2.0-or-later
// The runner's settings. Each one is a command-line option; the launcher
// (launcher.h) edits them and keeps them in <data>/df2-runner/settings.ini
// (~/.local/share/df2-runner/). The file is read only when the launcher is
// shown (no options, or --launcher), so command-line runs behave as given.
// The game's own settings stay in its df.cfg.
#pragma once
#include <string>
#include <vector>

namespace df {

struct Settings {
    std::string game_dir;        // --game-dir; "" = found automatically
    bool fullscreen = true;      // --window when false (Alt+Enter switches)
    int scale = 2;               // --scale: window size, multiples of 800x600 (the game's largest mode)
    bool integer_scale = true;   // --scaling integer|fit (Alt+S switches)
    bool crt = false;            // --crt: VGA monitor shaders (Alt+C switches)
    bool vsync = false;          // --vsync: wait for the display
    int mouse_sens = 60;         // --mouse-sens: mouse look, percent of the pointer's movement
    int fps = 62;                // --fps N: 62 = the game's own; 63-240 frames between its ticks, camera interpolated
    bool intro = true;           // --no-intro when false: the intro video (needs ffmpeg)
    bool hardware = false;       // --hardware: the game's Direct3D renderer (Hw_d3d.dll) instead of its own
    bool smooth_textures = false;  // --smooth-textures: Direct3D textures filtered as the game asks (bilinear)

    bool operator==(const Settings&) const = default;
};

// The settings in effect (main sets them before the game starts).
const Settings& settings();
void set_settings(const Settings& s);

// The saved settings; defaults for anything missing or unreadable.
Settings load_settings();
bool save_settings(const Settings& s);

// The command-line options that give the same run: one per setting that
// differs from the default (paths quoted when they hold spaces).
std::vector<std::string> settings_args(const Settings& s);

// Parses one option at argv[i] into `s` (advancing i past its value).
// False if it is not a settings option; `error` is set if it is one with a
// bad value.
bool parse_setting(int argc, char** argv, int& i, Settings& s, std::string& error);

// One line per option, for --help.
const char* settings_usage();

}  // namespace df
