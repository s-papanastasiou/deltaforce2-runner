// SPDX-License-Identifier: GPL-2.0-or-later
// KERNEL32 functions the Visual C++ 6 runtime in Df2.exe uses: heaps,
// locale strings, startup information, version, exceptions; and module
// loading.
//
// Behaviour follows Windows 98 (the system GetVersion reports), checked
// against Microsoft's documentation and Wine (dlls/kernelbase, dlls/kernel32).
// Windows 98 has no Unicode versions of the locale functions: they return 0
// with ERROR_CALL_NOT_IMPLEMENTED, and the runtime then uses the ANSI ones
// from then on (Df2.exe 0x489756 LCMapStringW, 0x48b484
// GetEnvironmentStringsW: on 0 it switches to the A version).
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../cpu.h"
#include "../guest_heap.h"
#include "../pe_image.h"
#include "../log.h"
#include "../settings.h"
#include "../movie.h"
#include "files.h"
#include "api.h"
#include "handles.h"
#include "process.h"

namespace df::win32 {

bool d3d_enabled();  // d3d.cpp

namespace {

constexpr uint32_t kErrCallNotImplemented = 120, kErrModNotFound = 126, kErrProcNotFound = 127,
                   kErrNotEnoughMemory = 8;

uint32_t not_on_win98() {
    set_last_error(kErrCallNotImplemented);
    return 0;
}

// Length of a counted ANSI string argument: -1 means NUL-terminated,
// counting the NUL (as the locale functions do).
uint32_t ansi_len(uint32_t s, int32_t n) { return n < 0 ? uint32_t(guest_string(s, 0x100000).size() + 1) : uint32_t(n); }

}  // namespace

// --- version and system --------------------------------------------------------

// Windows 98 (first edition) as Wine's version table has it: 4.10.1998,
// build field 0x040A07CE (9x put the version in the high word), platform
// VER_PLATFORM_WIN32_WINDOWS (1), service pack text " ". OSVERSIONINFOA:
// size, major, minor, build, platform (5 DWORDs) and szCSDVersion[128].
uint32_t GetVersionExA(uint32_t info) {
    const uint32_t size = guest_read<uint32_t>(info);
    if (size < 148) {
        set_last_error(122);  // ERROR_INSUFFICIENT_BUFFER
        return 0;
    }
    guest_write<uint32_t>(info + 4, 4);
    guest_write<uint32_t>(info + 8, 10);
    guest_write<uint32_t>(info + 12, 0x040A07CE);
    guest_write<uint32_t>(info + 16, 1);
    std::memset(guest_ptr(info + 20), 0, 128);
    guest_put_string(info + 20, 128, " ");
    return 1;
}

// SYSTEM_INFO (36 bytes): one Pentium-class processor, 4 KB pages, 64 KB
// allocation granularity.
void GetSystemInfo(uint32_t p) {
    std::memset(guest_ptr(p), 0, 36);
    guest_write<uint16_t>(p + 0, 0);            // PROCESSOR_ARCHITECTURE_INTEL
    guest_write<uint32_t>(p + 4, 0x1000);       // dwPageSize
    guest_write<uint32_t>(p + 8, 0x10000);      // lpMinimumApplicationAddress
    guest_write<uint32_t>(p + 12, 0x7FFEFFFF);  // lpMaximumApplicationAddress
    guest_write<uint32_t>(p + 16, 1);           // dwActiveProcessorMask
    guest_write<uint32_t>(p + 20, 1);           // dwNumberOfProcessors
    guest_write<uint32_t>(p + 24, 586);         // PROCESSOR_INTEL_PENTIUM
    guest_write<uint32_t>(p + 28, 0x10000);     // dwAllocationGranularity
    guest_write<uint16_t>(p + 32, 5);           // wProcessorLevel
}

// STARTUPINFOA (68 bytes): nothing set but its size; the runtime then
// takes the default show state and the standard handles.
void GetStartupInfoA(uint32_t p) {
    std::memset(guest_ptr(p), 0, 68);
    guest_write<uint32_t>(p, 68);
}

uint32_t GetEnvironmentStringsW() { return not_on_win98(); }
uint32_t FreeEnvironmentStringsW(uint32_t) { return not_on_win98(); }

uint32_t SetHandleCount(uint32_t n) { return n; }  // Win32: returns its argument
uint32_t GetCurrentProcess() { return 0xFFFFFFFF; }  // pseudo handle

uint32_t TerminateProcess(uint32_t process, uint32_t code) {
    if (process != 0xFFFFFFFF) return 0;
    DF_LOG("TerminateProcess(%u)", code);
    cpu_exit(int(code));
}

void OutputDebugStringA(Str s) { DF_LOG("game: %s", s.str().c_str()); }

// --- exceptions -----------------------------------------------------------------

// Only reached when the game raises an exception nothing handled: say so
// and let the runtime end the process (EXCEPTION_EXECUTE_HANDLER).
uint32_t UnhandledExceptionFilter(uint32_t pointers) {
    const uint32_t rec = guest_read<uint32_t>(pointers);
    DF_LOG("unhandled exception %08x at %08x", guest_read<uint32_t>(rec), guest_read<uint32_t>(rec + 12));
    return 1;
}

// RtlUnwind(target frame, target ip, record, return value): unlinks the
// SEH frames above `frame` (FS:[0] is the chain head in the TEB). The
// runner raises no exceptions yet, so there are no handlers to call while
// unwinding; this only keeps the chain right if the runtime unwinds itself.
void RtlUnwind(uint32_t frame, uint32_t, uint32_t, uint32_t) {
    uint32_t head = guest_read<uint32_t>(kTebAddr);
    while (head != 0xFFFFFFFF && head != frame && head) head = guest_read<uint32_t>(head);
    guest_write<uint32_t>(kTebAddr, frame ? frame : 0xFFFFFFFF);
}

// --- heaps ----------------------------------------------------------------------

// Heap handles are only checked to be ones HeapCreate gave; every block
// comes from the one guest heap (guest_heap.h).
constexpr uint32_t kHeapZeroMemory = 0x8, kHeapReallocInPlaceOnly = 0x10, kHeapGenerateExceptions = 0x4;
uint32_t g_next_heap = 0x00A00000;  // looks like a Win98 heap handle; never dereferenced by the game

uint32_t HeapCreate(uint32_t, uint32_t, uint32_t) { return g_next_heap += 0x10000; }
uint32_t HeapDestroy(uint32_t) { return 1; }

uint32_t HeapAlloc(uint32_t, uint32_t flags, uint32_t size) {
    uint32_t p = heap_alloc(std::max<uint32_t>(size, 1), 16, (flags & kHeapZeroMemory) != 0);
    if (!p) {
        set_last_error(kErrNotEnoughMemory);
        if (flags & kHeapGenerateExceptions) DF_LOG("HeapAlloc(%u): out of memory", size);
    }
    return p;
}

uint32_t HeapReAlloc(uint32_t, uint32_t flags, uint32_t p, uint32_t size) {
    size = std::max<uint32_t>(size, 1);
    if (flags & kHeapReallocInPlaceOnly) {
        // The runtime's small-block heap asks this first: in place or not at all.
        const uint32_t have = heap_size(p);
        if (have && size <= have) return p;
        set_last_error(kErrNotEnoughMemory);
        return 0;
    }
    uint32_t q = heap_realloc(p, size, (flags & kHeapZeroMemory) != 0);
    if (!q) set_last_error(kErrNotEnoughMemory);
    return q;
}

uint32_t HeapFree(uint32_t, uint32_t, uint32_t p) { return p == 0 || heap_free(p) ? 1 : 0; }

// --- locale strings (code page 1252, "C"-like rules) ------------------------------

namespace {

// CT_CTYPE1 flags.
constexpr uint16_t kUpper = 0x1, kLower = 0x2, kDigit = 0x4, kSpace = 0x8, kPunct = 0x10, kCntrl = 0x20,
                   kBlank = 0x40, kXdigit = 0x80, kAlpha = 0x100;

uint16_t ctype1(uint8_t c) {
    if (c < 0x80) {
        uint16_t t = 0;
        if (std::isupper(c)) t |= kUpper | kAlpha;
        if (std::islower(c)) t |= kLower | kAlpha;
        if (std::isdigit(c)) t |= kDigit;
        if (std::isspace(c)) t |= kSpace;
        if (std::ispunct(c)) t |= kPunct;
        if (std::iscntrl(c)) t |= kCntrl;
        if (c == ' ' || c == '\t') t |= kBlank;
        if (std::isxdigit(c)) t |= kXdigit;
        return t;
    }
    // Windows-1252's upper half: letters as in Latin-1 (and the few in
    // 0x80-0x9F), the rest punctuation; 0xA0 is a space.
    if (c == 0xA0) return kSpace | kBlank;
    if (c == 0x8A || c == 0x8C || c == 0x8E || c == 0x9F || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) return kUpper | kAlpha;
    if (c == 0x9A || c == 0x9C || c == 0x9E || c == 0x83 || (c >= 0xDF && c != 0xF7)) return kLower | kAlpha;
    if (c == 0x81 || c == 0x8D || c == 0x8F || c == 0x90 || c == 0x9D) return 0;  // undefined in 1252
    return kPunct;
}

uint8_t lower1252(uint8_t c) {
    if (c < 0x80) return uint8_t(std::tolower(c));
    if (c == 0x8A || c == 0x8C || c == 0x8E) return uint8_t(c + 0x10);
    if (c == 0x9F) return 0xFF;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return uint8_t(c + 0x20);
    return c;
}

uint8_t upper1252(uint8_t c) {
    if (c < 0x80) return uint8_t(std::toupper(c));
    if (c == 0x9A || c == 0x9C || c == 0x9E) return uint8_t(c - 0x10);
    if (c == 0xFF) return 0x9F;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return uint8_t(c - 0x20);
    return c;
}

}  // namespace

uint32_t GetStringTypeW(uint32_t, uint32_t, int32_t, uint32_t) { return not_on_win98(); }
uint32_t LCMapStringW(uint32_t, uint32_t, uint32_t, int32_t, uint32_t, int32_t) { return not_on_win98(); }
uint32_t CompareStringW(uint32_t, uint32_t, uint32_t, int32_t, uint32_t, int32_t) { return not_on_win98(); }

// GetStringTypeA(locale, info type, string, length, out WORD[]).
uint32_t GetStringTypeA(uint32_t, uint32_t type, uint32_t src, int32_t len, uint32_t out) {
    const uint32_t n = len < 0 ? uint32_t(guest_string(src, 0x100000).size() + 1) : uint32_t(len);
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t c = guest_read<uint8_t>(src + i);
        // CT_CTYPE2/3 (direction, extra classes): 0 is "no information".
        guest_write<uint16_t>(out + 2 * i, type == 1 ? ctype1(c) : 0);
    }
    return 1;
}

