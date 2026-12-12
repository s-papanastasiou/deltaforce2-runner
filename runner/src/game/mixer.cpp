// SPDX-License-Identifier: GPL-2.0-or-later
// The game's software sound mixer (hand-written assembly in `_TEXT`):
// FUN_00499028, about 4% of a mission's time emulated, and more in the
// emulator itself: it keeps its channels' positions in the code section
// and writes 18 of them per output sample, each a store into a page of
// translated code (the emulator's slow path). 2026-12-12 profile.
//
// FUN_00499028() (no arguments; pusha .. popa: every register kept):
//   - FUN_0049a7fb (the volume set-up) first, emulated: it patches each
//     channel's volume code (below) from the channels' volumes.
//   - [0xe07404] set: the buffer at [0xe07408] cleared, [0xe07430] dwords.
//   - else [0xe07430] stereo 16-bit samples mixed into [0xe07408], in four
//     blocks of ([0xe07430] + 4) >> 2 ([0x499014], counts [0x49901c],
//     [0x499018], [0x499010] in the code section). Per sample:
//       esi, ebp (left, right) = the previous sample's >> 2 (sar);
//       the music stream (0x49909f): position [0x497b3e] += [0x497b3a]
//         (22.10 fixed point; a carry: the stream's end, 0x49a76f), the
//         byte pair at ((pos sar 10) & ~1) + [0x497b32], each - 0x80, times
//         [0x497b56] / [0x497b5a] (imul), added;
//       16 channels, code at C = 0x4990ea + 0x40 i: position [imm C+1]
//         (0x496b7e + 0x40 i) += step (imm at C+6; a carry: the sound's end,
//         the jb at C+0xa), byte [(pos sar 10) + imm C+0x1c] - 0x80 = s;
//         left += shift(s * kL) (8 bytes of code at C+0x26 computing s * kL
//         with lea/shl/add/sub, from the table at 0x4ab9d0; a shl/sar at
//         C+0x2e from 0x498100), right likewise (C+0x33, C+0x3b);
//       the effect routine [0x49aacc] (below);
//       clamped to +-0x7fff, stored, edi += 4.
//     After each block: [0x499020]/[0x499024] = esi/ebp, each channel's
//     step [B+8] += [B+0x38] (B = 0x496b72 + 0x40 i) and into its code.
//
// Here the mixing runs natively: the volume code is decoded once per call
// (after the set-up) into multipliers and shifts, and decoded again after
// a sound's or the music's end. Those ends (every few hundred samples for
// the music, which streams in short pieces) run the original handler,
// emulated, from the jb to its jump back into the loop: it makes callbacks
// into the game and patches the next sound in. Whatever is not recognised
// (volume code of other forms, the reverbs) hands over to the original
// code at the very instruction, with every register and memory value as
// the original has them there, and the original finishes the call.
#include <cstring>

#include "../log.h"
#include "native.h"

