// SPDX-License-Identifier: GPL-2.0-or-later
// The copy of each finished frame from the game's back buffer to the
// locked DirectDraw surface: FUN_0047a5c0. At 1024x768 it was 16% of a
// mission's time when emulated (2026-12-10 profile): an MMX loop moving 16
// bytes per turn, about 200,000 turns per frame.
//
// FUN_0047a5c0() (no arguments; keeps EBX, ESI, EDI, EBP):
//   - 32-bit buffer on a 24-bit display: FUN_0047a4c0 does it instead.
//   - row bytes = width [0xe0f9e0] * bits [0xe0fa34] / 8; the first row
//     [0xe0fa4c] of the buffer at [0x50bc64].
//   - FUN_0047a370 locks the surface (its pitch to [0xe0fa1c]) and returns
//     its address; none: return.
//   - a smaller picture than the surface is centred ([0xe0f9e8], [0xe0f9ec]:
//     the surface's size; [0xe0f9e4]: the picture's height).
//   - rows [0xe0fa4c] .. [0xe0fa50]: copied as they are when the surface's
//     red mask [0xe0fa38] has bits 16..23, else each dword shifted left 8.
//   - emms; FUN_0047a3b0 unlocks.
// The native version copies a row at a time and leaves what the original
// leaves (MM0/MM1 hold the last 16 bytes it moved).
#include <cstring>

#include "../guest_memory.h"
#include "native.h"

namespace df::game {

namespace {

constexpr uint32_t kLock = 0x47a370, kUnlock = 0x47a3b0, kCopy24 = 0x47a4c0;

inline uint32_t rd(uint32_t a) { return guest_read<uint32_t>(a); }

DF_NATIVE_ABI(0x47a5c0, present_copy, CdeclVoid) {
    const uint32_t entry = r.esp;
    const uint32_t bpp = rd(0xe0fa34);
    if (bpp == 0x20 && rd(0x50bc6c) == 0x18) {
        Regs at = r;
        at.esp = entry - 4 - 0x18 - 4;  // ebp, locals, ebx
        const Regs after = call_function(at, kCopy24, {}, 0);
        r.eax = after.eax, r.ecx = after.ecx, r.edx = after.edx;
        ret_near(r);
        return;
    }
    const uint32_t row = (rd(0xe0f9e0) * bpp) >> 3;
    uint32_t src = rd(0xe0fa4c) * row + rd(0x50bc64);

    Regs at = r;
    at.esp = entry - 4 - 0x18 - 4;
    Regs after = call_function(at, kLock, {}, 0);
    const uint32_t dst = after.eax;
    if (dst == 0) {
        r.eax = 0, r.ecx = 0, r.edx = after.edx;
        ret_near(r);
        return;
    }
    uint32_t xoff = 0;
    if (rd(0xe0f9e0) != rd(0xe0f9e8)) xoff = ((rd(0xe0f9e8) - rd(0xe0f9e0)) >> 1) * (rd(0xe0fa34) >> 3);
    uint32_t y, y_end;
    if (rd(0xe0f9e4) != rd(0xe0f9ec)) {
        const uint32_t top = rd(0xe0fa4c);
        y = ((rd(0xe0f9ec) - rd(0xe0f9e4)) >> 1) + top;
        y_end = rd(0xe0fa50) - top + y;
    } else {
        y = rd(0xe0fa4c);
        y_end = rd(0xe0fa50);
    }

    FpuState f = cpu_fpu_read();
    if (rd(0xe0fa38) & 0xff0000) {
        const uint32_t bytes = (row >> 4) * 16;
        if (y < y_end) {
            for (; y < y_end; ++y, src += row) {
                const uint32_t d = rd(0xe0fa1c) * y + xoff + dst;
                if (bytes) std::memmove(guest_ptr(d), guest_ptr(src), bytes);
            }
            // The last turn's movq mm0/mm1 (row >= 16 bytes, as always).
            const uint32_t last = src - row + bytes - 16;
            f.mm[0] = guest_read<uint64_t>(last);
            f.mm[1] = guest_read<uint64_t>(last + 8);
            f.fpsw &= ~0x3800;  // MMX instructions set the stack top to 0
        }
    } else {
        const uint32_t dwords = row >> 2;
        for (; y < y_end; ++y, src += row) {
            const uint32_t d = rd(0xe0fa1c) * y + xoff + dst;
            for (uint32_t i = 0; i < dwords; ++i) guest_write<uint32_t>(d + 4 * i, rd(src + 4 * i) << 8);
        }
    }
    f.fptag = 0xFFFF;  // emms
    cpu_fpu_write(f);

    at.esp = entry - 4 - 0x18 - 4 - 8;  // and esi, edi
    after = call_function(at, kUnlock, {}, 0);
    r.eax = after.eax, r.ecx = after.ecx, r.edx = after.edx;
    ret_near(r);
}

}  // namespace

}  // namespace df::game
