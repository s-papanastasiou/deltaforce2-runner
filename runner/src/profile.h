// SPDX-License-Identifier: GPL-2.0-or-later
// Where the game's own code spends its time (DF_PROFILE): a thread raises a
// flag every 250 us, and the next translated block to start records its
// address. Time in a native replacement (game/native.h) is counted under
// that function's address, including any game code it calls.
//
//   DF_PROFILE=1           whole run
//   DF_PROFILE=40:60       seconds 40 to 60 only
//   DF_PROFILE=manual      only between DF_CONTROL's profile:on and
//                          profile:off:file (window.cpp)
//   DF_PROFILE_OUT=file    where the samples go (default profile.txt):
//                          "address count" lines; tools/profile.py groups
//                          them by function.
#pragma once
#include <cstdint>
#include <string>

namespace df {

bool profile_enabled();
void profile_start();             // starts the sampling thread
void profile_block(uint32_t pc);  // from the block hook
void profile_native(uint32_t addr);  // entering a native replacement (0: left it)
void profile_write();             // writes the samples (also done at the window's end)
void profile_resume();            // manual: start sampling
void profile_pause_write(const std::string& file);  // manual: stop, write, clear

// Marks a native replacement for the profile while it runs.
struct ProfileNative {
    uint32_t prev;
    explicit ProfileNative(uint32_t addr);
    ~ProfileNative();
};

}  // namespace df
