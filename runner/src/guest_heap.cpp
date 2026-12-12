// SPDX-License-Identifier: GPL-2.0-or-later
#include "guest_heap.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>

#include "guest_memory.h"

namespace df {

namespace {

std::map<uint32_t, uint32_t>& free_map() {  // start -> size
    static std::map<uint32_t, uint32_t> m{{mem::kHeapBase, mem::kSize - mem::kHeapBase}};
    return m;
}
std::map<uint32_t, uint32_t> g_used;  // start -> size

uint32_t round_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

void release(uint32_t start, uint32_t size) {
    auto& fm = free_map();
    auto [it, ok] = fm.emplace(start, size);
    if (auto next = std::next(it); next != fm.end() && it->first + it->second == next->first) {
        it->second += next->second;
        fm.erase(next);
    }
    if (it != fm.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second == it->first) {
            prev->second += it->second;
            fm.erase(it);
        }
    }
}

}  // namespace

uint32_t heap_used_end() {
    if (g_used.empty()) return mem::kHeapBase;
    auto it = std::prev(g_used.end());
    return it->first + it->second;
}

uint32_t heap_alloc(uint32_t size, uint32_t align, bool zero) {
    align = std::max<uint32_t>(align, 16);
    size = round_up(std::max<uint32_t>(size, 1), 16);
    auto& fm = free_map();
    for (auto it = fm.begin(); it != fm.end(); ++it) {
        const uint32_t start = it->first, len = it->second;
        const uint32_t a = round_up(start, align);
        if (a < start || uint64_t(a - start) + size > len) continue;
        fm.erase(it);
        if (a > start) fm.emplace(start, a - start);
        if (a + size < start + len) fm.emplace(a + size, start + len - (a + size));
        g_used[a] = size;
        if (zero) std::memset(guest_ptr(a), 0, size);
        return a;
    }
    return 0;
}

uint32_t heap_realloc(uint32_t addr, uint32_t size, bool zero_new) {
    auto it = g_used.find(addr);
    if (it == g_used.end()) return 0;
    const uint32_t old = it->second;
    const uint32_t want = round_up(std::max<uint32_t>(size, 1), 16);
    if (want <= old) {
        if (want < old) {
            it->second = want;
            release(addr + want, old - want);
        }
        return addr;
    }
    auto& fm = free_map();
    if (auto f = fm.find(addr + old); f != fm.end() && f->second >= want - old) {
        const uint32_t extra = want - old, fstart = f->first, flen = f->second;
        fm.erase(f);
        if (flen > extra) fm.emplace(fstart + extra, flen - extra);
        if (zero_new) std::memset(guest_ptr(addr + old), 0, extra);
        it->second = want;
        return addr;
    }
    uint32_t n = heap_alloc(want, 16, false);
    if (!n) return 0;
    std::memcpy(guest_ptr(n), guest_ptr(addr), old);
    if (zero_new) std::memset(guest_ptr(n + old), 0, want - old);
    heap_free(addr);
    return n;
}

bool heap_free(uint32_t addr) {
    auto it = g_used.find(addr);
    if (it == g_used.end()) return false;
    release(it->first, it->second);
    g_used.erase(it);
    return true;
}

uint32_t heap_size(uint32_t addr) {
    auto it = g_used.find(addr);
    return it == g_used.end() ? 0 : it->second;
}

bool heap_find(uint32_t addr, uint32_t& start, uint32_t& size) {
    auto it = g_used.upper_bound(addr);
    if (it == g_used.begin()) return false;
    --it;
    if (addr >= it->first + it->second) return false;
    start = it->first;
    size = it->second;
    return true;
}

uint64_t heap_free_bytes() {
    uint64_t n = 0;
    for (auto& [s, l] : free_map()) n += l;
    return n;
}

}  // namespace df
