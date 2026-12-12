// SPDX-License-Identifier: GPL-2.0-or-later
// Unpacking GOG's Windows installer (Inno Setup) without the innoextract
// program: the files it would put in the game's folder ({app}).
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace df {

struct InnoProgress {
    std::atomic<uint64_t> done{0}, total{0};  // bytes unpacked so far, in all
    std::atomic<bool> cancel{false};          // set to stop early
};

// Unpacks the installer's {app} files and folders into out_dir (created).
// Returns an empty string on success, else what went wrong. Every file is
// checked against the installer's SHA-1. Only the Inno Setup format GOG's
// installers of Delta Force and Delta Force 2 use (data version 5.5.7,
// Unicode, all in one .exe) is known.
std::string inno_unpack_app(const std::string& setup_exe, const std::string& out_dir, InnoProgress* progress);

}  // namespace df
