// SPDX-License-Identifier: GPL-2.0-or-later
// The voxel terrain ray caster of Df2.exe (hand-written MMX assembly in the
// `_text` section): FUN_004902fe, about half of a mission's time when
// emulated (2026-12-10 profile), with its coarse skip-ahead FUN_00490e8d and
// set-up FUN_00490e06.
//
// FUN_004902fe(P) (__cdecl, one argument; keeps EBX, ESI, EDI, EBP) walks
// P+0x48 ray records of 0x38 bytes from P+0x44. Each ray steps across the
// height map (tiles found through a table at P+0x0c: 8 bytes per entry,
// low word the tile's tag, then its height pointer) and, while it is below
// the terrain, writes two 8-byte values per screen row into the buffers at
// P+0x14 and P+0x18 (row index `edi`, counting down by P+0x28 to P+0x2c).
// A tile not in the table is fetched by the game's FUN_00471c00(P+0, x, y).
// What a ray reached is stored back in its record for the next call.
//
// The original writes P's values into its own instructions on every call,
// and keeps its working variables in its code page (0x490230..0x4902f3),
// writing one of them at every step: in the emulator each call
// retranslated the loop and every step took the slow path for writes to
// translated code. Here the constants are locals and the variables are
// written once, with the values the original leaves (DF_VERIFY compares
// them: CodeData below). The immediates the original patches are not
// written: only its own code reads them (dead once this is in place), and
// the sibling renderers at 0x490729 and 0x490a79, which share 0x490e8d and
// patch 0x4909a1 / 0x490d2e, call the set-up 0x490e06 themselves first.
//
// The code follows the original instruction by instruction: registers are
// variables of the same names, memory accesses are the same accesses, and
// the state left behind (registers, MMX, x87 tags) is the original's.
#include "../log.h"
#include "mmx.h"
#include "native.h"

