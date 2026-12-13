// SPDX-License-Identifier: GPL-2.0-or-later
// USER32 windows, messages and input, on SDL3 (video.h).
//
// The game has one top-level window. Its window procedure runs through
// cpu_call; messages come from the game (PostMessage) and from SDL events
// (keyboard, mouse, focus, close), translated to their Windows forms.
#include <SDL3/SDL.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "../log.h"
#include "../settings.h"
#include "../video.h"
#include "api.h"
#include "input_map.h"
#include "window.h"
#include "../profile.h"

namespace df::win32 {

namespace {

constexpr uint32_t WM_CREATE = 0x01, WM_DESTROY = 0x02, WM_MOVE = 0x03, WM_SIZE = 0x05, WM_ACTIVATE = 0x06,
                   WM_SETFOCUS = 0x07, WM_KILLFOCUS = 0x08, WM_PAINT = 0x0F, WM_CLOSE = 0x10, WM_QUIT = 0x12,
                   WM_ERASEBKGND = 0x14, WM_SHOWWINDOW = 0x18, WM_ACTIVATEAPP = 0x1C, WM_SETCURSOR = 0x20,
                   WM_NCCREATE = 0x81, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102,
                   WM_SYSKEYDOWN = 0x104, WM_SYSKEYUP = 0x105, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201,
                   WM_LBUTTONUP = 0x202, WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205, WM_MBUTTONDOWN = 0x207,
                   WM_MBUTTONUP = 0x208;
constexpr uint32_t MK_LBUTTON = 1, MK_RBUTTON = 2, MK_SHIFT = 4, MK_CONTROL = 8, MK_MBUTTON = 0x10;
constexpr int GWL_WNDPROC = -4, GWL_HINSTANCE = -6, GWL_STYLE = -16, GWL_EXSTYLE = -20, GWL_USERDATA = -21;

struct WndClass {
    std::string name;
    uint32_t wndproc = 0, style = 0, instance = 0;
};

struct Window {
    uint32_t hwnd = 0, wndproc = 0, style = 0, exstyle = 0, instance = 0, userdata = 0;
    std::string title, class_name;
    int x = 0, y = 0, w = 640, h = 480;
    bool visible = false;
};

struct Msg {
    uint32_t hwnd, message, wparam, lparam, time;
    int x, y;
};

std::map<std::string, WndClass> g_classes;  // upper-case name
std::map<uint32_t, Window> g_windows;
std::deque<Msg> g_queue;
uint32_t g_next_hwnd = 0x10010;
uint32_t g_focus = 0, g_capture = 0;
bool g_quit_posted = false;
uint32_t g_quit_code = 0;
int g_cursor_count = 0;
int g_mouse_x = 0, g_mouse_y = 0;
// While the game keeps moving the cursor back (SetCursorPos every frame, the
// first-person mouse look), the host pointer is in relative mode and
// g_mouse_x/y is a virtual cursor moved by the deltas.
bool g_relative = false;
uint64_t g_last_setcursor = 0;  // SDL ticks
float g_rel_x = 0, g_rel_y = 0;  // fractions of a pixel not yet applied
uint64_t g_last_pump = 0;

// Scale for mouse look on top of the game's own slider: --mouse-sens
// (percent; default 60, 100 = host pointer movement unchanged).
float mouse_sensitivity() {
    static const float sens = [] {
        const float v = float(settings().mouse_sens) / 100.0f;
        DF_LOG("mouse look sensitivity %.2f (--mouse-sens)", v);
        return v;
    }();
    return sens;
}

void set_relative(bool on) {
    if (on == g_relative) return;
    g_relative = on;
    g_rel_x = g_rel_y = 0;
    DF_LOG("mouse: relative mode %s (game %s the cursor)", on ? "on" : "off", on ? "centres" : "stopped centring");
    video_set_relative_mouse(on);
}
uint8_t g_keys[256];  // GetKeyboardState: bit 7 down, bit 0 toggled
auto g_t0 = SDL_GetTicks();

std::string upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

uint32_t msg_time() { return uint32_t(SDL_GetTicks() - g_t0); }

uint32_t main_hwnd() { return g_windows.empty() ? 0 : g_windows.begin()->first; }

void post(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    // As Windows, mouse moves not yet read merge into one message: a mouse
    // reporting thousands of times a second otherwise sends the game through
    // its window procedure once per report (in the emulator: slow frames).
    if (msg == WM_MOUSEMOVE && !g_queue.empty() && g_queue.back().message == WM_MOUSEMOVE &&
        g_queue.back().hwnd == hwnd) {
        g_queue.back() = {hwnd, msg, w, l, msg_time(), g_mouse_x, g_mouse_y};
        return;
    }
    g_queue.push_back({hwnd, msg, w, l, msg_time(), g_mouse_x, g_mouse_y});
}

uint32_t mouse_keys() {
    uint32_t k = 0;
    SDL_MouseButtonFlags b = SDL_GetMouseState(nullptr, nullptr);
    if (b & SDL_BUTTON_LMASK) k |= MK_LBUTTON;
    if (b & SDL_BUTTON_RMASK) k |= MK_RBUTTON;
    if (b & SDL_BUTTON_MMASK) k |= MK_MBUTTON;
    if (g_keys[0x10] & 0x80) k |= MK_SHIFT;
    if (g_keys[0x11] & 0x80) k |= MK_CONTROL;
    return k;
}

void key_event(const SDL_KeyboardEvent& e) {
    uint32_t hwnd = g_focus ? g_focus : main_hwnd();
    if (!hwnd) return;
    // Alt+Enter: the runner's fullscreen switch, not passed on.
    if (e.down && e.key == SDLK_RETURN && (e.mod & SDL_KMOD_ALT)) {
        video_toggle_fullscreen();
        return;
    }
    // Alt+C (CRT filter), Alt+S (scaling) and Alt+F (fps counter): the
    // runner's; their key-ups are not passed on either. Not Ctrl+F9/Ctrl+F11 as in the Fantasy
    // General runner: here Ctrl fires, F9 is the forward observer view and
    // F11 the GPS contour map (manual p. 10-11); the game gives Alt no job.
    // By scancode, so any keyboard layout (e.g. Greek) works.
    if ((e.scancode == SDL_SCANCODE_C || e.scancode == SDL_SCANCODE_S || e.scancode == SDL_SCANCODE_F) &&
        (e.mod & SDL_KMOD_ALT)) {
        if (e.down && !e.repeat) {
            if (e.scancode == SDL_SCANCODE_C) video_toggle_crt();
            else if (e.scancode == SDL_SCANCODE_S) video_toggle_scaling();
            else video_toggle_fps_counter();
        }
        return;
    }
    VkInfo vk = vk_from_scancode(e.scancode);
    if (!vk.vk) return;
    const bool alt = (e.mod & SDL_KMOD_ALT) != 0;
    // Messages carry the generic VK_SHIFT/VK_CONTROL/VK_MENU, as Windows
    // sends them (the left/right codes are only for GetKeyState and the
    // like): the game knows Ctrl (fire) as 0x11 only.
    const uint32_t wvk = vk.generic ? vk.generic : vk.vk;
    uint32_t l = 1 | (vk.scan << 16) | (vk.extended ? 1u << 24 : 0) | (alt ? 1u << 29 : 0);
    if (e.down) {
        if (g_keys[vk.vk] & 0x80) l |= 1u << 30;  // repeat
        g_keys[vk.vk] |= 0x80;
        g_keys[vk.vk] ^= 1;
        if (vk.generic) g_keys[vk.generic] |= 0x80;
        post(hwnd, alt || wvk == 0x12 ? WM_SYSKEYDOWN : WM_KEYDOWN, wvk, l);
    } else {
        g_keys[vk.vk] &= ~0x80;
        if (vk.generic) g_keys[vk.generic] &= ~0x80;
        post(hwnd, alt || wvk == 0x12 ? WM_SYSKEYUP : WM_KEYUP, wvk, l | 3u << 30);
    }
}

// Scripted input for tests without a person: DF_INPUT is a ';' list of
//   secs:key:Name     press and release (SDL key name, e.g. Return, A, Escape)
//   secs:down:Name / secs:up:Name
//   secs:click:x,y    left click at game pixel x,y
//   secs:poke:addr=v  write the 32-bit value v to game memory (hex; to
//                     change a setting the game has no key for, in tests)
bool g_control_exit = false;  // DF_CONTROL's exit

struct ScriptInput {
    double at;
    std::string kind, arg;
};

void script_key(const std::string& name, bool down) {
    SDL_KeyboardEvent k{};
    k.scancode = SDL_GetScancodeFromName(name.c_str());
    if (k.scancode == SDL_SCANCODE_UNKNOWN) {
        DF_LOG("DF_INPUT: unknown key %s", name.c_str());
        return;
    }
    // Modifiers held by the script count, as with a real keyboard (Alt+C..).
    static SDL_Keymod mods = SDL_KMOD_NONE;
    SDL_Keymod m = SDL_KMOD_NONE;
    switch (k.scancode) {
    case SDL_SCANCODE_LALT: m = SDL_KMOD_LALT; break;
    case SDL_SCANCODE_RALT: m = SDL_KMOD_RALT; break;
    case SDL_SCANCODE_LCTRL: m = SDL_KMOD_LCTRL; break;
    case SDL_SCANCODE_RCTRL: m = SDL_KMOD_RCTRL; break;
    case SDL_SCANCODE_LSHIFT: m = SDL_KMOD_LSHIFT; break;
    case SDL_SCANCODE_RSHIFT: m = SDL_KMOD_RSHIFT; break;
    default: break;
    }
    mods = down ? SDL_Keymod(mods | m) : SDL_Keymod(mods & ~m);
    k.key = SDL_GetKeyFromScancode(k.scancode, SDL_KMOD_NONE, false);
    k.mod = mods;
    k.down = down;
    key_event(k);
}

// Adds one item ("kind:arg") at time `at`; key and click also schedule
// their release.
void add_item(std::vector<ScriptInput>& v, double at, const std::string& kind, const std::string& arg) {
    if (kind == "key") {
        v.push_back({at, "down", arg});
        v.push_back({at + 0.15, "up", arg});
    } else if (kind == "click") {
        v.push_back({at, "click", arg});
        v.push_back({at + 0.1, "release", arg});
    } else {
        v.push_back({at, kind, arg});
    }
}

// DF_CONTROL=path: a FIFO (or file) read while the game runs, one item per
// line without the time, applied when read: the DF_INPUT kinds, plus
//   shot:file.png        the current frame to a PNG
//   profile:on           start sampling (with DF_PROFILE=manual)
//   profile:off:file     stop and write the samples to file
//   exit                 end the run
// For steering a test run step by step (mkfifo; echo click:320,240 > fifo).
void read_control(std::vector<ScriptInput>& items, double now) {
    static int fd = [] {
        const char* p = std::getenv("DF_CONTROL");
        if (!p || !*p) return -1;
        const int f = ::open(p, O_RDWR | O_NONBLOCK);  // RDWR: a FIFO without writers does not hit EOF
        if (f < 0) DF_LOG("DF_CONTROL: cannot open %s", p);
        else DF_LOG("DF_CONTROL: reading commands from %s", p);
        return f;
    }();
    if (fd < 0) return;
    static std::string pending;
    char buf[512];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0) break;
        pending.append(buf, size_t(n));
    }
    size_t nl;
    while ((nl = pending.find('\n')) != std::string::npos) {
        std::string line = pending.substr(0, nl);
        pending.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const size_t c = line.find(':');
        add_item(items, now, line.substr(0, c), c == std::string::npos ? "" : line.substr(c + 1));
    }
}

