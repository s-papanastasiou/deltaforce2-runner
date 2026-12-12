// SPDX-License-Identifier: GPL-2.0-or-later
// A textured, shaded, depth-tested span of the polygon renderer (hand-written
// MMX assembly in `_text`): FUN_0048fe70, 15% of a 1024x768 mission emulated
// (2026-12-10 profile, after the terrain ray casters).
//
// FUN_0048fe70(P) (__cdecl, one argument; keeps EBX, ESI, EDI, EBP; no
// emms) with the texture state S = [0x48f020]; P is kept in [0x48f024]:
//   P+4 first pixel, P+8 count, P+0x14/0x28 depth and its step,
//   P+0x0c/0x20 u and its step, P+0x10/0x24 v and its step (shifted left by
//   16 - S+0x24 and 16 - S+0x28), P+0x18/0x2c shade and its step (>> 4, as
//   four words); S+0x2c depth buffer, S+0x30 colour buffer, S+0x34 texels
//   (bytes, palette indexes).
// For each pixel nearer than the depth buffer's (unsigned compare): texel
// (u >> A) + ((v >> B) << C), its colour from the table T, each byte
// (b << 8 | b) >> 4 multiplied (pmulhw) by the shade, packed back; the
// colour and the depth written. A, B, C and T are immediates of its own
// instructions, patched by the set-up code just before it (0x48fe23,
// 0x48fe4e, 0x48fe2f, 0x48fe66): read from there on each call.
#include <cstdlib>

#include "mmx.h"
#include "native.h"

