// SPDX-License-Identifier: GPL-2.0-or-later
// Direct3D (DirectX 6: IDirect3D3, IDirect3DDevice3, IDirect3DViewport3,
// IDirect3DTexture2) for the game's Direct3D renderer, Hw_d3d.dll.
//
// The device is a "HAL" whose triangles are filled in C++ (d3d_raster.h)
// into the DirectDraw surfaces in guest memory: the back buffer the game's
// CPU code has already drawn the terrain into, and the depth buffer it has
// filled with the terrain's depths. Only what the DLL uses is implemented:
// pre-transformed vertices (D3DFVF_XYZRHW), triangle lists, strips and fans,
// textures from DirectDraw surfaces. Checked against Microsoft's DirectX 6
// documentation and Wine (dlls/ddraw: device.c, viewport.c, ddraw.c).
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../cpu.h"
#include "../log.h"
#include "../settings.h"
#include "api.h"
#include "com.h"
#include "d3d_raster.h"
#include "ddraw_surface.h"

namespace df::win32 {

// The game's own Options screen chooses: FULL_SCREEN_(HARDWARE) is
// df2.cfg's video_type 2, which loads Hw_d3d.dll. DF_D3D=0 takes Direct3D
// away (the game then stays in software), for comparisons.
bool d3d_enabled() {
    static const bool on = [] {
        const char* e = std::getenv("DF_D3D");
        return !(e && *e == '0');
    }();
    return on;
}

namespace {

constexpr uint32_t D3D_OK = 0, D3DERR_INVALIDPRIMITIVETYPE = 0x887602CA, D3DERR_INVALIDVERTEXTYPE = 0x887602CB;
constexpr char kHalGuid[] = "{84E63DE0-46AA-11CF-816F-0000C020156E}";
constexpr char kRgbGuid[] = "{A4665C60-2673-11CF-A31A-00AA00B93356}";

const char* const kUnknown[] = {"QueryInterface", "AddRef", "Release"};
std::vector<std::string> methods(std::initializer_list<const char*> rest) {
    std::vector<std::string> v(std::begin(kUnknown), std::end(kUnknown));
    for (const char* m : rest) v.push_back(m);
    return v;
}

uint32_t vt_d3d3() {
    return com_vtable("DDRAW.DLL", "IDirect3D3",
                      methods({"EnumDevices", "CreateLight", "CreateMaterial", "CreateViewport", "FindDevice",
                               "CreateDevice", "CreateVertexBuffer", "EnumZBufferFormats", "EvictManagedTextures"}));
}
uint32_t vt_device3() {
    return com_vtable(
        "DDRAW.DLL", "IDirect3DDevice3",
        methods({"GetCaps", "GetStats", "AddViewport", "DeleteViewport", "NextViewport", "EnumTextureFormats",
                 "BeginScene", "EndScene", "GetDirect3D", "SetCurrentViewport", "GetCurrentViewport",
                 "SetRenderTarget", "GetRenderTarget", "Begin", "BeginIndexed", "Vertex", "Index", "End",
                 "GetRenderState", "SetRenderState", "GetLightState", "SetLightState", "SetTransform", "GetTransform",
                 "MultiplyTransform", "DrawPrimitive", "DrawIndexedPrimitive", "SetClipStatus", "GetClipStatus",
                 "DrawPrimitiveStrided", "DrawIndexedPrimitiveStrided", "DrawPrimitiveVB", "DrawIndexedPrimitiveVB",
                 "ComputeSphereVisibility", "GetTexture", "SetTexture", "GetTextureStageState",
                 "SetTextureStageState", "ValidateDevice"}));
}
uint32_t vt_viewport3() {
    return com_vtable("DDRAW.DLL", "IDirect3DViewport3",
                      methods({"Initialize", "GetViewport", "SetViewport", "TransformVertices", "LightElements",
                               "SetBackground", "GetBackground", "SetBackgroundDepth", "GetBackgroundDepth", "Clear",
                               "AddLight", "DeleteLight", "NextLight", "GetViewport2", "SetViewport2",
                               "SetBackgroundDepth2", "GetBackgroundDepth2", "Clear2"}));
}
uint32_t vt_texture2() {
    return com_vtable("DDRAW.DLL", "IDirect3DTexture2", methods({"GetHandle", "PaletteChanged", "Load"}));
}

// --- fast state calls -----------------------------------------------------------------
//
// The DLL sets ~16 render and texture stage states per triangle, through
// IDirect3DDevice3::SetRenderState and SetTextureStageState: at 120
// frames/s 17% of the time went into getting from the emulated CPU to
// their handlers and back for a store. Their function table entries point
// instead to x86 stubs in guest memory that store the value into the
// device's state arrays, also in guest memory, and return; states needing
// more (legacy TEXTUREHANDLE, TEXTUREADDRESS, TEXTUREMAPBLEND, stage
// ADDRESS, values out of range) and other devices take the handlers as
// before (the stub jumps to the original thunk, the stack untouched). One
// device at a time is served this way: the newest. Without DF_TRACE only,
// so that traces still list every call.
//
//   rs:  mov eax,[esp+4] / cmp eax,[DEV] / jne slow / mov eax,[esp+8] /
//        cmp eax,255 / ja slow / cmp eax,1 / je slow / cmp eax,3 / je slow /
//        cmp eax,21 / je slow / mov ecx,[esp+12] / mov [RS+eax*4],ecx /
//        xor eax,eax / ret 12 / slow: mov eax,THUNK / jmp eax
//   tss: the same for (stage < 8, type < 32, type != 12) into
//        TSS[stage*32+type], ret 16
const uint8_t kStateStubs[] = {
    0x8b, 0x44, 0x24, 0x04, 0x3b, 0x05, 0x11, 0x11, 0x11, 0x11, 0x75, 0x2a, 0x8b, 0x44, 0x24, 0x08, 0x3d, 0xff,
    0x00, 0x00, 0x00, 0x77, 0x1f, 0x83, 0xf8, 0x01, 0x74, 0x1a, 0x83, 0xf8, 0x03, 0x74, 0x15, 0x83, 0xf8, 0x15,
    0x74, 0x10, 0x8b, 0x4c, 0x24, 0x0c, 0x89, 0x0c, 0x85, 0x22, 0x22, 0x22, 0x22, 0x31, 0xc0, 0xc2, 0x0c, 0x00,
    0xb8, 0x33, 0x33, 0x33, 0x33, 0xff, 0xe0, 0x8b, 0x44, 0x24, 0x04, 0x3b, 0x05, 0x11, 0x11, 0x11, 0x11, 0x75,
    0x2c, 0x8b, 0x44, 0x24, 0x08, 0x83, 0xf8, 0x07, 0x77, 0x23, 0x8b, 0x4c, 0x24, 0x0c, 0x83, 0xf9, 0x1f, 0x77,
    0x1a, 0x83, 0xf9, 0x0c, 0x74, 0x15, 0xc1, 0xe0, 0x05, 0x01, 0xc8, 0x8b, 0x4c, 0x24, 0x10, 0x89, 0x0c, 0x85,
    0x44, 0x44, 0x44, 0x44, 0x31, 0xc0, 0xc2, 0x10, 0x00, 0xb8, 0x55, 0x55, 0x55, 0x55, 0xff, 0xe0};
constexpr uint32_t kTssStub = 0x3d;  // where the second stub starts
// Patched fields: the device's address, the arrays, the original thunks.
constexpr uint32_t kRsDev = 0x06, kRsArray = 0x2d, kRsThunk = 0x37, kTssDev = 0x43, kTssArray = 0x6c,
                   kTssThunk = 0x76;
constexpr uint32_t kSetRenderStateSlot = 22, kSetTextureStageStateSlot = 40;

struct Device3;
struct FastState {
    uint32_t dev = 0, rs = 0, tss = 0;  // guest addresses: the device served, its arrays
    Device3* owner = nullptr;           // that device
};
FastState& fast_state() {
    static FastState f = [] {
        FastState f;
        if (std::getenv("DF_TRACE")) return f;
        // A page of its own: a write to a page of code (the arrays below
        // are written at each call) makes Unicorn retranslate it.
        const uint32_t code = scratch_alloc(4096, 4096);
        f.dev = scratch_alloc(4);
        f.rs = scratch_alloc(4 * d3d::kRenderStates);
        f.tss = scratch_alloc(4 * d3d::kStages * d3d::kStageStates);
        guest_write<uint32_t>(f.dev, 0);
        std::memcpy(guest_ptr(code), kStateStubs, sizeof kStateStubs);
        const uint32_t vt = vt_device3();
        for (uint32_t at : {kRsDev, kTssDev}) guest_write<uint32_t>(code + at, f.dev);
        guest_write<uint32_t>(code + kRsArray, f.rs);
        guest_write<uint32_t>(code + kTssArray, f.tss);
        guest_write<uint32_t>(code + kRsThunk, guest_read<uint32_t>(vt + 4 * kSetRenderStateSlot));
        guest_write<uint32_t>(code + kTssThunk, guest_read<uint32_t>(vt + 4 * kSetTextureStageStateSlot));
        guest_write<uint32_t>(vt + 4 * kSetRenderStateSlot, code);
        guest_write<uint32_t>(vt + 4 * kSetTextureStageStateSlot, code + kTssStub);
        return f;
    }();
    return f;
}

void log_once(const std::string& what) {
    static std::set<std::string> seen;
    if (seen.insert(what).second) DF_LOG("d3d: %s", what.c_str());
}

struct Viewport3 : ComObject {
    Device3* device = nullptr;  // the device it was added to
    uint32_t x = 0, y = 0, w = 0, h = 0;
    float min_z = 0, max_z = 1;
    uint32_t v2[11] = {};  // the D3DVIEWPORT2 as set, for GetViewport2
};

struct Device3 : ComObject {
    uint32_t d3d = 0;  // its IDirect3D3
    std::shared_ptr<Surface> target;
    std::shared_ptr<Surface> tex[d3d::kStages];
    std::vector<std::shared_ptr<Viewport3>> viewports;
    std::shared_ptr<Viewport3> current;
    d3d::State state;
    // Where its render and texture stage states are set: `state`'s arrays,
    // or for the device the fast state calls serve (below) their copy in
    // guest memory, copied into `state` before each draw.
    uint32_t* rs = state.rs;
    uint32_t* tss = &state.tss[0][0];
    bool in_scene = false;

