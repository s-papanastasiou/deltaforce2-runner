// SPDX-License-Identifier: GPL-2.0-or-later
#include "video.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

#include "crt.h"
#include "log.h"
#include "perf.h"
#include "png.h"
#include "settings.h"

namespace df {

namespace {

SDL_Window* g_window = nullptr;
SDL_Renderer* g_renderer = nullptr;
SDL_Texture* g_texture = nullptr;
int g_w = 640, g_h = 480;
std::vector<uint32_t> g_rgb;
// The pixels of the frame on screen (g_rgb, or a guest surface shown
// without a copy): for screenshots and DF_FRAMES.
const uint32_t* g_shown = nullptr;
CrtFilter g_crt;
bool g_crt_on = false, g_integer = true;
bool g_fps_counter = false;  // Alt+F

// At every game resolution; the filter itself draws plainly where a game
// line gets fewer than two screen rows (CrtFilter::preset_for).
bool crt_active() { return g_crt_on && g_crt.available(); }

// Integer scaling (exact pixels) when chosen, and always while the CRT
// filter is on: its shaders expect whole screen rows per game line.
void set_presentation() {
    SDL_SetRenderLogicalPresentation(g_renderer, g_w, g_h,
                                     g_integer || crt_active() ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE
                                                               : SDL_LOGICAL_PRESENTATION_LETTERBOX);
}

void ensure_texture() {
    if (g_texture) {
        float tw, th;
        SDL_GetTextureSize(g_texture, &tw, &th);
        if (int(tw) == g_w && int(th) == g_h) return;
        SDL_DestroyTexture(g_texture);
    }
    g_texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, g_w, g_h);
    SDL_SetTextureScaleMode(g_texture, SDL_SCALEMODE_NEAREST);
    set_presentation();
    g_rgb.assign(size_t(g_w) * g_h, 0);
    g_shown = nullptr;  // another size: nothing shown yet
}

// DF_FRAMES="secs:count:PREFIX": `count` presented frames in a row from
// `secs` after start, kept in memory and written once all are taken
// (PREFIX-00.png, ...), for checking frame-to-frame motion; timed shots
// (DF_SHOTS) cannot, a PNG takes longer to write than a frame.
void dump_frames() {
    static struct Dump {
        double at = -1;
        int count = 0;
        std::string prefix;
        std::vector<std::vector<uint32_t>> frames;
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    } d = [] {
        Dump v;
        if (const char* e = std::getenv("DF_FRAMES")) {
            const std::string s = e;
            const size_t a = s.find(':'), b = a == std::string::npos ? a : s.find(':', a + 1);
            if (b != std::string::npos) {
                v.at = std::atof(s.substr(0, a).c_str());
                v.count = std::atoi(s.substr(a + 1, b - a - 1).c_str());
                v.prefix = s.substr(b + 1);
            }
        }
        return v;
    }();
    if (d.at < 0 || int(d.frames.size()) >= d.count) return;
    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - d.t0).count() < d.at) return;
    d.frames.emplace_back(g_shown, g_shown + size_t(g_w) * g_h);
    if (int(d.frames.size()) < d.count) return;
    for (size_t i = 0; i < d.frames.size(); ++i) {
        std::vector<uint32_t>& px = d.frames[i];
        for (uint32_t& p : px) p &= 0xFFFFFF;
        char name[32];
        std::snprintf(name, sizeof name, "-%02zu.png", i);
        write_png(d.prefix + name, g_w, g_h, px.data());
    }
    DF_LOG("frames: %d written to %s-NN.png", d.count, d.prefix.c_str());
    d.frames.clear();
    d.at = -1;
}

