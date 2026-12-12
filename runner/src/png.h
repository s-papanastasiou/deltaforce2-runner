// SPDX-License-Identifier: GPL-2.0-or-later
// Minimal PNG writer (RGB, uncompressed deflate) for screenshots.
#pragma once
#include <cstdint>
#include <string>

namespace df {

// `pixels`: width*height 0x00RRGGBB values, rows top to bottom.
bool write_png(const std::string& path, int width, int height, const uint32_t* pixels);

}  // namespace df