void run_input_script() {
    static std::vector<ScriptInput> items = [] {
        std::vector<ScriptInput> v;
        const char* e = std::getenv("DF_INPUT");
        std::string s = e ? e : "";
        size_t pos = 0;
        while (pos < s.size()) {
            size_t end = s.find(';', pos);
            std::string item = s.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            size_t c1 = item.find(':'), c2 = c1 == std::string::npos ? c1 : item.find(':', c1 + 1);
            if (c2 != std::string::npos)
                add_item(v, std::atof(item.substr(0, c1).c_str()), item.substr(c1 + 1, c2 - c1 - 1),
                         item.substr(c2 + 1));
            if (end == std::string::npos) break;
            pos = end + 1;
        }
        return v;
    }();
    const double now = double(SDL_GetTicks() - g_t0) / 1000.0;
    read_control(items, now);
    if (items.empty()) return;
    const uint32_t hwnd = main_hwnd();
    for (auto it = items.begin(); it != items.end();) {
        if (now < it->at) {
            ++it;
            continue;
        }
        if (it->kind == "down" || it->kind == "up") {
            script_key(it->arg, it->kind == "down");
        } else if ((it->kind == "click" || it->kind == "release") && hwnd) {
            int x = 0, y = 0;
            std::sscanf(it->arg.c_str(), "%d,%d", &x, &y);
            g_mouse_x = x;
            g_mouse_y = y;
            const bool down = it->kind == "click";
            g_keys[1] = down ? 0x80 : 0;
            if (down) post(hwnd, WM_MOUSEMOVE, 0, uint32_t(y) << 16 | uint16_t(x));
            post(hwnd, down ? WM_LBUTTONDOWN : WM_LBUTTONUP, down ? 1 : 0, uint32_t(y) << 16 | uint16_t(x));
        } else if (it->kind == "rel" && hwnd) {  // mouse moved by dx,dy, n times (mouse look)
            int dx = 0, dy = 0, n = 1;
            std::sscanf(it->arg.c_str(), "%d,%d,%d", &dx, &dy, &n);
            for (int i = 0; i < n; ++i) {
                g_mouse_x += dx;
                g_mouse_y += dy;
                post(hwnd, WM_MOUSEMOVE, mouse_keys(), uint32_t(g_mouse_y) << 16 | uint16_t(g_mouse_x));
            }
        } else if (it->kind == "poke") {
            unsigned addr = 0, value = 0;
            if (std::sscanf(it->arg.c_str(), "%x=%x", &addr, &value) == 2) guest_write<uint32_t>(addr, value);
        } else if (it->kind == "shot") {
            video_save_png(it->arg);
        } else if (it->kind == "profile") {
            if (it->arg == "on") profile_resume();
            else if (it->arg.rfind("off:", 0) == 0) profile_pause_write(it->arg.substr(4));
        } else if (it->kind == "exit") {
            g_control_exit = true;
        }
        if (it->kind != "rel") DF_LOG("DF_INPUT %.1f %s %s", it->at, it->kind.c_str(), it->arg.c_str());
        it = items.erase(it);
    }
}

