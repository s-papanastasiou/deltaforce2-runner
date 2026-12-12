// SPDX-License-Identifier: GPL-2.0-or-later
// Allocator for the guest heap area (guest_memory.h: kHeapBase..kSize).
// Serves VirtualAlloc, GlobalAlloc and LocalAlloc. First fit over a map of
// free ranges, coalesced on free.
#pragma once
#include <cstdint>

namespace df {

// 0 when out of memory. `align` is a power of two (>= 16).
uint32_t heap_alloc(uint32_t size, uint32_t align = 16, bool zero = true);
// Grow or shrink in place if possible, else move (contents kept). 0 on failure
// (the old block stays valid).
uint32_t heap_realloc(uint32_t addr, uint32_t size, bool zero_new = true);
bool heap_free(uint32_t addr);
// Size of the block starting at `addr`, 0 if there is none.
uint32_t heap_size(uint32_t addr);
// The block containing `addr`: its start and size; false if none.
bool heap_find(uint32_t addr, uint32_t& start, uint32_t& size);
uint64_t heap_free_bytes();
// End of the highest block in use (kHeapBase if none).
uint32_t heap_used_end();

}  // namespace df
