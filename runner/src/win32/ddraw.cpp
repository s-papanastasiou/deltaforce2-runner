// SPDX-License-Identifier: GPL-2.0-or-later
// DirectDraw (DirectX 3-5 interfaces) on video.h.
//
// Surfaces keep their pixels in guest memory, so the game's software
// renderer writes them directly after Lock. What is on the primary surface
// is shown: on Flip, on Unlock or Blt of the primary, and when the primary's
// palette changes.
#include <vector>
#include <cstdlib>
#include <algorithm>
#include <chrono>
#include <thread>

#include "../guest_heap.h"
#include "../log.h"
#include "../video.h"
#include "api.h"
#include "com.h"

namespace df::win32 {

namespace {

constexpr uint32_t DD_OK = 0, DDERR_INVALIDPARAMS = E_INVALIDARG, DDERR_UNSUPPORTED = E_NOTIMPL,
                   DDERR_GENERIC = E_FAIL, DDERR_NOTFOUND = 0x887600FF, DDERR_INVALIDOBJECT = 0x88760082,
                   DDERR_OUTOFMEMORY = E_OUTOFMEMORY, DDERR_NOTLOCKED = 0x887601D6,
                   DDERR_INVALIDRECT = 0x88760096;
constexpr uint32_t DDSD_CAPS = 1, DDSD_HEIGHT = 2, DDSD_WIDTH = 4, DDSD_PITCH = 8, DDSD_BACKBUFFERCOUNT = 0x20,
                   DDSD_CKSRCBLT = 0x10000, DDSD_LPSURFACE = 0x800, DDSD_PIXELFORMAT = 0x1000,
                   DDSD_REFRESHRATE = 0x40000;
constexpr uint32_t DDSCAPS_BACKBUFFER = 0x4, DDSCAPS_COMPLEX = 0x8, DDSCAPS_FLIP = 0x10, DDSCAPS_FRONTBUFFER = 0x20,
                   DDSCAPS_OFFSCREENPLAIN = 0x40, DDSCAPS_PRIMARYSURFACE = 0x200, DDSCAPS_SYSTEMMEMORY = 0x800,
                   DDSCAPS_VISIBLE = 0x8000, DDSCAPS_VIDEOMEMORY = 0x4000, DDSCAPS_LOCALVIDMEM = 0x10000000;
constexpr uint32_t DDPF_PALETTEINDEXED8 = 0x20, DDPF_RGB = 0x40;
constexpr uint32_t DDBLT_COLORFILL = 0x400, DDBLT_KEYSRC = 0x8000, DDBLT_KEYSRCOVERRIDE = 0x10000,
                   DDBLTFAST_SRCCOLORKEY = 1, DDCKEY_SRCBLT = 8;
constexpr uint32_t kDescSize = 108;

const char* const kUnknown[] = {"QueryInterface", "AddRef", "Release"};

std::vector<std::string> methods(std::initializer_list<const char*> rest) {
    std::vector<std::string> v(std::begin(kUnknown), std::end(kUnknown));
    for (const char* m : rest) v.push_back(m);
    return v;
}

const std::vector<std::string> kDrawMethods = methods(
    {"Compact", "CreateClipper", "CreatePalette", "CreateSurface", "DuplicateSurface", "EnumDisplayModes",
     "EnumSurfaces", "FlipToGDISurface", "GetCaps", "GetDisplayMode", "GetFourCCCodes", "GetGDISurface",
     "GetMonitorFrequency", "GetScanLine", "GetVerticalBlankStatus", "Initialize", "RestoreDisplayMode",
     "SetCooperativeLevel", "SetDisplayMode", "WaitForVerticalBlank", "GetAvailableVidMem"});
const std::vector<std::string> kSurfaceMethods = methods(
    {"AddAttachedSurface", "AddOverlayDirtyRect", "Blt", "BltBatch", "BltFast", "DeleteAttachedSurface",
     "EnumAttachedSurfaces", "EnumOverlayZOrders", "Flip", "GetAttachedSurface", "GetBltStatus", "GetCaps",
     "GetClipper", "GetColorKey", "GetDC", "GetFlipStatus", "GetOverlayPosition", "GetPalette", "GetPixelFormat",
     "GetSurfaceDesc", "Initialize", "IsLost", "Lock", "ReleaseDC", "Restore", "SetClipper", "SetColorKey",
     "SetOverlayPosition", "SetPalette", "Unlock", "UpdateOverlay", "UpdateOverlayDisplay", "UpdateOverlayZOrder",
     "GetDDInterface", "PageLock", "PageUnlock", "SetSurfaceDesc"});
const std::vector<std::string> kPaletteMethods = methods({"GetCaps", "GetEntries", "Initialize", "SetEntries"});
const std::vector<std::string> kClipperMethods =
    methods({"GetClipList", "GetHWnd", "Initialize", "IsClipListChanged", "SetClipList", "SetHWnd"});

uint32_t vt_draw() { return com_vtable("DDRAW.DLL", "IDirectDraw", kDrawMethods); }
uint32_t vt_draw2() { return com_vtable("DDRAW.DLL", "IDirectDraw2", kDrawMethods); }
uint32_t vt_surface() { return com_vtable("DDRAW.DLL", "IDirectDrawSurface", kSurfaceMethods); }
uint32_t vt_palette() { return com_vtable("DDRAW.DLL", "IDirectDrawPalette", kPaletteMethods); }
uint32_t vt_clipper() { return com_vtable("DDRAW.DLL", "IDirectDrawClipper", kClipperMethods); }

struct Palette : ComObject {
    PaletteEntry entries[256] = {};
};

struct Surface : ComObject {
    int w = 0, h = 0, bpp = 8, pitch = 0;
    uint32_t pixels = 0;  // guest address
    uint32_t caps = 0;
    bool primary = false;
    std::shared_ptr<Surface> back;  // flip chain: the next buffer
    std::shared_ptr<Palette> palette;
    uint32_t palette_guest = 0;
    bool has_ckey = false;
    uint32_t ckey = 0;
    int locks = 0;
    ~Surface() override {
        if (pixels) heap_free(pixels);
    }
};

struct Clipper : ComObject {
    uint32_t hwnd = 0;
};

struct Draw : ComObject {};

struct Mode {
    int w = 640, h = 480, bpp = 8;
} g_mode;

std::weak_ptr<Surface> g_primary;
std::shared_ptr<Palette> g_default_palette = std::make_shared<Palette>();

void fill_pixel_format(uint32_t p, int bpp) {
    std::memset(guest_ptr(p), 0, 32);
    guest_write<uint32_t>(p, 32);
    if (bpp == 8) {
        guest_write<uint32_t>(p + 4, DDPF_RGB | DDPF_PALETTEINDEXED8);
        guest_write<uint32_t>(p + 12, 8);
    } else if (bpp == 32) {
        guest_write<uint32_t>(p + 4, DDPF_RGB);
        guest_write<uint32_t>(p + 12, 32);
        guest_write<uint32_t>(p + 16, 0xFF0000);  // XRGB8888
        guest_write<uint32_t>(p + 20, 0x00FF00);
        guest_write<uint32_t>(p + 24, 0x0000FF);
    } else {
        guest_write<uint32_t>(p + 4, DDPF_RGB);
        guest_write<uint32_t>(p + 12, uint32_t(bpp));
        guest_write<uint32_t>(p + 16, 0xF800);  // RGB565
        guest_write<uint32_t>(p + 20, 0x07E0);
        guest_write<uint32_t>(p + 24, 0x001F);
    }
}

void fill_desc(uint32_t d, const Surface& s, uint32_t pixels) {
    uint32_t size = guest_read<uint32_t>(d);
    std::memset(guest_ptr(d), 0, std::min<uint32_t>(size ? size : kDescSize, kDescSize));
    guest_write<uint32_t>(d, kDescSize);
    guest_write<uint32_t>(d + 4, DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT |
                                     (pixels ? DDSD_LPSURFACE : 0) | (s.back ? DDSD_BACKBUFFERCOUNT : 0));
    guest_write<uint32_t>(d + 8, uint32_t(s.h));
    guest_write<uint32_t>(d + 12, uint32_t(s.w));
    guest_write<int32_t>(d + 16, s.pitch);
    guest_write<uint32_t>(d + 20, s.back ? 1 : 0);
    guest_write<uint32_t>(d + 36, pixels);
    if (s.has_ckey) {
        guest_write<uint32_t>(d + 64, s.ckey);
        guest_write<uint32_t>(d + 68, s.ckey);
    }
    fill_pixel_format(d + 72, s.bpp);
    guest_write<uint32_t>(d + 104, s.caps);
}

std::shared_ptr<Surface> make_surface(int w, int h, int bpp, uint32_t caps) {
    auto s = std::make_shared<Surface>();
    s->w = w;
    s->h = h;
    s->bpp = bpp;
    s->pitch = ((w * (bpp / 8)) + 3) & ~3;
    s->caps = caps;
    s->pixels = heap_alloc(uint32_t(s->pitch) * uint32_t(h), 16, true);
    return s->pixels ? s : nullptr;
}

void present_primary() {
    auto p = g_primary.lock();
    if (!p) return;
    video_set_mode(p->w, p->h);
    if (p->bpp == 8) {
        const Palette& pal = p->palette ? *p->palette : *g_default_palette;
        video_present_8(guest_ptr(p->pixels), p->pitch, pal.entries);
    } else if (p->bpp == 16) {
        video_present_16(guest_ptr(p->pixels), p->pitch);
    } else if (p->bpp == 32) {
        video_present_xrgb_surface(reinterpret_cast<const uint32_t*>(guest_ptr(p->pixels)), p->w, p->h);
    }
}

struct Rect {
    int l, t, r, b;
};

bool read_rect(uint32_t p, const Surface& s, Rect& out) {
    if (!p) {
        out = {0, 0, s.w, s.h};
        return true;
    }
    out = {guest_read<int32_t>(p), guest_read<int32_t>(p + 4), guest_read<int32_t>(p + 8),
           guest_read<int32_t>(p + 12)};
    return out.l >= 0 && out.t >= 0 && out.r <= s.w && out.b <= s.h && out.l <= out.r && out.t <= out.b;
}

void fill_rect(Surface& s, const Rect& r, uint32_t color) {
    const int bytes = s.bpp / 8;
    for (int y = r.t; y < r.b; ++y) {
        uint8_t* row = guest_ptr(s.pixels + uint32_t(y * s.pitch + r.l * bytes));
        if (bytes == 1) {
            std::memset(row, int(color & 0xFF), size_t(r.r - r.l));
        } else {
            for (int x = 0; x < r.r - r.l; ++x) std::memcpy(row + x * bytes, &color, size_t(bytes));
        }
    }
}

// Copy (and scale, nearest pixel) `sr` of `src` to `dr` of `dst`; with a
// colour key, source pixels equal to `key` are skipped.
void copy_rect(Surface& dst, const Rect& dr, Surface& src, const Rect& sr, bool keyed, uint32_t key) {
    const int bytes = dst.bpp / 8;
    const int dw = dr.r - dr.l, dh = dr.b - dr.t, sw = sr.r - sr.l, sh = sr.b - sr.t;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    const bool same = &dst == &src;
    std::vector<uint8_t> tmp;
    const uint8_t* sbase = guest_ptr(src.pixels);
    int spitch = src.pitch;
    if (same) {  // overlapping copy within one surface: go through a copy
        tmp.assign(guest_ptr(src.pixels), guest_ptr(src.pixels) + size_t(src.pitch) * src.h);
        sbase = tmp.data();
    }
    for (int y = 0; y < dh; ++y) {
        const int sy = sr.t + (sh == dh ? y : y * sh / dh);
        const uint8_t* srow = sbase + size_t(sy) * spitch;
        uint8_t* drow = guest_ptr(dst.pixels + uint32_t((dr.t + y) * dst.pitch));
        if (!keyed && sw == dw) {
            std::memcpy(drow + dr.l * bytes, srow + sr.l * bytes, size_t(dw) * bytes);
            continue;
        }
        for (int x = 0; x < dw; ++x) {
            const int sx = sr.l + (sw == dw ? x : x * sw / dw);
            uint32_t v = 0;
            std::memcpy(&v, srow + sx * bytes, size_t(bytes));
            if (keyed && v == key) continue;
            std::memcpy(drow + (dr.l + x) * bytes, &v, size_t(bytes));
        }
    }
}

uint32_t no_surface(const char* what) {
    DF_LOG("%s: not a surface", what);
    return DDERR_INVALIDOBJECT;
}

}  // namespace

// --- DirectDrawCreate --------------------------------------------------------------

uint32_t DirectDrawCreate(uint32_t guid, Out<uint32_t> out, uint32_t outer) {
    if (guid) DF_LOG("DirectDrawCreate: driver %s", guid_string(guid).c_str());
    out.set(com_new(std::make_shared<Draw>(), vt_draw()));
    return DD_OK;
}

// --- IUnknown for all DirectDraw objects --------------------------------------------

uint32_t dd_QueryInterface(uint32_t self, uint32_t riid, Out<uint32_t> out) {
    static const char* const kDraw2 = "{B3A6F3E0-2B43-11CF-A2DE-00AA00B93356}";
    static const char* const kDraw = "{6C14DB80-A733-11CE-A521-0020AF0BE560}";
    static const char* const kSurf[] = {"{6C14DB81-A733-11CE-A521-0020AF0BE560}",
                                        "{57805885-6EEC-11CF-9441-A82303C10E27}",
                                        "{DA044E00-69B2-11D0-A1D5-00AA00B8DFBB}"};
    std::string iid = guid_string(riid);
    auto obj = com_get(self);
    if (!obj) return DDERR_INVALIDOBJECT;
    if (std::dynamic_pointer_cast<Draw>(obj)) {
        if (iid == kDraw2) return out.set(com_alias(obj, vt_draw2())), DD_OK;
        if (iid == kDraw) return out.set(com_alias(obj, vt_draw())), DD_OK;
    }
    if (std::dynamic_pointer_cast<Surface>(obj))
        for (const char* s : kSurf)
            if (iid == s) return com_addref(self), out.set(self), DD_OK;
    DF_LOG("DirectDraw QueryInterface: %s not supported", iid.c_str());
    out.set(0);
    return E_NOINTERFACE;
}
uint32_t dd_AddRef(uint32_t self) { return com_addref(self); }
uint32_t dd_Release(uint32_t self) { return com_release(self); }

// --- IDirectDraw / IDirectDraw2 --------------------------------------------------------

uint32_t Draw_SetCooperativeLevel(uint32_t self, uint32_t hwnd, uint32_t flags) {
    DF_LOG("SetCooperativeLevel(%x, %x)", hwnd, flags);
    return DD_OK;
}

// The colour depths offered: 8, 16, 32; DF_DEPTHS="8" (a list) offers fewer,
// e.g. to run the game's 8-bit renderers.
const std::vector<int>& depths() {
    static const std::vector<int> v = [] {
        std::vector<int> d;
        const char* e = std::getenv("DF_DEPTHS");
        for (const char* p = e ? e : ""; *p;) {
            char* end = nullptr;
            const long n = std::strtol(p, &end, 10);
            if (end == p) break;
            if (n == 8 || n == 16 || n == 32) d.push_back(int(n));
            p = *end ? end + 1 : end;
        }
        if (d.empty()) d = {8, 16, 32};
        return d;
    }();
    return v;
}

uint32_t set_mode(int w, int h, int bpp) {
    DF_LOG("SetDisplayMode(%d, %d, %d)", w, h, bpp);
    if (std::find(depths().begin(), depths().end(), bpp) == depths().end()) return DDERR_UNSUPPORTED;
    g_mode = {w, h, bpp};
    video_set_mode(w, h);
    return DD_OK;
}
uint32_t Draw_SetDisplayMode(uint32_t self, int32_t w, int32_t h, int32_t bpp) { return set_mode(w, h, bpp); }
uint32_t Draw2_SetDisplayMode(uint32_t self, int32_t w, int32_t h, int32_t bpp, uint32_t, uint32_t) {
    return set_mode(w, h, bpp);
}
uint32_t Draw_RestoreDisplayMode(uint32_t self) { return DD_OK; }

uint32_t Draw_GetDisplayMode(uint32_t self, uint32_t desc) {
    Surface s;
    s.w = g_mode.w;
    s.h = g_mode.h;
    s.bpp = g_mode.bpp;
    s.pitch = s.w * s.bpp / 8;
    fill_desc(desc, s, 0);
    guest_write<uint32_t>(desc + 4, DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE);
    guest_write<uint32_t>(desc + 24, 60);
    return DD_OK;
}

uint32_t Draw_EnumDisplayModes(uint32_t self, uint32_t flags, uint32_t filter, uint32_t context, uint32_t callback) {
    static const int kSizes[][2] = {{320, 200}, {320, 240}, {400, 300}, {512, 384}, {640, 400},
                                    {640, 480}, {800, 600}, {1024, 768}, {1280, 1024}};
    const uint32_t d = scratch_alloc(kDescSize);  // reused: the game copies what it needs
    for (int bpp : depths())
        for (auto& sz : kSizes) {
            if (filter && (guest_read<uint32_t>(filter + 4) & DDSD_WIDTH) &&
                guest_read<uint32_t>(filter + 12) != uint32_t(sz[0]))
                continue;
            Surface s;
            s.w = sz[0];
            s.h = sz[1];
            s.bpp = bpp;
            s.pitch = s.w * bpp / 8;
            guest_write<uint32_t>(d, kDescSize);
            fill_desc(d, s, 0);
            guest_write<uint32_t>(d + 4, DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE);
            guest_write<uint32_t>(d + 24, 60);
            if (cpu_call(callback, {d, context}) == 0) return DD_OK;  // DDENUMRET_CANCEL
        }
    return DD_OK;
}

uint32_t Draw_GetCaps(uint32_t self, uint32_t driver, uint32_t hel) {
    for (uint32_t c : {driver, hel}) {
        if (!c) continue;
        uint32_t size = guest_read<uint32_t>(c);
        std::memset(guest_ptr(c), 0, std::clamp<uint32_t>(size, 4, 380));
        guest_write<uint32_t>(c, size);
        guest_write<uint32_t>(c + 4, 0x40 | 0x04000000 | 0x40000);  // BLT, BLTCOLORFILL, COLORKEY
        guest_write<uint32_t>(c + 12, 0x200);                        // CKEYCAPS_SRCBLT
        guest_write<uint32_t>(c + 24, 4);                            // DDPCAPS_8BIT
        guest_write<uint32_t>(c + 60, 8u << 20);                     // dwVidMemTotal
        guest_write<uint32_t>(c + 64, 8u << 20);                     // dwVidMemFree
    }
    return DD_OK;
}

uint32_t Draw_GetAvailableVidMem(uint32_t self, uint32_t caps, Out<uint32_t> total, Out<uint32_t> free) {
    total.set(8u << 20);
    free.set(8u << 20);
    return DD_OK;
}

uint32_t Draw_GetMonitorFrequency(uint32_t self, Out<uint32_t> hz) {
    hz.set(60);
    return DD_OK;
}

uint32_t Draw_WaitForVerticalBlank(uint32_t self, uint32_t flags, uint32_t) {
    // Wait for the next 60 Hz tick.
    using namespace std::chrono;
    auto now = steady_clock::now().time_since_epoch();
    auto period = microseconds(16667);
    std::this_thread::sleep_for(period - duration_cast<microseconds>(now) % period);
    return DD_OK;
}

uint32_t Draw_GetVerticalBlankStatus(uint32_t self, Out<uint32_t> in_vb) {
    using namespace std::chrono;
    auto us = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
    in_vb.set(us % 16667 < 1000 ? 1 : 0);
    return DD_OK;
}

uint32_t Draw_FlipToGDISurface(uint32_t self) { return DD_OK; }

uint32_t Draw_CreateSurface(uint32_t self, uint32_t desc, Out<uint32_t> out, uint32_t outer) {
    const uint32_t flags = guest_read<uint32_t>(desc + 4);
    const uint32_t caps = (flags & DDSD_CAPS) ? guest_read<uint32_t>(desc + 104) : 0;
    std::shared_ptr<Surface> s;
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        const int backs = (flags & DDSD_BACKBUFFERCOUNT) ? int(guest_read<uint32_t>(desc + 20)) : 0;
        s = make_surface(g_mode.w, g_mode.h, g_mode.bpp,
                         caps | DDSCAPS_FRONTBUFFER | DDSCAPS_VISIBLE | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM);
        if (!s) return DDERR_OUTOFMEMORY;
        s->primary = true;
        std::shared_ptr<Surface> prev = s;
        for (int i = 0; i < backs; ++i) {
            auto b = make_surface(g_mode.w, g_mode.h, g_mode.bpp,
                                  (i == 0 ? DDSCAPS_BACKBUFFER : 0) | DDSCAPS_FLIP | DDSCAPS_COMPLEX |
                                      DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM);
            if (!b) return DDERR_OUTOFMEMORY;
            com_new(b, vt_surface());
            prev->back = b;
            prev = b;
        }
        g_primary = s;
        DF_LOG("CreateSurface: primary %dx%dx%d with %d back buffer(s)", s->w, s->h, s->bpp, backs);
    } else {
        int w = (flags & DDSD_WIDTH) ? int(guest_read<uint32_t>(desc + 12)) : g_mode.w;
        int h = (flags & DDSD_HEIGHT) ? int(guest_read<uint32_t>(desc + 8)) : g_mode.h;
        int bpp = g_mode.bpp;
        if (flags & DDSD_PIXELFORMAT) bpp = int(guest_read<uint32_t>(desc + 72 + 12));
        s = make_surface(w, h, bpp, caps | ((caps & DDSCAPS_VIDEOMEMORY) ? 0 : DDSCAPS_SYSTEMMEMORY));
        if (!s) return DDERR_OUTOFMEMORY;
        DF_TRACE("CreateSurface: %dx%dx%d caps %x", w, h, bpp, caps);
    }
    if (flags & DDSD_CKSRCBLT) {
        s->has_ckey = true;
        s->ckey = guest_read<uint32_t>(desc + 64);
    }
    out.set(com_new(s, vt_surface()));
    return DD_OK;
}