namespace df::game {

namespace {

inline uint32_t rd(uint32_t a) { return guest_read<uint32_t>(a); }
inline void wr(uint32_t a, uint32_t v) { guest_write<uint32_t>(a, v); }
inline uint8_t rd8(uint32_t a) { return guest_read<uint8_t>(a); }
inline uint32_t sar(uint32_t v, uint32_t n) { return uint32_t(int32_t(v) >> (n & 31)); }

constexpr uint32_t kSetup = 0x49a7fb, kAfterSetup = 0x49902e, kLoopCode = 0x4990ea, kEffectCall = 0x4994ea,
                   kMusicCarry = 0x4990aa, kChannels = 16;
// Data in the code section (DF_VERIFY compares it): channels and their
// queued sounds, the music streams, the random seed, the counters and the
// mixing code itself (its step immediates are written here), the effects'
// settings and delay lines.
const CodeData kChannelData(0x496b72, 0x497f72);
const CodeData kSeed(0x498348, 0x49834c);
const CodeData kLoop(0x499010, 0x4994ea);
const CodeData kEffects(0x49aabc, 0x4aaadc);

// Flags of `add a, b` (the jb to a sound's end follows one).
uint32_t add_flags(uint32_t eflags, uint32_t a, uint32_t b) {
    const uint32_t r = a + b;
    uint32_t f = eflags & ~0x8d5u;
    if (r < a) f |= 0x001;                                  // CF
    if (!__builtin_parity(r & 0xff)) f |= 0x004;            // PF
    if ((a ^ b ^ r) & 0x10) f |= 0x010;                     // AF
    if (r == 0) f |= 0x040;                                 // ZF
    if (r & 0x80000000u) f |= 0x080;                        // SF
    if (((a ^ r) & (b ^ r)) & 0x80000000u) f |= 0x800;      // OF
    return f;
}

// The volume code: 8 bytes computing EAX from EBX with lea, mov eax,imm,
// shl eax,n, sar eax,1, neg eax, add/sub eax,ebx, add eax,eax, and nop,
// mov ecx,ecx, shr ecx,0 (which change nothing): the table at 0x4ab9d0,
// indexed by volume -32..31. Returns false for anything else. Evaluated
// for EBX = x.
bool eval_volume(const uint8_t* c, uint32_t x, uint32_t eax_in, uint32_t& out) {
    uint32_t eax = eax_in;
    const uint32_t ebx = x;
    unsigned i = 0;
    while (i < 8) {
        const uint8_t op = c[i];
        if (op == 0x90) {  // nop
            ++i;
        } else if (op == 0x8b && i + 1 < 8 && c[i + 1] == 0xc9) {  // mov ecx,ecx
            i += 2;
        } else if (op == 0xf7 && i + 1 < 8 && c[i + 1] == 0xd8) {  // neg eax
            eax = 0u - eax;
            i += 2;
        } else if (op == 0xd1 && i + 1 < 8 && c[i + 1] == 0xf8) {  // sar eax,1
            eax = sar(eax, 1);
            i += 2;
        } else if (op == 0xc1 && i + 3 <= 8 && c[i + 1] == 0xe9 && c[i + 2] == 0) {  // shr ecx,0
            i += 3;
        } else if (op == 0xb8 && i + 5 <= 8) {  // mov eax,imm32
            std::memcpy(&eax, c + i + 1, 4);
            i += 5;
        } else if (op == 0xc1 && i + 3 <= 8 && c[i + 1] == 0xe0) {  // shl eax,n
            eax <<= (c[i + 2] & 31);
            i += 3;
        } else if ((op == 0x03 || op == 0x2b) && i + 2 <= 8 && (c[i + 1] == 0xc3 || c[i + 1] == 0xc0)) {
            const uint32_t v = c[i + 1] == 0xc3 ? ebx : eax;  // add/sub eax,ebx / eax,eax
            eax = op == 0x03 ? eax + v : eax - v;
            i += 2;
        } else if (op == 0x8d && i + 3 <= 8) {  // lea eax,[...] with a SIB byte
            const uint8_t modrm = c[i + 1], sib = c[i + 2];
            const unsigned mod = modrm >> 6;
            if ((modrm & 0x3f) != 0x04 || mod == 3) return false;  // reg eax, rm = SIB
            const unsigned scale = 1u << (sib >> 6), index = (sib >> 3) & 7, base = sib & 7;
            auto reg = [&](unsigned r, uint32_t& v) {
                if (r == 0) v = eax;
                else if (r == 3) v = ebx;
                else return false;
                return true;
            };
            uint32_t iv, bv = 0, disp = 0;
            if (!reg(index, iv)) return false;
            unsigned len = 3;
            if (base == 5 && mod == 0) {  // no base, disp32
                if (i + 7 > 8) return false;
                std::memcpy(&disp, c + i + 3, 4);
                len = 7;
            } else {
                if (!reg(base, bv)) return false;
                if (mod == 1) {
                    if (i + 4 > 8) return false;
                    disp = uint32_t(int32_t(int8_t(c[i + 3])));
                    len = 4;
                } else if (mod == 2) {
                    if (i + 7 > 8) return false;
                    std::memcpy(&disp, c + i + 3, 4);
                    len = 7;
                }
            }
            eax = bv + iv * scale + disp;
            i += len;
        } else {
            return false;
        }
    }
    out = eax;
    return true;
}

// The multiplier the volume code applies (it must be EBX * k whatever EAX
// was before).
bool decode_volume(uint32_t addr, int32_t& k) {
    uint8_t c[8];
    std::memcpy(c, guest_ptr(addr), 8);
    // Linear in EBX (s - 0x80: -128..127), whatever EAX was before.
    uint32_t a, b, z, n;
    if (!eval_volume(c, 1, 0x5a5a5a5a, a) || !eval_volume(c, 7, 0xa5a5a5a5, b) ||
        !eval_volume(c, 0, 0x12345678, z) || !eval_volume(c, uint32_t(-127), 0x0f0f0f0f, n))
        return false;
    if (z != 0 || b != a * 7 || n != a * uint32_t(-127)) return false;
    k = int32_t(a);
    return true;
}

// shl/sar/shr eax,n (3 bytes).
struct Shift {
    uint8_t kind, n;  // 4 shl, 5 shr, 7 sar
    uint32_t apply(uint32_t v) const {
        return kind == 4 ? v << n : kind == 5 ? v >> n : sar(v, n);
    }
};
bool decode_shift(uint32_t addr, Shift& s) {
    const uint8_t* c = guest_ptr(addr);
    if (c[0] != 0xc1) return false;
    const uint8_t m = c[1];
    if (m != 0xe0 && m != 0xe8 && m != 0xf8) return false;
    s.kind = uint8_t((m >> 3) & 7);
    s.n = c[2] & 31;
    return true;
}

struct Channel {
    uint32_t pos_addr, step, base, carry_to;
    int32_t kl, kr;
    Shift sl, sr;
};

// The fixed bytes of a channel's code (the rest is patched).
bool channel_code_ok(uint32_t c, uint32_t i) {
    const uint8_t* p = guest_ptr(c);
    const uint32_t pos = 0x496b7e + 0x40 * i;
    uint32_t a1, a2;
    std::memcpy(&a1, p + 1, 4);
    std::memcpy(&a2, p + 0x13, 4);
    return p[0] == 0xa1 && a1 == pos && p[5] == 0x05 && p[0xa] == 0x0f && p[0xb] == 0x82 && p[0x10] == 0x33 &&
           p[0x11] == 0xdb && p[0x12] == 0xa3 && a2 == pos && p[0x17] == 0xc1 && p[0x18] == 0xf8 &&
           p[0x19] == 0x0a && p[0x1a] == 0x8a && p[0x1b] == 0x98 && p[0x20] == 0x81 && p[0x21] == 0xeb &&
           rd(c + 0x22) == 0x80 && p[0x31] == 0x03 && p[0x32] == 0xf0 && p[0x3e] == 0x03 && p[0x3f] == 0xe8;
}

// The effect routines [0x49aacc] can point at (0x49aaac's table): none
// (0x4aaadc, a ret), two reverbs (0x4aaadd, 0x4aab30) and a filter
// (0x4aab83). The missions use none, the menus the filter; the reverbs
// were never seen (2026-12-12): they run emulated (handed over).
enum class Effect { None, Filter, Unknown };
Effect effect_of(uint32_t fn) {
    if (fn == 0x4aaadc && rd8(0x4aaadc) == 0xc3) return Effect::None;
    if (fn == 0x4aab83) {
        // Its code but for the patched shift count and mask, checked once.
        static const bool ok = [] {
            const uint8_t a[] = {0x8b, 0x15, 0xd8, 0xaa, 0x49, 0x00, 0x8b, 0x0d, 0xd4, 0xaa, 0x49, 0x00};
            return std::memcmp(guest_ptr(0x4aab83), a, sizeof a) == 0 && rd8(0x4aaba8) == 0xc1 &&
                   rd8(0x4aaba9) == 0xf8 && rd8(0x4aabab) == 0x81 && rd8(0x4aabac) == 0xe1 && rd8(0x4aabc1) == 0xc3;
        }();
        return ok ? Effect::Filter : Effect::Unknown;
    }
    return Effect::Unknown;
}

// FUN_004aab83: a running sum over a delay line.
void filter(uint32_t& eax, uint32_t& ecx, uint32_t& edx, uint32_t& esi, uint32_t& ebp) {
    edx = rd(0x49aad8);
    ecx = rd(0x49aad4);
    eax = rd(ecx * 4 + 0x49aadc);
    edx -= eax;
    eax = ebp + esi;
    edx += eax;
    wr(ecx * 4 + 0x49aadc, eax);
    eax = edx;
    ++ecx;
    eax = sar(eax, rd8(0x4aabaa));
    ecx &= rd(0x4aabad);
    ebp += eax;
    esi += eax;
    wr(0x49aad8, edx);
    wr(0x49aad4, ecx);
}

DF_NATIVE(0x499028, sound_mix) {
    // pusha
    const Regs entry = r;
    uint32_t sp = r.esp;
    for (uint32_t v : {r.eax, r.ecx, r.edx, r.ebx, r.esp, r.ebp, r.esi, r.edi}) {
        sp -= 4;
        wr(sp, v);
    }
    // call FUN_0049a7fb (emulated: it patches the volume code)
    Regs at = r;
    at.esp = sp;
    Regs s = call_function(at, kSetup, {}, 0);
    s.esp = sp;
    s.eip = kAfterSetup;

    auto finish = [&] {  // popa; ret
        r = entry;
        ret_near(r);
    };

    if (rd(0xe07404) != 0) {  // silence
        const uint32_t n = rd(0xe07430);
        std::memset(guest_ptr(rd(0xe07408)), 0, size_t(n) * 4);
        finish();
        return;
    }

    // The channels' code, decoded.
    Channel ch[kChannels];
    auto decode = [&] {
        bool ok = true;
        for (uint32_t i = 0; ok && i < kChannels; ++i) {
            const uint32_t c = kLoopCode + 0x40 * i;
            Channel& h = ch[i];
            ok = channel_code_ok(c, i) && decode_volume(c + 0x26, h.kl) && decode_shift(c + 0x2e, h.sl) &&
                 decode_volume(c + 0x33, h.kr) && decode_shift(c + 0x3b, h.sr);
            h.pos_addr = 0x496b7e + 0x40 * i;
            h.step = rd(c + 6);
            h.base = rd(c + 0x1c);
            h.carry_to = c + 0x10 + rd(c + 0xc);
        }
        return ok;
    };
    if (!decode()) {  // e.g. the first call: no volume code yet
        r = s;        // the original from the instruction after the call
        return;
    }

    uint32_t eax = s.eax, ebx = s.ebx, ecx = s.ecx, edx = s.edx, esi = s.esi, edi = s.edi, ebp = s.ebp;
    uint32_t eflags = s.eflags;
    uint32_t pos[kChannels];
    for (uint32_t i = 0; i < kChannels; ++i) pos[i] = rd(ch[i].pos_addr);
    uint32_t count = 0;  // [0x499010]
    // The music stream (its end changes them).
    uint32_t m_pos = rd(0x497b3e), m_step = 0, m_base = 0, m_vl = 0, m_vr = 0;
    auto load_music = [&] {
        m_step = rd(0x497b3a), m_base = rd(0x497b32), m_vl = rd(0x497b56), m_vr = rd(0x497b5a);
    };
    load_music();

    // What the original keeps in memory as it goes, and its registers.
    auto store = [&] {
        for (uint32_t i = 0; i < kChannels; ++i) wr(ch[i].pos_addr, pos[i]);
        wr(0x497b3e, m_pos);
        wr(0x499010, count);
    };
    auto regs = [&](uint32_t eip) {
        Regs g = s;
        g.eax = eax, g.ebx = ebx, g.ecx = ecx, g.edx = edx, g.esi = esi, g.edi = edi, g.ebp = ebp;
        g.eflags = eflags;
        g.eip = eip;
        return g;
    };
    // The original from `eip` to the end of the call.
    auto hand_over = [&](uint32_t eip) {
        static uint64_t n = 0;
        if (++n == 1 || n % 1000 == 0)
            DF_LOG("mixer: %llu calls finished by the original (from %08x)", (unsigned long long)n, eip);
        store();
        r = regs(eip);
    };
    // A sound's or the music's end: its handler (emulated: callbacks into
    // the game, the next sound patched in) up to its jump back to `back`;
    // then on here with what it changed. False: handed over instead.
    auto run_handler = [&](uint32_t eip, uint32_t back) {
        store();
        Regs g = regs(eip);
        cpu_run_guest(g, back);
        eax = g.eax, ebx = g.ebx, ecx = g.ecx, edx = g.edx, esi = g.esi, edi = g.edi, ebp = g.ebp;
        eflags = g.eflags;
        if (g.esp != s.esp || !decode()) {
            count = rd(0x499010);
            for (uint32_t i = 0; i < kChannels; ++i) pos[i] = rd(ch[i].pos_addr);
            m_pos = rd(0x497b3e);
            hand_over(back);
            return false;
        }
        for (uint32_t i = 0; i < kChannels; ++i) pos[i] = rd(ch[i].pos_addr);
        m_pos = rd(0x497b3e);
        count = rd(0x499010);
        load_music();
        return true;
    };

    // 0x49904a
    edi = rd(0xe07408);
    eax = rd(0xe07430);
    wr(0x49901c, eax);
    eax = (eax + 4) >> 2;
    wr(0x499014, eax);
    wr(0x499018, 4);
    uint8_t* const base = guest_base();
    for (;;) {
        // 0x49906f: the next block's length.
        const uint32_t len = rd(0x499014);
        eax = len;
        const uint32_t left = rd(0x49901c);
        const uint32_t rem = left - len;
        wr(0x49901c, rem);
        if (int64_t(int32_t(left)) - int32_t(len) < 0) {  // jge not taken: the last, short block
            eax = len + rem;
            if (eax == 0 || int64_t(int32_t(len)) + int32_t(rem) < 0) break;  // jle: done
        }
        count = eax;
        wr(0x499010, count);
        esi = rd(0x499020);
        ebp = rd(0x499024);
        const Effect fx = effect_of(rd(0x49aacc));
        {
            static uint32_t last = 0;
            if (rd(0x49aacc) != last) {
                last = rd(0x49aacc);
                DF_LOG("mixer: effect routine %08x", last);
            }
        }
        for (;;) {
            // 0x499099
            esi = sar(esi, 2);
            ebp = sar(ebp, 2);
            // The music stream.
            eax = m_pos + m_step;
            if (eax < m_pos) {
                eflags = add_flags(eflags, m_pos, m_step);
                if (!run_handler(kMusicCarry + 6 + rd(kMusicCarry + 2), 0x4990b0)) return;
            }
            // 0x4990b0
            m_pos = eax;
            eax = sar(eax, 10);
            ecx = m_base;
            eax &= 0xfffffffe;
            ebx = base[uint32_t(eax + ecx)];
            edx = base[uint32_t(eax + ecx + 1)];
            ebx = uint32_t(int32_t(ebx - 0x80) * int32_t(m_vl));
            esi += ebx;
            edx = uint32_t(int32_t(edx - 0x80) * int32_t(m_vr));
            ebp += edx;
            // The channels.
            for (uint32_t i = 0; i < kChannels; ++i) {
                eax = pos[i] + ch[i].step;
                if (eax < pos[i]) {
                    eflags = add_flags(eflags, pos[i], ch[i].step);
                    if (!run_handler(ch[i].carry_to, kLoopCode + 0x40 * i + 0x10)) return;
                }
                // C + 0x10
                const Channel& h = ch[i];
                pos[i] = eax;
                ebx = uint32_t(base[uint32_t(sar(eax, 10) + h.base)]) - 0x80;
                esi += h.sl.apply(ebx * uint32_t(h.kl));
                eax = h.sr.apply(ebx * uint32_t(h.kr));
                ebp += eax;
            }
            // The effect.
            wr(s.esp - 4, kEffectCall + 6);  // the call's return address
            switch (fx) {
            case Effect::None:
                break;
            case Effect::Filter:
                filter(eax, ecx, edx, esi, ebp);
                break;
            case Effect::Unknown:
                hand_over(kEffectCall);
                return;
            }
            // 0x4994f0: clamp and store.
            ebx = 0x7fff;
            if (int32_t(esi) > int32_t(ebx)) esi = ebx;
            if (int32_t(ebp) > int32_t(ebx)) ebp = ebx;
            ebx = uint32_t(-int32_t(ebx));
            if (int32_t(esi) < int32_t(ebx)) esi = ebx;
            if (int32_t(ebp) < int32_t(ebx)) ebp = ebx;
            guest_write<uint16_t>(edi, uint16_t(esi));
            guest_write<uint16_t>(edi + 2, uint16_t(ebp));
            edi += 4;
            if (int32_t(--count) <= 0) break;
        }
        // 0x499525: the block's end.
        store();
        wr(0x499020, esi);
        wr(0x499024, ebp);
        for (uint32_t i = 0; i < kChannels; ++i) {
            const uint32_t b = 0x496b72 + 0x40 * i;
            eax = rd(b + 8) + rd(b + 0x38);
            wr(b + 8, eax);
            Channel& h = ch[i];
            if (eax != h.step) {  // into its add's immediate, as the original
                cpu_write_code(kLoopCode + 0x40 * i + 6, &eax, 4);
                h.step = eax;
            }
        }
        const uint32_t blocks = rd(0x499018) - 1;
        wr(0x499018, blocks);
        if (int32_t(blocks) <= 0) break;
    }
    finish();
}

}  // namespace

}  // namespace df::game
