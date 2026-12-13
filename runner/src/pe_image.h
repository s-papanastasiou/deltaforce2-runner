// SPDX-License-Identifier: GPL-2.0-or-later
// Loading a Win32 PE executable (Df2.exe) into guest memory.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace df {

struct PeImport {
    std::string dll;   // upper case, e.g. "KERNEL32.DLL"
    std::string name;  // empty when imported by ordinal
    uint16_t ordinal = 0;
    uint32_t iat = 0;  // guest address of the IAT slot to fill in
};

struct PeSection {
    std::string name;
    uint32_t addr = 0, size = 0;  // guest address and mapped size
};

struct PeImage {
    uint32_t image_base = 0, image_size = 0, entry = 0;
    uint32_t stack_reserve = 0;
    std::vector<PeSection> sections;
    std::vector<PeImport> imports;
    // Guest addresses of the 32-bit absolute addresses in the image (base
    // relocations of type HIGHLOW): every place the code or data holds the
    // address of something in the image.
    std::vector<uint32_t> relocations;
    std::map<std::string, uint32_t> exports;  // name -> guest address
};

// Read `path` and copy it to its preferred base in guest memory (the game's
// relocations are not applied, only listed). Section sizes come from the gaps
// between sections when the header leaves VirtualSize at 0 (Watcom's linker
// does). On failure, logs why and returns false.
bool pe_load(const std::string& path, PeImage& out);
// The same at `base` instead of the preferred address (a DLL): relocations
// applied, exports read.
bool pe_load_at(const std::string& path, PeImage& out, uint32_t base);

}  // namespace df