// Alt+F: frames shown per second, in the window's top-right corner (over
// the black border in full screen, else the right of the game's message
// panel). Drawn in window pixels after the CRT filter, so sharp at any
// scale; counted over half a second, extra frames of --fps included. Not in
// screenshots (DF_SHOTS saves the game's frame).
void draw_fps_counter() {
    static uint64_t since = 0;
    static int frames = 0;
    static double fps = 0;
    const uint64_t now = SDL_GetTicksNS();
    if (!since) since = now;
    ++frames;
    if (now - since >= 500000000u) {
        fps = frames * 1e9 / double(now - since);
        frames = 0;
        since = now;
    }
    if (!g_fps_counter) return;
    int ow = 0, oh = 0;
    SDL_GetCurrentRenderOutputSize(g_renderer, &ow, &oh);
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(g_renderer, &lw, &lh, &mode);
    SDL_SetRenderLogicalPresentation(g_renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    char text[32];
    std::snprintf(text, sizeof text, "%.1f FPS", fps);
    // SDL's 8x8 debug font, scaled to the window: 2x at 1080 rows, 4x at 4K.
    const float s = std::max(1.0f, std::round(oh / 540.0f)), pad = 3;
    const float tw = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * float(std::strlen(text)),
                th = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
    const float x = ow / s - tw - 2 * pad - 2, y = 2;
    SDL_SetRenderScale(g_renderer, s, s);
    SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 170);
    const SDL_FRect box{x, y, tw + 2 * pad, th + 2 * pad};
    SDL_RenderFillRect(g_renderer, &box);
    SDL_SetRenderDrawColor(g_renderer, 120, 230, 90, 255);
    SDL_RenderDebugText(g_renderer, x + pad, y + pad, text);
    SDL_SetRenderScale(g_renderer, 1, 1);
    SDL_SetRenderLogicalPresentation(g_renderer, lw, lh, mode);
}

// `pixels`: g_w x g_h, 32-bit XRGB (the texture ignores the top byte).
void present(const uint32_t* pixels) {
    PerfScope perf(PerfBucket::Present);
    perf_frame();
    ensure_texture();
    g_shown = pixels;
    dump_frames();
    SDL_UpdateTexture(g_texture, nullptr, pixels, g_w * 4);
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
    SDL_RenderClear(g_renderer);
    SDL_FRect shown;  // where the image lands, in output pixels
    const bool filtered = crt_active() && SDL_GetRenderLogicalPresentationRect(g_renderer, &shown) &&
                          g_crt.begin(g_renderer, g_w, g_h, shown);
    SDL_RenderTexture(g_renderer, g_texture, nullptr, nullptr);
    if (filtered) g_crt.end(g_renderer);
    draw_fps_counter();
    SDL_RenderPresent(g_renderer);
}

}  // namespace

bool video_open(const char* title, int w, int h) {
    if (g_window) return true;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        DF_LOG("SDL video: %s", SDL_GetError());
        return false;
    }
    const Settings& st = settings();
    g_w = w > 0 ? w : 640;
    g_h = h > 0 ? h : 480;
    // High pixel density: on a scaled desktop, draw into real screen pixels.
    g_window = SDL_CreateWindow(title, 640, 480,
                                SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!g_window) {
        DF_LOG("SDL window: %s", SDL_GetError());
        return false;
    }
    {  // Window: scale x 800x600 (the game's largest mode) screen pixels,
       // at most what the desktop holds.
        float d = SDL_GetWindowPixelDensity(g_window);
        if (d <= 0) d = 1;
        int k = std::max(1, st.scale);
        SDL_Rect r;
        if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(g_window), &r))
            k = std::max(1, std::min({k, int(r.w * d) / 800, int(r.h * d) / 600}));
        SDL_SetWindowSize(g_window, int(800 * k / d + 0.5f), int(600 * k / d + 0.5f));
    }
    // SDL's GPU renderer on Vulkan runs the CRT filter's shaders (crt.h);
    // without it, SDL's usual renderer (no filter). $SDL_RENDER_DRIVER
    // still chooses, if set.
    if (!std::getenv("SDL_RENDER_DRIVER")) {
        SDL_SetHint(SDL_HINT_GPU_DRIVER, "vulkan");
        g_renderer = SDL_CreateRenderer(g_window, SDL_GPU_RENDERER);
        if (!g_renderer) DF_LOG("no GPU renderer (%s); the CRT filter is unavailable", SDL_GetError());
    }
    if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, nullptr);
    if (!g_renderer) {
        DF_LOG("SDL renderer: %s", SDL_GetError());
        return false;
    }
    // No waiting for the display by default: the emulated game would stall
    // up to a refresh per frame, and the game paces itself anyway (62.5
    // frames/s at most). Compositors (Wayland) do not tear. --vsync waits.
    SDL_SetRenderVSync(g_renderer, st.vsync ? 1 : 0);
    g_integer = st.integer_scale;
    g_crt_on = st.crt;
    g_crt.init(g_renderer);
    if (g_crt_on && !g_crt.available()) DF_LOG("crt: --crt given, but the filter is unavailable");
    if (st.fullscreen) SDL_SetWindowFullscreen(g_window, true);
    ensure_texture();
    DF_LOG("window open (%s renderer%s%s)", SDL_GetRendererName(g_renderer), st.fullscreen ? ", full screen" : "",
           g_crt_on ? ", CRT filter" : "");
    return true;
}

