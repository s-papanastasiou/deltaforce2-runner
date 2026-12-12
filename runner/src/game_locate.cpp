// SPDX-License-Identifier: GPL-2.0-or-later
#include "game_locate.h"

#include <strings.h>

#include <cstdlib>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace df {

namespace {

std::string file_in(const std::string& dir, const char* name) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if (strcasecmp(n.c_str(), name) == 0 && e.is_regular_file(ec)) return e.path().string();
    }
    return {};
}

}  // namespace

std::string game_exe_in(const std::string& dir) { return dir.empty() ? "" : file_in(dir, "df2.exe"); }

bool is_game_dir(const std::string& dir) { return !game_exe_in(dir).empty() && !file_in(dir, "df2.pff").empty(); }

std::string runner_data_dir() {
    std::string base;
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) base = x;
    else base = std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.local/share";
    return base + "/df2-runner";
}

std::string installed_game_dir() { return runner_data_dir() + "/game"; }

std::string find_installer() {
    const char* h = std::getenv("HOME");
    if (!h) return {};
    std::error_code ec;
    std::string best;
    fs::file_time_type best_time{};
    for (const auto& e : fs::directory_iterator(std::string(h) + "/Downloads", ec)) {
        const std::string n = e.path().filename().string();
        if (n.size() < 24 || strncasecmp(n.c_str(), "setup_delta_force_2_", 20) != 0 ||
            strcasecmp(n.c_str() + n.size() - 4, ".exe") != 0 || !e.is_regular_file(ec))
            continue;
        const auto t = e.last_write_time(ec);
        if (best.empty() || t > best_time) {
            best = e.path().string();
            best_time = t;
        }
    }
    return best;
}

std::string locate_game_dir(const std::string& chosen) {
    if (!chosen.empty()) return chosen;
    if (const char* e = std::getenv("DF_GAME_DIR"); e && *e) return e;
    if (is_game_dir(installed_game_dir())) return installed_game_dir();
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : ".";
    const std::vector<std::string> candidates = {
        home + "/Games/Heroic/Delta Force 2",
        home + "/GOG Games/Delta Force 2",
        home + "/Games/gog/delta-force-2/drive_c/GOG Games/Delta Force 2",
        home + "/Games/delta-force-2/drive_c/GOG Games/Delta Force 2",
        home + "/.wine/drive_c/GOG Games/Delta Force 2",
        home + "/.wine/drive_c/Program Files (x86)/GOG Galaxy/Games/Delta Force 2",
    };
    for (const std::string& c : candidates)
        if (is_game_dir(c)) return c;
    return {};
}

}  // namespace df