    // The references CreateDevice and AddViewport took.
    ~Device3() override;
};
Device3::~Device3() {
    d3d_finish();
    {
        for (auto& v : viewports) {
            v->device = nullptr;
            com_release(v->guest);
        }
        if (d3d) com_release(d3d);
    }
    if (FastState& f = fast_state(); f.owner == this) {
        f.owner = nullptr;
        guest_write<uint32_t>(f.dev, 0);
    }
}

// The fast state calls serve `d` from now on (its states move to guest
// memory); the device they served keeps its states in its own arrays.
void fast_state_take(Device3& d, uint32_t guest) {
    FastState& f = fast_state();
    if (!f.dev) return;
    if (Device3* o = f.owner) {
        std::memcpy(o->state.rs, guest_ptr(f.rs), sizeof o->state.rs);
        std::memcpy(o->state.tss, guest_ptr(f.tss), sizeof o->state.tss);
        o->rs = o->state.rs;
        o->tss = &o->state.tss[0][0];
    }
    std::memcpy(guest_ptr(f.rs), d.state.rs, sizeof d.state.rs);
    std::memcpy(guest_ptr(f.tss), d.state.tss, sizeof d.state.tss);
    d.rs = reinterpret_cast<uint32_t*>(guest_ptr(f.rs));
    d.tss = reinterpret_cast<uint32_t*>(guest_ptr(f.tss));
    f.owner = &d;
    guest_write<uint32_t>(f.dev, guest);
}

// --- descriptions --------------------------------------------------------------------

// D3DDEVICEDESC (DirectX 6, 252 bytes) of the device: a DirectX 6 hardware
// rasterizer's capabilities for what d3d_raster.h implements. `full` false:
// the other half of a HAL/HEL pair, only dwSize (as Windows' RGB device has
// no hardware description).
constexpr uint32_t kDeviceDescSize = 252;
void fill_device_desc(uint32_t d, bool full) {
    std::memset(guest_ptr(d), 0, kDeviceDescSize);
    guest_write<uint32_t>(d, kDeviceDescSize);
    if (!full) return;
    auto w = [&](uint32_t off, uint32_t v) { guest_write<uint32_t>(d + off, v); };
    w(4, 0x7FF);  // every field valid
    w(8, 2);      // D3DCOLOR_RGB
    // FLOATTLVERTEX, EXECUTESYSTEMMEMORY, TLVERTEXSYSTEMMEMORY, TEXTUREVIDEOMEMORY,
    // DRAWPRIMTLVERTEX, CANRENDERAFTERFLIP, DRAWPRIMITIVES2, HWRASTERIZATION
    w(12, 0x1 | 0x10 | 0x40 | 0x200 | 0x400 | 0x800 | 0x2000 | 0x80000);
    w(16, 8), w(20, 1);                       // transform caps: clip
    w(24, 1);                                 // bClipping
    w(28, 16), w(32, 0), w(36, 1), w(40, 0);  // lighting: none
    for (uint32_t pc : {44u, 100u}) {         // line and triangle D3DPRIMCAPS
        w(pc, 56);
        w(pc + 4, 0x2 | 0x10 | 0x20 | 0x40);           // MASKZ, CULLNONE/CW/CCW
        w(pc + 8, 0x10 | 0x20 | 0x80);                  // ZTEST, SUBPIXEL, FOGVERTEX
        w(pc + 12, 0xFF);                               // every depth comparison
        w(pc + 16, 0x1FFF), w(pc + 20, 0x1FFF);         // blend factors
        w(pc + 24, 0xFF);                               // every alpha comparison
        w(pc + 28, 0x8 | 0x200 | 0x4000 | 0x80000);     // Gouraud colour, specular, alpha, fog
        w(pc + 32, 0x1 | 0x2 | 0x4);                    // perspective, power-of-2 sizes, alpha
        w(pc + 36, 0x3 | 0x100 | 0x200 | 0x1000000 | 0x2000000);  // point/linear (also DX6 MIN/MAG bits)
        w(pc + 40, 0xFF);                               // legacy texture blends
        w(pc + 44, 0x1 | 0x2 | 0x4);                    // wrap, mirror, clamp
    }
    w(156, 0x400 | 0x100);          // render targets: 16, 32 bits
    w(160, 0x400 | 0x100);          // depth buffers: 16, 32 bits
    w(168, 65535);                  // vertices per call
    w(172, 1), w(176, 1), w(180, 1024), w(184, 1024);
    w(204, 1024), w(208, 1024);     // texture repeat, aspect
    w(240, 2);                      // FVF: 2 texture coordinate sets
    w(244, 0x1FFFF);                // texture ops (D3DTEXOPCAPS) up to BLENDCURRENTALPHA
    guest_write<uint16_t>(d + 248, 2), guest_write<uint16_t>(d + 250, 2);  // stages, textures
}

uint32_t guest_text(const char* t) {
    const uint32_t a = scratch_alloc(uint32_t(std::strlen(t) + 1));
    std::memcpy(guest_ptr(a), t, std::strlen(t) + 1);
    return a;
}

uint32_t guest_guid(const char* g) {  // "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}"
    unsigned d1, d2, d3, b[8];
    std::sscanf(g, "{%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5],
                &b[6], &b[7]);
    const uint32_t a = scratch_alloc(16);
    guest_write<uint32_t>(a, d1);
    guest_write<uint16_t>(a + 4, uint16_t(d2));
    guest_write<uint16_t>(a + 6, uint16_t(d3));
    for (int i = 0; i < 8; ++i) guest_ptr(a + 8)[i] = uint8_t(b[i]);
    return a;
}

// --- IUnknown ------------------------------------------------------------------------

uint32_t d3d_QueryInterface(uint32_t self, uint32_t riid, Out<uint32_t> out) {
    const std::string iid = guid_string(riid);
    auto obj = com_get(self);
    if (!obj) return DDERR_INVALIDOBJECT;
    if (std::dynamic_pointer_cast<Surface>(obj) && iid == "{0B2B8630-AD35-11D0-8EA6-00609797EA5B}")
        return out.set(com_alias(obj, vt_surface4())), D3D_OK;
    log_once("QueryInterface " + iid + ": not supported");
    out.set(0);
    return E_NOINTERFACE;
}
uint32_t d3d_AddRef(uint32_t self) { return com_addref(self); }
uint32_t d3d_Release(uint32_t self) { return com_release(self); }

// --- IDirect3D3 ----------------------------------------------------------------------

// Windows lists the RGB software device, then the HAL (Wine: RGB Emulation,
// Direct3D HAL); the game takes the HAL.
uint32_t D3D3_EnumDevices(uint32_t self, uint32_t callback, uint32_t context) {
    static const uint32_t hw = scratch_alloc(kDeviceDescSize), hel = scratch_alloc(kDeviceDescSize);
    static const uint32_t rgb = guest_guid(kRgbGuid), hal = guest_guid(kHalGuid);
    static const uint32_t rgb_desc = guest_text("Microsoft Direct3D RGB Software Emulation"),
                          rgb_name = guest_text("RGB Emulation"),
                          hal_desc = guest_text("Microsoft Direct3D Hardware acceleration through Direct3D HAL"),
                          hal_name = guest_text("Direct3D HAL");
    fill_device_desc(hw, false), fill_device_desc(hel, true);
    if (cpu_call(callback, {rgb, rgb_desc, rgb_name, hw, hel, context}) == 0) return D3D_OK;
    fill_device_desc(hw, true), fill_device_desc(hel, true);
    cpu_call(callback, {hal, hal_desc, hal_name, hw, hel, context});
    return D3D_OK;
}

// D3DFINDDEVICESEARCH: dwSize, dwFlags (1 colour model, 2 GUID, 4 hardware),
// bHardware, dcmColorModel, guid ...; D3DFINDDEVICERESULT: dwSize, guid,
// hardware and software D3DDEVICEDESC.
uint32_t D3D3_FindDevice(uint32_t self, uint32_t search, uint32_t result) {
    const uint32_t flags = guest_read<uint32_t>(search + 4);
    const std::string guid = (flags & 2) ? guid_string(search + 16) : "";
    if (!guid.empty() && guid != kHalGuid && guid != kRgbGuid) return DDERR_NOTFOUND;
    const bool hal = guid == kHalGuid || (guid.empty() && (!(flags & 4) || guest_read<uint32_t>(search + 8)));
    if (guest_read<uint32_t>(result) < 4 + 16 + 2 * kDeviceDescSize) return DDERR_INVALIDPARAMS;
    std::memcpy(guest_ptr(result + 4), guest_ptr(guest_guid(hal ? kHalGuid : kRgbGuid)), 16);
    fill_device_desc(result + 20, hal), fill_device_desc(result + 20 + kDeviceDescSize, true);
    return D3D_OK;
}

// Depth buffer formats (DDPIXELFORMAT, DDPF_ZBUFFER: bits at +12, depth mask
// at +20): 16, 24 in 32 (the top 24), 32 bits.
uint32_t D3D3_EnumZBufferFormats(uint32_t self, uint32_t device, uint32_t callback, uint32_t context) {
    static const uint32_t pf = scratch_alloc(32);
    // 24 bits in 32 as the cards of the day kept them, at the top
    // (0xFFFFFF00; Wine says 0x00FFFFFF): the DLL takes the first 32-bit
    // format, and Df2.exe copies its own terrain depths into that buffer
    // each frame (0x464120, a plain 32-bit copy) on that scale, about z *
    // 2^32. Read as the low 24 bits, the terrain stopped hiding objects
    // behind it (the SCUD launchers of the first quick mission).
    static const uint32_t kFormats[][2] = {{16, 0xFFFF}, {32, 0xFFFFFF00}, {32, 0xFFFFFFFF}};
    for (auto& f : kFormats) {
        std::memset(guest_ptr(pf), 0, 32);
        guest_write<uint32_t>(pf, 32);
        guest_write<uint32_t>(pf + 4, DDPF_ZBUFFER);
        guest_write<uint32_t>(pf + 12, f[0]);
        guest_write<uint32_t>(pf + 20, f[1]);
        if (cpu_call(callback, {pf, context}) == 0) break;
    }
    return D3D_OK;
}

uint32_t D3D3_CreateDevice(uint32_t self, uint32_t clsid, uint32_t surface, Out<uint32_t> out, uint32_t outer) {
    auto target = std::dynamic_pointer_cast<Surface>(com_get(surface));
    if (!target) return DDERR_INVALIDPARAMS;
    if (target->bpp != 32 && target->bpp != 16) {
        DF_LOG("d3d: CreateDevice on a %d-bit surface: not supported", target->bpp);
        return DDERR_UNSUPPORTED;
    }
    auto d = std::make_shared<Device3>();
    d->d3d = self;
    com_addref(self);
    d->target = target;
    d3d::default_state(d->state, target->zbuffer != nullptr);
    d->state.clip_r = target->w, d->state.clip_b = target->h;
    const uint32_t guest = com_new(d, vt_device3());
    fast_state_take(*d, guest);
    DF_LOG("d3d: device %s on a %dx%dx%d surface, depth buffer %s", guid_string(clsid).c_str(), target->w,
           target->h, target->bpp, target->zbuffer ? std::to_string(target->zbuffer->pf_bits).c_str() : "none");
    out.set(guest);
    return D3D_OK;
}

uint32_t D3D3_CreateViewport(uint32_t self, Out<uint32_t> out, uint32_t outer) {
    out.set(com_new(std::make_shared<Viewport3>(), vt_viewport3()));
    return D3D_OK;
}

uint32_t D3D3_CreateLight(uint32_t self, Out<uint32_t> out, uint32_t outer) {
    log_once("CreateLight: not supported");
    out.set(0);
    return DDERR_UNSUPPORTED;
}
uint32_t D3D3_CreateMaterial(uint32_t self, Out<uint32_t> out, uint32_t outer) {
    log_once("CreateMaterial: not supported");
    out.set(0);
    return DDERR_UNSUPPORTED;
}
uint32_t D3D3_CreateVertexBuffer(uint32_t self, uint32_t desc, Out<uint32_t> out, uint32_t flags, uint32_t outer) {
    log_once("CreateVertexBuffer: not supported");
    out.set(0);
    return DDERR_UNSUPPORTED;
}
uint32_t D3D3_EvictManagedTextures(uint32_t self) { return D3D_OK; }

// --- textures ------------------------------------------------------------------------

// A surface's pixels as ARGB8888, by its pixel format's masks (8-bit:
// through its palette), cached until it is written again.
void convert_texture(Surface& s) {
    const size_t n = size_t(s.w) * s.h;
    if (s.argb && s.argb_version == s.version && s.argb->size() == n) return;
    // Queued draws may still read the old picture: a new buffer then. (A
    // count of 1 stays 1: only this thread hands out references.)
    if (!s.argb || s.argb.use_count() > 1 || s.argb->size() != n) s.argb = std::make_shared<std::vector<uint32_t>>(n);
    std::vector<uint32_t>& out = *s.argb;
    const uint8_t* base = guest_ptr(s.pixels);
    if (s.bpp == 8) {
        for (int y = 0; y < s.h; ++y)
            for (int x = 0; x < s.w; ++x) {
                const PaletteEntry e = s.palette ? s.palette->entries[base[size_t(y) * s.pitch + x]] : PaletteEntry{};
                out[size_t(y) * s.w + x] = 0xFF000000u | uint32_t(e.r) << 16 | uint32_t(e.g) << 8 | e.b;
            }
    } else {
        uint32_t rm = s.pf_r, gm = s.pf_g, bm = s.pf_b, am = (s.pf_flags & DDPF_ALPHAPIXELS) ? s.pf_a : 0;
        if (!s.has_format) {
            if (s.bpp == 16) rm = 0xF800, gm = 0x07E0, bm = 0x001F;
            else rm = 0xFF0000, gm = 0xFF00, bm = 0xFF;
        }
        auto channel = [](uint32_t v, uint32_t mask) -> uint32_t {
            if (!mask) return 255;
            const int shift = std::countr_zero(mask), bits = std::popcount(mask);
            const uint32_t c = (v & mask) >> shift, max = (1u << bits) - 1;
            return (c * 255 + max / 2) / max;
        };
        const int bytes = s.bpp / 8;
        for (int y = 0; y < s.h; ++y)
            for (int x = 0; x < s.w; ++x) {
                uint32_t v = 0;
                std::memcpy(&v, base + size_t(y) * s.pitch + size_t(x) * bytes, size_t(bytes));
                out[size_t(y) * s.w + x] =
                    channel(v, am) << 24 | channel(v, rm) << 16 | channel(v, gm) << 8 | channel(v, bm);
            }
    }
    s.argb_version = s.version;
}

uint32_t Tex2_GetHandle(uint32_t self, uint32_t device, Out<uint32_t> handle) {
    // Handles are for the legacy TEXTUREHANDLE render state: the surface's
    // address, which SetRenderState resolves.
    handle.set(self);
    return D3D_OK;
}
uint32_t Tex2_PaletteChanged(uint32_t self, uint32_t start, uint32_t count) {
    if (auto s = std::dynamic_pointer_cast<Surface>(com_get(self))) ++s->version;
    return D3D_OK;
}
uint32_t Tex2_Load(uint32_t self, uint32_t source) {
    auto d = std::dynamic_pointer_cast<Surface>(com_get(self));
    auto s = std::dynamic_pointer_cast<Surface>(com_get(source));
    if (!d || !s) return DDERR_INVALIDPARAMS;
    if (d->w != s->w || d->h != s->h || d->bpp != s->bpp) return DDERR_INVALIDPARAMS;
    for (int y = 0; y < d->h; ++y)
        std::memcpy(guest_ptr(d->pixels + uint32_t(y * d->pitch)), guest_ptr(s->pixels + uint32_t(y * s->pitch)),
                    size_t(d->w) * (d->bpp / 8));
    ++d->version;
    return D3D_OK;
}

// --- IDirect3DViewport3 --------------------------------------------------------------

// D3DVIEWPORT2: dwSize, dwX, dwY, dwWidth, dwHeight, dvClipX, dvClipY,
// dvClipWidth, dvClipHeight, dvMinZ, dvMaxZ.
uint32_t Vp3_SetViewport2(uint32_t self, uint32_t vp) {
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(self));
    if (!v || !vp) return DDERR_INVALIDPARAMS;
    for (int i = 0; i < 11; ++i) v->v2[i] = guest_read<uint32_t>(vp + 4 * i);
    v->x = v->v2[1], v->y = v->v2[2], v->w = v->v2[3], v->h = v->v2[4];
    v->min_z = std::bit_cast<float>(v->v2[9]), v->max_z = std::bit_cast<float>(v->v2[10]);
    return D3D_OK;
}
uint32_t Vp3_GetViewport2(uint32_t self, uint32_t vp) {
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(self));
    if (!v || !vp) return DDERR_INVALIDPARAMS;
    for (int i = 1; i < 11; ++i) guest_write<uint32_t>(vp + 4 * i, v->v2[i]);
    return D3D_OK;
}
// D3DVIEWPORT: dwSize, dwX, dwY, dwWidth, dwHeight, dvScaleX, dvScaleY,
// dvMaxX, dvMaxY, dvMinZ, dvMaxZ: only the rectangle and depth range matter.
uint32_t Vp3_SetViewport(uint32_t self, uint32_t vp) {
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(self));
    if (!v || !vp) return DDERR_INVALIDPARAMS;
    v->x = guest_read<uint32_t>(vp + 4), v->y = guest_read<uint32_t>(vp + 8);
    v->w = guest_read<uint32_t>(vp + 12), v->h = guest_read<uint32_t>(vp + 16);
    v->v2[0] = 44, v->v2[1] = v->x, v->v2[2] = v->y, v->v2[3] = v->w, v->v2[4] = v->h;
    v->v2[9] = guest_read<uint32_t>(vp + 36), v->v2[10] = guest_read<uint32_t>(vp + 40);
    return D3D_OK;
}

