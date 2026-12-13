// SPDX-License-Identifier: GPL-2.0-or-later
// FUN_00425320: copies rows of 32-bit values from a buffer the width of the
// game's picture into a locked surface. In the Direct3D renderer Df2.exe
// copies its terrain depths into the Direct3D depth buffer with it each
// frame (called from 0x464120): an MMX loop moving 32 bytes per turn, 8% of
// the emulated game's time in that mode (2026-12-13 profile).
//
// FUN_00425320(src, dst, pitch, y0, y1) (__cdecl; keeps EBX, ESI, EDI, EBP):
//   - w = [0xa6df74], the width in values; src or dst 0: returns (no emms).
//   - src += 4 * w * y0 (stored back into the src argument).
//   - y0 < y1: for each row y0..y1-1, (w / 8) * 32 bytes from src to
//     dst + (pitch / 4) * 4 * y (movq mm0..mm3, 32 bytes per turn); the
//     src argument steps on by 4 * w, the dst argument holds the last row's
//     address, the pitch argument (pitch / 4) * 4.
//   - emms.
// The native version copies a row at a time and leaves what the original
// leaves: its arguments as above, MM0..MM3 the last 32 bytes moved.
#include <cstring>

#include "native.h"

namespace df::game {

namespace {

DF_NATIVE_ABI(0x425320, depth_copy, CdeclVoid) {
    const uint32_t src0 = stack_arg(r, 0), dst = stack_arg(r, 1), pitch = stack_arg(r, 2);
    const int32_t y0 = int32_t(stack_arg(r, 3)), y1 = int32_t(stack_arg(r, 4));
    const uint32_t w = guest_read<uint32_t>(0xa6df74);
    r.eax = w;
    if (src0 == 0 || dst == 0) {
        r.ecx = src0;
        ret_near(r);
        return;
    }
    const uint32_t src_stride = 4 * w, dst_stride = (uint32_t(int32_t(pitch) >> 2)) * 4;
    uint32_t src = src0 + src_stride * uint32_t(y0);
    guest_write<uint32_t>(r.esp + 4, src);
    FpuState f = cpu_fpu_read();
    if (y0 < y1) {
        const uint32_t turns = w >> 3, bytes = turns * 32;
        uint32_t d = dst + dst_stride * uint32_t(y0);
        // turns == 0 would loop 2^32 times in the original: no picture is
        // under 8 wide.
        for (int32_t y = y0; y < y1; ++y, src += src_stride, d += dst_stride) {
            guest_write<uint32_t>(r.esp + 8, d);
            if (bytes) std::memcpy(guest_ptr(d), guest_ptr(src), bytes);
        }
        guest_write<uint32_t>(r.esp + 4, src);
        guest_write<uint32_t>(r.esp + 16, dst_stride);
        if (bytes) {
            const uint32_t last = src - src_stride + bytes - 32;
            for (int i = 0; i < 4; ++i) f.mm[i] = guest_read<uint64_t>(last + 8 * uint32_t(i));
            f.fpsw &= ~0x3800;  // MMX instructions set the stack top to 0
        }
        r.eax = d, r.ecx = 0, r.edx = 0;
    } else {
        r.ecx = uint32_t(y1);
    }
    f.fptag = 0xFFFF;  // emms
    cpu_fpu_write(f);
    ret_near(r);
}

}  // namespace

}  // namespace df::game