// Pump SDL events into the message queue.
void pump_events() {
    run_input_script();
    g_last_pump = SDL_GetTicks();
    if (g_relative && g_last_pump - g_last_setcursor > 500) set_relative(false);
    if (video_poll_script() || g_control_exit) {
        DF_LOG(g_control_exit ? "DF_CONTROL: exit" : "DF_EXIT_AFTER reached");
        profile_write();
        cpu_exit(0);
    }
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        uint32_t hwnd = g_capture ? g_capture : main_hwnd();
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (hwnd) post(hwnd, WM_CLOSE, 0, 0);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            key_event(e.key);
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            if (g_relative) {
                g_rel_x += e.motion.xrel * mouse_sensitivity();
                g_rel_y += e.motion.yrel * mouse_sensitivity();
                const int dx = int(g_rel_x), dy = int(g_rel_y);
                g_rel_x -= float(dx);
                g_rel_y -= float(dy);
                if (!dx && !dy) break;
                g_mouse_x += dx;
                g_mouse_y += dy;
            } else {
                video_window_to_game(e.motion.x, e.motion.y, g_mouse_x, g_mouse_y);
            }
            if (hwnd) post(hwnd, WM_MOUSEMOVE, mouse_keys(), uint32_t(g_mouse_y) << 16 | uint16_t(g_mouse_x));
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (!g_relative) video_window_to_game(e.button.x, e.button.y, g_mouse_x, g_mouse_y);
            const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            uint32_t msg = 0;
            if (e.button.button == SDL_BUTTON_LEFT) msg = down ? WM_LBUTTONDOWN : WM_LBUTTONUP, g_keys[1] = down ? 0x80 : 0;
            if (e.button.button == SDL_BUTTON_RIGHT) msg = down ? WM_RBUTTONDOWN : WM_RBUTTONUP, g_keys[2] = down ? 0x80 : 0;
            if (e.button.button == SDL_BUTTON_MIDDLE) msg = down ? WM_MBUTTONDOWN : WM_MBUTTONUP, g_keys[4] = down ? 0x80 : 0;
            if (msg && hwnd) post(hwnd, msg, mouse_keys(), uint32_t(g_mouse_y) << 16 | uint16_t(g_mouse_x));
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            if (hwnd) {
                post(hwnd, WM_ACTIVATEAPP, 1, 0);
                post(hwnd, WM_ACTIVATE, 1, 0);
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            set_relative(false);
            if (hwnd) {
                post(hwnd, WM_ACTIVATE, 0, 0);
                post(hwnd, WM_ACTIVATEAPP, 0, 0);
            }
            std::memset(g_keys, 0, sizeof g_keys);
            break;
        default:
            break;
        }
    }
}