d3d::Target target_of(const Device3& d) {
    d3d::Target t;
    const Surface& s = *d.target;
    t.color = guest_ptr(s.pixels), t.pitch = s.pitch, t.w = s.w, t.h = s.h, t.bpp = s.bpp;
    if (const auto& z = s.zbuffer; z && z->w >= s.w && z->h >= s.h) {
        t.depth = guest_ptr(z->pixels), t.depth_pitch = z->pitch, t.depth_bpp = z->bpp;
        t.zbits = z->pf_g ? std::popcount(z->pf_g) : z->bpp;
        t.zshift = z->pf_g ? std::countr_zero(z->pf_g) : 0;
    }
    return t;
}

// Rectangles (D3DRECT: x1, y1, x2, y2) in the render target's pixels,
// within the viewport; flags: 1 target, 2 depth buffer.
uint32_t clear(Viewport3* v, uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z) {
    if (!v || !v->device || !rects || !count) return D3D_OK;
    Device3& d = *v->device;
    if (!d.target) return D3D_OK;
    d3d_finish();
    const d3d::Target t = target_of(d);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t r = rects + 16 * i;
        const int l = std::max<int>(guest_read<int32_t>(r), int(v->x));
        const int top = std::max<int>(guest_read<int32_t>(r + 4), int(v->y));
        const int rt = std::min<int>(guest_read<int32_t>(r + 8), int(v->x + v->w));
        const int b = std::min<int>(guest_read<int32_t>(r + 12), int(v->y + v->h));
        d3d::clear(t, l, top, rt, b, flags & 1, color, flags & 2, z);
    }
    return D3D_OK;
}
uint32_t Vp3_Clear2(uint32_t self, uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, uint32_t z,
                    uint32_t stencil) {
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(self));
    return clear(v.get(), count, rects, flags, color, std::bit_cast<float>(z));
}
uint32_t Vp3_Clear(uint32_t self, uint32_t count, uint32_t rects, uint32_t flags) {
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(self));
    return clear(v.get(), count, rects, flags, 0, 1.0f);  // background material: black
}

