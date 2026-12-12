// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher window (launcher.h). Drawn with SDL's renderer in layout
// units (760 x 680, scaled to the display), as an immediate-mode UI: every
// frame draws all widgets and handles the mouse in the same pass. The look
// follows the game's mission screens: green-on-black HUD panels with olive
// frames. Structure and widgets from the Fantasy General runner's launcher.
#include "launcher.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "crt.h"
#include "game_locate.h"
#include "inno.h"
#include "launcher_text.h"
#include "log.h"
#include "movie.h"
#include "png.h"

#ifndef DF_VERSION
#define DF_VERSION "dev"
#endif

namespace df {

namespace {

constexpr float kW = 760, kH = 680, kPad = 28;

constexpr SDL_Color rgb(uint32_t v) { return {uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v), 255}; }

// HUD green on black, olive frames.
constexpr SDL_Color kOuter = rgb(0x050805), kFrame = rgb(0x3e4c2c), kFrameLit = rgb(0x6f8a45),
                    kGround = rgb(0x0c120c), kText = rgb(0xd6e6cc), kMuted = rgb(0x83977a),
                    kDivider = rgb(0x2c3a24), kField = rgb(0x141d14), kFieldHover = rgb(0x1c281b),
                    kFieldBorder = rgb(0x3e4c2c), kOn = rgb(0x1f3b1c), kOnHover = rgb(0x28492a),
                    kHud = rgb(0x6fe36a), kHudDim = rgb(0x4aa547), kPlaque = rgb(0x081008),
                    kPlaqueText = rgb(0x9fb596), kBad = rgb(0xff7a5c), kCodeBg = rgb(0x050805),
                    kCodeText = rgb(0x8fe28a), kCodeCaption = rgb(0x83977a), kDisabledBg = rgb(0x1a201a),
                    kDisabledText = rgb(0x55624f);

SDL_FColor fcol(SDL_Color c) { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f}; }

bool inside(const SDL_FRect& r, float x, float y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

// A folder dialog's answer; SDL may call back on another thread. Owned by
// the launcher, or leaked when the window closes with a dialog still open.
struct DialogState {
    std::mutex m;
    bool done = false;
    bool cancelled = false;
    std::string path;
};

enum class Pick { Folder, Installer };

std::string base_name(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

class Launcher {
public:
    explicit Launcher(Settings& s) : s_(s) {}
    LauncherResult run();

private:
    struct Fonts {
        LauncherFont title, tab, label, launch, caption;  // Inter SemiBold
        LauncherFont r12, r13, r14, sb13, sb14;           // Inter
    } f_;
    bool open_window();
    void fit_to_display();
    bool load_fonts();
    void frame();

    // Drawing.
    void fill(const SDL_FRect& r, SDL_Color c);
    void round_rect(const SDL_FRect& r, float radius, SDL_Color c);
    void framed(const SDL_FRect& r, float radius, float border, SDL_Color edge, SDL_Color inner);
    void circle(float cx, float cy, float radius, SDL_Color c);
    void stroke(float x0, float y0, float x1, float y1, float w, SDL_Color c);
    void text(const LauncherFont& f, std::string_view s, float x, float y, SDL_Color c) { f.draw(ren_, s, x, y, c); }

    // Widgets: each returns true when clicked (pressed and released on it).
    bool hit(int id, const SDL_FRect& r, bool enabled = true);
    float segmented(float x, float y, const std::vector<std::string>& labels, int selected, int id, int& clicked,
                    int disabled = -1);
    void slider(int id, float x, float y, float w, int& v, int lo, int hi, int step);
    float label_row(float y, std::string_view label, std::string_view value = {});
    float hint(float y, std::string_view s, SDL_Color c = kMuted);

    void tab_game(float y);
    void tab_display(float y);
    void tab_controls(float y);
    void open_dialog(Pick what);
    void poll_dialog();
    // Installing from GOG's installer: unpacked on a thread (inno.h).
    void start_install(const std::string& installer);
    void poll_install();
    void cancel_install();

    Settings& s_;
    std::string game_dir_;  // where the game is: s_.game_dir or found automatically
    std::string game_error_;
    SDL_Window* win_ = nullptr;
    SDL_Renderer* ren_ = nullptr;
    float scale_ = 1;  // screen pixels per layout unit
    int screen_w_ = 0, screen_h_ = 0;  // the display's pixels
    int tab_ = 0;
    LauncherResult result_ = LauncherResult::Quit;
    bool done_ = false;

    // Mouse state for this frame.
    float mx_ = -1, my_ = -1;
    bool pressed_ = false, released_ = false, down_ = false;
    int active_ = 0;        // widget the button went down on
    bool pointer_ = false;  // something clickable is under the mouse
    SDL_Cursor* arrow_ = nullptr;
    SDL_Cursor* hand_ = nullptr;
    bool hand_shown_ = false;

    std::unique_ptr<DialogState> dialog_;
    Pick dialog_for_ = Pick::Folder;

    std::string installer_;           // found in ~/Downloads ("" if none)
    struct Install {
        std::thread thread;
        InnoProgress progress;
        std::atomic<bool> finished{false};
        std::string error;  // set before finished
    };
    std::unique_ptr<Install> install_;  // unpacking
    std::string install_tmp_, install_from_, install_error_;
    uint64_t install_t0_ = 0;
};

bool Launcher::open_window() {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        DF_LOG("launcher: SDL video: %s", SDL_GetError());
        return false;
    }
    if (SDL_CreateWindowAndRenderer("Delta Force 2", int(kW), int(kH),
                                    SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY, &win_, &ren_))
        return true;
    DF_LOG("launcher: no window with %s video: %s", SDL_GetCurrentVideoDriver(), SDL_GetError());
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return false;
}

// Window size for the display's scale, kept within the usable area. A
// large screen left at 100% (4K at scale 1) still gets a readable window:
// at least one layout unit per 1920x1080 of the screen's pixels (2x on 4K).
void Launcher::fit_to_display() {
    SDL_DisplayID d = SDL_GetDisplayForWindow(win_);
    float want = SDL_GetWindowDisplayScale(win_);
    if (want <= 0) want = 1;
    const float desktop = want;
    int mode_w = 0, mode_h = 0;
    if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(d)) {
        const float pd = m->pixel_density > 0 ? m->pixel_density : 1;
        mode_w = int(std::lround(m->w * pd));
        mode_h = int(std::lround(m->h * pd));
        want = std::max(want, std::max(1.f, std::floor(std::min(mode_w / 1920.f, mode_h / 1080.f))));
    }
    float density = SDL_GetWindowPixelDensity(win_);
    if (density <= 0) density = 1;
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(d, &usable)) {
        // Usable bounds are in window units; leave room for the title bar.
        float fit = std::min(usable.w * density / kW, (usable.h - 48) * density / kH);
        want = std::min(want, std::max(0.5f, fit));
    }
    SDL_SetWindowSize(win_, int(std::lround(kW * want / density)), int(std::lround(kH * want / density)));
    SDL_SyncWindow(win_);
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(win_, &pw, &ph);
    scale_ = std::max(0.25f, std::min(pw / kW, ph / kH));
    SDL_SetRenderScale(ren_, scale_, scale_);
    screen_w_ = mode_w;
    screen_h_ = mode_h;
    DF_LOG("launcher: screen %dx%d, desktop scale %.2f -> launcher %.2fx (%dx%d pixels)", mode_w, mode_h, desktop,
           scale_, pw, ph);
}