uint32_t call_wndproc(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end() || !it->second.wndproc) return 0;
    return cpu_call(it->second.wndproc, {hwnd, msg, w, l});
}

void write_msg(uint32_t p, const Msg& m) {
    const uint32_t v[7] = {m.hwnd, m.message, m.wparam, m.lparam, m.time, uint32_t(m.x), uint32_t(m.y)};
    for (int i = 0; i < 7; ++i) guest_write<uint32_t>(p + 4 * i, v[i]);
}

bool take_message(uint32_t p, uint32_t hwnd, uint32_t lo, uint32_t hi, bool remove) {
    for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
        if (hwnd && it->hwnd != hwnd) continue;
        if ((lo || hi) && (it->message < lo || it->message > hi)) continue;
        write_msg(p, *it);
        if (remove) g_queue.erase(it);
        return true;
    }
    if (g_quit_posted) {
        write_msg(p, {0, WM_QUIT, g_quit_code, 0, msg_time(), g_mouse_x, g_mouse_y});
        if (remove) g_quit_posted = false;
        return true;
    }
    return false;
}

void put_rect(uint32_t p, int l, int t, int r, int b) {
    guest_write<int32_t>(p, l);
    guest_write<int32_t>(p + 4, t);
    guest_write<int32_t>(p + 8, r);
    guest_write<int32_t>(p + 12, b);
}

}  // namespace