// --- IDirect3DDevice3 ----------------------------------------------------------------

std::shared_ptr<Device3> device(uint32_t self) { return std::dynamic_pointer_cast<Device3>(com_get(self)); }

uint32_t Dev3_GetCaps(uint32_t self, uint32_t hw, uint32_t hel) {
    if (hw) fill_device_desc(hw, true);
    if (hel) fill_device_desc(hel, true);
    return D3D_OK;
}
uint32_t Dev3_GetStats(uint32_t self, uint32_t stats) { return D3D_OK; }

uint32_t Dev3_AddViewport(uint32_t self, uint32_t vp) {
    auto d = device(self);
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(vp));
    if (!d || !v) return DDERR_INVALIDPARAMS;
    v->device = d.get();
    com_addref(vp);
    d->viewports.push_back(v);
    return D3D_OK;
}
uint32_t Dev3_DeleteViewport(uint32_t self, uint32_t vp) {
    auto d = device(self);
    auto v = std::dynamic_pointer_cast<Viewport3>(com_get(vp));
    if (!d || !v) return DDERR_INVALIDPARAMS;
    std::erase(d->viewports, v);
    if (d->current == v) d->current.reset();
    v->device = nullptr;
    com_release(vp);
    return D3D_OK;
}
uint32_t Dev3_SetCurrentViewport(uint32_t self, uint32_t vp) {
    auto d = device(self);
    if (!d) return DDERR_INVALIDOBJECT;
    d->current = std::dynamic_pointer_cast<Viewport3>(com_get(vp));
    return D3D_OK;
}
uint32_t Dev3_GetCurrentViewport(uint32_t self, Out<uint32_t> out) {
    auto d = device(self);
    if (!d || !d->current) return out.set(0), DDERR_INVALIDPARAMS;
    com_addref(d->current->guest);
    out.set(d->current->guest);
    return D3D_OK;
}

