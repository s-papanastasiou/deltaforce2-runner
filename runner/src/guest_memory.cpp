// SPDX-License-Identifier: GPL-2.0-or-later
#include "guest_memory.h"

#include <sys/mman.h>

#include "log.h"

namespace df {

uint8_t* g_guest_base = nullptr;

namespace {

uint32_t g_scratch_next = mem::kScratchBase;

}  // namespace

bool guest_memory_init() {
    void* p = mmap(nullptr, mem::kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        DF_LOG("cannot reserve %u MB for the game's memory", mem::kSize >> 20);
        return false;
    }
    g_guest_base = static_cast<uint8_t*>(p);
    return true;
}

std::string guest_string(uint32_t addr, uint32_t max) {
    if (addr == 0 || !guest_valid(addr, 1)) return {};
    const char* p = guest_ptr<const char>(addr);
    uint32_t limit = std::min<uint32_t>(max, mem::kSize - addr);
    return std::string(p, strnlen(p, limit));
}

uint32_t guest_put_string(uint32_t addr, uint32_t cap, const std::string& s) {
    if (cap == 0) return 0;
    uint32_t n = std::min<uint32_t>(uint32_t(s.size()), cap - 1);
    std::memcpy(guest_ptr(addr), s.data(), n);
    guest_ptr(addr)[n] = 0;
    return n;
}

uint32_t scratch_alloc(uint32_t size, uint32_t align) {
    uint32_t a = (g_scratch_next + align - 1) & ~(align - 1);
    if (a + size > mem::kScratchEnd) {
        DF_LOG("scratch area full (%u bytes wanted)", size);
        std::abort();
    }
    g_scratch_next = a + size;
    std::memset(guest_ptr(a), 0, size);
    return a;
}

}  // namespace df