uint32_t Draw_CreatePalette(uint32_t self, uint32_t flags, uint32_t entries, Out<uint32_t> out, uint32_t outer) {
    auto p = std::make_shared<Palette>();
    if (entries)
        for (int i = 0; i < 256; ++i)
            p->entries[i] = {guest_ptr(entries)[4 * i], guest_ptr(entries)[4 * i + 1], guest_ptr(entries)[4 * i + 2]};
    out.set(com_new(p, vt_palette()));
    return DD_OK;
}

uint32_t Draw_CreateClipper(uint32_t self, uint32_t flags, Out<uint32_t> out, uint32_t outer) {
    out.set(com_new(std::make_shared<Clipper>(), vt_clipper()));
    return DD_OK;
}

// --- IDirectDrawSurface ------------------------------------------------------------------

uint32_t Surf_GetSurfaceDesc(uint32_t self, uint32_t desc) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("GetSurfaceDesc");
    fill_desc(desc, *s, 0);
    return DD_OK;
}

uint32_t Surf_GetPixelFormat(uint32_t self, uint32_t pf) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("GetPixelFormat");
    fill_pixel_format(pf, s->bpp);
    return DD_OK;
}

uint32_t Surf_GetCaps(uint32_t self, uint32_t caps) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("GetCaps");
    guest_write<uint32_t>(caps, s->caps);
    return DD_OK;
}