uint32_t window_main() { return main_hwnd(); }
void window_mouse(int& x, int& y) {
    x = g_mouse_x;
    y = g_mouse_y;
}
void window_pump() { pump_events(); }

void window_keepalive() {
    const uint64_t now = SDL_GetTicks();
    if (now - g_last_pump < 250 || !video_is_open()) return;
    g_last_pump = now;
    SDL_PumpEvents();  // answers the desktop's "are you alive" pings; events stay queued
}

// --- classes and windows ------------------------------------------------------------

uint32_t RegisterClassA(uint32_t wc) {
    WndClass c;
    c.style = guest_read<uint32_t>(wc);
    c.wndproc = guest_read<uint32_t>(wc + 4);
    c.instance = guest_read<uint32_t>(wc + 16);
    uint32_t name = guest_read<uint32_t>(wc + 36);
    c.name = name < 0x10000 ? "#" + std::to_string(name) : guest_string(name);
    DF_LOG("RegisterClassA(%s): window procedure %08x", c.name.c_str(), c.wndproc);
    g_classes[upper(c.name)] = c;
    return 0xC000 + uint32_t(g_classes.size());
}

uint32_t CreateWindowExA(uint32_t exstyle, Str cls, Str title, uint32_t style, int32_t x, int32_t y, int32_t w,
                         int32_t h, uint32_t parent, uint32_t menu, uint32_t instance, uint32_t param) {
    auto it = g_classes.find(upper(cls.str()));
    if (it == g_classes.end()) {
        DF_LOG("CreateWindowExA: unknown class %s", cls.str().c_str());
        set_last_error(1407);  // ERROR_CANNOT_FIND_WND_CLASS
        return 0;
    }
    Window win;
    win.hwnd = g_next_hwnd;
    g_next_hwnd += 0x10;
    win.wndproc = it->second.wndproc;
    win.style = style;
    win.exstyle = exstyle;
    win.instance = instance;
    win.title = title.str();
    win.class_name = it->second.name;
    win.x = x == int32_t(0x80000000) ? 0 : x;
    win.y = y == int32_t(0x80000000) ? 0 : y;
    win.w = w == int32_t(0x80000000) || w <= 0 ? 640 : w;
    win.h = h == int32_t(0x80000000) || h <= 0 ? 480 : h;
    g_windows[win.hwnd] = win;
    DF_LOG("CreateWindowExA(%s, \"%s\", style %08x, %d,%d %dx%d) = %x", win.class_name.c_str(), win.title.c_str(),
           style, win.x, win.y, win.w, win.h, win.hwnd);
    if (!parent && !video_is_open()) video_open(win.title.empty() ? "Delta Force 2" : win.title.c_str(), 640, 480);

    // CREATESTRUCTA on the guest stack area for WM_NCCREATE / WM_CREATE.
    static uint32_t cs = scratch_alloc(48);
    const uint32_t v[12] = {param, instance, menu, parent, uint32_t(win.h), uint32_t(win.w),
                            uint32_t(win.y), uint32_t(win.x), style, title.addr, cls.addr, exstyle};
    for (int i = 0; i < 12; ++i) guest_write<uint32_t>(cs + 4 * i, v[i]);
    if (!call_wndproc(win.hwnd, WM_NCCREATE, 0, cs)) {
        g_windows.erase(win.hwnd);
        return 0;
    }
    if (int32_t(call_wndproc(win.hwnd, WM_CREATE, 0, cs)) == -1) {
        g_windows.erase(win.hwnd);
        return 0;
    }
    if (style & 0x10000000) ShowWindow(win.hwnd, 1);  // WS_VISIBLE
    return win.hwnd;
}