// LCMapStringA(locale, flags, src, srclen, dst, dstlen): only the case maps
// (LCMAP_LOWERCASE 0x100, LCMAP_UPPERCASE 0x200) and plain copies are
// needed by the runtime (sort keys only for strcoll-like calls). dstlen 0:
// the length needed.
uint32_t LCMapStringA(uint32_t, uint32_t flags, uint32_t src, int32_t srclen, uint32_t dst, int32_t dstlen) {
    const uint32_t n = ansi_len(src, srclen);
    if (flags & 0x400) DF_LOG("LCMapStringA: sort key requested (flags %x), copying instead", flags);
    if (dstlen == 0) return n;
    if (uint32_t(dstlen) < n) {
        set_last_error(122);  // ERROR_INSUFFICIENT_BUFFER
        return 0;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t c = guest_read<uint8_t>(src + i);
        if (flags & 0x100) c = lower1252(c);
        else if (flags & 0x200) c = upper1252(c);
        guest_write<uint8_t>(dst + i, c);
    }
    return n;
}

// CompareStringA(locale, flags, s1, n1, s2, n2): CSTR_LESS_THAN 1,
// CSTR_EQUAL 2, CSTR_GREATER_THAN 3. NORM_IGNORECASE (1) honoured; the
// order is by character code, not the locale's (word sort).
uint32_t CompareStringA(uint32_t, uint32_t flags, uint32_t s1, int32_t n1, uint32_t s2, int32_t n2) {
    // -1: NUL-terminated, without the NUL here.
    const uint32_t a = n1 < 0 ? uint32_t(guest_string(s1, 0x100000).size()) : uint32_t(n1);
    const uint32_t b = n2 < 0 ? uint32_t(guest_string(s2, 0x100000).size()) : uint32_t(n2);
    for (uint32_t i = 0; i < std::min(a, b); ++i) {
        uint8_t x = guest_read<uint8_t>(s1 + i), y = guest_read<uint8_t>(s2 + i);
        if (flags & 1) x = lower1252(x), y = lower1252(y);
        if (x != y) return x < y ? 1 : 3;
    }
    return a == b ? 2 : a < b ? 1 : 3;
}