// Texture formats (DDPIXELFORMAT): 16-bit 565, 1555, 4444; 32-bit 8888.
uint32_t Dev3_EnumTextureFormats(uint32_t self, uint32_t callback, uint32_t context) {
    static const uint32_t pf = scratch_alloc(32);
    static const uint32_t kFormats[][6] = {{0x40, 16, 0xF800, 0x07E0, 0x001F, 0},
                                           {0x41, 16, 0x7C00, 0x03E0, 0x001F, 0x8000},
                                           {0x41, 16, 0x0F00, 0x00F0, 0x000F, 0xF000},
                                           {0x41, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000}};
    for (auto& f : kFormats) {
        std::memset(guest_ptr(pf), 0, 32);
        guest_write<uint32_t>(pf, 32);
        guest_write<uint32_t>(pf + 4, f[0]);
        for (int i = 1; i < 6; ++i) guest_write<uint32_t>(pf + 8 + 4 * uint32_t(i), f[i]);
        if (cpu_call(callback, {pf, context}) == 0) break;
    }
    return D3D_OK;
}

uint32_t Dev3_BeginScene(uint32_t self) {
    if (auto d = device(self)) d->in_scene = true;
    return D3D_OK;
}
uint32_t Dev3_EndScene(uint32_t self) {
    if (auto d = device(self)) d->in_scene = false;
    return D3D_OK;
}
uint32_t Dev3_GetDirect3D(uint32_t self, Out<uint32_t> out) {
    auto d = device(self);
    if (!d) return DDERR_INVALIDOBJECT;
    com_addref(d->d3d);
    out.set(d->d3d);
    return D3D_OK;
}
// The render target as IDirectDrawSurface4, with a reference (Wine:
// d3d_device3_GetRenderTarget).
uint32_t Dev3_GetRenderTarget(uint32_t self, Out<uint32_t> out) {
    auto d = device(self);
    if (!d || !d->target) return out.set(0), DDERR_INVALIDOBJECT;
    out.set(com_alias(d->target, vt_surface4()));
    return D3D_OK;
}
uint32_t Dev3_SetRenderTarget(uint32_t self, uint32_t surface, uint32_t flags) {
    auto d = device(self);
    auto s = std::dynamic_pointer_cast<Surface>(com_get(surface));
    if (!d || !s) return DDERR_INVALIDPARAMS;
    d3d_finish();
    d->target = s;
    d->rs[d3d::RS_ZENABLE] = s->zbuffer ? 1 : 0;
    return D3D_OK;
}

