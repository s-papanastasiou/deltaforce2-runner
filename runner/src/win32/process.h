// SPDX-License-Identifier: GPL-2.0-or-later
// Process-wide state the Windows replacement hands to the game: where it
// thinks it is installed, its command line and environment, its module.
#pragma once
#include <cstdint>
#include <string>

namespace df::win32 {

// The game sees its install folder as this Windows path.
constexpr const char* kGameDirWin = "C:\\DF2";
constexpr const char* kExeNameWin = "C:\\DF2\\DF2.EXE";

struct ProcessInfo {
    std::string game_dir;    // host path of the install
    uint32_t image_base = 0;
    uint32_t cmdline_a = 0, cmdline_w = 0, environment = 0;
};

// Set up the TEB/PEB and the strings the game asks for. Once, before cpu_run.
void process_init(const std::string& game_dir, uint32_t image_base, const std::string& args);
const ProcessInfo& process();

}  // namespace df::win32
