// SPDX-License-Identifier: GPL-2.0-or-later
// Changes to the loaded Df2.exe: ones that make it run better in the
// emulator without changing what it does, and fixes to the original game's
// bugs (which do). So far: the main menu without its Play on NovaWorld,
// Multiplayer Options and Update Product buttons, and 1024x768 in the
// Settings menu (game_patches.cpp).
#pragma once
#include "pe_image.h"

namespace df {

// Apply the changes for the Df2.exe build they were made for (GOG 1.06.15).
void patch_game(const PeImage& img);

}  // namespace df
