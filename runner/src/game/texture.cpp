// SPDX-License-Identifier: GPL-2.0-or-later
// FUN_00491012 (hand-written MMX in `_text`, called from 0x471bca): fills a
// row of 8-byte colours by sampling a byte texture along a stepped
// position, through a 256-entry colour ramp. A quarter of a mission's time
// once the terrain rays were native (2026-12-10 profile).
//
// P (__cdecl, one argument; keeps EBX, ESI, EDI, EBP):
//   +0x00 texture (bytes)   +0x08 output (8 bytes per pixel)
//   +0x0c ramp (256 x 8 bytes)   +0x10/+0x14 the ramp's two end colours
//   +0x18/+0x1c start position, +0x20/+0x24 step (16.16; the second pixel
//   of each pair starts one step on, both advance two steps)
//   +0x28 texture row shift   +0x2c pixel count (two per loop)
// The ramp is rebuilt only when the colours differ from the last ones
// (kept at 0x49100a/0x49100e, in the code section).
//
// Follows the original instruction by instruction; the state left behind
// (registers, MMX, x87 tags: no emms) is the original's.
#include "mmx.h"
#include "native.h"

namespace df::game {

namespace {

using namespace mmx;

constexpr uint32_t V230 = 0x490230, V234 = 0x490234, V238 = 0x490238, V23c = 0x49023c, Vdc = 0x4902dc,
                   Vcol0 = 0x49100a, Vcol1 = 0x49100e, kShiftImm = 0x491166;
const CodeData kVars(0x49100a, 0x491012);  // 0x490230.. is declared by terrain.cpp

// Four 16-bit lanes.
inline uint16_t w(uint64_t v, int i) { return uint16_t(v >> (16 * i)); }
inline uint64_t mkw(const uint16_t (&x)[4]) {
    return uint64_t(x[0]) | uint64_t(x[1]) << 16 | uint64_t(x[2]) << 32 | uint64_t(x[3]) << 48;
}
template <typename F>
inline uint64_t each(uint64_t a, uint64_t b, F f) {
    uint16_t x[4];
    for (int i = 0; i < 4; ++i) x[i] = uint16_t(f(w(a, i), w(b, i)));
    return mkw(x);
}
inline uint64_t punpcklbw0(uint32_t v) {  // punpcklbw with a zero register
    const uint16_t x[4] = {uint16_t(v & 0xff), uint16_t(v >> 8 & 0xff), uint16_t(v >> 16 & 0xff), uint16_t(v >> 24)};
    return mkw(x);
}
inline uint64_t psllw(uint64_t a, int n) { return each(a, 0, [n](uint16_t x, uint16_t) { return x << n; }); }
inline uint64_t psrlw(uint64_t a, int n) { return each(a, 0, [n](uint16_t x, uint16_t) { return x >> n; }); }
inline uint64_t psraw(uint64_t a, int n) {
    return each(a, 0, [n](uint16_t x, uint16_t) { return uint16_t(int16_t(x) >> n); });
}
inline uint64_t paddw(uint64_t a, uint64_t b) { return each(a, b, [](uint16_t x, uint16_t y) { return x + y; }); }
inline uint64_t psubw(uint64_t a, uint64_t b) { return each(a, b, [](uint16_t x, uint16_t y) { return x - y; }); }
// packuswb mm, mm (the same register twice): signed words to unsigned
// saturated bytes, the four in both halves.
inline uint64_t packuswb_self(uint64_t a) {
    uint64_t r = 0;
    for (int i = 0; i < 4; ++i) {
        const int16_t s = int16_t(w(a, i));
        const uint64_t b = s < 0 ? 0 : s > 255 ? 255 : uint64_t(s);
        r |= b << (8 * i) | b << (8 * (i + 4));
    }
    return r;
}

DF_NATIVE(0x491012, texture_row) {
    const uint32_t P = stack_arg(r, 0);
    uint32_t eax, ebx, ecx, edx = P, esi, edi;
    uint64_t m[8];
    {
        const FpuState f = cpu_fpu_read();
        for (int i = 0; i < 8; ++i) m[i] = f.mm[i];
    }
    // The ramp (0x49101a..0x4910a4).
    eax = rd(Vcol0);
    ebx = rd(edx + 0x10);
    bool rebuild = eax != ebx;
    if (!rebuild) {
        eax = rd(Vcol1);
        ebx = rd(edx + 0x14);
        rebuild = eax != ebx;
    }
    if (rebuild) {
        ecx = 0x100;
        edi = rd(edx + 0xc);
        eax = rd(edx + 0x10);
        ebx = rd(edx + 0x14);
        wr(Vcol0, eax);
        wr(Vcol1, ebx);
        m[0] = punpcklbw0(eax);
        m[1] = punpcklbw0(ebx);
        m[2] = 0;
        m[0] = psllw(m[0], 7);
        m[1] = psllw(m[1], 7);
        m[1] = psubw(m[1], m[0]);
        m[1] = psraw(m[1], 8);
        m[2] = m[1];
        m[3] = m[1];
        m[1] = m[0];
        m[1] = paddw(m[1], m[2]);
        m[2] = psllw(m[2], 1);
        m[3] = psllw(m[3], 1);
        do {
            m[4] = m[0];
            m[5] = m[1];
            m[4] = psrlw(m[4], 7);
            m[5] = psrlw(m[5], 7);
            m[4] = packuswb_self(m[4]);
            m[5] = packuswb_self(m[5]);
            wr64(edi, m[4]);
            wr64(edi + 8, m[5]);
            m[0] = paddw(m[0], m[2]);
            m[1] = paddw(m[1], m[3]);
            edi += 0x10;
            ecx -= 2;
        } while (ecx != 0);
    }
    // Positions, steps and the row mask (0x4910a6..0x491141).
    eax = rd(edx + 0x18);
    ebx = rd(edx + 0x20);
    wr(V230, eax);
    eax += ebx;
    wr(V234, eax);
    ebx <<= 1;
    wr(V238, ebx);
    wr(V23c, ebx);
    m[0] = rd64(V230);
    m[1] = rd64(V238);
    eax = rd(edx + 0x1c);
    ebx = rd(edx + 0x24);
    wr(V230, eax);
    eax += ebx;
    wr(V234, eax);
    ebx <<= 1;
    wr(V238, ebx);
    wr(V23c, ebx);
    m[2] = rd64(V230);
    m[3] = rd64(V238);
    eax = 0xffff;
    ebx = rd(edx + 0x28);
    ecx = 0x10 - ebx;
    eax = uint32_t(int32_t(eax) >> (ecx & 31));
    eax <<= 0x10;
    wr(V230, eax);
    wr(V234, eax);
    m[6] = rd64(V230);
    m[7] = rd64(V230);
    ebx = rd(edx + 0x28);
    eax = rd(Vdc);
    if (eax != ebx) {
        eax = 0x10 - ebx;
        guest_write<uint8_t>(kShiftImm, uint8_t(eax));  // the original patches its psrad
    }
    const uint8_t shift = guest_read<uint8_t>(kShiftImm);
    ecx = rd(edx + 0x2c);
    ecx = uint32_t(int32_t(ecx) >> 1);
    esi = rd(edx);
    edi = rd(edx + 8);
    edx = rd(edx + 0xc);
    // The row (0x491153..0x49119a), two pixels per pass.
    Lanes m0 = m[0], m1 = m[1], m2 = m[2], m3 = m[3], m4 = m[4], m5 = m[5];
    const Lanes m6 = m[6], m7 = m[7];
    for (;;) {
        m5 = m2;
        m4 = m0;
        m4 = pand(m4, m6);
        m5 = pand(m5, m7);
        m4 = psrad(m4, 0x10);
        m5 = psrad(m5, shift);
        m4 = paddd(m4, m5);
        m0 = paddd(m0, m1);
        eax = lo(m4);
        m2 = paddd(m2, m3);
        m4 = psrlq(m4, 0x20);
        eax = guest_read<uint8_t>(eax + esi);
        ebx = lo(m4);
        m4 = rd64(edx + eax * 8);
        ebx = guest_read<uint8_t>(ebx + esi);
        wr64(edi, m4);
        edi += 8;
        m5 = rd64(edx + ebx * 8);
        if (--ecx == 0) break;
        wr64(edi, m5);
        edi += 8;
        if (--ecx == 0) break;
    }
    FpuState f = cpu_fpu_read();
    const Lanes out[8] = {m0, m1, m2, m3, m4, m5, m6, m7};
    for (int i = 0; i < 8; ++i) f.mm[i] = out[i].q();
    f.fpsw &= ~0x3800;  // MMX instructions set the stack top to 0
    f.fptag = 0;        // and mark every register valid (no emms here)
    cpu_fpu_write(f);
    r.eax = eax;
    r.ecx = ecx;
    r.edx = edx;
    ret_near(r);
}

}  // namespace

}  // namespace df::game
