// SPDX-License-Identifier: GPL-2.0-or-later
// The Windows replacement: how imported functions reach their handlers.
//
// Each handler is an ordinary C++ function with typed parameters, e.g.
//     uint32_t GetModuleFileNameA(uint32_t module, OutStr buf, uint32_t size);
// registered with DF_API("KERNEL32.DLL", GetModuleFileNameA). The adapter
// (Wrap) reads the __stdcall arguments from the guest stack, converts them,
// calls the handler, puts the result in EAX and returns past the arguments.
// Handlers never see the emulator: they work on guest memory
// (guest_memory.h). Decompiled game code can call them directly later.
//
// Every import gets a 4-byte thunk `int FEh; hlt; nop` in the thunk area; the
// IAT slot points at it. A call to an import without a handler stops the
// runner and names it (DF_TRACE=1 logs every call).
#pragma once
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>

#include "../cpu.h"
#include "../guest_memory.h"

namespace df {

struct PeImage;

namespace win32 {

using Handler = uint32_t (*)(const uint32_t* args);

struct Registrar {
    // cdecl: the caller removes the arguments (the game's own DLLs);
    // otherwise __stdcall, as Windows' functions.
    Registrar(const char* dll, const char* name, int nargs, Handler fn, bool cdecl = false);
};

// Point every import of `img` at a thunk. Imports by ordinal are named
// from the known ordinal tables where possible.
bool bind_imports(const PeImage& img);
// Synthesize a thunk for a function not imported by the image (returned by
// GetProcAddress). 0 if there is no handler.
uint32_t thunk_for(const std::string& dll, const std::string& name);
// A thunk for `dll`!`name` whether or not it has a handler (a call to one
// without stops and names it). For COM function tables.
uint32_t make_thunk(const std::string& dll, const std::string& name);
// Called by the CPU on `int FEh` in the thunk area.
void dispatch(Regs& r, uint32_t thunk);

// The registers of the call being handled (EAX..EIP as at the `int FEh`).
const Regs& current_regs();

// --- parameter types --------------------------------------------------------

// A pointer to a NUL-terminated string (may be null).
struct Str {
    uint32_t addr;
    bool null() const { return addr == 0; }
    std::string str() const { return guest_string(addr); }
};

// A pointer the handler writes to (may be null).
template <typename T>
struct Out {
    uint32_t addr;
    bool null() const { return addr == 0; }
    void set(T v) const {
        if (addr) guest_write<T>(addr, v);
    }
};

template <typename T>
struct is_out : std::false_type {};
template <typename T>
struct is_out<Out<T>> : std::true_type {};

template <typename T>
T convert(uint32_t v) {
    if constexpr (std::is_same_v<T, Str>) return Str{v};
    else if constexpr (is_out<T>::value) return T{v};
    else if constexpr (std::is_same_v<T, bool>) return v != 0;
    else return static_cast<T>(v);
}

template <auto F>
struct Wrap;

template <typename R, typename... A, R (*F)(A...)>
struct Wrap<F> {
    static constexpr int kArgs = sizeof...(A);
    static uint32_t call(const uint32_t* a) {
        return [&]<size_t... I>(std::index_sequence<I...>) -> uint32_t {
            if constexpr (std::is_void_v<R>) {
                F(convert<A>(a[I])...);
                return 0;
            } else {
                return static_cast<uint32_t>(F(convert<A>(a[I])...));
            }
        }(std::index_sequence_for<A...>{});
    }
};

// Register under an explicit name, e.g. COM methods "IDirectDraw::CreateSurface".
#define DF_API_AS(DLL, NAME, FN)                                                                \
    static const ::df::win32::Registrar df_api_##FN{DLL, NAME, ::df::win32::Wrap<&FN>::kArgs, \
                                                    &::df::win32::Wrap<&FN>::call}

#define DF_API(DLL, NAME)                                                                              \
    static const ::df::win32::Registrar df_api_##NAME{DLL, #NAME, ::df::win32::Wrap<&NAME>::kArgs, \
                                                      &::df::win32::Wrap<&NAME>::call}

// A __cdecl function (the caller pops its arguments), e.g. netsock_Init.
#define DF_API_CDECL(DLL, NAME)                                                                        \
    static const ::df::win32::Registrar df_api_##NAME{DLL, #NAME, ::df::win32::Wrap<&NAME>::kArgs, \
                                                      &::df::win32::Wrap<&NAME>::call, true}

// --- per-thread state (one thread for now) ----------------------------------

void set_last_error(uint32_t e);
uint32_t get_last_error();

}  // namespace win32
}  // namespace df
