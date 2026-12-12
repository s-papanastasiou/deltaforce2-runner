// SPDX-License-Identifier: GPL-2.0-or-later
// What other parts of the Windows replacement need from window.cpp.
#pragma once
#include <cstdint>

namespace df::win32 {

uint32_t window_main();              // the game's top-level window (0 if none)
void window_mouse(int& x, int& y);   // pointer position in game pixels
void window_pump();                  // turn pending SDL events into messages
// Let the desktop know the window is alive while the game is busy without
// reading messages (loading): cheap, call often.
void window_keepalive();

uint32_t ShowWindow(uint32_t hwnd, uint32_t cmd);

}  // namespace df::win32
