// SPDX-License-Identifier: GPL-2.0-or-later
// Direct3D 6 triangles filled in C++: what a DirectX 6 HAL device does with
// pre-transformed vertices (D3DFVF_XYZRHW), for the game's Direct3D renderer
// (Hw_d3d.dll). The game's own CPU code writes the terrain into the same
// colour and depth buffers before the triangles come.
//
// The rules followed (Microsoft's Direct3D 6 documentation):
//   * pixel centres at whole coordinates, the top-left fill convention;
//   * depth interpolated linearly in screen space (a z-buffer, 0..1 scaled
//     to the buffer's bits); texture coordinates and colours perspective
//     correct (through 1/w);
//   * texels centred at half coordinates, point or bilinear sampling, wrap,
//     mirror or clamp;
//   * texture stages (D3DTSS_COLOROP/ALPHAOP and their arguments), then
//     specular, fog, alpha test, alpha blending, depth test and write.
#pragma once
#include <cstddef>
#include <cstdint>

namespace df::d3d {

// D3DRENDERSTATETYPE and D3DTEXTURESTAGESTATETYPE values used here.
enum : uint32_t {
    RS_TEXTUREPERSPECTIVE = 4, RS_ZENABLE = 7, RS_SHADEMODE = 9, RS_ZWRITEENABLE = 14, RS_ALPHATESTENABLE = 15,
    RS_SRCBLEND = 19, RS_DESTBLEND = 20, RS_CULLMODE = 22, RS_ZFUNC = 23, RS_ALPHAREF = 24, RS_ALPHAFUNC = 25,
    RS_DITHERENABLE = 26, RS_ALPHABLENDENABLE = 27, RS_FOGENABLE = 28, RS_SPECULARENABLE = 29, RS_FOGCOLOR = 34,
    RS_FOGTABLEMODE = 35, RS_TEXTUREFACTOR = 60,
};
enum : uint32_t {
    TSS_COLOROP = 1, TSS_COLORARG1 = 2, TSS_COLORARG2 = 3, TSS_ALPHAOP = 4, TSS_ALPHAARG1 = 5, TSS_ALPHAARG2 = 6,
    TSS_TEXCOORDINDEX = 11, TSS_ADDRESS = 12, TSS_ADDRESSU = 13, TSS_ADDRESSV = 14, TSS_MAGFILTER = 16,
    TSS_MINFILTER = 17, TSS_MIPFILTER = 18,
};
constexpr int kStages = 8, kStageStates = 32, kRenderStates = 256;

struct Vertex {
    float x, y, z, rhw;
    uint32_t diffuse, specular;  // ARGB
    float u[2], v[2];            // texture coordinate sets 0 and 1
};

struct Texture {
    const uint32_t* argb = nullptr;  // ARGB8888, w x h
    int w = 0, h = 0;
};

// Where the triangles go: XRGB8888 or RGB565 colour, a 32-bit (`zbits`
// from bit `zshift` up used) or 16-bit depth buffer, or none.
struct Target {
    uint8_t* color = nullptr;
    int pitch = 0, w = 0, h = 0, bpp = 32;
    uint8_t* depth = nullptr;
    int depth_pitch = 0, depth_bpp = 32, zbits = 24, zshift = 0;
};

struct State {
    uint32_t rs[kRenderStates] = {};
    uint32_t tss[kStages][kStageStates] = {};
    Texture tex[kStages];
    int clip_l = 0, clip_t = 0, clip_r = 0, clip_b = 0;  // the viewport, right/bottom exclusive
};

// Default states of a new DirectX 6 device (Microsoft's documentation of
// each state); `has_depth`: a depth buffer is attached (ZENABLE on).
void default_state(State& s, bool has_depth);

// One triangle. Returns false if it was culled or empty.
bool triangle(const Target& t, const State& s, const Vertex& a, const Vertex& b, const Vertex& c);

// Many at once with the same state (set up once): points, lines (pairs)
// or triangles (threes).
enum class Primitive { Points, Lines, Triangles };
void draw(const Target& t, const State& s, Primitive type, const Vertex* v, size_t n);

// A line (the end pixel left out) and a point.
bool line(const Target& t, const State& s, const Vertex& a, const Vertex& b);
bool point(const Target& t, const State& s, const Vertex& a);

// The CPUs this process may run on (its affinity: a container or taskset
// may allow fewer than the machine has).
int usable_cpus();

// Fill a rectangle of the colour (XRGB) and/or depth buffer (0..1).
void clear(const Target& t, int l, int top, int r, int b, bool color, uint32_t argb, bool depth, float z);

}  // namespace df::d3d