uint32_t Dev3_GetRenderState(uint32_t self, uint32_t state, Out<uint32_t> value) {
    auto d = device(self);
    if (!d || state >= d3d::kRenderStates) return DDERR_INVALIDPARAMS;
    value.set(d->rs[state]);
    return D3D_OK;
}
uint32_t Dev3_SetRenderState(uint32_t self, uint32_t state, uint32_t value) {
    auto d = device(self);
    if (!d || state >= d3d::kRenderStates) return DDERR_INVALIDPARAMS;
    d->rs[state] = value;
    switch (state) {
    case 1: {  // TEXTUREHANDLE (legacy): a handle from GetHandle
        auto s = value ? std::dynamic_pointer_cast<Surface>(com_get(value)) : nullptr;
        d->tex[0] = s;
        break;
    }
    case 3:  // TEXTUREADDRESS (legacy): both of stage 0's
        d->tss[d3d::TSS_ADDRESSU] = d->tss[d3d::TSS_ADDRESSV] = value;
        break;
    case 21:  // TEXTUREMAPBLEND (legacy)
        log_once("TEXTUREMAPBLEND " + std::to_string(value) + ": not supported");
        break;
    default: break;
    }
    return D3D_OK;
}
uint32_t Dev3_GetLightState(uint32_t self, uint32_t state, Out<uint32_t> value) {
    value.set(0);
    return D3D_OK;
}
uint32_t Dev3_SetLightState(uint32_t self, uint32_t state, uint32_t value) { return D3D_OK; }
uint32_t Dev3_SetTransform(uint32_t self, uint32_t type, uint32_t matrix) { return D3D_OK; }
uint32_t Dev3_GetTransform(uint32_t self, uint32_t type, uint32_t matrix) { return D3D_OK; }
uint32_t Dev3_MultiplyTransform(uint32_t self, uint32_t type, uint32_t matrix) { return D3D_OK; }
uint32_t Dev3_SetClipStatus(uint32_t self, uint32_t status) { return D3D_OK; }
uint32_t Dev3_GetClipStatus(uint32_t self, uint32_t status) {
    if (status) std::memset(guest_ptr(status), 0, 32);
    return D3D_OK;
}

uint32_t Dev3_GetTexture(uint32_t self, uint32_t stage, Out<uint32_t> out) {
    auto d = device(self);
    if (!d || stage >= d3d::kStages) return out.set(0), DDERR_INVALIDPARAMS;
    out.set(d->tex[stage] ? com_alias(d->tex[stage], vt_texture2()) : 0);
    return D3D_OK;
}
// The texture is an IDirect3DTexture2 of a surface (Wine: d3d_device3_SetTexture).
uint32_t Dev3_SetTexture(uint32_t self, uint32_t stage, uint32_t texture) {
    auto d = device(self);
    if (!d || stage >= d3d::kStages) return DDERR_INVALIDPARAMS;
    d->tex[stage] = texture ? std::dynamic_pointer_cast<Surface>(com_get(texture)) : nullptr;
    return D3D_OK;
}
uint32_t Dev3_GetTextureStageState(uint32_t self, uint32_t stage, uint32_t type, Out<uint32_t> value) {
    auto d = device(self);
    if (!d || stage >= d3d::kStages || type >= d3d::kStageStates) return DDERR_INVALIDPARAMS;
    value.set(d->tss[stage * d3d::kStageStates + type]);
    return D3D_OK;
}
uint32_t Dev3_SetTextureStageState(uint32_t self, uint32_t stage, uint32_t type, uint32_t value) {
    auto d = device(self);
    if (!d || stage >= d3d::kStages || type >= d3d::kStageStates) return DDERR_INVALIDPARAMS;
    uint32_t* t = d->tss + stage * d3d::kStageStates;
    t[type] = value;
    if (type == d3d::TSS_ADDRESS) t[d3d::TSS_ADDRESSU] = t[d3d::TSS_ADDRESSV] = value;
    return D3D_OK;
}
uint32_t Dev3_ValidateDevice(uint32_t self, Out<uint32_t> passes) {
    passes.set(1);
    return D3D_OK;
}

// --- drawing -------------------------------------------------------------------------

// The vertex layout of a flexible vertex format: pre-transformed positions
// (D3DFVF_XYZRHW) only; the device does no transforms or lighting.
struct Layout {
    bool ok = false;
    int stride = 0, diffuse = -1, specular = -1, tex = 0, texcount = 0;
};
Layout layout(uint32_t fvf) {
    Layout l;
    if ((fvf & 0xE) != 0x4) return l;  // XYZRHW
    int off = 16;
    if (fvf & 0x10) off += 12;  // normal
    if (fvf & 0x20) off += 4;   // reserved
    if (fvf & 0x40) l.diffuse = off, off += 4;
    if (fvf & 0x80) l.specular = off, off += 4;
    l.texcount = int((fvf >> 8) & 0xF);
    l.tex = off;
    l.stride = off + 8 * l.texcount;
    l.ok = true;
    return l;
}

d3d::Vertex read_vertex(uint32_t base, const Layout& l, uint32_t i) {
    const uint32_t p = base + uint32_t(l.stride) * i;
    d3d::Vertex v{};
    v.x = std::bit_cast<float>(guest_read<uint32_t>(p));
    v.y = std::bit_cast<float>(guest_read<uint32_t>(p + 4));
    v.z = std::bit_cast<float>(guest_read<uint32_t>(p + 8));
    v.rhw = std::bit_cast<float>(guest_read<uint32_t>(p + 12));
    v.diffuse = l.diffuse >= 0 ? guest_read<uint32_t>(p + uint32_t(l.diffuse)) : 0xFFFFFFFF;
    v.specular = l.specular >= 0 ? guest_read<uint32_t>(p + uint32_t(l.specular)) : 0;
    for (int t = 0; t < 2 && t < l.texcount; ++t) {
        v.u[t] = std::bit_cast<float>(guest_read<uint32_t>(p + uint32_t(l.tex + 8 * t)));
        v.v[t] = std::bit_cast<float>(guest_read<uint32_t>(p + uint32_t(l.tex + 8 * t + 4)));
    }
    if (l.texcount == 1) v.u[1] = v.u[0], v.v[1] = v.v[0];
    return v;
}

// --- the render thread ------------------------------------------------------------------
//
// A draw call reads its vertices and copies the device's state into a
// command and returns; one thread draws the commands in order, while the
// DLL's emulated code goes on to the next. Whatever reads or writes the
// pixels otherwise waits for it first (d3d_finish: Lock, Blt, BltFast,
// Flip, showing the primary surface, freeing a surface, Clear, a new
// render target). Textures go along as shared buffers, so a texture
// written or released meanwhile does not change a queued draw.
// DF_D3D_SYNC=1: drawn in the call instead.
struct DrawCmd {
    d3d::Target target;
    d3d::State state;
    std::shared_ptr<std::vector<uint32_t>> tex[d3d::kStages];
    d3d::Primitive type = d3d::Primitive::Triangles;
    std::vector<d3d::Vertex> verts;

    void run() const { d3d::draw(target, state, type, verts.data(), verts.size()); }
};

class Renderer;
std::atomic<Renderer*> g_renderer{nullptr};  // made at the first draw

class Renderer {
public:
    static Renderer& get() {
        static Renderer r;
        g_renderer.store(&r, std::memory_order_release);
        return r;
    }
    bool async() const { return async_; }