bool video_is_open() { return g_window != nullptr; }

void video_show(bool shown) {
    if (!g_window) return;
    if (shown) {
        SDL_ShowWindow(g_window);
        present(g_shown ? g_shown : g_rgb.data());
    } else {
        SDL_HideWindow(g_window);
    }
}

void video_set_mode(int w, int h) {
    if (w == g_w && h == g_h) return;
    g_w = w;
    g_h = h;
    DF_LOG("display mode %dx%d", w, h);
    if (g_renderer) ensure_texture();
}

void video_size(int& w, int& h) {
    w = g_w;
    h = g_h;
}

void video_present_8(const uint8_t* pixels, int pitch, const PaletteEntry* pal) {
    if (!g_renderer) return;
    ensure_texture();
    uint32_t lut[256];
    for (int i = 0; i < 256; ++i) lut[i] = 0xFF000000u | pal[i].r << 16 | pal[i].g << 8 | pal[i].b;
    for (int y = 0; y < g_h; ++y) {
        const uint8_t* src = pixels + size_t(y) * pitch;
        uint32_t* dst = g_rgb.data() + size_t(y) * g_w;
        for (int x = 0; x < g_w; ++x) dst[x] = lut[src[x]];
    }
    present(g_rgb.data());
}

void video_present_16(const uint8_t* pixels, int pitch) {
    if (!g_renderer) return;
    ensure_texture();
    for (int y = 0; y < g_h; ++y) {
        const uint16_t* src = reinterpret_cast<const uint16_t*>(pixels + size_t(y) * pitch);
        uint32_t* dst = g_rgb.data() + size_t(y) * g_w;
        for (int x = 0; x < g_w; ++x) {
            uint16_t c = src[x];
            uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
            dst[x] = 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
        }
    }
    present(g_rgb.data());
}

void video_present_xrgb(const uint32_t* pixels, int w, int h) {
    if (!g_renderer) return;
    video_set_mode(w, h);
    ensure_texture();
    for (size_t i = 0; i < g_rgb.size(); ++i) g_rgb[i] = 0xFF000000u | pixels[i];
    present(g_rgb.data());
}

void video_present_xrgb_surface(const uint32_t* pixels, int w, int h) {
    if (!g_renderer) return;
    video_set_mode(w, h);
    present(pixels);  // no copy: the texture ignores the top byte
}

void video_window_to_game(float wx, float wy, int& gx, int& gy) {
    float x = wx, y = wy;
    if (g_renderer) SDL_RenderCoordinatesFromWindow(g_renderer, wx, wy, &x, &y);
    gx = std::clamp(int(x), 0, g_w - 1);
    gy = std::clamp(int(y), 0, g_h - 1);
}

void video_toggle_fullscreen() {
    if (!g_window) return;
    bool fs = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(g_window, !fs);
}

void video_toggle_crt() {
    if (!g_renderer) return;
    g_crt_on = !g_crt_on;
    DF_LOG("crt: %s%s", g_crt_on ? "on" : "off",
           g_crt_on && !g_crt.available() ? " (unavailable: no GPU renderer with Vulkan)" : "");
    set_presentation();
}

