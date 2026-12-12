// SPDX-License-Identifier: GPL-2.0-or-later
// Helpers for native code that follows the game's MMX assembly: operations
// on an MMX register's two 32-bit lanes, and guest memory accesses.
#pragma once
#include <emmintrin.h>

#include <cstdint>

#include "../guest_memory.h"

namespace df::game::mmx {

inline uint32_t lo(uint64_t v) { return uint32_t(v); }
inline uint32_t hi(uint64_t v) { return uint32_t(v >> 32); }
inline uint64_t mk(uint32_t l, uint32_t h) { return uint64_t(l) | uint64_t(h) << 32; }
inline uint64_t paddd(uint64_t a, uint64_t b) { return mk(lo(a) + lo(b), hi(a) + hi(b)); }
inline uint64_t psubd(uint64_t a, uint64_t b) { return mk(lo(a) - lo(b), hi(a) - hi(b)); }
inline uint64_t pslld(uint64_t a, uint8_t n) { return n > 31 ? 0 : mk(lo(a) << n, hi(a) << n); }
inline uint64_t psrld(uint64_t a, uint8_t n) { return n > 31 ? 0 : mk(lo(a) >> n, hi(a) >> n); }
inline uint64_t psrad(uint64_t a, uint8_t n) {
    const uint8_t c = n > 31 ? 31 : n;
    return mk(uint32_t(int32_t(lo(a)) >> c), uint32_t(int32_t(hi(a)) >> c));
}
inline uint64_t psrlq(uint64_t a, uint8_t n) { return n > 63 ? 0 : a >> n; }

inline uint32_t rd(uint32_t a) { return guest_read<uint32_t>(a); }
inline void wr(uint32_t a, uint32_t v) { guest_write<uint32_t>(a, v); }
inline void wr8(uint32_t a, uint32_t v) { guest_write<uint8_t>(a, uint8_t(v)); }
inline void wr16(uint32_t a, uint32_t v) { guest_write<uint16_t>(a, uint16_t(v)); }
inline void wr64(uint32_t a, uint64_t v) { guest_write<uint64_t>(a, v); }
inline uint64_t rd64(uint32_t a) { return guest_read<uint64_t>(a); }

inline uint64_t pand(uint64_t a, uint64_t b) { return a & b; }

// An MMX register kept as its two lanes, for hot loops: the same operations
// without packing and unpacking a 64-bit value at each one (about a quarter
// of the terrain renderer's time). Converts from and to the 64-bit form.
struct Lanes {
    uint32_t l = 0, h = 0;
    Lanes() = default;
    constexpr Lanes(uint64_t v) : l(uint32_t(v)), h(uint32_t(v >> 32)) {}  // NOLINT: implicit on purpose
    constexpr Lanes(uint32_t lo_, uint32_t hi_, int) : l(lo_), h(hi_) {}
    constexpr uint64_t q() const { return uint64_t(l) | uint64_t(h) << 32; }
};
inline uint32_t lo(Lanes v) { return v.l; }
inline uint32_t hi(Lanes v) { return v.h; }
inline Lanes paddd(Lanes a, Lanes b) { return {a.l + b.l, a.h + b.h, 0}; }
inline Lanes psubd(Lanes a, Lanes b) { return {a.l - b.l, a.h - b.h, 0}; }
inline Lanes pslld(Lanes a, uint8_t n) { return n > 31 ? Lanes{} : Lanes{a.l << n, a.h << n, 0}; }
inline Lanes psrld(Lanes a, uint8_t n) { return n > 31 ? Lanes{} : Lanes{a.l >> n, a.h >> n, 0}; }
inline Lanes psrad(Lanes a, uint8_t n) {
    const uint8_t c = n > 31 ? 31 : n;
    return {uint32_t(int32_t(a.l) >> c), uint32_t(int32_t(a.h) >> c), 0};
}
inline Lanes psrlq(Lanes a, uint8_t n) { return n > 63 ? Lanes{} : Lanes{a.q() >> n}; }
inline Lanes pand(Lanes a, Lanes b) { return {a.l & b.l, a.h & b.h, 0}; }
inline Lanes operator&(Lanes a, Lanes b) { return pand(a, b); }
inline void wr64(uint32_t a, Lanes v) { guest_write<uint64_t>(a, v.q()); }

// An MMX register in the low half of an XMM register: the operations of
// Lanes with SSE2's, whose shifts treat a count as MMX's do (too large:
// cleared, or filled with the sign), so no count is checked. The upper
// half is never read: every operation keeps the two 64-bit halves apart.
struct Xmm {
    __m128i v;
    Xmm() : v(_mm_setzero_si128()) {}
    Xmm(uint64_t q) : v(_mm_cvtsi64_si128(int64_t(q))) {}  // NOLINT: implicit on purpose
    Xmm(uint32_t lo_, uint32_t hi_, int) : v(_mm_unpacklo_epi32(_mm_cvtsi32_si128(int(lo_)), _mm_cvtsi32_si128(int(hi_)))) {}
    explicit Xmm(__m128i x) : v(x) {}
    uint64_t q() const { return uint64_t(_mm_cvtsi128_si64(v)); }
};
inline uint32_t lo(Xmm a) { return uint32_t(_mm_cvtsi128_si32(a.v)); }
inline uint32_t hi(Xmm a) { return uint32_t(_mm_cvtsi128_si32(_mm_srli_epi64(a.v, 32))); }
inline Xmm paddd(Xmm a, Xmm b) { return Xmm(_mm_add_epi32(a.v, b.v)); }
inline Xmm psubd(Xmm a, Xmm b) { return Xmm(_mm_sub_epi32(a.v, b.v)); }
inline Xmm pslld(Xmm a, uint8_t n) { return Xmm(_mm_sll_epi32(a.v, _mm_cvtsi32_si128(n))); }
inline Xmm psrld(Xmm a, uint8_t n) { return Xmm(_mm_srl_epi32(a.v, _mm_cvtsi32_si128(n))); }
inline Xmm psrad(Xmm a, uint8_t n) { return Xmm(_mm_sra_epi32(a.v, _mm_cvtsi32_si128(n))); }
inline Xmm psrlq(Xmm a, uint8_t n) { return Xmm(_mm_srl_epi64(a.v, _mm_cvtsi32_si128(n))); }
inline void wr64(uint32_t a, Xmm v) { _mm_storel_epi64(reinterpret_cast<__m128i*>(guest_ptr(a)), v.v); }
// Both lanes the low one's value (movd, then punpckldq x,x).
inline Lanes dup_lo(Lanes a) { return {a.l, a.l, 0}; }
inline Xmm dup_lo(Xmm a) { return Xmm(_mm_shuffle_epi32(a.v, 0)); }

// --- 16-bit lanes in a 64-bit value (the colour arithmetic) ---------------
inline uint16_t w16(uint64_t q, int i) { return uint16_t(q >> (16 * i)); }
template <typename F>
inline uint64_t per_word(F f) {
    uint64_t o = 0;
    for (int i = 0; i < 4; ++i) o |= uint64_t(uint16_t(f(i))) << (16 * i);
    return o;
}
// punpcklbw x,x: the low four bytes b as words b << 8 | b.
inline uint64_t unpack_self(uint32_t x) {
    return per_word([x](int i) { const uint32_t b = (x >> (8 * i)) & 0xff; return (b << 8) | b; });
}
// punpcklwd x,x: words 0,0,1,1.
inline uint64_t punpcklwd_self(uint64_t q) {
    return per_word([q](int i) { return w16(q, i / 2); });
}
inline uint64_t psrlw(uint64_t q, uint8_t n) {
    return n > 15 ? 0 : per_word([=](int i) { return w16(q, i) >> n; });
}
inline uint64_t psllw(uint64_t q, uint8_t n) {
    return n > 15 ? 0 : per_word([=](int i) { return uint32_t(w16(q, i)) << n; });
}
inline uint64_t paddw(uint64_t a, uint64_t b) {
    return per_word([=](int i) { return w16(a, i) + w16(b, i); });
}
inline uint64_t psubw(uint64_t a, uint64_t b) {
    return per_word([=](int i) { return w16(a, i) - w16(b, i); });
}
inline uint64_t pmulhw(uint64_t a, uint64_t b) {
    return per_word([=](int i) {
        return uint32_t(int32_t(int16_t(w16(a, i))) * int16_t(w16(b, i))) >> 16;
    });
}
// packuswb x,x: each signed word saturated to a byte, in both halves.
inline uint32_t packus_lo(uint64_t q) {
    uint32_t out = 0;
    for (int i = 0; i < 4; ++i) {
        const int16_t w = int16_t(w16(q, i));
        out |= uint32_t(w < 0 ? 0 : w > 255 ? 255 : w) << (8 * i);
    }
    return out;
}
inline Lanes packus_self(uint64_t q) {
    const uint32_t o = packus_lo(q);
    return Lanes(o, o, 0);
}

// --- the same colour operations with SSE2 on the low 64 bits ---------------
// SSE2's integer instructions on the low half of an XMM register give the
// same bits as their MMX forms (punpcklbw, psrlw, pmulhw, paddw, packuswb):
// the hot loops use these instead of four 16-bit lanes one at a time.
inline __m128i v_q(uint64_t q) { return _mm_cvtsi64_si128(int64_t(q)); }
inline uint64_t q_v(__m128i v) { return uint64_t(_mm_cvtsi128_si64(v)); }
// punpcklbw x,x of a dword.
inline __m128i v_unpack_self(uint32_t x) {
    const __m128i v = _mm_cvtsi32_si128(int(x));
    return _mm_unpacklo_epi8(v, v);
}
// packuswb x,x: the low dword.
inline uint32_t v_packus_lo(__m128i v) { return uint32_t(_mm_cvtsi128_si32(_mm_packus_epi16(v, v))); }

}  // namespace df::game::mmx