bool Launcher::load_fonts() {
    float d = scale_;
    return f_.title.init(ren_, FontFace::SemiBold, 30, d) && f_.tab.init(ren_, FontFace::SemiBold, 15, d) &&
           f_.label.init(ren_, FontFace::SemiBold, 14, d) && f_.launch.init(ren_, FontFace::SemiBold, 16, d) &&
           f_.caption.init(ren_, FontFace::SemiBold, 11, d) && f_.r12.init(ren_, FontFace::Regular, 12, d) &&
           f_.r13.init(ren_, FontFace::Regular, 13, d) && f_.r14.init(ren_, FontFace::Regular, 14, d) &&
           f_.sb13.init(ren_, FontFace::SemiBold, 13, d) && f_.sb14.init(ren_, FontFace::SemiBold, 14, d);
}

void Launcher::fill(const SDL_FRect& r, SDL_Color c) {
    SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(ren_, &r);
}

void Launcher::round_rect(const SDL_FRect& r, float radius, SDL_Color c) {
    radius = std::min({radius, r.w / 2, r.h / 2});
    std::vector<SDL_Vertex> v;
    SDL_FColor fc = fcol(c);
    v.push_back({{r.x + r.w / 2, r.y + r.h / 2}, fc, {0, 0}});
    const float cx[4] = {r.x + r.w - radius, r.x + radius, r.x + radius, r.x + r.w - radius};
    const float cy[4] = {r.y + radius, r.y + radius, r.y + r.h - radius, r.y + r.h - radius};
    constexpr int kSteps = 6;
    for (int k = 0; k < 4; ++k)
        for (int i = 0; i <= kSteps; ++i) {
            float a = (k * 90 + i * 90.f / kSteps) * 3.14159265f / 180;
            v.push_back({{cx[k] + radius * std::cos(a), cy[k] - radius * std::sin(a)}, fc, {0, 0}});
        }
    std::vector<int> idx;
    int n = int(v.size()) - 1;
    for (int i = 1; i <= n; ++i) {
        idx.push_back(0);
        idx.push_back(i);
        idx.push_back(i % n + 1);
    }
    SDL_RenderGeometry(ren_, nullptr, v.data(), int(v.size()), idx.data(), int(idx.size()));
}

void Launcher::framed(const SDL_FRect& r, float radius, float border, SDL_Color edge, SDL_Color inner) {
    round_rect(r, radius, edge);
    round_rect({r.x + border, r.y + border, r.w - 2 * border, r.h - 2 * border}, std::max(0.f, radius - border),
               inner);
}