uint32_t Surf_Lock(uint32_t self, uint32_t rect, uint32_t desc, uint32_t flags, uint32_t event) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("Lock");
    Rect r;
    if (!read_rect(rect, *s, r)) return DDERR_INVALIDRECT;
    ++s->locks;
    fill_desc(desc, *s, s->pixels + uint32_t(r.t * s->pitch + r.l * (s->bpp / 8)));
    return DD_OK;
}

uint32_t Surf_Unlock(uint32_t self, uint32_t ptr) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("Unlock");
    if (s->locks > 0) --s->locks;
    if (s->primary) present_primary();
    return DD_OK;
}

uint32_t Surf_IsLost(uint32_t self) { return DD_OK; }
uint32_t Surf_Restore(uint32_t self) { return DD_OK; }
uint32_t Surf_PageLock(uint32_t self, uint32_t) { return DD_OK; }
uint32_t Surf_PageUnlock(uint32_t self, uint32_t) { return DD_OK; }
uint32_t Surf_GetBltStatus(uint32_t self, uint32_t) { return DD_OK; }
uint32_t Surf_GetFlipStatus(uint32_t self, uint32_t) { return DD_OK; }

uint32_t Surf_GetAttachedSurface(uint32_t self, uint32_t caps, Out<uint32_t> out) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("GetAttachedSurface");
    const uint32_t want = guest_read<uint32_t>(caps);
    if (s->back && (want & (DDSCAPS_BACKBUFFER | DDSCAPS_FLIP))) {
        com_addref(s->back->guest);
        out.set(s->back->guest);
        return DD_OK;
    }
    DF_LOG("GetAttachedSurface(caps %x): none", want);
    return DDERR_NOTFOUND;
}