// --- mutexes (one thread: always free) ----------------------------------------------

struct Mutex : Object {
    std::string name;
    const char* kind() const override { return "mutex"; }
};

uint32_t CreateMutexA(uint32_t, uint32_t, Str name) {
    auto m = std::make_shared<Mutex>();
    if (!name.null()) m->name = name.str();
    DF_TRACE("CreateMutexA(%s)", m->name.c_str());
    set_last_error(0);  // no other copy of the game runs
    return handle_new(m);
}
uint32_t ReleaseMutex(uint32_t h) { return handle_as<Mutex>(h) ? 1 : 0; }

// --- modules ----------------------------------------------------------------------

// LoadLibraryA gives system DLLs the runner implements a handle that
// GetProcAddress resolves through the handler table; other DLLs (the game's
// own, e.g. Hw_d3d.dll, the Direct3D renderer) are reported missing.
namespace {
std::map<uint32_t, std::string>& modules() {
    static std::map<uint32_t, std::string> m;
    return m;
}
// DLLs of the game's own loaded as on Windows: Hw_d3d.dll, its Direct3D
// renderer (DF_D3D=1), at 0xE20000 (Df2.exe ends at 0xE13000; the DLL's
// preferred base is inside the heap), relocated, its DllMain run.
std::map<uint32_t, PeImage>& loaded_dlls() {
    static std::map<uint32_t, PeImage> m;
    return m;
}
std::string module_name(std::string s) {
    if (auto slash = s.find_last_of("\\/"); slash != std::string::npos) s = s.substr(slash + 1);
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (s.find('.') == std::string::npos) s += ".DLL";
    return s;
}
}  // namespace