    // A command to fill in: reused, so its buffers keep their size.
    std::unique_ptr<DrawCmd> take() {
        std::lock_guard lock(m_);
        if (pool_.empty()) return std::make_unique<DrawCmd>();
        auto c = std::move(pool_.back());
        pool_.pop_back();
        return c;
    }
    void submit(std::unique_ptr<DrawCmd> c) {
        bool wake;
        {
            std::lock_guard lock(m_);
            queue_.push_back(std::move(c));
            pending_.fetch_add(1, std::memory_order_release);
            wake = sleeping_;
        }
        if (wake) work_.notify_one();
    }
    void finish() {
        if (pending_.load(std::memory_order_acquire) == 0) return;
        std::unique_lock lock(m_);
        idle_.wait(lock, [&] { return pending_.load(std::memory_order_acquire) == 0; });
    }

private:
    Renderer() {
        const char* e = std::getenv("DF_D3D_SYNC");
        async_ = !(e && *e && *e != '0');
        spin_us_ = d3d::usable_cpus() > 4 ? 10 : 0;
        if (async_) thread_ = std::thread([this] { loop(); });
    }
    ~Renderer() {
        g_renderer.store(nullptr);
        if (!async_) return;
        {
            std::lock_guard lock(m_);
            quit_ = true;
        }
        work_.notify_one();
        thread_.join();
    }
    void loop() {
        for (;;) {
            std::unique_ptr<DrawCmd> c;
            {
                std::unique_lock lock(m_);
                if (queue_.empty()) {
                    // The next draw is usually a few microseconds away:
                    // look again for 10 us before sleeping (waking the
                    // thread costs more: uncapped 157 frames/s against
                    // 142 without, 16 CPUs). Not with 4 CPUs or fewer:
                    // there it saved no time, only took ~5% more CPU.
                    lock.unlock();
                    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(spin_us_);
                    while (pending_.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < until)
#if defined(__x86_64__) || defined(__i386__)
                        __builtin_ia32_pause();
#else
                        std::this_thread::yield();
#endif
                    lock.lock();
                    sleeping_ = true;
                    work_.wait(lock, [&] { return quit_ || !queue_.empty(); });
                    sleeping_ = false;
                    if (quit_ && queue_.empty()) return;
                }
                c = std::move(queue_.front());
                queue_.pop_front();
            }
            c->run();
            for (auto& t : c->tex) t.reset();  // let go of the textures now
            c->verts.clear();
            std::lock_guard lock(m_);
            pool_.push_back(std::move(c));
            if (pending_.fetch_sub(1, std::memory_order_acq_rel) == 1) idle_.notify_all();
        }
    }

    bool async_ = false;
    int spin_us_ = 10;
    std::mutex m_;
    std::condition_variable work_, idle_;
    std::deque<std::unique_ptr<DrawCmd>> queue_;
    std::vector<std::unique_ptr<DrawCmd>> pool_;
    std::atomic<int> pending_{0};
    bool sleeping_ = false, quit_ = false;
    std::thread thread_;
};

// The device's state for a draw: its render and stage states, the
// viewport rectangle, the textures.
void prepare(Device3& d, DrawCmd& c) {
    d3d::State& s = c.state;
    std::memcpy(s.rs, d.rs, sizeof s.rs);
    std::memcpy(s.tss, d.tss, sizeof s.tss);
    // The DLL asks for bilinear filtering on every texture (no mipmaps:
    // MIPFILTER stays NONE). Sharp by default, as the software renderer
    // looks (user, 2026-12-13); --smooth-textures keeps the DLL's choice.
    if (!settings().smooth_textures)
        for (auto& st : s.tss) st[d3d::TSS_MAGFILTER] = st[d3d::TSS_MINFILTER] = 1;
    s.clip_l = 0, s.clip_t = 0, s.clip_r = d.target->w, s.clip_b = d.target->h;
    if (d.current) {
        s.clip_l = std::max<int>(0, int(d.current->x));
        s.clip_t = std::max<int>(0, int(d.current->y));
        s.clip_r = std::min<int>(d.target->w, int(d.current->x + d.current->w));
        s.clip_b = std::min<int>(d.target->h, int(d.current->y + d.current->h));
    }
    for (int st = 0; st < d3d::kStages; ++st) {
        s.tex[st] = {};
        c.tex[st].reset();
        if (s.tss[st][d3d::TSS_COLOROP] == 1) break;  // DISABLE: this and the stages after
        if (Surface* t = d.tex[st].get()) {
            convert_texture(*t);
            c.tex[st] = t->argb;
            s.tex[st] = {t->argb->data(), t->w, t->h};
        }
    }
    c.target = target_of(d);
}

// The primitives of a type (1 points, 2 line list, 3 line strip, 4
// triangle list, 5 strip, 6 fan) from vertex index(k): as points, line
// pairs or triangles.
template <typename Index>
uint32_t draw(Device3& d, uint32_t type, uint32_t count, Index index, uint32_t verts, const Layout& l) {
    if (type < 1 || type > 6) return D3DERR_INVALIDPRIMITIVETYPE;
    Renderer& r = Renderer::get();
    std::unique_ptr<DrawCmd> c = r.take();
    prepare(d, *c);
    std::vector<d3d::Vertex>& out = c->verts;
    auto v = [&](uint32_t k) { out.push_back(read_vertex(verts, l, index(k))); };
    switch (type) {
    case 1:
        c->type = d3d::Primitive::Points;
        for (uint32_t i = 0; i < count; ++i) v(i);
        break;
    case 2:
        c->type = d3d::Primitive::Lines;
        for (uint32_t i = 0; i + 1 < count; i += 2) v(i), v(i + 1);
        break;
    case 3:
        c->type = d3d::Primitive::Lines;
        for (uint32_t i = 0; i + 1 < count; ++i) v(i), v(i + 1);
        break;
    case 4:
        c->type = d3d::Primitive::Triangles;
        for (uint32_t i = 0; i + 2 < count; i += 3) v(i), v(i + 1), v(i + 2);
        break;
    case 5:  // strip: every other triangle turned back to the same winding
        c->type = d3d::Primitive::Triangles;
        for (uint32_t i = 0; i + 2 < count; ++i) (i & 1) ? (v(i + 1), v(i), v(i + 2)) : (v(i), v(i + 1), v(i + 2));
        break;
    default:
        c->type = d3d::Primitive::Triangles;
        for (uint32_t i = 1; i + 1 < count; ++i) v(0), v(i), v(i + 1);
        break;
    }
    if (r.async()) {
        r.submit(std::move(c));
    } else {
        c->run();
        for (auto& t : c->tex) t.reset();
        c->verts.clear();
    }
    return D3D_OK;
}

