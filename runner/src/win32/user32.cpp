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

// RECT left, top, right, bottom.
uint32_t SetRect(uint32_t r, int32_t l, int32_t t, int32_t rt, int32_t b) {
    if (!r) return 0;
    guest_write<int32_t>(r, l), guest_write<int32_t>(r + 4, t), guest_write<int32_t>(r + 8, rt),
        guest_write<int32_t>(r + 12, b);
    return 1;
}

DF_API("USER32.DLL", CharUpperBuffA);
DF_API("USER32.DLL", SetRect);

}  // namespace df::win32