uint32_t ShowWindow(uint32_t hwnd, uint32_t cmd) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) return 0;
    const bool was = it->second.visible;
    const bool show = cmd != 0;  // SW_HIDE = 0
    it->second.visible = show;
    if (show != was) {
        call_wndproc(hwnd, WM_SHOWWINDOW, show, 0);
        if (show) {
            video_show(true);
            g_focus = hwnd;
            call_wndproc(hwnd, WM_ACTIVATEAPP, 1, 0);
            call_wndproc(hwnd, WM_ACTIVATE, 1, 0);
            call_wndproc(hwnd, WM_SETFOCUS, 0, 0);
            call_wndproc(hwnd, WM_SIZE, 0, uint32_t(it->second.h) << 16 | uint16_t(it->second.w));
            call_wndproc(hwnd, WM_MOVE, 0, 0);
        } else {
            video_show(false);
        }
    }
    return was ? 1 : 0;
}

uint32_t UpdateWindow(uint32_t hwnd) {
    if (!g_windows.count(hwnd)) return 0;
    call_wndproc(hwnd, WM_PAINT, 0, 0);
    return 1;
}

uint32_t DestroyWindow(uint32_t hwnd) {
    if (!g_windows.count(hwnd)) return 0;
    DF_TRACE("DestroyWindow(%x), called from %08x", hwnd, guest_read<uint32_t>(current_regs().esp));
    call_wndproc(hwnd, WM_DESTROY, 0, 0);
    g_windows.erase(hwnd);
    if (g_focus == hwnd) g_focus = 0;
    if (g_windows.empty()) video_show(false);
    return 1;
}

uint32_t DefWindowProcA(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    switch (msg) {
    case WM_NCCREATE:
        return 1;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        return 0;
    default:
        return 0;
    }
}

uint32_t IsWindow(uint32_t hwnd) { return g_windows.count(hwnd) ? 1 : 0; }
uint32_t IsIconic(uint32_t) { return 0; }
uint32_t GetDesktopWindow() { return 0x10000; }
uint32_t GetActiveWindow() { return g_focus; }
uint32_t GetFocus() { return g_focus; }
uint32_t GetForegroundWindow() { return main_hwnd(); }
uint32_t SetFocus(uint32_t hwnd) {
    uint32_t old = g_focus;
    g_focus = hwnd;
    return old;
}
uint32_t SetCapture(uint32_t hwnd) {
    uint32_t old = g_capture;
    g_capture = hwnd;
    return old;
}
uint32_t ReleaseCapture() {
    g_capture = 0;
    return 1;
}

uint32_t GetWindowLongA(uint32_t hwnd, int32_t index) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) return 0;
    switch (index) {
    case GWL_WNDPROC: return it->second.wndproc;
    case GWL_HINSTANCE: return it->second.instance;
    case GWL_STYLE: return it->second.style | (it->second.visible ? 0x10000000 : 0);
    case GWL_EXSTYLE: return it->second.exstyle;
    case GWL_USERDATA: return it->second.userdata;
    default: return 0;
    }
}

// Returns the previous value. The style change (the game switches between
// a framed window and a popup) does not reach the host window: video.cpp
// decides how it is shown. WS_VISIBLE (0x10000000) follows the style.
uint32_t SetWindowLongA(uint32_t hwnd, int32_t index, uint32_t value) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) {
        set_last_error(1400);  // ERROR_INVALID_WINDOW_HANDLE
        return 0;
    }
    Window& w = it->second;
    const uint32_t old = GetWindowLongA(hwnd, index);
    switch (index) {
    case GWL_WNDPROC: w.wndproc = value; break;
    case GWL_HINSTANCE: w.instance = value; break;
    case GWL_STYLE:
        w.style = value & ~0x10000000u;
        w.visible = (value & 0x10000000u) != 0;
        break;
    case GWL_EXSTYLE: w.exstyle = value; break;
    case GWL_USERDATA: w.userdata = value; break;
    default: DF_LOG("SetWindowLongA(%x, %d): index not supported", hwnd, index); return 0;
    }
    DF_TRACE("SetWindowLongA(%x, %d, %x) (was %x)", hwnd, index, value, old);
    return old;
}

uint32_t GetWindowTextA(uint32_t hwnd, uint32_t buf, int32_t size) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end() || size <= 0) return 0;
    return guest_put_string(buf, uint32_t(size), it->second.title);
}

uint32_t GetClientRect(uint32_t hwnd, uint32_t rect) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) return 0;
    put_rect(rect, 0, 0, it->second.w, it->second.h);
    return 1;
}

