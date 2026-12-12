// SPDX-License-Identifier: GPL-2.0-or-later
#include "native.h"

#include "../perf.h"

#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <string>
#include <map>
#include <vector>

#include "../guest_heap.h"
#include "../log.h"
#include "../win32/async.h"
#include "../profile.h"

namespace df::game {

namespace {

struct Entry {
    const char* name;
    NativeFn fn;
    uint8_t original[2];  // the bytes replaced by `int 0xFD`
    uint64_t calls = 0, verified = 0;
    bool verify = true;  // DF_VERIFY_ONLY can leave it out
    Abi abi = Abi::Exact;
    bool deferred = false;  // NativeDeferred: only with DF_VERIFY
    bool (*when)() = nullptr;  // NativeHook: installed only if this says so, never verified
};

std::map<uint32_t, Entry>& registry() {
    static std::map<uint32_t, Entry> m;
    return m;
}

// The installed natives by address, for the calls (a std::map walk twice
// per call was 4-5% of the walk's time with ~950,000 direct calls a
// second): open addressing, filled by native_install.
constexpr uint32_t kSlots = 1024;  // power of two, well over the natives
struct Slot {
    uint32_t addr = 0;
    Entry* e = nullptr;
};
Slot g_slots[kSlots];
uint32_t slot_of(uint32_t addr) { return (addr * 2654435761u) >> 22; }  // 10 bits
void slots_build() {
    for (Slot& s : g_slots) s = {};
    for (auto& [a, e] : registry()) {
        uint32_t i = slot_of(a);
        while (g_slots[i].e) i = (i + 1) & (kSlots - 1);
        g_slots[i] = {a, &e};
    }
}
inline Entry* find_native(uint32_t addr) {
    for (uint32_t i = slot_of(addr);; i = (i + 1) & (kSlots - 1)) {
        if (g_slots[i].addr == addr && g_slots[i].e) return g_slots[i].e;
        if (!g_slots[i].e) return nullptr;
    }
}

constexpr uint8_t kIntFD[2] = {0xCD, 0xFD};

// --- verification (DF_VERIFY=N: every Nth call of each function) -------------
//
// From the same machine state, run the original code and the native
// version, and compare every register, the MMX/x87 state and all memory
// the game can see, except the code section (the originals patch their own
// instructions; nothing runs those once the native version is in place)
// and the stack below the caller's ESP.

uint32_t g_verify_every = 0;
uint32_t g_code_lo = 0, g_code_hi = 0, g_image_end = 0;

struct Region {
    uint32_t lo, hi;
};

// Data the game keeps inside its code section (DF2's assembly modules
// have no relocations to move it out): compared like other data.
std::vector<Region>& code_data() {
    static std::vector<Region> v;
    return v;
}

std::vector<Region> regions(uint32_t esp) {
    std::vector<Region> rs = {
        {0x10000, 0x20000},                      // system area (TEB: last error)
        {esp, mem::kStackTop},                   // the caller's stack and above
        {g_code_hi, g_image_end},                // data, .bss
        {mem::kMovedData, mem::kMovedData + 0x10000},
    };
    rs.insert(rs.end(), code_data().begin(), code_data().end());
    rs.push_back({mem::kHeapBase, heap_used_end()});  // last: verified_call widens it
    return rs;
}

std::vector<uint8_t> snapshot(const std::vector<Region>& rs) {
    size_t n = 0;
    for (auto& r : rs) n += r.hi - r.lo;
    std::vector<uint8_t> v(n);
    size_t o = 0;
    for (auto& r : rs) {
        std::memcpy(v.data() + o, guest_ptr(r.lo), r.hi - r.lo);
        o += r.hi - r.lo;
    }
    return v;
}

void restore(const std::vector<Region>& rs, const std::vector<uint8_t>& v) {
    size_t o = 0;
    for (auto& r : rs) {
        std::memcpy(guest_ptr(r.lo), v.data() + o, r.hi - r.lo);
        o += r.hi - r.lo;
    }
}

// Returns true when native and original agree.
bool compare(const char* name, Abi abi, const Regs& ro, const Regs& rn, const FpuState& fo, const FpuState& fn,
             const std::vector<Region>& rs, const std::vector<uint8_t>& mo, const std::vector<uint8_t>& mn) {
    bool ok = true;
    const struct {
        const char* n;
        uint32_t o, v;
    } regs[] = {{"eax", ro.eax, rn.eax}, {"ebx", ro.ebx, rn.ebx}, {"ecx", ro.ecx, rn.ecx}, {"edx", ro.edx, rn.edx},
                {"esi", ro.esi, rn.esi}, {"edi", ro.edi, rn.edi}, {"ebp", ro.ebp, rn.ebp}, {"esp", ro.esp, rn.esp},
                {"eip", ro.eip, rn.eip}};
    for (auto& r : regs) {
        // Registers the calling convention leaves to the callee.
        const bool scratch = (abi != Abi::Exact && (!std::strcmp(r.n, "ecx") || !std::strcmp(r.n, "edx"))) ||
                             (abi == Abi::CdeclVoid && !std::strcmp(r.n, "eax"));
        if (!scratch && r.o != r.v) {
            DF_LOG("verify %s: %s original %08x native %08x", name, r.n, r.o, r.v);
            ok = false;
        }
    }
    for (int i = 0; i < 8; ++i)
        if (fo.mm[i] != fn.mm[i]) {
            DF_LOG("verify %s: mm%d original %016llx native %016llx", name, i, (unsigned long long)fo.mm[i],
                   (unsigned long long)fn.mm[i]);
            ok = false;
        }
    if (fo.fptag != fn.fptag || (fo.fpsw & 0x3800) != (fn.fpsw & 0x3800)) {
        DF_LOG("verify %s: x87 tags/top original %04x/%x native %04x/%x", name, fo.fptag, (fo.fpsw >> 11) & 7,
               fn.fptag, (fn.fpsw >> 11) & 7);
        ok = false;
    }
    size_t o = 0;
    int shown = 0, diffs = 0;
    for (auto& r : rs) {
        for (uint32_t a = r.lo; a < r.hi; ++a, ++o)
            if (mo[o] != mn[o]) {
                ++diffs;
                if (shown++ < 12)
                    DF_LOG("verify %s: memory %08x original %02x native %02x", name, a, mo[o], mn[o]);
            }
    }
    if (diffs) {
        DF_LOG("verify %s: %d bytes differ", name, diffs);
        ok = false;
    }
    return ok;
}

void verified_call(uint32_t addr, Entry& e, Regs& r) {
    win32::cs_enter();  // no timer callbacks in between: they would change memory
    const Regs r0 = r;
    const FpuState f0 = cpu_fpu_read();
    const uint32_t ret = guest_read<uint32_t>(r0.esp);
    // Callbacks the function makes may allocate: room above the heap's end.
    auto rs = regions(r0.esp);
    rs.back().hi = std::min<uint32_t>(rs.back().hi + 0x800000, mem::kSize);
    const std::vector<uint8_t> m0 = snapshot(rs);
    // The code section is restored too (the game keeps variables in it,
    // and the originals patch their instructions) but not compared.
    const std::vector<Region> code{{g_code_lo, g_code_hi}};
    const std::vector<uint8_t> c0 = snapshot(code);

    const bool tr = std::getenv("DF_VERIFY_TRACE") != nullptr;
    if (tr) {
        g_trace = true;
        DF_LOG("verify: call %llu esp %08x arg %08x, first run", (unsigned long long)e.calls, r0.esp,
               guest_read<uint32_t>(r0.esp + 4));
    }
    if (std::getenv("DF_VERIFY_SELF")) {  // test of the check itself: the original twice
        cpu_write_code(addr, e.original, 2);
        r.eip = addr;
        cpu_run_guest(r, ret);
        cpu_write_code(addr, kIntFD, 2);
    } else {
        e.fn(r);
    }
    if (r.eip != ret) {  // handed over to the original code: nothing to compare
        win32::cs_leave();
        return;
    }
    const Regs rn = r;
    cpu_fpu_sync();  // the state as the emulator holds it, as for the original below
    const FpuState fn = cpu_fpu_read();
    const std::vector<uint8_t> mn = snapshot(rs);

    // Same starting state, original code.
    restore(rs, m0);
    restore(code, c0);
    cpu_flush_code(g_code_lo, g_code_hi);
    if (tr) DF_LOG("verify: second run");
    cpu_fpu_write(f0);
    cpu_write_code(addr, e.original, 2);
    Regs ro = r0;
    ro.eip = addr;
    cpu_run_guest(ro, ret);
    cpu_write_code(addr, kIntFD, 2);
    const FpuState fo = cpu_fpu_read();
    if (tr) {
        DF_LOG("verify: done");
        g_trace = false;
    }
    const std::vector<uint8_t> mo = snapshot(rs);

    ++e.verified;
    if (!compare(e.name, e.abi, ro, rn, fo, fn, rs, mo, mn))
        cpu_fatal(r0, "native %s (%08x) differs from the original, call %llu", e.name, addr,
                  (unsigned long long)e.calls);
    if (e.verified == 1 || e.verified % 100 == 0)
        DF_LOG("verify %s: %llu calls checked, all identical", e.name, (unsigned long long)e.verified);
    r = ro;  // the original's result (the same)
    win32::cs_leave();
}

}  // namespace

CodeData::CodeData(uint32_t lo, uint32_t hi) { code_data().push_back({lo, hi}); }

NativeRegistrar::NativeRegistrar(uint32_t addr, const char* name, NativeFn fn, Abi abi) {
    Entry e{name, fn, {0, 0}};
    e.abi = abi;
    registry()[addr] = e;
}

bool run_native(Regs& r, uint32_t addr, Entry& e);

Regs call_function(const Regs& at, uint32_t fn, std::initializer_list<uint32_t> args, uint32_t gap) {
    Entry* e = find_native(fn);
    if (!e) {
        Regs a = at;
        a.esp += 64 - gap;  // cpu_call_regs leaves 64 bytes
        return cpu_call_regs(a, fn, args);
    }
    // Native: the stack as a call instruction leaves it, returning to a
    // `hlt` in the thunk area (where cpu_call_regs returns too).
    constexpr uint32_t kReturn = mem::kThunkEnd - 4;
    guest_ptr(kReturn)[0] = 0xF4;
    uint32_t sp = (at.esp - gap) & ~3u;
    for (auto it = std::rbegin(args); it != std::rend(args); ++it) {
        sp -= 4;
        guest_write<uint32_t>(sp, *it);
    }
    sp -= 4;
    guest_write<uint32_t>(sp, kReturn);
    Regs r = at;
    r.esp = sp;
    r.eip = fn;
    run_native(r, fn, *e);
    if (r.eip != kReturn) cpu_run_guest(r, kReturn);  // it handed over to the original code
    return r;                                          // ESP as cpu_call_regs leaves it
}

NativeDeferred::NativeDeferred(uint32_t addr) { registry().at(addr).deferred = true; }

NativeHook::NativeHook(uint32_t addr, const char* name, NativeFn fn, bool (*when)()) {
    Entry e{name, fn, {0, 0}};
    e.when = when;
    e.verify = false;
    registry()[addr] = e;
}

void native_install(uint32_t code_lo, uint32_t code_hi, uint32_t image_end) {
    g_code_lo = code_lo;
    g_code_hi = code_hi;
    g_image_end = image_end;
    // DF_NO_NATIVE: "1" or empty keeps all game code emulated; a list of
    // names ("sky_row,terrain_flat32") only those functions.
    const char* no = std::getenv("DF_NO_NATIVE");
    const std::string skip = no ? "," + std::string(no) + "," : "";
    if (no && (!*no || skip == ",1,")) {
        DF_LOG("DF_NO_NATIVE: all game code runs emulated");
        return;
    }
    if (const char* v = std::getenv("DF_VERIFY")) g_verify_every = uint32_t(std::atoi(v));
    size_t n = 0;
    for (auto it = registry().begin(); it != registry().end();) {
        if ((it->second.deferred && !g_verify_every) || (it->second.when && !it->second.when())) {
            it = registry().erase(it);
            continue;
        }
        if (skip.find("," + std::string(it->second.name) + ",") != std::string::npos) {
            DF_LOG("DF_NO_NATIVE: %s (%08x) runs emulated", it->second.name, it->first);
            it = registry().erase(it);
            continue;
        }
        // DF_VERIFY_ONLY=names: check only these (the others still run natively).
        if (const char* only = std::getenv("DF_VERIFY_ONLY"); only && *only && !it->second.when)
            it->second.verify =
                ("," + std::string(only) + ",").find("," + std::string(it->second.name) + ",") != std::string::npos;
        std::memcpy(it->second.original, guest_ptr(it->first), 2);
        std::memcpy(guest_ptr(it->first), kIntFD, 2);
        ++n, ++it;
    }
    slots_build();
    DF_LOG("%zu game functions run natively%s", n,
           g_verify_every ? " (checked against the original: DF_VERIFY)" : "");
}

std::map<std::pair<uint32_t, uint32_t>, uint64_t> g_callers;  // DF_PERF: (native, return address)

// DF_PERF: the natives by calls (crossings from emulated code), at exit.
void native_report() {
    {
        if (!perf_enabled()) return;
        std::vector<std::pair<uint64_t, const Entry*>> v;
        for (auto& [a, e] : registry())
            if (e.calls) v.push_back({e.calls, &e});
        std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first > y.first; });
        for (size_t i = 0; i < v.size() && i < 15; ++i)
            DF_LOG("perf: native %-24s %llu calls", v[i].second->name, (unsigned long long)v[i].first);
        std::vector<std::pair<uint64_t, std::pair<uint32_t, uint32_t>>> c;
        for (auto& [k, n] : g_callers) c.push_back({n, k});
        std::sort(c.begin(), c.end(), [](auto& x, auto& y) { return x.first > y.first; });
        for (size_t i = 0; i < c.size() && i < 15; ++i)
            DF_LOG("perf: native %-24s from %08x: %llu calls", registry().at(c[i].second.first).name, c[i].second.second,
                   (unsigned long long)c[i].first);
    }
}

bool native_call(Regs& r, uint32_t addr) {
    Entry* e = find_native(addr);
    return e && run_native(r, addr, *e);
}

bool run_native(Regs& r, uint32_t addr, Entry& e) {
    ++e.calls;
    if (perf_enabled() && guest_read<uint32_t>(r.esp) != mem::kThunkEnd - 4)  // not call_function's (direct)
        ++g_callers[{addr, guest_read<uint32_t>(r.esp)}];
    ProfileNative prof(addr);
    if (g_verify_every && e.verify && e.calls % g_verify_every == 0)
        verified_call(addr, e, r);
    else
        e.fn(r);
    return true;
}

}  // namespace df::game
