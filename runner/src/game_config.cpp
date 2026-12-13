// SPDX-License-Identifier: GPL-2.0-or-later
#include "game_config.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "log.h"
#include "win32/files.h"
#include "win32/process.h"

namespace df::win32 {
bool d3d_enabled();  // d3d.cpp
}

namespace df {

namespace {

// "key = value" as the game writes it: the key padded to 17 columns, CRLF.
std::string cfg_line(const std::string& key, int value) {
    std::string k = key;
    if (k.size() < 17) k.resize(17, ' ');
    return k + "= " + std::to_string(value);
}

// The key of a "key = value" line ("" if it is not one).
std::string key_of(const std::string& line) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) return "";
    std::string k = line.substr(0, eq);
    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
    return k;
}

int value_of(const std::string& line) {
    const size_t eq = line.find('=');
    return eq == std::string::npos ? -1 : std::atoi(line.c_str() + eq + 1);
}

}  // namespace

void prepare_game_config(bool hardware) {
    // Hardware needs Direct3D (DF_D3D=0 turns it off): software then.
    if (hardware && !win32::d3d_enabled()) hardware = false;
    const std::string win = std::string(win32::kGameDirWin) + "\\df2.cfg";
    const std::string have = win32::host_existing(win);
    std::vector<std::string> lines;
    if (!have.empty()) {
        std::ifstream in(std::filesystem::path(have), std::ios::binary);
        std::string l;
        while (std::getline(in, l)) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(l);
        }
    }
    const bool made = have.empty();
    if (made) lines = {"// DISPLAY", cfg_line("game_res", 5)};

    bool found = false, changed = made;
    for (std::string& l : lines) {
        if (key_of(l) != "video_type") continue;
        found = true;
        const int v = value_of(l);
        const int want = hardware ? 2 : (v == 0 || v == 1 ? v : 1);
        if (v != want) l = cfg_line("video_type", want), changed = true;
    }
    if (!found) {
        // After the "// DISPLAY" heading, where the game keeps it.
        size_t at = 0;
        for (size_t i = 0; i < lines.size(); ++i)
            if (lines[i].rfind("// DISPLAY", 0) == 0) at = i + 1;
        lines.insert(lines.begin() + std::ptrdiff_t(at), cfg_line("video_type", hardware ? 2 : 1));
        changed = true;
    }
    if (!changed) return;

    const std::string out_path = win32::host_for_write(win, false);
    std::ofstream out(std::filesystem::path(out_path), std::ios::binary | std::ios::trunc);
    for (const std::string& l : lines) out << l << "\r\n";
    if (!out) {
        DF_LOG("cannot write %s", out_path.c_str());
        return;
    }
    DF_LOG("df2.cfg: %s renderer%s", hardware ? "hardware (Direct3D)" : "software",
           made ? ", 800x600 (new file)" : "");
}

}  // namespace df
