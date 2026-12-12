// SPDX-License-Identifier: GPL-2.0-or-later
// Game functions replaced by native C++ (the decompilation, one function at
// a time).
//
// A replaced function's first two bytes become `int 0xFD`; the CPU's
// interrupt hook then calls the native version with the registers, and the
// native version does what the original would have, ending with the return
// (see ret_near). Replacements must leave every register and memory value
// the callers can observe exactly as the original code does.
// DF_NO_NATIVE=1 runs the original code everywhere (for comparisons).
// DF_VERIFY=N runs every Nth call of each replaced function both ways from
// the same state and stops at the first difference (game/native.cpp).
#pragma once
#include <cstdint>
#include <initializer_list>
#include <iterator>

#include "../cpu.h"
#include "../guest_memory.h"

namespace df::game {

using NativeFn = void (*)(Regs& r);

// What DF_VERIFY compares on return. Exact: every register (hand-written
// assembly, whose callers may use anything). Cdecl: the compiled game's
// __cdecl functions keep EBX, ESI, EDI, EBP and leave EAX (result), ECX and
// EDX to the callee, so ECX and EDX are not compared; CdeclVoid: nor EAX.
enum class Abi { Exact, Cdecl, CdeclVoid };

struct NativeRegistrar {
    NativeRegistrar(uint32_t addr, const char* name, NativeFn fn, Abi abi = Abi::Exact);
};

// A native version that is slower than the emulated one on its own (a
// small function called very often: each crossing costs more than its
// work) until its callers are native too. It is only installed for
// DF_VERIFY, so it is checked but the game normally runs the original.
struct NativeDeferred {
    explicit NativeDeferred(uint32_t addr);
};

// A change inside the game's code rather than a replacement of a function
// (it continues wherever it sets EIP), installed only when `when()` is
// true at start-up, and never checked by DF_VERIFY (no function to compare).
struct NativeHook {
    NativeHook(uint32_t addr, const char* name, NativeFn fn, bool (*when)());
};
#define DF_HOOK(ADDR, NAME, WHEN) \
    static void NAME(::df::Regs& r); \
    static ::df::game::NativeHook NAME##_reg(ADDR, #NAME, NAME, WHEN); \
    static void NAME(::df::Regs& r)

// Variables the game keeps in its code section, [lo, hi): DF_VERIFY
// compares them like other data (it restores the code section but does
// not compare it, since the originals patch their own instructions).
struct CodeData {
    CodeData(uint32_t lo, uint32_t hi);
};

// Patch the registered functions into the loaded image. The code section
// [code_lo, code_hi) and the image's end are for DF_VERIFY's comparisons.
void native_install(uint32_t code_lo, uint32_t code_hi, uint32_t image_end);
// From the CPU's interrupt hook: `int 0xFD` at `addr`. False if none there.
bool native_call(Regs& r, uint32_t addr);
// DF_PERF: log the natives most often entered from emulated code.
void native_report();

// Stack argument i (0-based) on entry, before the native code changed ESP.
inline uint32_t stack_arg(const Regs& r, int i) { return guest_read<uint32_t>(r.esp + 4 + 4 * uint32_t(i)); }
// `ret` (the caller removes the arguments).
inline void ret_near(Regs& r) {
    r.eip = guest_read<uint32_t>(r.esp);
    r.esp += 4;
}

#define DF_NATIVE(ADDR, NAME) \
    static void NAME(::df::Regs& r); \
    static ::df::game::NativeRegistrar NAME##_reg(ADDR, #NAME, NAME); \
    static void NAME(::df::Regs& r)

// A native for a function the callers treat with another convention (Abi).
#define DF_NATIVE_ABI(ADDR, NAME, ABI) \
    static void NAME(::df::Regs& r); \
    static ::df::game::NativeRegistrar NAME##_reg(ADDR, #NAME, NAME, ::df::game::Abi::ABI); \
    static void NAME(::df::Regs& r)

// --- decompiled __cdecl functions ---------------------------------------------
//
// The arguments of a __cdecl call: a[i] is stack argument i (32 bits).
// Calls from here to game code that is still emulated go below the
// caller's stack (call_cdecl).
struct Args {
    const Regs& r;
    uint32_t operator[](int i) const { return stack_arg(r, i); }
    int32_t i(int n) const { return int32_t(stack_arg(r, n)); }
};

// Call a __cdecl game function with the registers `at` (ESP: the stack
// goes below it): its native version directly when it has one (no
// emulator, no crossing), else the original code. Returns the registers
// after it. `gap`: bytes left free below `at.esp` before the arguments (0:
// the call exactly where the original makes it; assembly may save ESP).
Regs call_function(const Regs& at, uint32_t fn, std::initializer_list<uint32_t> args, uint32_t gap = 64);

// Call a __cdecl game function from decompiled code; returns its EAX.
inline uint32_t call_cdecl(const Args& a, uint32_t fn, std::initializer_list<uint32_t> args) {
    return call_function(a.r, fn, args).eax;
}

// The stack frame of a decompiled function: locals that game code sees (it
// gets their address) live in guest memory below the caller's stack, and
// calls go right below them. Allocate as the original does (its pushes and
// locals) and calls happen at the original's ESP. Not compared by
// DF_VERIFY (below the caller's ESP).
class Frame {
public:
    explicit Frame(const Args& a) : regs_(a.r) {}
    uint32_t alloc(uint32_t bytes) {
        regs_.esp = (regs_.esp - bytes) & ~3u;
        return regs_.esp;
    }
    // Room below the frame for data no call outlives (calls overwrite it).
    uint32_t scratch(uint32_t bytes) const { return (regs_.esp - bytes) & ~3u; }
    uint32_t call(uint32_t fn, std::initializer_list<uint32_t> args) const {
        return call_function(regs_, fn, args, 0).eax;
    }
    // With some registers as the original code has them at the call (for
    // assembly that may read them).
    Regs call_regs(Regs at, uint32_t fn, std::initializer_list<uint32_t> args) const {
        at.esp = regs_.esp;
        return call_function(at, fn, args, 0);
    }
    const Regs& regs() const { return regs_; }
    // For a C++ call to another decompiled function (one taking Args): its
    // arguments and return address go where the original's call puts them,
    // so the callee's Args and Frame see the original's stack.
    Regs enter(std::initializer_list<uint32_t> args, uint32_t ret) const {
        Regs r = regs_;
        for (auto it = std::rbegin(args); it != std::rend(args); ++it) {
            r.esp -= 4;
            guest_write<uint32_t>(r.esp, *it);
        }
        r.esp -= 4;
        guest_write<uint32_t>(r.esp, ret);
        return r;
    }

private:
    Regs regs_;
};

// `DF_CDECL(0x45cb40, matrix_mul) { ... return v; }`: a __cdecl game
// function returning a 32-bit value (EAX); DF_CDECL_VOID returns nothing.
#define DF_CDECL(ADDR, NAME) \
    static uint32_t NAME(const ::df::game::Args& a); \
    static void NAME##_entry(::df::Regs& r) { \
        r.eax = NAME(::df::game::Args{r}); \
        ::df::game::ret_near(r); \
    } \
    static ::df::game::NativeRegistrar NAME##_reg(ADDR, #NAME, NAME##_entry, ::df::game::Abi::Cdecl); \
    static uint32_t NAME(const ::df::game::Args& a)
#define DF_CDECL_VOID(ADDR, NAME) \
    static void NAME(const ::df::game::Args& a); \
    static void NAME##_entry(::df::Regs& r) { \
        NAME(::df::game::Args{r}); \
        ::df::game::ret_near(r); \
    } \
    static ::df::game::NativeRegistrar NAME##_reg(ADDR, #NAME, NAME##_entry, ::df::game::Abi::CdeclVoid); \
    static void NAME(const ::df::game::Args& a)

// Guest memory, as the decompiled code uses it.
template <typename T = int32_t>
inline T ld(uint32_t addr) { return guest_read<T>(addr); }
template <typename T = int32_t>
inline void st(uint32_t addr, T v) { guest_write<T>(addr, v); }
// (a * b) >> n of the 64-bit product, low 32 bits (imul; shrd eax,edx,n).
inline int32_t mulshr(int32_t a, int32_t b, int n) { return int32_t((int64_t(a) * b) >> n); }

}  // namespace df::game
