// SPDX-License-Identifier: GPL-2.0-or-later
#include "files.h"

#include <strings.h>

#include <cctype>
#include <cstdlib>
#include <filesystem>

#include "../log.h"
#include "process.h"

namespace fs = std::filesystem;

namespace df::win32 {

namespace {

std::string g_game_dir;  // host
std::string g_user_c;    // host: <user>/drive-c
std::string g_cwd = kGameDirWin;

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\\' || c == '/') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool ieq(const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) == 0; }

// Follow `parts` from `root`, matching each name case-insensitively.
// Returns the host path if every part exists.
std::string resolve(const std::string& root, const std::vector<std::string>& parts) {
    std::string cur = root;
    for (const std::string& p : parts) {
        std::error_code ec;
        std::string exact = cur + "/" + p;
        if (fs::exists(exact, ec)) {
            cur = exact;
            continue;
        }
        bool found = false;
        for (const auto& e : fs::directory_iterator(cur, ec)) {
            if (ieq(e.path().filename().string(), p)) {
                cur = e.path().string();
                found = true;
                break;
            }
        }
        if (!found) return {};
    }
    return cur;
}

// Where a Windows path lives: the roots to search (overlay first) and the
// path components below them.
struct Location {
    std::vector<std::string> roots;  // host folders
    std::string write_root;          // host folder for writes ("" = read-only)
    std::vector<std::string> parts;
};

Location locate(const std::string& win) {
    std::string full = full_path(win);
    Location loc;
    char drive = char(std::toupper(static_cast<unsigned char>(full[0])));
    std::vector<std::string> parts = split(full.substr(2));
    if (drive == 'C' && !parts.empty() && ieq(parts[0], kGameDirWin + 3)) {
        parts.erase(parts.begin());
        loc.roots = {g_user_c + "/" + (kGameDirWin + 3), g_game_dir};
        loc.write_root = g_user_c + "/" + (kGameDirWin + 3);
    } else if (drive == 'C') {
        loc.roots = {g_user_c};
        loc.write_root = g_user_c;
    } else if (drive == 'D') {
        loc.roots = {g_game_dir};
    }
    loc.parts = std::move(parts);
    return loc;
}

}  // namespace

void files_init(const std::string& game_dir) {
    g_game_dir = game_dir;
    std::string base;
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) base = x;
    else base = std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.local/share";
    g_user_c = base + "/df2-runner/drive-c";
    std::error_code ec;
    fs::create_directories(g_user_c + "/" + (kGameDirWin + 3), ec);
    fs::create_directories(g_user_c + "/WINDOWS/TEMP", ec);
    DF_LOG("game folder %s, writes go to %s/%s", g_game_dir.c_str(), g_user_c.c_str(), kGameDirWin + 3);
}

const std::string& current_dir() { return g_cwd; }

std::string full_path(const std::string& win) {
    std::string p = win;
    for (char& c : p)
        if (c == '/') c = '\\';
    std::string abs;
    if (p.size() >= 2 && p[1] == ':') {
        abs = p.size() >= 3 && p[2] == '\\' ? p : p.substr(0, 2) + "\\" + p.substr(2);  // "C:x" ~ "C:\x"
    } else if (!p.empty() && p[0] == '\\') {
        abs = g_cwd.substr(0, 2) + p;
    } else {
        abs = g_cwd + "\\" + p;
    }
    std::vector<std::string> out;
    for (const std::string& part : split(abs.substr(2))) {
        if (part == ".") continue;
        if (part == "..") {
            if (!out.empty()) out.pop_back();
            continue;
        }
        out.push_back(part);
    }
    std::string r(1, char(std::toupper(static_cast<unsigned char>(abs[0]))));
    r += ":";
    if (out.empty()) return r + "\\";
    for (const std::string& part : out) r += "\\" + part;
    return r;
}

std::string host_existing(const std::string& win) {
    Location loc = locate(win);
    for (const std::string& root : loc.roots) {
        std::string h = resolve(root, loc.parts);
        if (!h.empty()) return h;
    }
    return {};
}

std::string host_for_write(const std::string& win, bool copy_up) {
    Location loc = locate(win);
    if (loc.write_root.empty() || loc.parts.empty()) return {};
    // Parent folder: reuse the case of an existing one in the overlay, else
    // create it with the game's spelling.
    std::vector<std::string> parent(loc.parts.begin(), loc.parts.end() - 1);
    std::string dir = resolve(loc.write_root, parent);
    if (dir.empty()) {
        dir = loc.write_root;
        for (const std::string& p : parent) dir += "/" + p;
        std::error_code ec;
        fs::create_directories(dir, ec);
    }
    std::string name = loc.parts.back();
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (ieq(e.path().filename().string(), name)) return e.path().string();
    std::string target = dir + "/" + name;
    if (copy_up) {
        for (size_t i = 1; i < loc.roots.size(); ++i) {
            std::string src = resolve(loc.roots[i], loc.parts);
            if (!src.empty() && fs::is_regular_file(src, ec)) {
                fs::copy_file(src, target, ec);
                break;
            }
        }
    }
    return target;
}

std::vector<std::string> host_dirs(const std::string& win) {
    Location loc = locate(win);
    std::vector<std::string> out;
    for (const std::string& root : loc.roots) {
        std::string h = resolve(root, loc.parts);
        std::error_code ec;
        if (!h.empty() && fs::is_directory(h, ec)) out.push_back(h);
    }
    return out;
}

bool wildcard_match(const std::string& pat, const std::string& name) {
    // "*.*" matches names without a dot too, as on Windows.
    if (pat == "*.*" || pat == "*") return true;
    size_t p = 0, n = 0, star = std::string::npos, mark = 0;
    auto eq = [](char a, char b) { return std::toupper(static_cast<unsigned char>(a)) == std::toupper(static_cast<unsigned char>(b)); };
    while (n < name.size()) {
        if (p < pat.size() && (pat[p] == '?' || eq(pat[p], name[n]))) {
            ++p;
            ++n;
        } else if (p < pat.size() && pat[p] == '*') {
            star = p++;
            mark = n;
        } else if (star != std::string::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && (pat[p] == '*' || (pat[p] == '.' && p + 1 == pat.size()))) ++p;
    return p == pat.size();
}

}  // namespace df::win32