uint32_t GetWindowRect(uint32_t hwnd, uint32_t rect) {
    if (hwnd == GetDesktopWindow()) {
        int w, h;
        video_size(w, h);
        put_rect(rect, 0, 0, w, h);
        return 1;
    }
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) return 0;
    put_rect(rect, it->second.x, it->second.y, it->second.x + it->second.w, it->second.y + it->second.h);
    return 1;
}

// No frames: the client area is the window.
uint32_t AdjustWindowRect(uint32_t, uint32_t, uint32_t) { return 1; }

uint32_t ClientToScreen(uint32_t hwnd, uint32_t pt) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) return 0;
    guest_write<int32_t>(pt, guest_read<int32_t>(pt) + it->second.x);
    guest_write<int32_t>(pt + 4, guest_read<int32_t>(pt + 4) + it->second.y);
    return 1;
}

uint32_t MoveWindow(uint32_t hwnd, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t repaint) {
    auto it = g_windows.find(hwnd);
    if (it == g_windows.end()) return 0;
    Window& win = it->second;
    win.x = x;
    win.y = y;
    if (w != win.w || h != win.h) {
        win.w = w;
        win.h = h;
        call_wndproc(hwnd, WM_SIZE, 0, uint32_t(h) << 16 | uint16_t(w));
    }
    call_wndproc(hwnd, WM_MOVE, 0, uint32_t(y) << 16 | uint16_t(x));
    return 1;
}

uint32_t EnumWindows(uint32_t callback, uint32_t lparam) {
    for (auto& [hwnd, w] : g_windows)
        if (!cpu_call(callback, {hwnd, lparam})) break;
    return 1;
}

// --- messages ---------------------------------------------------------------------

uint32_t PeekMessageA(uint32_t msg, uint32_t hwnd, uint32_t lo, uint32_t hi, uint32_t remove) {
    pump_events();
    return take_message(msg, hwnd, lo, hi, (remove & 1) != 0) ? 1 : 0;
}

uint32_t GetMessageA(uint32_t msg, uint32_t hwnd, uint32_t lo, uint32_t hi) {
    for (;;) {
        pump_events();
        if (take_message(msg, hwnd, lo, hi, true)) return guest_read<uint32_t>(msg + 4) == WM_QUIT ? 0 : 1;
        SDL_WaitEventTimeout(nullptr, 10);
    }
}

uint32_t TranslateMessage(uint32_t msg) {
    uint32_t m = guest_read<uint32_t>(msg + 4);
    if (m != WM_KEYDOWN) return 0;
    uint32_t vk = guest_read<uint32_t>(msg + 8);
    int ch = char_from_vk(vk, (g_keys[0x10] & 0x80) != 0, (g_keys[0x14] & 1) != 0);
    if (ch > 0) post(guest_read<uint32_t>(msg), WM_CHAR, uint32_t(ch), guest_read<uint32_t>(msg + 12));
    return 1;
}

uint32_t DispatchMessageA(uint32_t msg) {
    return call_wndproc(guest_read<uint32_t>(msg), guest_read<uint32_t>(msg + 4), guest_read<uint32_t>(msg + 8),
                        guest_read<uint32_t>(msg + 12));
}

uint32_t PostMessageA(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    post(hwnd, msg, w, l);
    return 1;
}

uint32_t SendMessageA(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) { return call_wndproc(hwnd, msg, w, l); }

void PostQuitMessage(uint32_t code) {
    DF_TRACE("PostQuitMessage(%u), called from %08x", code, guest_read<uint32_t>(current_regs().esp));
    g_quit_posted = true;
    g_quit_code = code;
}

// --- painting ---------------------------------------------------------------------

uint32_t BeginPaint(uint32_t hwnd, uint32_t ps) {
    std::memset(guest_ptr(ps), 0, 64);
    guest_write<uint32_t>(ps, 0x20000 + hwnd);  // hdc
    auto it = g_windows.find(hwnd);
    if (it != g_windows.end()) put_rect(ps + 8, 0, 0, it->second.w, it->second.h);
    return 0x20000 + hwnd;
}
uint32_t EndPaint(uint32_t, uint32_t) { return 1; }
uint32_t GetDC(uint32_t hwnd) { return 0x20000 + hwnd; }
uint32_t ReleaseDC(uint32_t, uint32_t) { return 1; }

// --- keyboard, mouse, cursor ---------------------------------------------------------

