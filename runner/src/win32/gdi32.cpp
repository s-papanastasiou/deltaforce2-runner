// SPDX-License-Identifier: GPL-2.0-or-later
// GDI32: stock objects and palettes. Drawing through GDI (SetDIBitsToDevice,
// StretchDIBits) comes when the game is seen to use it.
#include <algorithm>
#include <cstdlib>
#include <map>
#include <vector>

#include "../log.h"
#include "../video.h"
#include "api.h"

namespace df::win32 {

namespace {

struct GdiPalette {
    std::vector<uint32_t> entries;  // PALETTEENTRY as a dword
};

std::map<uint32_t, GdiPalette> g_palettes;
uint32_t g_next_palette = 0x50000;

// The 20 static colours of the Windows system palette, as COLORREF (0x00BBGGRR,
// which is also the PALETTEENTRY byte order).
const uint32_t kStatic[20] = {0x000000, 0x000080, 0x008000, 0x008080, 0x800000, 0x800080, 0x808000,
                              0xC0C0C0, 0xC0DCC0, 0xF0CAA6, 0xF0FBFF, 0xA4A0A0, 0x808080, 0x0000FF,
                              0x00FF00, 0x00FFFF, 0xFF0000, 0xFF00FF, 0xFFFF00, 0xFFFFFF};

}  // namespace

uint32_t GetStockObject(uint32_t i) { return 0x40000 + i; }
uint32_t DeleteObject(uint32_t h) {
    g_palettes.erase(h);
    return 1;
}
uint32_t UnrealizeObject(uint32_t) { return 1; }
uint32_t SetSystemPaletteUse(uint32_t, uint32_t) { return 1; }  // SYSPAL_STATIC

uint32_t CreatePalette(uint32_t logpal) {
    uint16_t n = guest_read<uint16_t>(logpal + 2);
    GdiPalette p;
    for (uint32_t i = 0; i < n; ++i) p.entries.push_back(guest_read<uint32_t>(logpal + 4 + 4 * i));
    uint32_t h = g_next_palette++;
    g_palettes[h] = std::move(p);
    return h;
}

uint32_t SetPaletteEntries(uint32_t h, uint32_t start, uint32_t n, uint32_t entries) {
    auto it = g_palettes.find(h);
    if (it == g_palettes.end()) return 0;
    auto& e = it->second.entries;
    if (e.size() < start + n) e.resize(start + n);
    for (uint32_t i = 0; i < n; ++i) e[start + i] = guest_read<uint32_t>(entries + 4 * i);
    return n;
}

std::map<uint32_t, uint32_t> g_dc_palette;  // hdc -> selected palette

uint32_t SelectPalette(uint32_t hdc, uint32_t pal, uint32_t) {
    uint32_t old = g_dc_palette.count(hdc) ? g_dc_palette[hdc] : 0x40000 + 15;  // DEFAULT_PALETTE
    g_dc_palette[hdc] = pal;
    return old;
}
uint32_t RealizePalette(uint32_t) { return 0; }

uint32_t GetSystemPaletteEntries(uint32_t hdc, uint32_t start, uint32_t n, uint32_t out) {
    for (uint32_t i = 0; i < n && start + i < 256; ++i) {
        uint32_t idx = start + i, rgb = 0;
        if (idx < 10) rgb = kStatic[idx];
        else if (idx >= 246) rgb = kStatic[idx - 236];
        // PALETTEENTRY: red, green, blue, flags
        guest_write<uint32_t>(out + 4 * i, rgb);
    }
    return n;
}

namespace {

// Show a device-independent bitmap drawn to the game window: the source
// rectangle becomes the frame (the game draws whole screens). 8-bit (with
// its colour table or the DC's palette), 16-bit (5-5-5), 24 and 32-bit.
uint32_t show_dib(uint32_t hdc, int sx, int sy, int sw, int sh, uint32_t bits, uint32_t bmi, uint32_t usage) {
    const uint32_t hdr = guest_read<uint32_t>(bmi);
    const int32_t w = guest_read<int32_t>(bmi + 4), h = guest_read<int32_t>(bmi + 8);
    const uint16_t bpp = guest_read<uint16_t>(bmi + 14);
    const uint32_t compression = guest_read<uint32_t>(bmi + 16);
    const bool bitfields = compression == 3;  // BI_BITFIELDS: masks follow the header
    if ((bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) || (compression != 0 && !bitfields)) {
        static bool told = false;
        if (!told) DF_LOG("DIB with %u bits per pixel, compression %u: not shown", bpp, compression);
        told = true;
        return 0;
    }
    uint32_t lut[256] = {};
    if (bpp == 8) {
        uint32_t used = guest_read<uint32_t>(bmi + 32);
        if (used == 0 || used > 256) used = 256;
        const uint32_t colors = bmi + hdr;
        if (usage == 1) {  // DIB_PAL_COLORS: indices into the DC's palette
            auto it = g_palettes.find(g_dc_palette.count(hdc) ? g_dc_palette[hdc] : 0);
            for (uint32_t i = 0; i < used; ++i) {
                uint16_t idx = guest_read<uint16_t>(colors + 2 * i);
                uint32_t e = it != g_palettes.end() && idx < it->second.entries.size() ? it->second.entries[idx] : 0;
                lut[i] = (e & 0xFF) << 16 | (e & 0xFF00) | (e >> 16 & 0xFF);
            }
        } else {  // RGBQUAD: blue, green, red, 0
            for (uint32_t i = 0; i < used; ++i) lut[i] = guest_read<uint32_t>(colors + 4 * i) & 0xFFFFFF;
        }
    }
    bool rgb565 = false;
    if (bitfields && bpp == 16) rgb565 = guest_read<uint32_t>(bmi + hdr + 4) == 0x07E0;
    const int aw = std::abs(w), ah = std::abs(h);
    const int pitch = ((aw * bpp / 8) + 3) & ~3;
    sw = std::min(sw, aw - sx);
    sh = std::min(sh, ah - sy);
    if (sw <= 0 || sh <= 0) return 0;
    std::vector<uint32_t> frame(size_t(sw) * sh);
    for (int y = 0; y < sh; ++y) {
        const int row = sy + y;
        const int src_row = h < 0 ? row : ah - 1 - row;  // bottom-up unless the height is negative
        const uint8_t* src = guest_ptr(bits + uint32_t(src_row * pitch));
        uint32_t* dst = &frame[size_t(y) * sw];
        for (int x = 0; x < sw; ++x) {
            const int sxp = sx + x;
            switch (bpp) {
            case 8: dst[x] = lut[src[sxp]]; break;
            case 16: {
                uint16_t c = uint16_t(src[2 * sxp] | src[2 * sxp + 1] << 8);
                uint32_t r, g, b;
                if (rgb565) r = c >> 11 & 31, g = (c >> 5 & 63) >> 1, b = c & 31;
                else r = c >> 10 & 31, g = c >> 5 & 31, b = c & 31;
                dst[x] = (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
                break;
            }
            case 24: dst[x] = uint32_t(src[3 * sxp + 2]) << 16 | src[3 * sxp + 1] << 8 | src[3 * sxp]; break;
            default: {
                uint32_t v;
                std::memcpy(&v, src + 4 * sxp, 4);
                dst[x] = v & 0xFFFFFF;
            }
            }
        }
    }
    video_present_xrgb(frame.data(), sw, sh);
    return uint32_t(sh);
}

}  // namespace

uint32_t StretchDIBits(uint32_t hdc, int32_t dx, int32_t dy, int32_t dw, int32_t dh, int32_t sx, int32_t sy,
                       int32_t sw, int32_t sh, uint32_t bits, uint32_t bmi, uint32_t usage, uint32_t rop) {
    return show_dib(hdc, sx, sy, sw, sh, bits, bmi, usage);
}

uint32_t SetDIBitsToDevice(uint32_t hdc, int32_t dx, int32_t dy, uint32_t w, uint32_t h, int32_t sx, int32_t sy,
                           uint32_t start, uint32_t lines, uint32_t bits, uint32_t bmi, uint32_t usage) {
    return show_dib(hdc, sx, sy, int(w), int(h), bits, bmi, usage);
}

DF_API("GDI32.DLL", StretchDIBits);
DF_API("GDI32.DLL", SetDIBitsToDevice);
DF_API("GDI32.DLL", GetStockObject);
DF_API("GDI32.DLL", DeleteObject);
DF_API("GDI32.DLL", UnrealizeObject);
DF_API("GDI32.DLL", SetSystemPaletteUse);
DF_API("GDI32.DLL", CreatePalette);
DF_API("GDI32.DLL", SetPaletteEntries);
DF_API("GDI32.DLL", SelectPalette);
DF_API("GDI32.DLL", RealizePalette);
DF_API("GDI32.DLL", GetSystemPaletteEntries);

}  // namespace df::win32
