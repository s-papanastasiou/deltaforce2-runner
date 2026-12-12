// SPDX-License-Identifier: GPL-2.0-or-later
// USER32: text helpers. Windows, messages and input are in window.cpp.
#include <cctype>

#include "api.h"

namespace df::win32 {

uint32_t CharUpperBuffA(uint32_t s, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t& c = guest_ptr(s)[i];
        if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) c = uint8_t(c - 0x20);
    }
    return n;
}

DF_API("USER32.DLL", CharUpperBuffA);

}  // namespace df::win32