uint32_t Surf_Flip(uint32_t self, uint32_t target, uint32_t flags) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("Flip");
    // Rotate the pixel memory along the chain: the back buffer's picture
    // becomes the front's, as on a real flip.
    std::vector<Surface*> chain;
    for (Surface* p = s.get(); p; p = p->back.get()) {
        chain.push_back(p);
        if (chain.size() > 8) break;
    }
    if (chain.size() >= 2) {
        uint32_t first = chain[0]->pixels;
        for (size_t i = 0; i + 1 < chain.size(); ++i) chain[i]->pixels = chain[i + 1]->pixels;
        chain.back()->pixels = first;
    }
    if (s->primary) present_primary();
    return DD_OK;
}

uint32_t Surf_SetPalette(uint32_t self, uint32_t pal) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("SetPalette");
    if (s->palette_guest) com_release(s->palette_guest);
    s->palette = pal ? com_as<Palette>(pal) : nullptr;
    s->palette_guest = pal;
    if (pal) com_addref(pal);
    if (s->primary) present_primary();
    return DD_OK;
}

uint32_t Surf_GetPalette(uint32_t self, Out<uint32_t> out) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("GetPalette");
    if (!s->palette_guest) return 0x88760083;  // DDERR_NOPALETTEATTACHED
    com_addref(s->palette_guest);
    out.set(s->palette_guest);
    return DD_OK;
}