void video_toggle_fps_counter() {
    g_fps_counter = !g_fps_counter;
    DF_LOG("fps counter: %s", g_fps_counter ? "on" : "off");
}

void video_toggle_scaling() {
    if (!g_renderer) return;
    g_integer = !g_integer;
    DF_LOG("scaling: %s%s", g_integer ? "integer (exact pixels)" : "fit (fills the window)",
           crt_active() ? "; integer while the CRT filter is on" : "");
    set_presentation();
}

void video_set_relative_mouse(bool on) {
    if (g_window) SDL_SetWindowRelativeMouseMode(g_window, on);
}

bool video_save_png(const std::string& path) {
    if (!g_shown) return false;
    std::vector<uint32_t> px(size_t(g_w) * g_h);
    for (size_t i = 0; i < px.size(); ++i) px[i] = g_shown[i] & 0xFFFFFF;
    bool ok = write_png(path, g_w, g_h, px.data());
    DF_LOG("screenshot %s: %s", path.c_str(), ok ? "saved" : "failed");
    return ok;
}

bool video_poll_script() {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point t0 = Clock::now();
    static std::vector<std::pair<double, std::string>> shots = [] {
        std::vector<std::pair<double, std::string>> v;
        const char* e = std::getenv("DF_SHOTS");
        std::string s = e ? e : "";
        size_t pos = 0;
        while (pos < s.size()) {
            size_t end = s.find(';', pos);
            std::string item = s.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            size_t colon = item.find(':');
            if (colon != std::string::npos) v.push_back({std::atof(item.substr(0, colon).c_str()), item.substr(colon + 1)});
            if (end == std::string::npos) break;
            pos = end + 1;
        }
        return v;
    }();
    static const double exit_after = [] {
        const char* e = std::getenv("DF_EXIT_AFTER");
        return e ? std::atof(e) : 0.0;
    }();
    const double now = std::chrono::duration<double>(Clock::now() - t0).count();
    // DF_CRT_SHOTS="secs:PREFIX": the frame through the CRT filter at 1080p,
    // 1440p and 4K output (PREFIX-1080p.png, ...), for checks without a screen.
    static std::pair<double, std::string> crt_shot = [] {
        const char* e = std::getenv("DF_CRT_SHOTS");
        std::string s = e ? e : "";
        size_t colon = s.find(':');
        if (colon == std::string::npos) return std::pair<double, std::string>{-1, ""};
        return std::pair<double, std::string>{std::atof(s.substr(0, colon).c_str()), s.substr(colon + 1)};
    }();
    if (crt_shot.first >= 0 && now >= crt_shot.first && g_texture) {
        if (!g_crt.available()) DF_LOG("DF_CRT_SHOTS: the CRT filter is unavailable");
        else
            for (auto [name, w, h] : {std::tuple{"1080p", 1920, 1080}, {"1440p", 2560, 1440}, {"4k", 3840, 2160}})
                g_crt.render_to_png(g_renderer, g_texture, g_w, g_h, w, h, crt_shot.second + "-" + name + ".png");
        if (g_crt.available())  // 4K filling the height (non-whole scale), to compare
            g_crt.render_to_png(g_renderer, g_texture, g_w, g_h, 3840, 2160, crt_shot.second + "-4k-fill.png", true);
        crt_shot.first = -1;
    }
    for (auto it = shots.begin(); it != shots.end();) {
        if (now >= it->first) {
            video_save_png(it->second);
            it = shots.erase(it);
        } else {
            ++it;
        }
    }
    return exit_after > 0 && now >= exit_after;
}

void video_close() {
    g_crt.shutdown();
    if (g_texture) SDL_DestroyTexture(g_texture);
    if (g_renderer) SDL_DestroyRenderer(g_renderer);
    if (g_window) SDL_DestroyWindow(g_window);
    g_texture = nullptr;
    g_renderer = nullptr;
    g_window = nullptr;
}

}  // namespace df