namespace df::game {

namespace {

using namespace mmx;

const CodeData kSpanVars(0x48f024, 0x48f028);

// The span P, leaving EAX, ECX, EDX and the MMX state as the original.
void span_run(uint32_t P, Regs& r) {
    wr(0x48f024, P);
    const uint32_t S = rd(0x48f020);
    const uint32_t count = rd(P + 8);
    if (int32_t(count) <= 0) {
        r.eax = count;
        r.edx = P;
        return;
    }
    const uint8_t A = guest_read<uint8_t>(0x48ff15), B = guest_read<uint8_t>(0x48ff19),
                  C = guest_read<uint8_t>(0x48ff1d);
    const uint32_t T = rd(0x48ff2c);

    uint8_t cl = uint8_t(0x10 - rd(S + 0x24)) & 31;
    Lanes m0(rd(P + 0x0c) << cl, 0, 0), m2(rd(P + 0x20) << cl, 0, 0);
    cl = uint8_t(0x10 - rd(S + 0x28)) & 31;
    Lanes m1(rd(P + 0x10) << cl, 0, 0), m3(rd(P + 0x24) << cl, 0, 0);
    const uint64_t w6 = uint16_t(int32_t(rd(P + 0x18)) >> 4), w7 = uint16_t(int32_t(rd(P + 0x2c)) >> 4);
    __m128i m6 = v_q(w6 * 0x0001000100010001ull);
    const __m128i m7 = v_q(w7 * 0x0001000100010001ull);

    uint32_t ebp = rd(P + 0x14);
    const uint32_t step = rd(P + 0x28);
    const uint32_t first = rd(P + 4) << 2;
    uint32_t edi = rd(S + 0x30) + first, edx = rd(S + 0x2c) + first;
    const uint32_t texels = rd(S + 0x34);
    uint32_t eax = 0;
    Lanes m4, m5;
    bool drawn = false;

    uint8_t* const base = guest_base();
    for (uint32_t n = count; n != 0; --n) {
        eax = *reinterpret_cast<uint32_t*>(base + edx);
        if (ebp < eax) {
            m4 = psrld(m0, A);
            m5 = pslld(psrld(m1, B), C);
            m4 = paddd(m4, m5);
            eax = base[uint32_t(m4.l + texels)];
            const uint32_t c = *reinterpret_cast<uint32_t*>(base + eax * 4 + T);
            const uint32_t out = v_packus_lo(_mm_mulhi_epi16(_mm_srli_epi16(v_unpack_self(c), 4), m6));
            drawn = true;
            *reinterpret_cast<uint32_t*>(base + edi) = out;
            *reinterpret_cast<uint32_t*>(base + edx) = ebp;
            m4 = Lanes(out, out, 0);  // packuswb mm4,mm4
        }
        m0 = paddd(m0, m2);
        m1 = paddd(m1, m3);
        m6 = _mm_add_epi16(m6, m7);
        ebp += step;
        edx += 4;
        edi += 4;
    }

    FpuState f = cpu_fpu_read();
    f.mm[0] = m0.q(), f.mm[1] = m1.q(), f.mm[2] = m2.q(), f.mm[3] = m3.q();
    if (drawn) f.mm[4] = m4.q(), f.mm[5] = m5.q();
    f.mm[6] = q_v(m6), f.mm[7] = q_v(m7);
    f.fpsw &= ~0x3800;  // MMX instructions: stack top 0, all valid
    f.fptag = 0;
    cpu_fpu_write(f);
    r.eax = eax;
    r.ecx = 0;
    r.edx = edx;
}

// FUN_0048fb09(P): the unshaded textured span, two pixels per turn (MM0/MM1
// hold u and v of a pixel and of the next one). Texel (u >> A) + ((v >> B)
// << C) of S+0x34, its colour from the fixed table 0x48f5d0, depth-tested
// and written as FUN_0048fe70. A, B, C: the immediates at 0x48fbaf,
// 0x48fbb3, 0x48fbb7 (patched by the set-up at 0x48fad3..0x48fafe).
void span_tex_run(uint32_t P, Regs& r) {
    wr(0x48f024, P);
    const uint32_t S = rd(0x48f020);
    const uint32_t count = rd(P + 8);
    if (int32_t(count) <= 0) {
        r.eax = count;
        r.edx = P;
        return;
    }
    const uint8_t A = guest_read<uint8_t>(0x48fbaf), B = guest_read<uint8_t>(0x48fbb3),
                  C = guest_read<uint8_t>(0x48fbb7);
    constexpr uint32_t kColours = 0x48f5d0;

    uint8_t cl = uint8_t(0x10 - rd(S + 0x24)) & 31;
    uint32_t u = rd(P + 0x0c) << cl, du = rd(P + 0x20) << cl;
    Lanes m0(u, u + du, 0), m2(du << 1, du << 1, 0);
    cl = uint8_t(0x10 - rd(S + 0x28)) & 31;
    uint32_t v = rd(P + 0x10) << cl, dv = rd(P + 0x24) << cl;
    Lanes m1(v, v + dv, 0), m3(dv << 1, dv << 1, 0);
    const Lanes m7(0, dv, 0);
    const uint32_t tex = rd(S + 0x34);
    const Lanes m6(tex, tex, 0);

    uint32_t ebp = rd(P + 0x14);
    const uint32_t step = rd(P + 0x28);
    const uint32_t first = rd(P + 4) << 2;
    uint32_t edi = rd(S + 0x30) + first, edx = rd(S + 0x2c) + first;
    uint32_t eax = 0, ecx = count;
    Lanes m4, m5;
    uint8_t* const base = guest_base();
    auto pixel = [&](uint32_t texel) {
        eax = *reinterpret_cast<uint32_t*>(base + edx);
        if (ebp < eax) {
            eax = *reinterpret_cast<uint32_t*>(base + base[texel] * 4 + kColours);
            *reinterpret_cast<uint32_t*>(base + edi) = eax;
            *reinterpret_cast<uint32_t*>(base + edx) = ebp;
        }
        ebp += step;
        edx += 4;
        edi += 4;
    };
    for (;;) {
        m4 = psrld(m0, A);
        m5 = pslld(psrld(m1, B), C);
        m4 = paddd(paddd(m4, m5), m6);
        const uint32_t second = m4.h;
        pixel(m4.l);
        m4 = psrlq(m4, 32);
        if (--ecx == 0) break;
        pixel(second);
        m0 = paddd(m0, m2);
        m1 = paddd(m1, m3);
        if (--ecx == 0) break;
    }

    FpuState f = cpu_fpu_read();
    f.mm[0] = m0.q(), f.mm[1] = m1.q(), f.mm[2] = m2.q(), f.mm[3] = m3.q();
    f.mm[4] = m4.q(), f.mm[5] = m5.q(), f.mm[6] = m6.q(), f.mm[7] = m7.q();
    f.fpsw &= ~0x3800;
    f.fptag = 0;
    cpu_fpu_write(f);
    r.eax = eax;
    r.ecx = 0;
    r.edx = edx;
}

// FUN_0048fcdb(P): the translucent textured span. Per pixel nearer than the
// depth buffer: texel t = (u >> A) + ((v >> B) << C), colour index byte
// [t*2 + T1], alpha byte [t*2 + T2]; the colour from T3, each byte
// (b << 8 | b) >> 4 multiplied (pmulhw) by the shade in MM7 (left there by
// the set-up FUN_0048fc34, so taken from the MMX state on entry); blended
// with the pixel on screen d: ((c - d) << 4) * alpha' + d, alpha' the
// alpha byte spread to words (b << 8 | b) >> 4; the depth written only when
// alpha > 0x7f. A, B, C at 0x48fd54, 0x48fd58, 0x48fd5c; T1, T2, T3 at
// 0x48fd67, 0x48fd6f, 0x48fd77 (patched by FUN_0048fc34).
void span_blend_run(uint32_t P, Regs& r) {
    wr(0x48f024, P);
    const uint32_t S = rd(0x48f020);
    const uint32_t count = rd(P + 8);
    if (int32_t(count) <= 0) {
        r.eax = count;
        r.edx = P;
        return;
    }
    const uint8_t A = guest_read<uint8_t>(0x48fd54), B = guest_read<uint8_t>(0x48fd58),
                  C = guest_read<uint8_t>(0x48fd5c);
    const uint32_t T1 = rd(0x48fd67), T2 = rd(0x48fd6f), T3 = rd(0x48fd77);

    FpuState f = cpu_fpu_read();
    const __m128i m7 = v_q(f.mm[7]);
    uint8_t cl = uint8_t(0x10 - rd(S + 0x24)) & 31;
    Lanes m0(rd(P + 0x0c) << cl, 0, 0), m2(rd(P + 0x20) << cl, 0, 0);
    cl = uint8_t(0x10 - rd(S + 0x28)) & 31;
    Lanes m1(rd(P + 0x10) << cl, 0, 0), m3(rd(P + 0x24) << cl, 0, 0);

    uint32_t ebp = rd(P + 0x14);
    const uint32_t first = rd(P + 4) << 2;
    uint32_t edi = rd(S + 0x30) + first;
    const uint32_t step = rd(P + 0x28);
    uint32_t esi = rd(S + 0x2c) + first;
    uint32_t eax = 0;
    uint64_t m4 = f.mm[4], m5 = f.mm[5], m6 = f.mm[6];
    uint8_t* const base = guest_base();
    for (uint32_t n = count; n != 0; --n) {
        eax = *reinterpret_cast<uint32_t*>(base + esi);
        if (ebp < eax) {
            const Lanes t = paddd(psrld(m0, A), pslld(psrld(m1, B), C));
            m5 = pslld(psrld(m1, B), C).q();
            const uint32_t ti = t.l;
            eax = base[uint32_t(ti * 2 + T1)];
            const uint32_t ebx = base[uint32_t(ti * 2 + T2)];
            // The alpha byte b in all four words: (b << 8 | b) >> 4.
            const __m128i a = _mm_set1_epi16(int16_t(((ebx << 8) | ebx) >> 4));
            const __m128i c =
                _mm_mulhi_epi16(_mm_srli_epi16(v_unpack_self(*reinterpret_cast<uint32_t*>(base + eax * 4 + T3)), 4), m7);
            const __m128i d = _mm_srli_epi16(v_unpack_self(*reinterpret_cast<uint32_t*>(base + edi)), 8);
            const uint32_t out =
                v_packus_lo(_mm_add_epi16(_mm_mulhi_epi16(_mm_slli_epi16(_mm_sub_epi16(c, d), 4), a), d));
            m5 = q_v(d);
            m6 = q_v(a);
            m4 = uint64_t(out) | uint64_t(out) << 32;
            *reinterpret_cast<uint32_t*>(base + edi) = out;
            if (ebx > 0x7f) *reinterpret_cast<uint32_t*>(base + esi) = ebp;
        }
        m0 = paddd(m0, m2);
        m1 = paddd(m1, m3);
        ebp += step;
        esi += 4;
        edi += 4;
    }

    f.mm[0] = m0.q(), f.mm[1] = m1.q(), f.mm[2] = m2.q(), f.mm[3] = m3.q();
    f.mm[4] = m4, f.mm[5] = m5, f.mm[6] = m6;
    f.fpsw &= ~0x3800;
    f.fptag = 0;
    cpu_fpu_write(f);
    r.eax = eax;
    r.ecx = 0;
    r.edx = step;
}

DF_NATIVE(0x48fe70, span_tex_shaded) {
    span_run(stack_arg(r, 0), r);
    ret_near(r);
}
DF_NATIVE(0x48fb09, span_tex) {
    span_tex_run(stack_arg(r, 0), r);
    ret_near(r);
}
DF_NATIVE(0x48fcdb, span_blend) {
    span_blend_run(stack_arg(r, 0), r);
    ret_near(r);
}

// FUN_0048f4f6(P): the flat-shaded textured span: as FUN_0048fe70 with one
// shade for the whole span, in MM7 from its set-up (taken from the MMX state
// on entry). A, B, C at 0x48f572, 0x48f576, 0x48f57a; the colour table at
// 0x48f589.
void span_flat_run(uint32_t P, Regs& r) {
    wr(0x48f024, P);
    const uint32_t S = rd(0x48f020);
    const uint32_t count = rd(P + 8);
    if (int32_t(count) <= 0) {
        r.eax = count;
        r.edx = P;
        return;
    }
    const uint8_t A = guest_read<uint8_t>(0x48f572), B = guest_read<uint8_t>(0x48f576),
                  C = guest_read<uint8_t>(0x48f57a);
    const uint32_t T = rd(0x48f589);

    FpuState f = cpu_fpu_read();
    const __m128i m7 = v_q(f.mm[7]);
    uint8_t cl = uint8_t(0x10 - rd(S + 0x24)) & 31;
    Lanes m0(rd(P + 0x0c) << cl, 0, 0), m2(rd(P + 0x20) << cl, 0, 0);
    cl = uint8_t(0x10 - rd(S + 0x28)) & 31;
    Lanes m1(rd(P + 0x10) << cl, 0, 0), m3(rd(P + 0x24) << cl, 0, 0);

    uint32_t ebp = rd(P + 0x14);
    const uint32_t step = rd(P + 0x28);
    const uint32_t first = rd(P + 4) << 2;
    uint32_t edi = rd(S + 0x30) + first, edx = rd(S + 0x2c) + first;
    const uint32_t texels = rd(S + 0x34);
    uint32_t eax = 0;
    uint64_t m4 = f.mm[4], m5 = f.mm[5];
    uint8_t* const base = guest_base();
    for (uint32_t n = count; n != 0; --n) {
        eax = *reinterpret_cast<uint32_t*>(base + edx);
        if (ebp < eax) {
            const Lanes v = pslld(psrld(m1, B), C);
            m5 = v.q();
            eax = base[uint32_t(paddd(psrld(m0, A), v).l + texels)];
            const uint32_t out =
                v_packus_lo(_mm_mulhi_epi16(_mm_srli_epi16(v_unpack_self(*reinterpret_cast<uint32_t*>(base + eax * 4 + T)), 4), m7));
            m4 = uint64_t(out) | uint64_t(out) << 32;
            *reinterpret_cast<uint32_t*>(base + edi) = out;
            *reinterpret_cast<uint32_t*>(base + edx) = ebp;
        }
        m0 = paddd(m0, m2);
        m1 = paddd(m1, m3);
        ebp += step;
        edx += 4;
        edi += 4;
    }

    f.mm[0] = m0.q(), f.mm[1] = m1.q(), f.mm[2] = m2.q(), f.mm[3] = m3.q();
    f.mm[4] = m4, f.mm[5] = m5;
    f.fpsw &= ~0x3800;
    f.fptag = 0;
    cpu_fpu_write(f);
    r.eax = eax;
    r.ecx = 0;
    r.edx = edx;
}
DF_NATIVE(0x48f4f6, span_flat) {
    span_flat_run(stack_arg(r, 0), r);
    ret_near(r);
}

// FUN_004697d0 draws its queued spans (count [0x539478], 0x34-byte records
// from 0x53a4e0) by calling the span function in EBX for each:
//   4698e1 xor edi,edi; mov esi,0x53a4e0; test ecx,ecx; jle 469902
//   4698ec mov eax,esi; add esi,0x34; push eax; call ebx; mov ecx,[0x539478];
//          add esp,4; inc edi; cmp edi,ecx; jl 4698ec
// With EBX one of the native spans, the whole loop runs here: ~10 million crossings
// in the benchmark walk saved. Not with DF_VERIFY (the spans are checked
// one call at a time there).
bool spans_hook_wanted() { return std::getenv("DF_VERIFY") == nullptr; }

DF_HOOK(0x4698e1, span_queue, spans_hook_wanted) {
    uint32_t edi = 0, esi = 0x53a4e0;
    uint32_t ecx = r.ecx;
    void (*run)(uint32_t, Regs&) = r.ebx == 0x48fe70 ? span_run
                                   : r.ebx == 0x48fb09 ? span_tex_run
                                   : r.ebx == 0x48fcdb ? span_blend_run
                                   : r.ebx == 0x48f4f6 ? span_flat_run
                                                       : nullptr;
    if (run && guest_read<uint16_t>(r.ebx) != 0xFDCD) run = nullptr;  // not installed (int 0xFD)
    if (!run || int32_t(ecx) <= 0) {
        r.edi = 0;  // xor edi,edi: on to mov esi,0x53a4e0 as the original
        r.eip = 0x4698e3;
        return;
    }
    do {
        const uint32_t rec = esi;
        esi += 0x34;
        wr(r.esp - 4, rec);         // push eax
        wr(r.esp - 8, 0x4698f4);    // the return address
        r.eax = rec;
        run(rec, r);
        ecx = rd(0x539478);
        ++edi;
    } while (int32_t(edi) < int32_t(ecx));
    r.ecx = ecx;
    r.edi = edi;
    r.esi = esi;
    r.eip = 0x469902;
}

}  // namespace

}  // namespace df::game