uint32_t LoadLibraryA(Str name) {
    const std::string dll = module_name(name.str());
    static const char* const kSystem[] = {"KERNEL32.DLL", "USER32.DLL", "GDI32.DLL", "WINMM.DLL",
                                          "DDRAW.DLL",    "DSOUND.DLL", "OLE32.DLL", "MSACM32.DLL"};
    for (const char* s : kSystem)
        if (dll == s) {
            for (const auto& [h, n] : modules())
                if (n == dll) return h;
            const uint32_t h = 0x70000000 + 0x10000 * uint32_t(modules().size());
            modules()[h] = dll;
            DF_LOG("LoadLibraryA(%s) -> %08x", name.str().c_str(), h);
            return h;
        }
    if (dll == "HW_D3D.DLL" && d3d_enabled()) {
        for (auto& [h, img] : loaded_dlls()) return h;
        const std::string path = host_existing("C:\\DF2\\" + dll);
        PeImage img;
        if (!path.empty() && pe_load_at(path, img, 0xE20000)) {
            bind_imports(img);
            const uint32_t h = img.image_base;
            loaded_dlls()[h] = img;
            modules()[h] = dll;
            const uint32_t ok = cpu_call(img.entry, {h, 1, 0});  // DLL_PROCESS_ATTACH
            DF_LOG("LoadLibraryA(%s) -> %08x, DllMain %u", dll.c_str(), h, ok);
            return h;
        }
    }
    DF_LOG("LoadLibraryA(%s): not available", name.str().c_str());
    set_last_error(kErrModNotFound);
    return 0;
}

uint32_t GetProcAddress(uint32_t module, uint32_t proc) {
    std::string dll;
    if (auto it = modules().find(module); it != modules().end()) dll = it->second;
    const std::string name = proc < 0x10000 ? "#" + std::to_string(proc) : guest_string(proc, 256);
    uint32_t t = dll.empty() ? 0 : thunk_for(dll, name);
    if (auto it = loaded_dlls().find(module); it != loaded_dlls().end()) {
        auto e = it->second.exports.find(name);
        t = e != it->second.exports.end() ? e->second : 0;
    }
    DF_LOG("GetProcAddress(%s, %s) -> %08x", dll.c_str(), name.c_str(), t);
    if (!t) set_last_error(kErrProcNotFound);
    return t;
}

// --- processes ----------------------------------------------------------------------

// The game starts binkplay.exe for its intro video ("binkplay.exe
// DF2INTRO.BIK /r/D208/U1/C") and then polls GetExitCodeProcess every 500
// ms (0x43a9c3..0x43aa1c) with its window hidden. Here the runner plays the
// file itself (movie.h, with ffmpeg) inside the call and returns a process
// that has already ended with code 0. Anything else, or no ffmpeg, or the
// intro turned off (--no-intro; scripted test runs unless DF_INTRO=1):
// fails as if the program were missing (ERROR_FILE_NOT_FOUND), and the game
// goes on without the video.
struct Process : Object {
    uint32_t exit_code = 0;
    const char* kind() const override { return "process"; }
};