uint32_t GetKeyboardState(uint32_t p) {
    pump_events();
    std::memcpy(guest_ptr(p), g_keys, 256);
    return 1;
}
uint32_t SetKeyboardState(uint32_t p) {
    std::memcpy(g_keys, guest_ptr(p), 256);
    return 1;
}

int32_t ShowCursor(uint32_t show) {
    g_cursor_count += show ? 1 : -1;
    if (g_cursor_count >= 0) SDL_ShowCursor();
    else SDL_HideCursor();
    return g_cursor_count;
}

uint32_t SetCursorPos(int32_t x, int32_t y) {
    // Screen to client coordinates of the game window.
    auto it = g_windows.find(main_hwnd());
    if (it != g_windows.end()) x -= it->second.x, y -= it->second.y;
    const bool moved = x != g_mouse_x || y != g_mouse_y;
    g_mouse_x = x;
    g_mouse_y = y;
    // Windows reports the jump with a WM_MOUSEMOVE. The game's mouse look
    // needs it: without it, the last real movement is read again every frame.
    if (moved && main_hwnd()) post(main_hwnd(), WM_MOUSEMOVE, mouse_keys(), uint32_t(y) << 16 | uint16_t(x));
    g_last_setcursor = SDL_GetTicks();
    if (g_focus || SDL_GetKeyboardFocus()) set_relative(true);
    return 1;
}

uint32_t LoadCursorA(uint32_t, uint32_t id) { return 0x30000 + (id & 0xFFFF); }
uint32_t LoadIconA(uint32_t, uint32_t id) { return 0x31000 + (id & 0xFFFF); }

// --- message boxes and dialogs --------------------------------------------------------

uint32_t MessageBoxA(uint32_t hwnd, Str text, Str caption, uint32_t type) {
    DF_LOG("MessageBoxA(\"%s\", \"%s\", %x)", caption.str().c_str(), text.str().c_str(), type);
    if (video_is_open() && !std::getenv("DF_NO_DIALOGS"))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, caption.str().c_str(), text.str().c_str(), nullptr);
    return (type & 0xF) == 4 || (type & 0xF) == 3 ? 6 : 1;  // IDYES for yes/no boxes, else IDOK
}

uint32_t MessageBeep(uint32_t) { return 1; }

DF_API("USER32.DLL", RegisterClassA);
DF_API("USER32.DLL", CreateWindowExA);
DF_API("USER32.DLL", ShowWindow);
DF_API("USER32.DLL", UpdateWindow);
DF_API("USER32.DLL", DestroyWindow);
DF_API("USER32.DLL", DefWindowProcA);
DF_API("USER32.DLL", IsWindow);
DF_API("USER32.DLL", IsIconic);
DF_API("USER32.DLL", GetDesktopWindow);
DF_API("USER32.DLL", GetActiveWindow);
DF_API("USER32.DLL", GetFocus);
DF_API("USER32.DLL", GetForegroundWindow);
DF_API("USER32.DLL", SetFocus);
DF_API("USER32.DLL", SetCapture);
DF_API("USER32.DLL", ReleaseCapture);
DF_API("USER32.DLL", GetWindowLongA);
DF_API("USER32.DLL", SetWindowLongA);
DF_API("USER32.DLL", GetWindowTextA);
DF_API("USER32.DLL", GetClientRect);
DF_API("USER32.DLL", GetWindowRect);
DF_API("USER32.DLL", AdjustWindowRect);
DF_API("USER32.DLL", ClientToScreen);
DF_API("USER32.DLL", MoveWindow);
DF_API("USER32.DLL", EnumWindows);
DF_API("USER32.DLL", PeekMessageA);
DF_API("USER32.DLL", GetMessageA);
DF_API("USER32.DLL", TranslateMessage);
DF_API("USER32.DLL", DispatchMessageA);
DF_API("USER32.DLL", PostMessageA);
DF_API("USER32.DLL", SendMessageA);
DF_API("USER32.DLL", PostQuitMessage);
DF_API("USER32.DLL", BeginPaint);
DF_API("USER32.DLL", EndPaint);
DF_API("USER32.DLL", GetDC);
DF_API("USER32.DLL", ReleaseDC);
DF_API("USER32.DLL", GetKeyboardState);
DF_API("USER32.DLL", SetKeyboardState);
DF_API("USER32.DLL", ShowCursor);
DF_API("USER32.DLL", SetCursorPos);
DF_API("USER32.DLL", LoadCursorA);
DF_API("USER32.DLL", LoadIconA);
DF_API("USER32.DLL", MessageBoxA);
DF_API("USER32.DLL", MessageBeep);

}  // namespace df::win32