uint32_t Surf_SetColorKey(uint32_t self, uint32_t flags, uint32_t key) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("SetColorKey");
    if (flags & DDCKEY_SRCBLT) {
        s->has_ckey = key != 0;
        if (key) s->ckey = guest_read<uint32_t>(key);
    }
    return DD_OK;
}

uint32_t Surf_GetColorKey(uint32_t self, uint32_t flags, uint32_t key) {
    auto s = com_as<Surface>(self);
    if (!s) return no_surface("GetColorKey");
    if (!s->has_ckey) return 0x88760258;  // DDERR_NOCOLORKEY
    guest_write<uint32_t>(key, s->ckey);
    guest_write<uint32_t>(key + 4, s->ckey);
    return DD_OK;
}

uint32_t Surf_SetClipper(uint32_t self, uint32_t clipper) { return DD_OK; }

uint32_t Surf_Blt(uint32_t self, uint32_t dst_rect, uint32_t src_surf, uint32_t src_rect, uint32_t flags,
                  uint32_t fx) {
    auto d = com_as<Surface>(self);
    if (!d) return no_surface("Blt");
    Rect dr;
    if (!read_rect(dst_rect, *d, dr)) return DDERR_INVALIDRECT;
    if (flags & DDBLT_COLORFILL) {
        fill_rect(*d, dr, fx ? guest_read<uint32_t>(fx + 80) : 0);
    } else {
        auto s = com_as<Surface>(src_surf);
        if (!s) return DDERR_INVALIDPARAMS;
        Rect sr;
        if (!read_rect(src_rect, *s, sr)) return DDERR_INVALIDRECT;
        bool keyed = false;
        uint32_t key = 0;
        if ((flags & DDBLT_KEYSRCOVERRIDE) && fx) keyed = true, key = guest_read<uint32_t>(fx + 100);
        else if ((flags & DDBLT_KEYSRC) && s->has_ckey) keyed = true, key = s->ckey;
        if (s->bpp != d->bpp) {
            DF_LOG("Blt between %d and %d bits per pixel not supported", s->bpp, d->bpp);
            return DDERR_UNSUPPORTED;
        }
        copy_rect(*d, dr, *s, sr, keyed, key);
    }
    if (d->primary) present_primary();
    return DD_OK;
}