uint32_t Dev3_DrawPrimitive(uint32_t self, uint32_t type, uint32_t fvf, uint32_t verts, uint32_t count,
                            uint32_t flags) {
    auto d = device(self);
    if (!d || !d->target) return DDERR_INVALIDOBJECT;
    const Layout l = layout(fvf);
    if (!l.ok) {
        log_once("vertex format " + std::to_string(fvf) + ": not supported (not pre-transformed)");
        return D3DERR_INVALIDVERTEXTYPE;
    }
    return draw(*d, type, count, [](uint32_t i) { return i; }, verts, l);
}
uint32_t Dev3_DrawIndexedPrimitive(uint32_t self, uint32_t type, uint32_t fvf, uint32_t verts, uint32_t vcount,
                                   uint32_t indices, uint32_t icount, uint32_t flags) {
    auto d = device(self);
    if (!d || !d->target) return DDERR_INVALIDOBJECT;
    const Layout l = layout(fvf);
    if (!l.ok) {
        log_once("vertex format " + std::to_string(fvf) + ": not supported (not pre-transformed)");
        return D3DERR_INVALIDVERTEXTYPE;
    }
    return draw(*d, type, icount,
                [&](uint32_t i) {
                    const uint32_t k = guest_read<uint16_t>(indices + 2 * i);
                    return k < vcount ? k : 0u;
                },
                verts, l);
}
// Not used by the game: logged once.
uint32_t Dev3_Unsupported6(uint32_t self, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {
    log_once("a strided or vertex-buffer draw call: not supported");
    return DDERR_UNSUPPORTED;
}
uint32_t Dev3_Unsupported8(uint32_t self, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {
    log_once("an indexed strided draw call: not supported");
    return DDERR_UNSUPPORTED;
}
uint32_t Dev3_Begin(uint32_t self, uint32_t, uint32_t, uint32_t) {
    log_once("Begin/Vertex/End: not supported");
    return DDERR_UNSUPPORTED;
}

}  // namespace

void d3d_finish() {
    if (Renderer* r = g_renderer.load(std::memory_order_acquire)) r->finish();
}

uint32_t d3d_direct3d3(const std::shared_ptr<ComObject>& draw) { return com_alias(draw, vt_d3d3()); }
uint32_t d3d_texture2(const std::shared_ptr<ComObject>& surface) { return com_alias(surface, vt_texture2()); }

#define D3D(IFACE, NAME, FN)                                                                   \
    static const Registrar df_d3d_##IFACE##_##NAME{"DDRAW.DLL", #IFACE "::" #NAME, Wrap<&FN>::kArgs, \
                                                   &Wrap<&FN>::call}
#define D3D_UNKNOWN(IFACE)                                 \
    D3D(IFACE, QueryInterface, d3d_QueryInterface);        \
    D3D(IFACE, AddRef, d3d_AddRef);                        \
    D3D(IFACE, Release, d3d_Release)

D3D_UNKNOWN(IDirect3D3);
D3D_UNKNOWN(IDirect3DDevice3);
D3D_UNKNOWN(IDirect3DViewport3);
D3D_UNKNOWN(IDirect3DTexture2);

D3D(IDirect3D3, EnumDevices, D3D3_EnumDevices);
D3D(IDirect3D3, FindDevice, D3D3_FindDevice);
D3D(IDirect3D3, EnumZBufferFormats, D3D3_EnumZBufferFormats);
D3D(IDirect3D3, CreateDevice, D3D3_CreateDevice);
D3D(IDirect3D3, CreateViewport, D3D3_CreateViewport);
D3D(IDirect3D3, CreateLight, D3D3_CreateLight);
D3D(IDirect3D3, CreateMaterial, D3D3_CreateMaterial);
D3D(IDirect3D3, CreateVertexBuffer, D3D3_CreateVertexBuffer);
D3D(IDirect3D3, EvictManagedTextures, D3D3_EvictManagedTextures);

D3D(IDirect3DTexture2, GetHandle, Tex2_GetHandle);
D3D(IDirect3DTexture2, PaletteChanged, Tex2_PaletteChanged);
D3D(IDirect3DTexture2, Load, Tex2_Load);

D3D(IDirect3DViewport3, SetViewport, Vp3_SetViewport);
D3D(IDirect3DViewport3, SetViewport2, Vp3_SetViewport2);
D3D(IDirect3DViewport3, GetViewport2, Vp3_GetViewport2);
D3D(IDirect3DViewport3, Clear, Vp3_Clear);
D3D(IDirect3DViewport3, Clear2, Vp3_Clear2);

D3D(IDirect3DDevice3, GetCaps, Dev3_GetCaps);
D3D(IDirect3DDevice3, GetStats, Dev3_GetStats);
D3D(IDirect3DDevice3, AddViewport, Dev3_AddViewport);
D3D(IDirect3DDevice3, DeleteViewport, Dev3_DeleteViewport);
D3D(IDirect3DDevice3, EnumTextureFormats, Dev3_EnumTextureFormats);
D3D(IDirect3DDevice3, BeginScene, Dev3_BeginScene);
D3D(IDirect3DDevice3, EndScene, Dev3_EndScene);
D3D(IDirect3DDevice3, GetDirect3D, Dev3_GetDirect3D);
D3D(IDirect3DDevice3, SetCurrentViewport, Dev3_SetCurrentViewport);
D3D(IDirect3DDevice3, GetCurrentViewport, Dev3_GetCurrentViewport);
D3D(IDirect3DDevice3, SetRenderTarget, Dev3_SetRenderTarget);
D3D(IDirect3DDevice3, GetRenderTarget, Dev3_GetRenderTarget);
D3D(IDirect3DDevice3, Begin, Dev3_Begin);
D3D(IDirect3DDevice3, GetRenderState, Dev3_GetRenderState);
D3D(IDirect3DDevice3, SetRenderState, Dev3_SetRenderState);
D3D(IDirect3DDevice3, GetLightState, Dev3_GetLightState);
D3D(IDirect3DDevice3, SetLightState, Dev3_SetLightState);
D3D(IDirect3DDevice3, SetTransform, Dev3_SetTransform);
D3D(IDirect3DDevice3, GetTransform, Dev3_GetTransform);
D3D(IDirect3DDevice3, MultiplyTransform, Dev3_MultiplyTransform);
D3D(IDirect3DDevice3, DrawPrimitive, Dev3_DrawPrimitive);
D3D(IDirect3DDevice3, DrawIndexedPrimitive, Dev3_DrawIndexedPrimitive);
D3D(IDirect3DDevice3, SetClipStatus, Dev3_SetClipStatus);
D3D(IDirect3DDevice3, GetClipStatus, Dev3_GetClipStatus);
D3D(IDirect3DDevice3, DrawPrimitiveStrided, Dev3_Unsupported6);
D3D(IDirect3DDevice3, DrawIndexedPrimitiveStrided, Dev3_Unsupported8);
D3D(IDirect3DDevice3, DrawPrimitiveVB, Dev3_Unsupported6);
D3D(IDirect3DDevice3, DrawIndexedPrimitiveVB, Dev3_Unsupported6);
D3D(IDirect3DDevice3, GetTexture, Dev3_GetTexture);
D3D(IDirect3DDevice3, SetTexture, Dev3_SetTexture);
D3D(IDirect3DDevice3, GetTextureStageState, Dev3_GetTextureStageState);
D3D(IDirect3DDevice3, SetTextureStageState, Dev3_SetTextureStageState);
D3D(IDirect3DDevice3, ValidateDevice, Dev3_ValidateDevice);

}  // namespace df::win32
