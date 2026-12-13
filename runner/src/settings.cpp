// SPDX-License-Identifier: GPL-2.0-or-later
#include "settings.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "log.h"

namespace df {

namespace {

Settings g_settings;

std::string settings_file() {
    char* pref = SDL_GetPrefPath("", "df2-runner");
    if (!pref) return "";
    std::string f = std::string(pref) + "settings.ini";
    SDL_free(pref);
    return f;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

bool to_int(const std::string& v, int lo, int hi, int& out) {
    char* end = nullptr;
    long n = std::strtol(v.c_str(), &end, 10);
    if (v.empty() || *end) return false;
    out = int(std::clamp<long>(n, lo, hi));
    return true;
}

std::string quoted(const std::string& s) {
    return s.find_first_of(" \t'\"") == std::string::npos ? s : "\"" + s + "\"";
}

}  // namespace

const Settings& settings() { return g_settings; }
void set_settings(const Settings& s) { g_settings = s; }

Settings load_settings() {
    Settings s;
    std::string f = settings_file();
    if (f.empty()) return s;
    std::ifstream in(std::filesystem::path(f), std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "game-dir") s.game_dir = v;
        else if (k == "fullscreen") s.fullscreen = v != "false";
        else if (k == "scale") to_int(v, 1, 16, s.scale);
        else if (k == "scaling") s.integer_scale = v != "fit";
        else if (k == "crt") s.crt = v == "true";
        else if (k == "vsync") s.vsync = v == "true";
        else if (k == "mouse-sens") to_int(v, 10, 300, s.mouse_sens);
        else if (k == "fps") to_int(v, 62, 240, s.fps);
        else if (k == "intro") s.intro = v != "false";
        else if (k == "renderer") s.hardware = v == "hardware";
        else if (k == "textures") s.smooth_textures = v == "smooth";
    }
    return s;
}

bool save_settings(const Settings& s) {
    std::string f = settings_file();
    if (f.empty()) return false;
    std::ofstream out(std::filesystem::path(f), std::ios::binary | std::ios::trunc);
    out << "# Delta Force 2 runner: the launcher's settings (each is a command-line option)\n"
        << "game-dir = " << s.game_dir << "\n"
        << "fullscreen = " << (s.fullscreen ? "true" : "false") << "\n"
        << "scale = " << s.scale << "\n"
        << "scaling = " << (s.integer_scale ? "integer" : "fit") << "\n"
        << "crt = " << (s.crt ? "true" : "false") << "\n"
        << "vsync = " << (s.vsync ? "true" : "false") << "\n"
        << "fps = " << s.fps << "\n"
        << "mouse-sens = " << s.mouse_sens << "\n"
        << "intro = " << (s.intro ? "true" : "false") << "\n"
        << "renderer = " << (s.hardware ? "hardware" : "software") << "\n"
        << "textures = " << (s.smooth_textures ? "smooth" : "sharp") << "\n";
    if (!out) {
        DF_LOG("cannot write %s", f.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> settings_args(const Settings& s) {
    const Settings d;
    std::vector<std::string> a;
    if (s.game_dir != d.game_dir) a.push_back("--game-dir " + quoted(s.game_dir));
    if (s.fullscreen != d.fullscreen) a.push_back(s.fullscreen ? "--fullscreen" : "--window");
    if (s.scale != d.scale) a.push_back("--scale " + std::to_string(s.scale));
    if (s.integer_scale != d.integer_scale) a.push_back(s.integer_scale ? "--scaling integer" : "--scaling fit");
    if (s.crt != d.crt) a.push_back("--crt");
    if (s.vsync != d.vsync) a.push_back("--vsync");
    if (s.mouse_sens != d.mouse_sens) a.push_back("--mouse-sens " + std::to_string(s.mouse_sens));
    if (s.fps != d.fps) a.push_back("--fps " + std::to_string(s.fps));
    if (s.intro != d.intro) a.push_back(s.intro ? "--intro" : "--no-intro");
    if (s.hardware != d.hardware) a.push_back(s.hardware ? "--hardware" : "--software");
    if (s.smooth_textures != d.smooth_textures) a.push_back(s.smooth_textures ? "--smooth-textures" : "--sharp-textures");
    return a;
}

bool parse_setting(int argc, char** argv, int& i, Settings& s, std::string& error) {
    const std::string a = argv[i];
    auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    if (a == "--game-dir") {
        const char* v = value();
        if (!v) error = "--game-dir needs a folder";
        else s.game_dir = v;
    } else if (a == "--fullscreen") {
        s.fullscreen = true;
    } else if (a == "--window") {
        s.fullscreen = false;
    } else if (a == "--scale") {
        const char* v = value();
        if (!v || !to_int(v, 1, 16, s.scale)) error = "--scale needs a number (1-16)";
    } else if (a == "--scaling") {
        const char* v = value();
        if (v && std::string(v) == "integer") s.integer_scale = true;
        else if (v && std::string(v) == "fit") s.integer_scale = false;
        else error = "--scaling needs integer or fit";
    } else if (a == "--crt") {
        s.crt = true;
    } else if (a == "--vsync") {
        s.vsync = true;
    } else if (a == "--fps") {
        const char* v = value();
        if (!v || !to_int(v, 62, 240, s.fps)) error = "--fps needs a frame rate (62-240; 62 = the game's own)";
    } else if (a == "--intro") {
        s.intro = true;
    } else if (a == "--no-intro") {
        s.intro = false;
    } else if (a == "--hardware") {
        s.hardware = true;
    } else if (a == "--software") {
        s.hardware = false;
    } else if (a == "--smooth-textures") {
        s.smooth_textures = true;
    } else if (a == "--sharp-textures") {
        s.smooth_textures = false;
    } else if (a == "--mouse-sens") {
        const char* v = value();
        if (!v || !to_int(v, 10, 300, s.mouse_sens)) error = "--mouse-sens needs a percentage (10-300)";
    } else {
        return false;
    }
    return true;
}

const char* settings_usage() {
    return "  --game-dir DIR       the Delta Force 2 install (default: found automatically)\n"
           "  --window             start in a window (default full screen; Alt+Enter switches)\n"
           "  --fullscreen         start full screen\n"
           "  --scale N            window size: N x 800x600 (default 2)\n"
           "  --scaling integer|fit  exact pixels with borders (default) or fill the screen; Alt+S\n"
           "  --crt                CRT filter: DOSBox Staging's VGA monitor shaders (Vulkan); Alt+C\n"
           "  --vsync              wait for the display (smoother on some screens, slower)\n"
           "  --fps N              frames/s, 62-240 (default 62, the game's own): more are drawn\n"
           "                       between its ticks, the camera interpolated (experimental;\n"
           "                       needs a fast CPU)\n"
           "  --mouse-sens PCT     mouse look speed, percent of the pointer's movement (default 60)\n"
           "  --no-intro           skip the intro video (it needs the ffmpeg program)\n"
           "  --hardware           the game's hardware renderer, Direct3D, drawn by the runner on\n"
           "                       the CPU (default: its software one); sets df2.cfg's video_type\n"
           "  --smooth-textures    hardware renderer: textures filtered (bilinear), as the game\n"
           "                       asks (default: sharp, as in software)\n"
           "  --unpack-installer SETUP.exe DIR\n"
           "                       unpack the game from GOG's installer into DIR and quit\n";
}

}  // namespace df
