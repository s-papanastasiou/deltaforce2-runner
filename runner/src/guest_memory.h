// SPDX-License-Identifier: GPL-2.0-or-later
// The game's 32-bit address space, as one block of host memory.
//
// Guest address A lives at host address base + A. The emulator maps the
// same block (cpu_unicorn.cpp), so the Windows replacement and, later,
// decompiled game code read and write game memory directly through
// guest_ptr() / guest_ref(), without going through the emulator.
//
// Layout (guest addresses):
//   0x00000000-0x0000ffff  not mapped: null-pointer accesses fault
//   0x00010000-0x0001ffff  system area: GDT, ring-0 entry stub, TEB, PEB
//   0x00020000-0x0002ffff  import thunks (one `int FEh` per imported function)
//   0x00030000-0x000fffff  free (small runner-owned data: strings, tables)
//   0x00100000-0x001fffff  main thread stack
//   0x00400000-0x00d59fff  Df2.exe image
//   0x01000000-kSize       heap (VirtualAlloc, GlobalAlloc, LocalAlloc)
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

namespace df {

namespace mem {

constexpr uint32_t kSize = 0x20000000;  // 512 MB, reserved lazily
constexpr uint32_t kNullGuard = 0x10000;
constexpr uint32_t kSysBase = 0x10000;
constexpr uint32_t kThunkBase = 0x20000;
constexpr uint32_t kThunkEnd = 0x30000;
constexpr uint32_t kScratchBase = 0x30000;
constexpr uint32_t kScratchEnd = 0x100000;
constexpr uint32_t kStackBase = 0x100000;
constexpr uint32_t kStackTop = 0x200000;
constexpr uint32_t kMovedData = 0xF00000;  // game data moved out of code pages (game_patches.h)
constexpr uint32_t kHeapBase = 0x1000000;

}  // namespace mem

// Reserve the block. Once, before anything else touches guest memory.
bool guest_memory_init();
// Inline: native game code reads and writes game memory per pixel.
extern uint8_t* g_guest_base;
inline uint8_t* guest_base() { return g_guest_base; }

inline bool guest_valid(uint32_t addr, uint32_t len) {
    return addr >= mem::kNullGuard && addr <= mem::kSize && len <= mem::kSize - addr;
}

template <typename T = uint8_t>
inline T* guest_ptr(uint32_t addr) {
    return reinterpret_cast<T*>(guest_base() + addr);
}

template <typename T>
inline T guest_read(uint32_t addr) {
    T v;
    std::memcpy(&v, guest_base() + addr, sizeof v);
    return v;
}

template <typename T>
inline void guest_write(uint32_t addr, T v) {
    std::memcpy(guest_base() + addr, &v, sizeof v);
}

// A NUL-terminated string in guest memory ("" for a null pointer).
std::string guest_string(uint32_t addr, uint32_t max = 4096);
// Copy `s` with its NUL to guest memory at `addr`, at most `cap` bytes
// (truncated, still terminated). Returns the length written without the NUL.
uint32_t guest_put_string(uint32_t addr, uint32_t cap, const std::string& s);

// Bump allocator for small runner-owned data in the scratch area (command
// line, environment block, ...). Never freed.
uint32_t scratch_alloc(uint32_t size, uint32_t align = 4);

}  // namespace df