void Launcher::circle(float cx, float cy, float radius, SDL_Color c) {
    round_rect({cx - radius, cy - radius, 2 * radius, 2 * radius}, radius, c);
}

void Launcher::stroke(float x0, float y0, float x1, float y1, float w, SDL_Color c) {
    float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0) return;
    float nx = -dy / len * w / 2, ny = dx / len * w / 2;
    SDL_FColor fc = fcol(c);
    SDL_Vertex v[4] = {{{x0 + nx, y0 + ny}, fc, {0, 0}}, {{x1 + nx, y1 + ny}, fc, {0, 0}},
                       {{x1 - nx, y1 - ny}, fc, {0, 0}}, {{x0 - nx, y0 - ny}, fc, {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(ren_, nullptr, v, 4, idx, 6);
    circle(x0, y0, w / 2, c);  // round joints and ends
    circle(x1, y1, w / 2, c);
}

bool Launcher::hit(int id, const SDL_FRect& r, bool enabled) {
    if (dialog_ || !enabled) return false;
    bool over = inside(r, mx_, my_);
    if (over) pointer_ = true;
    if (over && pressed_) active_ = id;
    return over && released_ && active_ == id;
}

// A row of option buttons; returns its width. `clicked` gets the index of
// the one clicked, if any. Button `disabled` (-2: all of them) is drawn
// dimmed and ignores the mouse.
float Launcher::segmented(float x, float y, const std::vector<std::string>& labels, int selected, int id,
                          int& clicked, int disabled) {
    float x0 = x;
    for (size_t i = 0; i < labels.size(); ++i) {
        bool on = int(i) == selected, off = int(i) == disabled || disabled == -2;
        const LauncherFont& font = on ? f_.sb14 : f_.r14;
        SDL_FRect r{x, y, font.width(labels[i]) + 32, 38};
        bool over = !dialog_ && !off && inside(r, mx_, my_);
        if (hit(id + int(i), r, !off)) clicked = int(i);
        if (on) framed(r, 3, 2, kHudDim, over ? kOnHover : kOn);
        else framed(r, 3, 1, off ? kField : kFieldBorder, over ? kFieldHover : kField);
        text(font, labels[i], r.x + 16, r.y + (r.h - font.line_height()) / 2, on ? kHud : off ? kFieldBorder : kMuted);
        x += r.w + 4;
    }
    return x - x0;
}

void Launcher::slider(int id, float x, float y, float w, int& v, int lo, int hi, int step) {
    SDL_FRect r{x - 10, y, w + 20, 28};
    float cy = y + 14;
    hit(id, r);
    if (active_ == id && down_ && !dialog_) {
        float t = std::clamp((mx_ - x) / w, 0.f, 1.f);
        int nv = lo + int(std::lround(t * (hi - lo) / step)) * step;
        v = std::clamp(nv, lo, hi);
    }
    float t = float(std::clamp(v, lo, hi) - lo) / float(hi - lo);
    round_rect({x, cy - 2.5f, w, 5}, 2.5f, kDivider);
    round_rect({x, cy - 2.5f, std::max(5.f, w * t), 5}, 2.5f, kHudDim);
    bool big = active_ == id || inside(r, mx_, my_);
    circle(x + w * t, cy, big ? 10.5f : 9.5f, kHud);
    circle(x + w * t, cy, big ? 7 : 6, kOn);
}

// A setting's name, and its value on the right. Returns the y below it.
float Launcher::label_row(float y, std::string_view label, std::string_view value) {
    text(f_.label, label, kPad, y, kText);
    if (!value.empty()) text(f_.sb13, value, kW - kPad - f_.sb13.width(value), y + 1, kHud);
    return y + f_.label.line_height() + 6;
}

float Launcher::hint(float y, std::string_view s, SDL_Color c) {
    text(f_.r12, f_.r12.elide(s, kW - 2 * kPad), kPad, y, c);
    return y + f_.r12.line_height();
}

void Launcher::open_dialog(Pick what) {
    dialog_ = std::make_unique<DialogState>();
    dialog_for_ = what;
    auto done = [](void* ud, const char* const* files, int) {
        auto* d = static_cast<DialogState*>(ud);
        std::lock_guard<std::mutex> lock(d->m);
        if (!files) DF_LOG("file dialog: %s", SDL_GetError());
        if (!files || !files[0]) d->cancelled = true;
        else d->path = files[0];
        d->done = true;
    };
    if (what == Pick::Installer) {
        static const SDL_DialogFileFilter kFilter[] = {{"GOG installer (setup_delta_force_2_*.exe)", "exe"}};
        const char* h = std::getenv("HOME");
        const std::string start = installer_.empty() ? (h ? std::string(h) + "/Downloads" : "") : installer_;
        SDL_ShowOpenFileDialog(done, dialog_.get(), win_, kFilter, 1, start.empty() ? nullptr : start.c_str(),
                               false);
        return;
    }
    SDL_ShowOpenFolderDialog(
        [](void* ud, const char* const* files, int) {
            auto* d = static_cast<DialogState*>(ud);
            std::lock_guard<std::mutex> lock(d->m);
            if (!files) DF_LOG("folder dialog: %s", SDL_GetError());
            if (!files || !files[0]) d->cancelled = true;
            else d->path = files[0];
            d->done = true;
        },
        dialog_.get(), win_, game_dir_.empty() ? nullptr : game_dir_.c_str(), false);
}

void Launcher::poll_dialog() {
    if (!dialog_) return;
    std::string path;
    {
        std::lock_guard<std::mutex> lock(dialog_->m);
        if (!dialog_->done) return;
        if (!dialog_->cancelled) path = dialog_->path;
    }
    dialog_.reset();
    if (path.empty()) return;
    if (dialog_for_ == Pick::Installer) {
        start_install(path);
        return;
    }
    if (!is_game_dir(path)) {
        game_error_ = "No Delta Force 2 files (Df2.exe, Df2.pff) in " + path;
        DF_LOG("launcher: no Df2.exe/Df2.pff in %s", path.c_str());
        return;
    }
    s_.game_dir = game_dir_ = path;
    game_error_.clear();
}

// The installer's {app} files (the game) are unpacked into a folder next to
// the destination, which then takes its place.
void Launcher::start_install(const std::string& installer) {
    install_error_.clear();
    const std::string data = runner_data_dir();
    install_tmp_ = data + "/install.tmp";
    std::error_code ec;
    std::filesystem::remove_all(install_tmp_, ec);
    install_from_ = installer;
    install_t0_ = SDL_GetTicks();
    install_ = std::make_unique<Install>();
    Install* in = install_.get();
    const std::string out = install_tmp_ + "/app";
    in->thread = std::thread([in, installer, out] {
        in->error = inno_unpack_app(installer, out, &in->progress);
        in->finished = true;
    });
    DF_LOG("launcher: installing from %s", installer.c_str());
}

void Launcher::poll_install() {
    if (!install_ || !install_->finished) return;
    install_->thread.join();
    const std::string err = install_->error;
    install_.reset();
    const std::string app = install_tmp_ + "/app", dest = installed_game_dir();
    std::error_code ec;
    if (!err.empty() || !is_game_dir(app)) {
        install_error_ = !err.empty() ? "Cannot install from " + base_name(install_from_) + ": " + err +
                                            ". Is this GOG's Delta Force 2 installer?"
                                      : "No Df2.exe and Df2.pff in " + base_name(install_from_) + ".";
        std::filesystem::remove_all(install_tmp_, ec);
        DF_LOG("launcher: install failed: %s", install_error_.c_str());
        return;
    }
    std::filesystem::remove_all(dest, ec);  // the runner's own copy, if any (saves are elsewhere)
    std::filesystem::rename(app, dest, ec);
    std::filesystem::remove_all(install_tmp_, ec);
    if (ec || !is_game_dir(dest)) {
        install_error_ = "Cannot move the game to " + dest + ": " + ec.message();
        return;
    }
    DF_LOG("launcher: installed into %s (%.0f s)", dest.c_str(), (SDL_GetTicks() - install_t0_) / 1000.0);
    s_.game_dir.clear();  // found automatically from now on
    game_dir_ = dest;
    game_error_.clear();
}

void Launcher::cancel_install() {
    if (!install_) return;
    install_->progress.cancel = true;
    install_->thread.join();
    install_.reset();
    std::error_code ec;
    std::filesystem::remove_all(install_tmp_, ec);
    DF_LOG("launcher: install cancelled");
}

void Launcher::tab_game(float y) {
    y = label_row(y, "Game folder");
    const LauncherFont& b = f_.r14;
    float bw = b.width("Browse…") + 32;
    SDL_FRect field{kPad, y, kW - 2 * kPad - bw - 8, 38};
    framed(field, 3, 1, kFieldBorder, kField);
    const bool ok = is_game_dir(game_dir_);
    if (game_dir_.empty())
        text(f_.r13, "Not found", field.x + 12, y + (38 - f_.r13.line_height()) / 2, kBad);
    else
        text(f_.r13, f_.r13.elide(game_dir_, field.w - 24), field.x + 12, y + (38 - f_.r13.line_height()) / 2,
             ok ? kText : kBad);
    SDL_FRect browse{field.x + field.w + 8, y, bw, 38};
    bool over = !dialog_ && inside(browse, mx_, my_);
    if (hit(10, browse)) open_dialog(Pick::Folder);
    framed(browse, 3, 1, kFieldBorder, over ? kFieldHover : kField);
    text(b, "Browse…", browse.x + 16, y + (38 - b.line_height()) / 2, kText);
    y += 46;
    if (game_dir_.empty())
        y = hint(y, "Choose the folder GOG installed Delta Force 2 to, or install it from GOG's installer below.", kBad);
    else if (!ok)
        y = hint(y, "This folder has no Df2.exe and Df2.pff. --game-dir", kBad);
    else if (!s_.game_dir.empty())
        y = hint(y, "Chosen by you; remembered for next time. --game-dir");
    else
        y = hint(y, "Found automatically (Heroic, GOG, Lutris, Wine). --game-dir");
    if (!game_error_.empty()) y = hint(y + 2, game_error_, kBad);
    if (!s_.game_dir.empty()) {
        std::string a = "Find automatically";
        SDL_FRect r{kPad - 4, y + 4, f_.r12.width(a) + 8, 22};
        bool o = !dialog_ && inside(r, mx_, my_);
        if (hit(11, r)) {
            s_.game_dir.clear();
            game_dir_ = locate_game_dir("");
            game_error_.clear();
        }
        text(f_.r12, a, kPad, y + 6, o ? kText : kHudDim);
        y += 26;
    }

    // Installing from GOG's installer.
    y = label_row(y + 18, "Install from GOG's installer");
    if (install_) {
        const uint64_t total = install_->progress.total, done = install_->progress.done;
        const int pct = total ? int(done * 100 / total) : 0;
        const int dots = int(SDL_GetTicks() / 400 % 4);
        text(f_.sb13, "Installing from " + base_name(install_from_) + std::string(dots, '.'), kPad, y + 2, kHud);
        y = hint(y + 22, "Unpacking about 530 MB: " + std::to_string(pct) + "%");
        std::string c = "Cancel";
        SDL_FRect r{kPad - 4, y + 2, f_.r12.width(c) + 8, 22};
        bool o = !dialog_ && inside(r, mx_, my_);
        if (hit(13, r)) cancel_install();
        text(f_.r12, c, kPad, y + 4, o ? kText : kHudDim);
        y += 24;
    } else {
        float x = kPad;
        if (!installer_.empty()) {
            const std::string l = "Install " + base_name(installer_);
            SDL_FRect r{x, y, f_.r14.width(l) + 32, 38};
            bool o = !dialog_ && inside(r, mx_, my_);
            if (hit(14, r)) start_install(installer_);
            framed(r, 3, 2, kHudDim, o ? kOnHover : kOn);
            text(f_.r14, l, r.x + 16, y + (38 - f_.r14.line_height()) / 2, kHud);
            x += r.w + 8;
        }
        const std::string l = installer_.empty() ? "Choose installer…" : "Other…";
        SDL_FRect r{x, y, f_.r14.width(l) + 32, 38};
        bool o = !dialog_ && inside(r, mx_, my_);
        if (hit(12, r)) open_dialog(Pick::Installer);
        framed(r, 3, 1, kFieldBorder, o ? kFieldHover : kField);
        text(f_.r14, l, r.x + 16, y + (38 - f_.r14.line_height()) / 2, kText);
        y = hint(y + 46, installer_.empty()
                             ? "setup_delta_force_2_….exe from GOG.com: unpacked into " + installed_game_dir()
                             : "Found in Downloads; unpacked into " + installed_game_dir());
    }
    if (!install_error_.empty()) y = hint(y + 2, install_error_, kBad);

    y = label_row(y + 18, "Saved games and settings");
    y = hint(y, runner_data_dir() + "/drive-c/DF2");
    y = hint(y, "The install itself is never changed: what the game writes goes here.");

    y = label_row(y + 18, "Intro video");
    int c = -1;
    segmented(kPad, y, {"Play", "Skip"}, s_.intro ? 0 : 1, 65, c);
    if (c >= 0) s_.intro = c == 0;
    hint(y + 46, movie_available() ? "Played with ffmpeg; Escape, Space, Return or a click skips it. --no-intro"
                                   : "Needs the ffmpeg program, which was not found: skipped. --no-intro");
}

void Launcher::tab_display(float y) {
    int c = -1;
    y = label_row(y, "Start in");
    segmented(kPad, y, {"Full screen", "Window"}, s_.fullscreen ? 0 : 1, 30, c);
    if (c >= 0) s_.fullscreen = c == 0;
    y = hint(y + 46, "Alt+Enter switches while playing. --window");

    // Window size and scaling side by side.
    y += 18;
    std::vector<std::string> sizes{"1×", "2×", "3×", "4×"};
    if (s_.scale > 4) sizes.push_back(std::to_string(s_.scale) + "×");
    text(f_.label, "Window size", kPad, y, kText);
    float row = y + f_.label.line_height() + 6;
    c = -1;
    // Full screen sizes itself (the largest whole size that fits, or the
    // whole height with Fit); the size is the window's, after Alt+Enter.
    float w = segmented(kPad, row, sizes, s_.fullscreen ? -1 : s_.scale > 4 ? 4 : s_.scale - 1, 40, c,
                        s_.fullscreen ? -2 : -1);
    if (c >= 0 && c < 4) s_.scale = c + 1;
    float x2 = kPad + w + 28;
    text(f_.label, "Scaling", x2, y, kText);
    c = -1;
    // The CRT filter needs whole screen rows per game line: no Fit with it.
    segmented(x2, row, {"Integer (sharp)", "Fit (fills screen)"}, s_.integer_scale ? 0 : 1, 50, c, s_.crt ? 1 : -1);
    if (c >= 0) s_.integer_scale = c == 0;
    y = hint(row + 46, std::string(s_.fullscreen ? "Full screen: size automatic. " : "800×600 times the size. ") +
                           (s_.crt ? "Exact pixels, black borders: the CRT filter needs them."
                            : s_.integer_scale ? "Exact pixels, black borders."
                                               : "Fills the screen, uneven pixels.") +
                           " Alt+S switches. --scale --scaling");

    y = label_row(y + 18, "CRT filter");
    c = -1;
    // Each look only on the screen it was made for (crt.h): greyed out on
    // others; the hint names the game resolutions it applies to here.
    const bool has_look = CrtFilter::screen_has_look(screen_h_);
    segmented(kPad, y, {"Off", "VGA monitor"}, s_.crt ? 1 : 0, 55, c, has_look ? -1 : 1);
    if (c >= 0) s_.crt = c == 1;
    if (s_.crt) s_.integer_scale = true;  // Fit is not possible with the filter
    std::string where;
    if (has_look) {
        static const int kModes[][2] = {{320, 240}, {400, 300}, {512, 384}, {640, 480}, {800, 600}, {1024, 768}};
        const char* look = nullptr;
        for (auto& m : kModes) {
            const int k = std::min(screen_w_ / m[0], screen_h_ / m[1]);
            if (const char* p = CrtFilter::preset_for(m[1], k * m[1], screen_h_)) {
                look = p;
                where += (where.empty() ? "" : ", ") + std::to_string(m[0]) + "×" + std::to_string(m[1]);
            }
        }
        where = "Here: " + std::string(look ? look : "") + " at " + where + " (menus 640×480); other sizes plain.";
    } else {
        where = "Made for 1080p, 1440p and 4K screens; this one is " + std::to_string(screen_w_) + "×" +
                std::to_string(screen_h_) + ".";
    }
    y = hint(y + 46, "DOSBox Staging's VGA shaders, Vulkan. " + where + " Alt+C. --crt");

    // Vsync and frame rate side by side.
    y += 18;
    text(f_.label, "Wait for the display (vsync)", kPad, y, kText);
    row = y + f_.label.line_height() + 6;
    c = -1;
    w = segmented(kPad, row, {"Off", "On"}, s_.vsync ? 1 : 0, 58, c);
    if (c >= 0) s_.vsync = c == 1;
    x2 = std::max(kPad + w + 28, x2);
    text(f_.label, "Frame rate", x2, y, kText);
    c = -1;
    segmented(x2, row, {"62 (original)", s_.fps > 62 && s_.fps != 120 ? std::to_string(s_.fps) : "120 (experimental)"},
              s_.fps > 62 ? 1 : 0, 70, c);
    if (c >= 0) s_.fps = c == 1 ? (s_.fps > 62 ? s_.fps : 120) : 62;
    hint(row + 46, s_.fps > 62 ? "Frames between the game's 62.5 ticks/s, the camera in between (16 ms behind). "
                                 "Vsync on: one per refresh of the display. --vsync --fps"
                                 : "Vsync off is smoother here: the game paces itself. --vsync --fps");
}

void Launcher::tab_controls(float y) {
    y = label_row(y, "Mouse look speed", std::to_string(s_.mouse_sens) + "%");
    slider(60, kPad, y, kW - 2 * kPad, s_.mouse_sens, 10, 200, 5);
    hint(y + 34, "Percent of the pointer's movement, on top of the game's own mouse slider. Default 60. --mouse-sens");
}

void Launcher::frame() {
    pointer_ = false;
    if (s_.crt) s_.integer_scale = true;  // the CRT filter needs whole rows per game line
    poll_dialog();

    // Frame: black, olive, black, panel.
    fill({0, 0, kW, kH}, kOuter);
    fill({2, 2, kW - 4, kH - 4}, kFrame);
    fill({5, 5, kW - 10, kH - 10}, kOuter);
    fill({7, 7, kW - 14, kH - 14}, kGround);

    // Title plaque.
    float th = f_.title.line_height(), sh = f_.r13.line_height();
    SDL_FRect plaque{20, 18, kW - 40, 12 + th + 2 + sh + 12};
    framed(plaque, 2, 1, kFrameLit, kPlaque);
    fill({plaque.x + 1, plaque.y + 1, 4, plaque.h - 2}, kHudDim);
    text(f_.title, "DELTA FORCE 2", plaque.x + 18, plaque.y + 10, kHud);
    std::string sub = std::string("NovaLogic, 1999 • runner ") + DF_VERSION;
    text(f_.r12, sub, plaque.x + plaque.w - 16 - f_.r12.width(sub), plaque.y + 12 + th - f_.r12.line_height() - 4,
         kPlaqueText);
    float sy = plaque.y + 12 + th + 2;
    float ix = plaque.x + 18, iy = sy + sh / 2;
    if (is_game_dir(game_dir_)) {
        stroke(ix + 1, iy, ix + 5, iy + 4, 2.2f, kHud);
        stroke(ix + 5, iy + 4, ix + 12, iy - 4, 2.2f, kHud);
        text(f_.r13, "Game found", ix + 20, sy, kPlaqueText);
    } else {
        stroke(ix + 2, iy - 4, ix + 10, iy + 4, 2.2f, kBad);
        stroke(ix + 10, iy - 4, ix + 2, iy + 4, 2.2f, kBad);
        text(f_.r13, "Game not found: choose its folder on the Game tab", ix + 20, sy, kBad);
    }

    // Tabs.
    float ty = plaque.y + plaque.h + 10;
    const char* tabs[3] = {"GAME", "DISPLAY", "CONTROLS"};
    float tx = kPad;
    for (int i = 0; i < 3; ++i) {
        SDL_FRect r{tx, ty, f_.tab.width(tabs[i]) + 32, 40};
        if (hit(100 + i, r)) tab_ = i;
        bool over = !dialog_ && inside(r, mx_, my_);
        text(f_.tab, tabs[i], r.x + 16, r.y + (r.h - f_.tab.line_height()) / 2,
             tab_ == i ? kHud : over ? kText : kMuted);
        if (tab_ == i) fill({r.x, r.y + r.h - 3, r.w, 3}, kHud);
        tx += r.w + 4;
    }
    fill({7, ty + 40, kW - 14, 1}, kDivider);

    float cy = ty + 40 + 18;
    switch (tab_) {
    case 0: tab_game(cy); break;
    case 1: tab_display(cy); break;
    default: tab_controls(cy); break;
    }

    // Footer: Restore defaults, Quit, Launch.
    float by = kH - 20 - 44;
    std::string rd = "Restore defaults";
    SDL_FRect rr{kPad - 4, by, f_.r14.width(rd) + 8, 44};
    if (hit(200, rr)) {
        s_ = Settings{};
        game_dir_ = locate_game_dir("");
    }
    bool over_rd = !dialog_ && inside(rr, mx_, my_);
    float rdy = by + (44 - f_.r14.line_height()) / 2;
    text(f_.r14, rd, kPad, rdy, over_rd ? kText : kMuted);
    fill({kPad, rdy + f_.r14.line_height() - 2, f_.r14.width(rd), 1}, over_rd ? kText : kMuted);

    poll_install();
    bool can_launch = is_game_dir(game_dir_) && !install_;
    SDL_FRect launch{kW - kPad - std::max(140.f, f_.launch.width("LAUNCH") + 48), by, 0, 44};
    launch.w = kW - kPad - launch.x;
    SDL_FRect quit{0, by, std::max(104.f, f_.tab.width("QUIT") + 40), 44};
    quit.x = launch.x - 10 - quit.w;
    bool over_q = !dialog_ && inside(quit, mx_, my_);
    if (hit(201, quit)) {
        result_ = LauncherResult::Quit;
        done_ = true;
    }
    framed(quit, 3, 1, kFieldBorder, over_q ? kFieldHover : kField);
    text(f_.tab, "QUIT", quit.x + (quit.w - f_.tab.width("QUIT")) / 2, by + (44 - f_.tab.line_height()) / 2, kText);
    bool over_l = !dialog_ && inside(launch, mx_, my_);
    if (hit(202, launch) && can_launch) {
        result_ = LauncherResult::Launch;
        done_ = true;
    }
    if (!can_launch && over_l && released_) tab_ = 0;
    if (can_launch) framed(launch, 3, 2, kHud, over_l ? kOnHover : kOn);
    else framed(launch, 3, 1, kFieldBorder, kDisabledBg);
    text(f_.launch, "LAUNCH", launch.x + (launch.w - f_.launch.width("LAUNCH")) / 2,
         by + (44 - f_.launch.line_height()) / 2, can_launch ? kHud : kDisabledText);
    if (over_l) pointer_ = true;

    // The equivalent command line.
    float ch = f_.caption.line_height(), lh = f_.r13.line_height();
    SDL_FRect box{kPad, 0, kW - 2 * kPad, 10 + ch + 4 + 2 * lh + 10};
    box.y = by - 14 - box.h;
    framed(box, 3, 1, kDivider, kCodeBg);
    text(f_.caption, "SAME AS RUNNING", box.x + 12, box.y + 10, kCodeCaption);
    std::string cmd = "df2-runner";
    for (const std::string& a : settings_args(s_)) cmd += " " + a;
    std::vector<std::string> lines = f_.r13.wrap(cmd, box.w - 24);
    if (lines.size() > 2) {
        std::string rest = lines[1];
        for (size_t i = 2; i < lines.size(); ++i) rest += " " + lines[i];
        lines.resize(2);
        lines[1] = f_.r13.elide(rest, box.w - 24);
    }
    for (size_t i = 0; i < lines.size(); ++i)
        text(f_.r13, lines[i], box.x + 12, box.y + 10 + ch + 4 + i * lh, kCodeText);

    if (pointer_ != hand_shown_) {
        hand_shown_ = pointer_;
        SDL_SetCursor(pointer_ ? hand_ : arrow_);
    }
}

LauncherResult Launcher::run() {
    game_dir_ = locate_game_dir(s_.game_dir);
    installer_ = find_installer();
    if (!open_window()) return LauncherResult::NoWindow;
    DF_LOG("launcher: %s video, %s renderer", SDL_GetCurrentVideoDriver(), SDL_GetRendererName(ren_));
    fit_to_display();
    if (!load_fonts()) {
        DF_LOG("launcher: cannot prepare its fonts");
        SDL_DestroyRenderer(ren_);
        SDL_DestroyWindow(win_);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return LauncherResult::NoWindow;
    }
    SDL_SetRenderVSync(ren_, 1);
    arrow_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    hand_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    SDL_ShowWindow(win_);
    float shown_scale = scale_;

    // For checking the look without a person: DF_LAUNCHER_SHOTS=PREFIX draws
    // each tab once into PREFIX-N.png and quits (e.g. with
    // SDL_VIDEO_DRIVER=offscreen).
    if (const char* shots = std::getenv("DF_LAUNCHER_SHOTS")) {
        for (tab_ = 0; tab_ < 3; ++tab_) {
            SDL_RenderClear(ren_);
            frame();
            if (SDL_Surface* sf = SDL_RenderReadPixels(ren_, nullptr)) {
                if (SDL_Surface* c = SDL_ConvertSurface(sf, SDL_PIXELFORMAT_XRGB8888)) {
                    std::vector<uint32_t> px(size_t(c->w) * c->h);
                    for (int y = 0; y < c->h; ++y)
                        std::memcpy(&px[size_t(y) * c->w], static_cast<uint8_t*>(c->pixels) + y * c->pitch,
                                    size_t(c->w) * 4);
                    for (uint32_t& p : px) p &= 0xFFFFFF;
                    write_png(std::string(shots) + "-" + std::to_string(tab_) + ".png", c->w, c->h, px.data());
                    SDL_DestroySurface(c);
                }
                SDL_DestroySurface(sf);
            }
            SDL_RenderPresent(ren_);
        }
        done_ = true;
    }

    while (!done_) {
        pressed_ = released_ = false;
        SDL_Event e;
        bool any = SDL_WaitEventTimeout(&e, 100);  // also paces the install progress
        while (any) {
            SDL_ConvertEventToRenderCoordinates(ren_, &e);
            switch (e.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                result_ = LauncherResult::Quit;
                done_ = true;
                break;
            case SDL_EVENT_MOUSE_MOTION:
                mx_ = e.motion.x;
                my_ = e.motion.y;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    pressed_ = down_ = true;
                    mx_ = e.button.x;
                    my_ = e.button.y;
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    released_ = true;
                    down_ = false;
                    mx_ = e.button.x;
                    my_ = e.button.y;
                }
                break;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE: mx_ = my_ = -1; break;
            case SDL_EVENT_KEY_DOWN:
                if (dialog_ || e.key.repeat) break;
                if (e.key.key == SDLK_ESCAPE) {
                    result_ = LauncherResult::Quit;
                    done_ = true;
                } else if ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && is_game_dir(game_dir_) &&
                           !install_) {
                    result_ = LauncherResult::Launch;
                    done_ = true;
                } else if (e.key.key == SDLK_TAB && (e.key.mod & SDL_KMOD_CTRL)) {
                    tab_ = (tab_ + ((e.key.mod & SDL_KMOD_SHIFT) ? 2 : 1)) % 3;
                }
                break;
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: fit_to_display(); break;
            default: break;
            }
            // A press and its release in one batch: handle the press first.
            if (pressed_ && released_) break;
            any = SDL_PollEvent(&e);
        }
        if (done_) break;
        if (scale_ != shown_scale) {
            shown_scale = scale_;
            load_fonts();
        }
        SDL_SetRenderDrawColor(ren_, kOuter.r, kOuter.g, kOuter.b, 255);
        SDL_RenderClear(ren_);
        frame();
        if (released_) active_ = 0;
        SDL_RenderPresent(ren_);
    }

    if (dialog_) (void)dialog_.release();  // SDL may still call back into it: leak it
    cancel_install();
    for (LauncherFont* f : {&f_.title, &f_.tab, &f_.label, &f_.launch, &f_.caption, &f_.r12, &f_.r13, &f_.r14,
                            &f_.sb13, &f_.sb14})
        f->release();
    SDL_DestroyCursor(arrow_);
    SDL_DestroyCursor(hand_);
    SDL_DestroyRenderer(ren_);
    SDL_DestroyWindow(win_);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return result_;
}

}  // namespace

LauncherResult run_launcher(Settings& s) {
    Launcher l(s);
    return l.run();
}

}  // namespace df