namespace {

std::vector<std::string> split_args(const std::string& s) {
    std::vector<std::string> v;
    std::string cur;
    bool quoted = false, any = false;
    for (char c : s) {
        if (c == '"') {
            quoted = !quoted;
            any = true;
        } else if (!quoted && (c == ' ' || c == '\t')) {
            if (any) v.push_back(cur), cur.clear(), any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any) v.push_back(cur);
    return v;
}

bool intro_wanted() {
    if (!settings().intro) return false;
    for (const char* v : {"DF_INPUT", "DF_SHOTS", "DF_EXIT_AFTER", "DF_CONTROL"})
        if (const char* e = std::getenv(v); e && *e) {
            const char* want = std::getenv("DF_INTRO");
            return want && *want == '1';
        }
    return true;
}

}  // namespace

uint32_t CreateProcessA(Str app, Str cmdline, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, Str, uint32_t,
                        uint32_t info) {
    const std::string line = cmdline.null() ? (app.null() ? "" : app.str()) : cmdline.str();
    DF_LOG("CreateProcessA(%s, %s)", app.null() ? "NULL" : app.str().c_str(), line.c_str());
    const auto args = split_args(line);
    std::string prog = args.empty() ? "" : args[0];
    if (const size_t slash = prog.find_last_of("\\/"); slash != std::string::npos) prog = prog.substr(slash + 1);
    for (auto& c : prog) c = char(std::tolower(static_cast<unsigned char>(c)));
    if ((prog == "binkplay.exe" || prog == "binkplay") && args.size() > 1 && intro_wanted()) {
        const std::string host = host_existing(args[1]);
        if (!host.empty() && movie_play(host)) {
            if (info) {  // PROCESS_INFORMATION
                guest_write<uint32_t>(info, handle_new(std::make_shared<Process>()));
                guest_write<uint32_t>(info + 4, handle_new(std::make_shared<Process>()));
                guest_write<uint32_t>(info + 8, 0x104);
                guest_write<uint32_t>(info + 12, 0x108);
            }
            return 1;
        }
    }
    set_last_error(2);
    return 0;
}
uint32_t GetExitCodeProcess(uint32_t h, Out<uint32_t> code) {
    if (auto p = handle_as<Process>(h)) {
        code.set(p->exit_code);
        return 1;
    }
    code.set(0);
    set_last_error(6);  // ERROR_INVALID_HANDLE
    return 0;
}

DF_API("KERNEL32.DLL", GetVersionExA);
DF_API("KERNEL32.DLL", GetSystemInfo);
DF_API("KERNEL32.DLL", GetStartupInfoA);
DF_API("KERNEL32.DLL", GetEnvironmentStringsW);
DF_API("KERNEL32.DLL", FreeEnvironmentStringsW);
DF_API("KERNEL32.DLL", SetHandleCount);
DF_API("KERNEL32.DLL", GetCurrentProcess);
DF_API("KERNEL32.DLL", TerminateProcess);
DF_API("KERNEL32.DLL", OutputDebugStringA);
DF_API("KERNEL32.DLL", UnhandledExceptionFilter);
DF_API("KERNEL32.DLL", RtlUnwind);
DF_API("KERNEL32.DLL", HeapCreate);
DF_API("KERNEL32.DLL", HeapDestroy);
DF_API("KERNEL32.DLL", HeapAlloc);
DF_API("KERNEL32.DLL", HeapReAlloc);
DF_API("KERNEL32.DLL", HeapFree);
DF_API("KERNEL32.DLL", GetStringTypeW);
DF_API("KERNEL32.DLL", LCMapStringW);
DF_API("KERNEL32.DLL", CompareStringW);
DF_API("KERNEL32.DLL", GetStringTypeA);
DF_API("KERNEL32.DLL", LCMapStringA);
DF_API("KERNEL32.DLL", CompareStringA);
DF_API("KERNEL32.DLL", CreateMutexA);
DF_API("KERNEL32.DLL", ReleaseMutex);
DF_API("KERNEL32.DLL", LoadLibraryA);
DF_API("KERNEL32.DLL", GetProcAddress);
DF_API("KERNEL32.DLL", CreateProcessA);
DF_API("KERNEL32.DLL", GetExitCodeProcess);

}  // namespace df::win32
