// SPDX-License-Identifier: GPL-2.0-or-later
// The host window (SDL3) and getting the game's frames onto it.
//
// The game draws every frame itself (software renderer) into a DirectDraw
// surface; the runner only converts that to RGB and shows it scaled,
// aspect-correct. Main thread only.
#pragma once
#include <cstdint>
#include <string>

namespace df {

struct PaletteEntry {
    uint8_t r, g, b;
};

bool video_open(const char* title, int w, int h);  // the window, hidden
bool video_is_open();
void video_show(bool shown);
// The game's display mode: size of the frames to come.
void video_set_mode(int w, int h);
void video_size(int& w, int& h);  // current mode
// Show a frame: 8-bit pixels through `pal`, or 16-bit RGB565.
void video_present_8(const uint8_t* pixels, int pitch, const PaletteEntry* pal);
void video_present_16(const uint8_t* pixels, int pitch);
// A frame already in 0xXXRRGGBB, `w`x`h` (sets the mode to that size).
void video_present_xrgb(const uint32_t* pixels, int w, int h);
// The same from memory that stays valid (a guest surface, w x h without
// padding): shown without a copy.
void video_present_xrgb_surface(const uint32_t* pixels, int w, int h);
// Window pixel position -> game pixel position (clamped to the frame).
void video_window_to_game(float wx, float wy, int& gx, int& gy);
void video_toggle_fullscreen();
// Alt+C: the CRT filter on/off; Alt+S: integer or fit scaling; Alt+F: the
// frames-per-second counter.
void video_toggle_crt();
void video_toggle_scaling();
void video_toggle_fps_counter();
// Relative mouse mode: the pointer is hidden and held, motion is reported
// as deltas (first-person view).
void video_set_relative_mouse(bool on);
void video_close();

// Save the last frame shown as PNG.
bool video_save_png(const std::string& path);
// Scripted checks (DF_SHOTS="5:/tmp/a.png;12:/tmp/b.png", DF_EXIT_AFTER=secs):
// called often from the message loop. Returns true when it is time to exit.
bool video_poll_script();

}  // namespace df