uint32_t Surf_BltFast(uint32_t self, uint32_t x, uint32_t y, uint32_t src_surf, uint32_t src_rect, uint32_t trans) {
    auto d = com_as<Surface>(self);
    auto s = com_as<Surface>(src_surf);
    if (!d || !s) return no_surface("BltFast");
    Rect sr;
    if (!read_rect(src_rect, *s, sr)) return DDERR_INVALIDRECT;
    Rect dr{int(x), int(y), int(x) + (sr.r - sr.l), int(y) + (sr.b - sr.t)};
    if (dr.r > d->w || dr.b > d->h) return DDERR_INVALIDRECT;
    copy_rect(*d, dr, *s, sr, (trans & DDBLTFAST_SRCCOLORKEY) && s->has_ckey, s->ckey);
    if (d->primary) present_primary();
    return DD_OK;
}

// --- IDirectDrawPalette ----------------------------------------------------------------

uint32_t Pal_GetCaps(uint32_t self, Out<uint32_t> caps) {
    caps.set(4 | 0x40);  // 8BIT | ALLOW256
    return DD_OK;
}

uint32_t Pal_GetEntries(uint32_t self, uint32_t flags, uint32_t start, uint32_t count, uint32_t entries) {
    auto p = com_as<Palette>(self);
    if (!p || start + count > 256) return DDERR_INVALIDPARAMS;
    for (uint32_t i = 0; i < count; ++i) {
        const PaletteEntry& e = p->entries[start + i];
        guest_ptr(entries)[4 * i] = e.r;
        guest_ptr(entries)[4 * i + 1] = e.g;
        guest_ptr(entries)[4 * i + 2] = e.b;
        guest_ptr(entries)[4 * i + 3] = 0;
    }
    return DD_OK;
}

