// SPDX-License-Identifier: GPL-2.0-or-later
// DirectDraw surfaces and palettes, shared by ddraw.cpp and the Direct3D
// device (d3d.cpp), which draws into them.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../guest_heap.h"
#include "../video.h"
#include "com.h"

namespace df::win32 {

constexpr uint32_t DD_OK = 0, DDERR_INVALIDPARAMS = E_INVALIDARG, DDERR_UNSUPPORTED = E_NOTIMPL,
                   DDERR_GENERIC = E_FAIL, DDERR_NOTFOUND = 0x887600FF, DDERR_INVALIDOBJECT = 0x88760082,
                   DDERR_OUTOFMEMORY = E_OUTOFMEMORY, DDERR_NOTLOCKED = 0x887601D6,
                   DDERR_INVALIDRECT = 0x88760096;

constexpr uint32_t DDSCAPS_TEXTURE = 0x1000, DDSCAPS_3DDEVICE = 0x2000, DDSCAPS_ZBUFFER = 0x20000,
                   DDSCAPS_MIPMAP = 0x400000;
constexpr uint32_t DDPF_ALPHAPIXELS = 1, DDPF_ZBUFFER = 0x400;

struct Palette : ComObject {
    PaletteEntry entries[256] = {};
};

// Waits until the Direct3D triangles queued so far are drawn (d3d.cpp):
// before anything reads or writes a surface's pixels.
void d3d_finish();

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
    // The DDPIXELFORMAT it was created with (flags, bits, masks), when one
    // was given: textures (1555, 4444) and depth buffers. Without, the
    // display's format for its depth.
    bool has_format = false;
    uint32_t pf_flags = 0, pf_bits = 0, pf_r = 0, pf_g = 0, pf_b = 0, pf_a = 0;
    // Direct3D: the depth buffer attached to a render target; the
    // IDirectDraw4 that made the surface (GetDDInterface).
    std::shared_ptr<Surface> zbuffer;
    uint32_t draw4 = 0;
    // Bumped on every possible write (Lock, Blt, BltFast): the Direct3D
    // texture cache converts the pixels again when it changes.
    uint32_t version = 0;
    // That cache: ARGB8888, w x h. Shared with queued draws (d3d.cpp), so
    // it is made anew rather than overwritten while one still uses it.
    std::shared_ptr<std::vector<uint32_t>> argb;
    uint32_t argb_version = ~0u;
    ~Surface() override {
        d3d_finish();  // queued triangles may still draw into its memory
        // The reference AddAttachedSurface took, as Windows lets go of
        // attached surfaces with their parent.
        if (zbuffer) com_release(zbuffer->guest);
        if (pixels) heap_free(pixels);
    }
};

// The IDirectDrawSurface4 function table (Direct3D hands surfaces back
// through it).
uint32_t vt_surface4();

// d3d.cpp: Direct3D (DirectX 6) on top of DirectDraw.
// Whether the game's Direct3D renderer (Hw_d3d.dll) is offered.
bool d3d_enabled();
// The IDirect3D3 interface of a DirectDraw object (its QueryInterface).
uint32_t d3d_direct3d3(const std::shared_ptr<ComObject>& draw);
// The IDirect3DTexture2 interface of a surface.
uint32_t d3d_texture2(const std::shared_ptr<ComObject>& surface);

}  // namespace df::win32