namespace df::game {

namespace {

using namespace mmx;

// Working variables (code section, 0x490230..).
constexpr uint32_t V230 = 0x490230, V234 = 0x490234, V238 = 0x490238, V23c = 0x49023c, V240 = 0x490240,
                   V244 = 0x490244, V248 = 0x490248, V24c = 0x49024c, V250 = 0x490250, Vc8 = 0x4902c8,
                   Vcc = 0x4902cc, Vd0 = 0x4902d0, Vd4 = 0x4902d4, Vd8 = 0x4902d8, Ve0 = 0x4902e0,
                   Ve4 = 0x4902e4, Ve8 = 0x4902e8, Vf0 = 0x4902f0;
const CodeData kVars(0x490230, 0x4902f4);

constexpr uint32_t kFetchTile = 0x471c00;

inline uint32_t shl32(uint32_t v, uint8_t n) { return v << (n & 31); }
inline uint32_t sar32(uint32_t v, uint8_t n) { return uint32_t(int32_t(v) >> (n & 31)); }
// imul r32 / shrd eax, edx, 16: bits 16..47 of the signed product.
inline uint32_t mul_shr16(uint32_t a, uint32_t b) { return uint32_t(uint64_t(int64_t(int32_t(a)) * int32_t(b)) >> 16); }

// The constants the original patches into its instructions (from P).
struct Consts {
    uint32_t p0, step_ebp, step_ebx, tiles, rows_step, zbuf, row_end, cbuf, slope;
    uint8_t sa, sb, sc, sd;
    // FUN_00490e06's, for the skip-ahead.
    uint8_t c1, e_b2, e_b6, e_ba;
    uint32_t k_ea0, k_ebd, cmap, k64c;
};

// The MMX registers in XMM registers (mmx.h, Xmm): as pairs of 32-bit lanes
// the state did not fit the host's registers and every shift checked its
// count (about 15% of the tiled caster's time, 25% of the flat one's).
struct State {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    Xmm m0, m1, m2, m3, m4, m5, m6, m7;
};

// FUN_00490e8d: while the ray is above the coarse height map (P+0x34,
// words, << 13) and before its distance limit [0x4902f0], step 1 << c1
// times as far; then one such step back. EDX, ESI, EDI are kept.
[[gnu::always_inline]] inline void skip_ahead(State& s, const Consts& k, uint32_t vf0) {
    s.m1 = pslld(s.m1, k.c1);
    s.eax = shl32(s.eax, k.c1);
    s.m3 = pslld(s.m3, k.c1);
    uint32_t esi, edx;
    for (;;) {
        s.m0 = paddd(s.m0, s.m1);
        s.ebp += k.k_ea0;
        s.m4 = s.m0;
        s.ecx += s.eax;
        s.m2 = paddd(s.m2, s.m3);
        s.m5 = s.m0;
        s.m4 = psrld(s.m4, k.e_b2);
        s.m5 = psrlq(s.m5, k.e_b6);
        s.m5 = pslld(s.m5, k.e_ba);
        s.ebx += k.k_ebd;
        s.m4 = paddd(s.m4, s.m5);
        esi = lo(s.m4);
        edx = uint32_t(guest_read<uint16_t>(esi * 2 + k.cmap)) << 13;
        if (!(int32_t(s.ecx) > int32_t(edx))) break;
        esi = vf0;
        if (s.ebp > esi) break;
    }
    s.ebp -= k.k_ea0;  // K_ee6 == K_ea0
    s.m0 = psubd(s.m0, s.m1);
    s.ecx -= s.eax;
    s.m2 = psubd(s.m2, s.m3);
    s.ebx -= k.k_ebd;  // K_ef4 == K_ebd
    s.m1 = psrad(s.m1, k.c1);
    s.eax = sar32(s.eax, k.c1);
    s.m3 = psrad(s.m3, k.c1);
}

// The tile fetch as the original makes it: push eax, ebx, ecx; MM0..MM7 to
// 0x490250..; [0x490230] = MM0; push MM0's high, low and P+0; call; add esp,
// 0xc; pop ecx, ebx, eax; MM0..MM7 from 0x490250... The callee sees the
// registers and MMX state the original has there.
[[gnu::noinline]] void fetch_tile(const Regs& r, State& s, const Consts& k) {
    const Xmm mm[8] = {s.m0, s.m1, s.m2, s.m3, s.m4, s.m5, s.m6, s.m7};
    for (int i = 0; i < 8; ++i) wr64(V250 + 8 * i, mm[i]);
    wr64(V230, s.m0);
    const uint32_t x = rd(V230), y = rd(V234);
    FpuState f = cpu_fpu_read();
    for (int i = 0; i < 8; ++i) f.mm[i] = mm[i].q();
    f.fpsw &= ~0x3800;
    f.fptag = 0;  // after MMX instructions: all valid
    cpu_fpu_write(f);
    Regs at = r;
    at.eax = x;
    at.ebx = y;
    at.ecx = k.p0;
    at.edx = s.edx;
    at.esi = s.esi;
    at.edi = s.edi;
    at.ebp = s.ebp;
    at.esp = r.esp - 4 * 4 - 3 * 4;  // the four saved registers, then eax, ebx, ecx
    const Regs after = call_function(at, kFetchTile, {k.p0, x, y}, 0);
    s.edx = after.edx;
    s.esi = after.esi;
    s.edi = after.edi;
    s.ebp = after.ebp;
    // eax, ebx, ecx: popped back.
    s.m0 = rd64(V250), s.m1 = rd64(V250 + 8), s.m2 = rd64(V250 + 16), s.m3 = rd64(V250 + 24);
    s.m4 = rd64(V250 + 32), s.m5 = rd64(V250 + 40), s.m6 = rd64(V250 + 48), s.m7 = rd64(V250 + 56);
}

DF_NATIVE(0x4902fe, terrain_rays) {
    static bool logged = false;
    if (!logged) {
        logged = true;
        DF_LOG("terrain: first frame's rays cast natively");
    }
    State s{};
    {
        const FpuState f = cpu_fpu_read();  // what the original leaves untouched stays
        s.m0 = f.mm[0], s.m1 = f.mm[1], s.m2 = f.mm[2], s.m3 = f.mm[3];
        s.m4 = f.mm[4], s.m5 = f.mm[5], s.m6 = f.mm[6], s.m7 = f.mm[7];
    }
    s.ecx = r.ecx;
    const uint32_t P = stack_arg(r, 0);

    // Set-up (0x490302..0x4903d6).
    uint32_t vd4 = P, ve8 = 1, vd8 = rd(P + 0x44), ve4 = rd(P + 0x48);
    wr(V248, rd(P + 0x5c));
    wr(V24c, rd(P + 0x60));
    s.m3 = rd64(V248);
    Consts k{};
    k.step_ebx = rd(P + 0x64);   // 0x4904c6, 0x4905cc, 0x4905f5
    k.step_ebp = rd(P + 0x54);   // 0x4904b8, 0x4905fb
    k.tiles = rd(P + 0x0c);      // 0x4904f9, 0x4905a4; +4: 0x4905b0
    k.rows_step = rd(P + 0x28);  // 0x4905e2
    k.zbuf = rd(P + 0x14);       // 0x4905d4
    k.row_end = rd(P + 0x2c);    // 0x490611
    k.cbuf = rd(P + 0x18);       // 0x4905dc
    k.slope = rd(P + 0x58);      // 0x49042d
    k.p0 = rd(P);                // 0x490554
    s.ebx = rd(P);
    s.ecx = rd(P + 4);
    k.sa = uint8_t(0x16 + s.ecx - s.ebx);
    k.sb = uint8_t(0xa - s.ecx + s.ebx);
    k.sc = uint8_t(0x20 - s.ecx);
    s.eax = 0x20 - s.ecx;
    k.sd = uint8_t(s.eax);
    s.edx = P;
    // FUN_00490e06(edx = P).
    {
        const uint32_t sh = rd(P + 0x3c);
        k.c1 = uint8_t(sh);
        const uint8_t cl = uint8_t(sh);
        k.k_ea0 = shl32(rd(P + 0x54), cl);
        k.k_ebd = shl32(rd(P + 0x64), cl);
        s.eax = 0x20 - rd(P + 0x40);
        k.e_b2 = uint8_t(s.eax);
        s.eax += 0x20;
        k.e_b6 = uint8_t(s.eax);
        k.e_ba = uint8_t(rd(P + 0x40));
        k.cmap = rd(P + 0x34);
        s.ecx = shl32(1, cl);
        s.eax = shl32(1, uint8_t(s.ecx));
        k.k64c = s.eax;  // 0x4909a1, 0x49064c, 0x490d2e
    }

    uint32_t vf0 = rd(Vf0), vcc = rd(Vcc), ve0 = rd(Ve0), vd0 = rd(Vd0);
    if (ve4 != 0) {
        for (;;) {
            s.edx = vd8;
            s.eax = rd(s.edx + 8);
            if (s.eax == 0) {
                ve8 = 0;
                s.eax = rd(s.edx + 0x1c);
                bool skip = false;
                if (int32_t(s.eax) > 0x20000000) {
                    s.eax = rd(s.edx + 0x28);
                    if (int32_t(s.eax) >= 0) {
                        wr(s.edx + 8, 1);
                        skip = true;
                    }
                }
                if (!skip) {
                    // One ray (0x490429..0x4906eb).
                    s.eax = rd(s.edx + 0x10);
                    {
                        const int64_t p = int64_t(int32_t(s.eax)) * int32_t(k.slope);
                        s.eax = uint32_t(uint64_t(p) >> 16);
                        s.edx = uint32_t(uint64_t(p) >> 32);
                    }
                    vf0 = s.eax;
                    s.edx = vd8;
                    const uint32_t R = s.edx;
                    wr(V230, rd(R + 0x14));
                    wr(V234, rd(R + 0x18));
                    wr(V238, rd(R + 0x20));
                    wr(V23c, rd(R + 0x24));
                    wr(V240, rd(R + 0x2c));
                    s.ebx = rd(R + 0x30);
                    wr(V244, s.ebx);
                    s.m0 = rd64(V230);
                    s.m1 = rd64(V238);
                    s.m2 = rd64(V240);
                    s.eax = rd(R + 0xc);
                    vcc = s.eax;
                    wr(Vc8, 0xffffff);
                    s.ebp = rd(R);
                    s.eax = rd(R + 0x28);
                    s.ebx = rd(R + 0x34);
                    s.ecx = rd(R + 0x1c);
                    skip_ahead(s, k, vf0);
                    ve0 = 0;
                    bool step = true;  // enter at 0x4904b6 (else 0x4904ca)
                    for (;;) {
                        if (step) {
                            s.ebp += k.step_ebp;
                            s.m0 = paddd(s.m0, s.m1);
                            s.m2 = paddd(s.m2, s.m3);
                            s.ecx += s.eax;
                            s.ebx += k.step_ebx;
                        }
                        // 0x4904ca
                        s.m4 = s.m0;
                        s.m6 = s.m0;
                        s.m4 = psrld(s.m4, k.sa);
                        s.m6 = pslld(s.m6, k.sb);
                        s.m6 = psrld(s.m6, k.sc);
                        s.m5 = s.m4;
                        s.m7 = s.m6;
                        s.m5 = psrlq(s.m5, 0x18);
                        s.m7 = psrlq(s.m7, k.sd);
                        s.m4 = paddd(s.m4, s.m5);
                        s.m6 = paddd(s.m6, s.m7);
                        s.esi = lo(s.m6);
                        s.edi = lo(s.m4);
                        s.edx = rd(s.esi * 8 + k.tiles);
                        if (uint16_t(s.edx) != uint16_t(s.edi)) {
                            wr(Vf0, vf0);  // as the original has it in memory
                            wr(Vcc, vcc);
                            wr(Ve0, ve0);
                            {
                                // A copy: with `s` itself the compiler keeps the
                                // whole state in memory for the hot loop.
                                State t = s;
                                fetch_tile(r, t, k);
                                s = t;
                            }
                            s.esi = lo(s.m6);
                            s.edx = rd(s.esi * 8 + k.tiles);
                        }
                        // 0x4905a8
                        if (int32_t(s.ecx) >= int32_t(s.edx)) {
                            // 0x490627: above the terrain.
                            s.edx = ve0;
                            s.esi = vf0;
                            ++s.edx;
                            if (s.ebp > s.esi) {
                                vd0 = 0;
                                break;
                            }
                            ve0 = s.edx;
                            if (s.edx >= k.k64c) {
                                skip_ahead(s, k, vf0);
                                ve0 = 0;
                            }
                            step = true;
                            continue;
                        }
                        // Below it: one row (0x4905ac).
                        s.m7 = Xmm(rd(s.esi * 8 + k.tiles + 4), 0, 0);
                        s.m6 = Xmm(s.ebp, 0, 0);
                        s.edi = vcc;
                        s.m0 = psubd(s.m0, s.m2);
                        s.m6 = Xmm(s.ebp, s.ebp, 0);
                        s.m7 = dup_lo(s.m7);
                        s.ecx -= s.ebx;
                        s.m1 = psubd(s.m1, s.m3);
                        s.eax -= k.step_ebx;
                        wr64(s.edi * 4 + k.zbuf, s.m7);
                        wr64(s.edi * 4 + k.cbuf, s.m6);
                        s.edi -= k.rows_step;
                        if (s.ebp != 0) {
                            s.m0 = psubd(s.m0, s.m1);
                            s.ecx -= s.eax;
                            s.m2 = psubd(s.m2, s.m3);
                            s.ebx -= k.step_ebx;
                            s.ebp -= k.step_ebp;
                        }
                        ve0 = 0;
                        vcc = s.edi;
                        if (int32_t(s.edi) >= int32_t(k.row_end)) {
                            step = false;
                            continue;
                        }
                        vd0 = 1;
                        break;
                    }
                    // 0x49066a: the ray's state back into its record.
                    s.esi = vd8;
                    const uint32_t E = s.esi;
                    wr(E, s.ebp);
                    wr(E + 0x28, s.eax);
                    wr(E + 0x34, s.ebx);
                    wr(E + 0x1c, s.ecx);
                    wr(E + 0xc, vcc);
                    wr(E + 0x14, lo(s.m0));
                    wr(E + 0x20, lo(s.m1));
                    s.m0 = psrlq(s.m0, 0x20);
                    s.m1 = psrlq(s.m1, 0x20);
                    wr(E + 0x18, lo(s.m0));
                    wr(E + 0x24, lo(s.m1));
                    s.eax = lo(s.m2);
                    s.m2 = psrlq(s.m2, 0x20);
                    s.ebx = lo(s.m2);
                    wr(E + 0x2c, s.eax);
                    wr(E + 0x30, s.ebx);
                    wr(E + 8, vd0);
                    s.ebx = rd(vd4 + 0x68);
                    for (uint32_t off : {0x20u, 0x24u, 0x28u}) {
                        const int64_t p = int64_t(int32_t(rd(E + off))) * int32_t(s.ebx);
                        s.eax = uint32_t(uint64_t(p) >> 16);
                        s.edx = uint32_t(uint64_t(p) >> 32);
                        wr(E + off, s.eax);
                    }
                    s.ecx = s.ebx;
                }
            }
            // 0x4906ee: next record.
            s.edx = vd8 + 0x38;
            s.eax = ve4 - 1;
            vd8 = s.edx;
            ve4 = s.eax;
            if (s.eax == 0) break;
        }
    }
    // 0x490714: emms; P+0x50 = [0x4902e8].
    wr(Vd4, vd4);
    wr(Ve8, ve8);
    wr(Vd8, vd8);
    wr(Ve4, ve4);
    wr(Vf0, vf0);
    wr(Vcc, vcc);
    wr(Ve0, ve0);
    wr(Vd0, vd0);
    s.edx = vd4;
    s.eax = ve8;
    wr(s.edx + 0x50, s.eax);
    FpuState f = cpu_fpu_read();
    const Xmm out[8] = {s.m0, s.m1, s.m2, s.m3, s.m4, s.m5, s.m6, s.m7};
    for (int i = 0; i < 8; ++i) f.mm[i] = out[i].q();
    f.fpsw &= ~0x3800;  // MMX instructions set the stack top to 0
    f.fptag = 0xFFFF;   // emms: all empty
    cpu_fpu_write(f);
    // EBX, ESI, EDI, EBP: saved and restored by the original.
    r.eax = s.eax;
    r.ecx = s.ecx;
    r.edx = s.edx;
    ret_near(r);
}

// FUN_00490729(P) and FUN_00490a79(P): the ray casters for a single flat
// height map (P+0x0c,
// words, << 13) with its colours (P+0x10, dwords) instead of tiles. The
// same ray records, buffers and working variables as FUN_004902fe; each row
// below the terrain gets the mean of the previous and the new colour;
// FUN_00490a79 (`lit`) first shades the new one through its material
// (byte map P+0x1c, then per material a scale P+0x20 for pmulhw and an
// offset P+0x24, 8 bytes each: 0x490c84, 0x490c8f, 0x490c9e).
// Every 1 << [P+0x3c] steps above the terrain (counted by MM7 shifting left)
// it takes the coarse skip-ahead. Its patched immediates: 0x4908d0/0x490962
// P+0x54, 0x4908de/0x49094e/0x49095c P+0x64, 0x4908fe P+0x0c, 0x490906
// P+0x10, 0x490936 P+0x14, 0x490940 P+0x18, 0x490949 P+0x28, 0x490968
// P+0x2c, 0x490849 P+0x58, shifts 0x4908eb/ef/f3 0x16 + [P] (FUN_00490a79:
// the same at its own addresses).
void rays_mapped(Regs& r, bool lit) {
    State s{};
    {
        const FpuState f = cpu_fpu_read();
        s.m0 = f.mm[0], s.m1 = f.mm[1], s.m2 = f.mm[2], s.m3 = f.mm[3];
        s.m4 = f.mm[4], s.m5 = f.mm[5], s.m6 = f.mm[6], s.m7 = f.mm[7];
    }
    s.ecx = r.ecx;
    const uint32_t P = stack_arg(r, 0);

    // Set-up (0x49072d..0x4907f7).
    uint32_t vd4 = P, ve8 = 1, vd8 = rd(P + 0x44), ve4 = rd(P + 0x48);
    wr(V248, rd(P + 0x5c));
    wr(V24c, rd(P + 0x60));
    s.m3 = rd64(V248);
    Consts k{};
    k.step_ebx = rd(P + 0x64);
    k.step_ebp = rd(P + 0x54);
    k.tiles = rd(P + 0x0c);  // the height map (words)
    k.p0 = rd(P + 0x10);     // the colours (dwords)
    k.zbuf = rd(P + 0x28);   // here: the row step
    k.cbuf = rd(P + 0x14);   // colour rows
    k.rows_step = rd(P + 0x18);  // here: distance rows
    k.row_end = rd(P + 0x2c);
    k.slope = rd(P + 0x58);
    s.ebx = rd(P);
    k.sa = uint8_t(0x16 + s.ebx);
    s.ecx = s.ebx;
    s.eax = shl32(0x3ff >> (s.ecx & 31), uint8_t(s.ecx + 0x16));
    s.ecx += 0x16;
    wr(V248, s.eax);
    wr(V24c, s.eax);
    s.m6 = Xmm(s.eax, s.eax, 0);
    s.edx = P;
    // FUN_00490e06(edx = P).
    {
        const uint32_t sh = rd(P + 0x3c);
        k.c1 = uint8_t(sh);
        const uint8_t cl = uint8_t(sh);
        k.k_ea0 = shl32(rd(P + 0x54), cl);
        k.k_ebd = shl32(rd(P + 0x64), cl);
        k.e_b2 = uint8_t(0x20 - rd(P + 0x40));
        k.e_b6 = uint8_t(0x40 - rd(P + 0x40));
        k.e_ba = uint8_t(rd(P + 0x40));
        k.cmap = rd(P + 0x34);
        s.ecx = shl32(1, cl);
        s.eax = shl32(1, uint8_t(s.ecx));
        k.k64c = s.eax;
    }
    const uint32_t row_step = k.zbuf, cbuf = k.cbuf, zbuf = k.rows_step, hmap = k.tiles, colours = k.p0;
    const uint32_t materials = rd(P + 0x1c), scales = rd(P + 0x20), offsets = rd(P + 0x24);

    uint32_t vf0 = rd(Vf0), vcc = rd(Vcc), vd0 = rd(Vd0);
    if (ve4 != 0) {
        for (;;) {
            s.edx = vd8;
            s.eax = rd(s.edx + 8);
            if (s.eax == 0) {
                ve8 = 0;
                s.eax = rd(s.edx + 0x1c);
                bool skip = false;
                if (int32_t(s.eax) > 0x20000000) {
                    s.eax = rd(s.edx + 0x28);
                    if (int32_t(s.eax) >= 0) {
                        wr(s.edx + 8, 1);
                        skip = true;
                    }
                }
                if (!skip) {
                    // One ray (0x490845..0x490a3b).
                    s.eax = rd(s.edx + 0x10);
                    {
                        const int64_t p = int64_t(int32_t(s.eax)) * int32_t(k.slope);
                        s.eax = uint32_t(uint64_t(p) >> 16);
                        s.edx = uint32_t(uint64_t(p) >> 32);
                    }
                    vf0 = s.eax;
                    const uint32_t R = vd8;
                    s.edx = R;
                    s.m6 = Xmm(rd(R + 4), 0, 0);
                    wr(V230, rd(R + 0x14));
                    wr(V234, rd(R + 0x18));
                    wr(V238, rd(R + 0x20));
                    wr(V23c, rd(R + 0x24));
                    wr(V240, rd(R + 0x2c));
                    s.ebx = rd(R + 0x30);
                    wr(V244, s.ebx);
                    s.m0 = rd64(V230);
                    s.m1 = rd64(V238);
                    s.m2 = rd64(V240);
                    vcc = rd(R + 0xc);
                    s.ebp = rd(R);
                    s.eax = rd(R + 0x28);
                    s.ebx = rd(R + 0x34);
                    s.ecx = rd(R + 0x1c);
                    skip_ahead(s, k, vf0);
                    s.m7 = psrld(s.m7, 0x1e);
                    s.edi = vcc;
                    bool step = true;  // enter at 0x4908ce (else 0x4908e2)
                    for (;;) {
                        if (step) {
                            s.ebp += k.step_ebp;
                            s.m0 = paddd(s.m0, s.m1);
                            s.ecx += s.eax;
                            s.m2 = paddd(s.m2, s.m3);
                            s.ebx += k.step_ebx;
                        }
                        // 0x4908e2
                        s.m4 = psrld(s.m0, k.sa);
                        s.m5 = psrld(s.m0, k.sa);
                        s.m4 = psrlq(s.m4, k.sa);
                        s.m4 = paddd(s.m4, s.m5);
                        s.esi = lo(s.m4);
                        s.edx = uint32_t(guest_read<uint16_t>(s.esi * 2 + hmap));
                        s.m5 = Xmm(rd(s.esi * 4 + colours), 0, 0);
                        s.edx <<= 13;
                        s.m7 = pslld(s.m7, 1);
                        if (int32_t(s.ecx) >= int32_t(s.edx)) {
                            // 0x490983: above the terrain.
                            s.esi = vf0;
                            s.m6 = s.m5;
                            if (s.ebp > s.esi) {
                                vd0 = 0;
                                break;
                            }
                            s.edx = lo(s.m7);
                            if (s.edx >= k.k64c) {
                                skip_ahead(s, k, vf0);
                                s.m7 = psrld(s.m7, 0x1e);
                            }
                            step = true;
                            continue;
                        }
                        // Below it: one row (0x490915).
                        __m128i w5;
                        if (lit) {  // 0x490c81
                            s.edx = guest_read<uint8_t>(s.esi + materials);
                            w5 = _mm_srli_epi16(v_unpack_self(lo(s.m5)), 4);
                            w5 = _mm_mulhi_epi16(w5, v_q(rd64(s.edx * 8 + scales)));
                            w5 = _mm_add_epi16(w5, v_q(rd64(s.edx * 8 + offsets)));
                            w5 = _mm_srli_epi16(w5, 1);
                        } else {
                            w5 = _mm_srli_epi16(v_unpack_self(lo(s.m5)), 9);
                        }
                        s.m5 = Xmm(w5);
                        const uint32_t c6 = v_packus_lo(_mm_add_epi16(_mm_srli_epi16(v_unpack_self(lo(s.m6)), 9), w5));
                        s.m6 = Xmm(c6, c6, 0);
                        s.m4 = Xmm(s.ebp, s.ebp, 0);
                        s.m0 = psubd(s.m0, s.m2);
                        wr64(s.edi * 4 + cbuf, s.m6);
                        s.ecx -= s.ebx;
                        wr64(s.edi * 4 + zbuf, s.m4);
                        s.m1 = psubd(s.m1, s.m3);
                        s.edi -= row_step;
                        s.eax -= k.step_ebx;
                        s.m0 = psubd(s.m0, s.m1);
                        s.ecx -= s.eax;
                        s.m2 = psubd(s.m2, s.m3);
                        s.ebx -= k.step_ebx;
                        s.ebp -= k.step_ebp;
                        if (int32_t(s.edi) >= int32_t(k.row_end)) {
                            s.m7 = psrld(s.m7, 0x1e);
                            step = false;
                            continue;
                        }
                        vd0 = 1;
                        break;
                    }
                    // 0x4909b9: the ray's state back into its record.
                    const uint32_t E = vd8;
                    s.esi = E;
                    wr(E, s.ebp);
                    wr(E + 0x28, s.eax);
                    wr(E + 0x34, s.ebx);
                    wr(E + 0x1c, s.ecx);
                    wr(E + 0xc, s.edi);
                    wr(E + 4, lo(s.m6));
                    wr(E + 0x14, lo(s.m0));
                    wr(E + 0x20, lo(s.m1));
                    s.m0 = psrlq(s.m0, 0x20);
                    s.m1 = psrlq(s.m1, 0x20);
                    wr(E + 0x18, lo(s.m0));
                    wr(E + 0x24, lo(s.m1));
                    s.eax = lo(s.m2);
                    s.m2 = psrlq(s.m2, 0x20);
                    s.ebx = lo(s.m2);
                    wr(E + 0x2c, s.eax);
                    wr(E + 0x30, s.ebx);
                    wr(E + 8, vd0);
                    s.ebx = rd(vd4 + 0x68);
                    for (uint32_t off : {0x20u, 0x24u, 0x28u}) {
                        const int64_t p = int64_t(int32_t(rd(E + off))) * int32_t(s.ebx);
                        s.eax = uint32_t(uint64_t(p) >> 16);
                        s.edx = uint32_t(uint64_t(p) >> 32);
                        wr(E + off, s.eax);
                    }
                    s.ecx = s.ebx;
                }
            }
            // 0x490a3e: next record.
            s.edx = vd8 + 0x38;
            s.eax = ve4 - 1;
            vd8 = s.edx;
            ve4 = s.eax;
            if (s.eax == 0) break;
        }
    }
    // 0x490a64: emms; P+0x50 = [0x4902e8].
    wr(Vd4, vd4);
    wr(Ve8, ve8);
    wr(Vd8, vd8);
    wr(Ve4, ve4);
    wr(Vf0, vf0);
    wr(Vcc, vcc);
    wr(Vd0, vd0);
    s.edx = vd4;
    s.eax = ve8;
    wr(s.edx + 0x50, s.eax);
    FpuState f = cpu_fpu_read();
    const Xmm out[8] = {s.m0, s.m1, s.m2, s.m3, s.m4, s.m5, s.m6, s.m7};
    for (int i = 0; i < 8; ++i) f.mm[i] = out[i].q();
    f.fpsw &= ~0x3800;
    f.fptag = 0xFFFF;
    cpu_fpu_write(f);
    r.eax = s.eax;
    r.ecx = s.ecx;
    r.edx = s.edx;
    ret_near(r);
}

DF_NATIVE(0x490729, terrain_rays_flat) { rays_mapped(r, false); }
DF_NATIVE(0x490a79, terrain_rays_lit) { rays_mapped(r, true); }

}  // namespace

}  // namespace df::game