uint32_t Pal_SetEntries(uint32_t self, uint32_t flags, uint32_t start, uint32_t count, uint32_t entries) {
    auto p = com_as<Palette>(self);
    if (!p || start + count > 256) return DDERR_INVALIDPARAMS;
    for (uint32_t i = 0; i < count; ++i)
        p->entries[start + i] = {guest_ptr(entries)[4 * i], guest_ptr(entries)[4 * i + 1],
                                 guest_ptr(entries)[4 * i + 2]};
    if (auto prim = g_primary.lock(); prim && prim->palette == p) present_primary();
    return DD_OK;
}

// --- IDirectDrawClipper ----------------------------------------------------------------

uint32_t Clip_SetHWnd(uint32_t self, uint32_t flags, uint32_t hwnd) {
    if (auto c = com_as<Clipper>(self)) c->hwnd = hwnd;
    return DD_OK;
}
uint32_t Clip_GetHWnd(uint32_t self, Out<uint32_t> hwnd) {
    auto c = com_as<Clipper>(self);
    hwnd.set(c ? c->hwnd : 0);
    return DD_OK;
}

DF_API("DDRAW.DLL", DirectDrawCreate);
namespace {
// One registration per interface name (the registrar's variable name comes
// from the function name, so give each interface its own aliases).
#define DD_ALIAS(IFACE)                                                                   \
    uint32_t dd_QueryInterface_##IFACE(uint32_t s, uint32_t r, Out<uint32_t> o) {         \
        return dd_QueryInterface(s, r, o);                                                \
    }                                                                                     \
    uint32_t dd_AddRef_##IFACE(uint32_t s) { return dd_AddRef(s); }                       \
    uint32_t dd_Release_##IFACE(uint32_t s) { return dd_Release(s); }                     \
    DF_API_AS("DDRAW.DLL", #IFACE "::QueryInterface", dd_QueryInterface_##IFACE);         \
    DF_API_AS("DDRAW.DLL", #IFACE "::AddRef", dd_AddRef_##IFACE);                         \
    DF_API_AS("DDRAW.DLL", #IFACE "::Release", dd_Release_##IFACE)
DD_ALIAS(IDirectDraw);
DD_ALIAS(IDirectDraw2);
DD_ALIAS(IDirectDrawSurface);
DD_ALIAS(IDirectDrawPalette);
DD_ALIAS(IDirectDrawClipper);
}  // namespace

#define DD_METHOD(IFACE, NAME, FN) DF_API_AS("DDRAW.DLL", #IFACE "::" #NAME, FN)
#define DD_BOTH(NAME, FN) \
    DD_METHOD(IDirectDraw, NAME, FN); \
    static const ::df::win32::Registrar df_api2_##FN{"DDRAW.DLL", "IDirectDraw2::" #NAME, Wrap<&FN>::kArgs, &Wrap<&FN>::call}

DD_BOTH(SetCooperativeLevel, Draw_SetCooperativeLevel);
DD_METHOD(IDirectDraw, SetDisplayMode, Draw_SetDisplayMode);
DD_METHOD(IDirectDraw2, SetDisplayMode, Draw2_SetDisplayMode);
DD_BOTH(RestoreDisplayMode, Draw_RestoreDisplayMode);
DD_BOTH(GetDisplayMode, Draw_GetDisplayMode);
DD_BOTH(EnumDisplayModes, Draw_EnumDisplayModes);
DD_BOTH(GetCaps, Draw_GetCaps);
DD_BOTH(GetMonitorFrequency, Draw_GetMonitorFrequency);
DD_BOTH(WaitForVerticalBlank, Draw_WaitForVerticalBlank);
DD_BOTH(GetVerticalBlankStatus, Draw_GetVerticalBlankStatus);
DD_BOTH(FlipToGDISurface, Draw_FlipToGDISurface);
DD_BOTH(CreateSurface, Draw_CreateSurface);
DD_BOTH(CreatePalette, Draw_CreatePalette);
DD_BOTH(CreateClipper, Draw_CreateClipper);
DD_METHOD(IDirectDraw2, GetAvailableVidMem, Draw_GetAvailableVidMem);

DD_METHOD(IDirectDrawSurface, GetSurfaceDesc, Surf_GetSurfaceDesc);
DD_METHOD(IDirectDrawSurface, GetPixelFormat, Surf_GetPixelFormat);
DD_METHOD(IDirectDrawSurface, GetCaps, Surf_GetCaps);
DD_METHOD(IDirectDrawSurface, Lock, Surf_Lock);
DD_METHOD(IDirectDrawSurface, Unlock, Surf_Unlock);
DD_METHOD(IDirectDrawSurface, IsLost, Surf_IsLost);
DD_METHOD(IDirectDrawSurface, Restore, Surf_Restore);
DD_METHOD(IDirectDrawSurface, PageLock, Surf_PageLock);
DD_METHOD(IDirectDrawSurface, PageUnlock, Surf_PageUnlock);
DD_METHOD(IDirectDrawSurface, GetBltStatus, Surf_GetBltStatus);
DD_METHOD(IDirectDrawSurface, GetFlipStatus, Surf_GetFlipStatus);
DD_METHOD(IDirectDrawSurface, GetAttachedSurface, Surf_GetAttachedSurface);
DD_METHOD(IDirectDrawSurface, Flip, Surf_Flip);
DD_METHOD(IDirectDrawSurface, SetPalette, Surf_SetPalette);
DD_METHOD(IDirectDrawSurface, GetPalette, Surf_GetPalette);
DD_METHOD(IDirectDrawSurface, SetColorKey, Surf_SetColorKey);
DD_METHOD(IDirectDrawSurface, GetColorKey, Surf_GetColorKey);
DD_METHOD(IDirectDrawSurface, SetClipper, Surf_SetClipper);
DD_METHOD(IDirectDrawSurface, Blt, Surf_Blt);
DD_METHOD(IDirectDrawSurface, BltFast, Surf_BltFast);

DD_METHOD(IDirectDrawPalette, GetCaps, Pal_GetCaps);
DD_METHOD(IDirectDrawPalette, GetEntries, Pal_GetEntries);
DD_METHOD(IDirectDrawPalette, SetEntries, Pal_SetEntries);

DD_METHOD(IDirectDrawClipper, SetHWnd, Clip_SetHWnd);
DD_METHOD(IDirectDrawClipper, GetHWnd, Clip_GetHWnd);

}  // namespace df::win32
