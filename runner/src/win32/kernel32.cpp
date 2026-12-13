// SPDX-License-Identifier: GPL-2.0-or-later
// KERNEL32: process, memory, time and string functions. Files are in
// kernel32_file.cpp.
#include <chrono>
#include <ctime>
#include <thread>

#include "../guest_heap.h"
#include "../log.h"
#include "api.h"
#include "async.h"
#include "process.h"

namespace df::win32 {

namespace {

constexpr uint32_t kErrNotEnoughMemory = 8, kErrInvalidParameter = 87;

auto g_start = std::chrono::steady_clock::now();

uint32_t ms_since_start() {
    return uint32_t(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_start).count());
}

}  // namespace

// --- process -------------------------------------------------------------------

// Windows 98 (4.10): the game was made for 95/98, and the readme reports
// multiplayer trouble on later systems.
uint32_t GetVersion() { return 0xC0000A04; }
uint32_t GetCommandLineA() { return process().cmdline_a; }
uint32_t GetCommandLineW() { return process().cmdline_w; }
uint32_t GetEnvironmentStrings() { return process().environment; }
uint32_t FreeEnvironmentStringsA(uint32_t) { return 1; }
uint32_t SetEnvironmentVariableA(Str name, Str value) {
    DF_TRACE("SetEnvironmentVariableA(%s, %s) ignored", name.str().c_str(), value.str().c_str());
    return 1;
}
uint32_t SetEnvironmentVariableW(uint32_t, uint32_t) { return 1; }

uint32_t LoadLibraryA(Str name);
bool d3d_enabled();
uint32_t GetModuleHandleA(Str name) {
    if (name.null()) return process().image_base;
    // Hw_d3d.dll looks for DDRAW.DLL, loaded on Windows as its import.
    if (d3d_enabled()) {
        std::string n = name.str();
        for (char& c : n) c = char(std::toupper(static_cast<unsigned char>(c)));
        if (n == "DDRAW.DLL" || n == "DDRAW") return LoadLibraryA(name);
    }
    DF_LOG("GetModuleHandleA(%s): not loaded", name.str().c_str());
    set_last_error(126);  // ERROR_MOD_NOT_FOUND
    return 0;
}

uint32_t GetModuleFileNameA(uint32_t module, uint32_t buf, uint32_t size) {
    if (module != 0 && module != process().image_base) return 0;
    return guest_put_string(buf, size, kExeNameWin);
}

uint32_t GetModuleFileNameW(uint32_t module, uint32_t buf, uint32_t size) {
    if (module != 0 && module != process().image_base) return 0;
    std::string s = kExeNameWin;
    if (size == 0) return 0;
    uint32_t n = std::min<uint32_t>(uint32_t(s.size()), size - 1);
    for (uint32_t i = 0; i < n; ++i) guest_write<uint16_t>(buf + 2 * i, static_cast<unsigned char>(s[i]));
    guest_write<uint16_t>(buf + 2 * n, 0);
    return n;
}

uint32_t GetCurrentProcessId() { return 1; }
uint32_t GetCurrentThreadId() { return 1; }
uint32_t GetCurrentThread() { return 0xFFFFFFFE; }  // pseudo handle

void ExitProcess(uint32_t code) {
    const Regs& r = current_regs();
    DF_LOG("ExitProcess(%u), called from %08x (esp %08x, eip %08x)", code, guest_read<uint32_t>(r.esp), r.esp, r.eip);
    cpu_exit(int(code));
}

uint32_t GetLastError() { return get_last_error(); }
void SetLastError(uint32_t e) { set_last_error(e); }

uint32_t SetUnhandledExceptionFilter(uint32_t) { return 0; }
uint32_t SetConsoleCtrlHandler(uint32_t, uint32_t) { return 1; }

// A GUI program has no standard handles.
uint32_t GetStdHandle(uint32_t) { return 0; }
uint32_t SetStdHandle(uint32_t, uint32_t) { return 1; }

// --- thread-local storage (TEB slots, as Windows) -----------------------------

namespace {
constexpr uint32_t kTlsSlots = kTebAddr + 0xE10;
constexpr int kTlsCount = 64;
bool g_tls_used[kTlsCount];
}  // namespace

uint32_t TlsAlloc() {
    for (int i = 0; i < kTlsCount; ++i)
        if (!g_tls_used[i]) {
            g_tls_used[i] = true;
            guest_write<uint32_t>(kTlsSlots + 4 * i, 0);
            return uint32_t(i);
        }
    return 0xFFFFFFFF;
}
uint32_t TlsFree(uint32_t i) {
    if (i >= kTlsCount) return 0;
    g_tls_used[i] = false;
    return 1;
}
uint32_t TlsGetValue(uint32_t i) {
    if (i >= kTlsCount) return 0;
    set_last_error(0);
    return guest_read<uint32_t>(kTlsSlots + 4 * i);
}
uint32_t TlsSetValue(uint32_t i, uint32_t v) {
    if (i >= kTlsCount) return 0;
    guest_write<uint32_t>(kTlsSlots + 4 * i, v);
    return 1;
}

// --- critical sections ---------------------------------------------------------------
// One game thread runs at a time, so they need not lock; their depth only
// holds off callbacks (async.h) while the game is inside one.

void InitializeCriticalSection(uint32_t) {}
void DeleteCriticalSection(uint32_t) {}
void EnterCriticalSection(uint32_t) { cs_enter(); }
void LeaveCriticalSection(uint32_t) { cs_leave(); }

// --- memory ----------------------------------------------------------------------

namespace {
constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemRelease = 0x8000;
constexpr uint32_t kGmemZeroInit = 0x40;
}  // namespace

uint32_t VirtualAlloc(uint32_t addr, uint32_t size, uint32_t type, uint32_t protect) {
    if (addr != 0) {
        // Committing inside a block reserved earlier: it is already usable.
        uint32_t start, len;
        if ((type & kMemCommit) && heap_find(addr, start, len) && addr + size <= start + len) return addr;
        DF_LOG("VirtualAlloc(%08x, %x, %x, %x): fixed address not supported", addr, size, type, protect);
        set_last_error(kErrInvalidParameter);
        return 0;
    }
    uint32_t a = heap_alloc((size + 0xFFF) & ~0xFFFu, 0x10000, true);
    if (!a) set_last_error(kErrNotEnoughMemory);
    return a;
}

uint32_t VirtualFree(uint32_t addr, uint32_t, uint32_t type) {
    if (type & kMemRelease) return heap_free(addr) ? 1 : 0;
    return 1;  // decommit: keep the memory
}

uint32_t VirtualProtect(uint32_t, uint32_t, uint32_t protect, Out<uint32_t> old) {
    old.set(4);  // PAGE_READWRITE
    (void)protect;
    return 1;
}

uint32_t VirtualQuery(uint32_t addr, uint32_t info, uint32_t len) {
    if (len < 28) return 0;
    uint32_t start, size, base;
    bool used = heap_find(addr, start, size);
    base = start;
    if (!used && addr >= mem::kStackBase && addr < mem::kStackTop) {
        // The main thread's stack: the Watcom runtime asks for its bottom.
        used = true;
        base = mem::kStackBase;
        start = addr & ~0xFFFu;
        size = mem::kStackTop - start;
    } else if (!used) {
        start = base = addr & ~0xFFFu;
        size = 0x1000;
    }
    guest_write<uint32_t>(info + 0, start);                      // BaseAddress
    guest_write<uint32_t>(info + 4, base);                       // AllocationBase
    guest_write<uint32_t>(info + 8, 4);                          // AllocationProtect
    guest_write<uint32_t>(info + 12, size);                      // RegionSize
    guest_write<uint32_t>(info + 16, used ? kMemCommit : 0x10000);  // State: commit / free
    guest_write<uint32_t>(info + 20, 4);                         // Protect
    guest_write<uint32_t>(info + 24, 0x20000);                   // Type: private
    return 28;
}

// Global/Local memory: every handle is the block's address (GMEM_FIXED
// semantics); locking returns it.
uint32_t GlobalAlloc(uint32_t flags, uint32_t size) {
    uint32_t a = heap_alloc(size, 16, (flags & kGmemZeroInit) != 0);
    if (!a) set_last_error(kErrNotEnoughMemory);
    return a;
}
uint32_t GlobalReAlloc(uint32_t h, uint32_t size, uint32_t flags) {
    return heap_realloc(h, size, (flags & kGmemZeroInit) != 0);
}
uint32_t GlobalFree(uint32_t h) { return heap_free(h) ? 0 : h; }
uint32_t GlobalLock(uint32_t h) { return h; }
uint32_t GlobalUnlock(uint32_t) { return 0; }
uint32_t GlobalHandle(uint32_t p) { return p; }
uint32_t GlobalSize(uint32_t h) { return heap_size(h); }

uint32_t LocalAlloc(uint32_t flags, uint32_t size) { return GlobalAlloc(flags, size); }
uint32_t LocalReAlloc(uint32_t h, uint32_t size, uint32_t flags) { return GlobalReAlloc(h, size, flags); }
uint32_t LocalFree(uint32_t h) { return GlobalFree(h); }
uint32_t LocalLock(uint32_t h) { return h; }
uint32_t LocalUnlock(uint32_t) { return 0; }

void GlobalMemoryStatus(uint32_t st) {
    // A 1999 machine with plenty of memory: 128 MB, mostly free.
    guest_write<uint32_t>(st + 0, 32);                 // dwLength
    guest_write<uint32_t>(st + 4, 20);                 // dwMemoryLoad
    guest_write<uint32_t>(st + 8, 128u << 20);         // dwTotalPhys
    guest_write<uint32_t>(st + 12, 100u << 20);        // dwAvailPhys
    guest_write<uint32_t>(st + 16, 256u << 20);        // dwTotalPageFile
    guest_write<uint32_t>(st + 20, 200u << 20);        // dwAvailPageFile
    guest_write<uint32_t>(st + 24, 0x7FFE0000);        // dwTotalVirtual
    guest_write<uint32_t>(st + 28, uint32_t(std::min<uint64_t>(heap_free_bytes(), 0x7FFE0000)));
}

// --- time -------------------------------------------------------------------------

// The game's fixed-step loop (0x468ab0) polls GetTickCount and Sleep(0)
// until 16 ms have passed: millions of times a second, a whole CPU core in
// the menus and at the frame cap. Windows spins there too (Sleep(0) only
// yields). Nothing can change for the game before the next millisecond, so
// Sleep(0) right after a GetTickCount that saw the current millisecond
// sleeps until the next one.
uint32_t g_last_tick = 0;
bool g_tick_fresh = false;  // GetTickCount was the last clock call

uint32_t GetTickCount() {
    g_last_tick = ms_since_start();
    g_tick_fresh = true;
    return g_last_tick;
}

void Sleep(uint32_t ms) {
    if (ms == 0 && g_tick_fresh && ms_since_start() == g_last_tick)
        std::this_thread::sleep_until(g_start + std::chrono::milliseconds(g_last_tick + 1));
    else if (ms > 0)
        async_sleep(ms);  // timer callbacks keep running meanwhile
    else
        std::this_thread::yield();
    g_tick_fresh = false;
}

namespace {
void put_systemtime(uint32_t p, const std::tm& t, int ms) {
    const uint16_t v[8] = {uint16_t(t.tm_year + 1900), uint16_t(t.tm_mon + 1), uint16_t(t.tm_wday),
                           uint16_t(t.tm_mday),        uint16_t(t.tm_hour),    uint16_t(t.tm_min),
                           uint16_t(t.tm_sec),         uint16_t(ms)};
    for (int i = 0; i < 8; ++i) guest_write<uint16_t>(p + 2 * i, v[i]);
}
void now_tm(bool local, std::tm& t, int& ms) {
    auto now = std::chrono::system_clock::now();
    std::time_t s = std::chrono::system_clock::to_time_t(now);
    ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    if (local) localtime_r(&s, &t);
    else gmtime_r(&s, &t);
}
}  // namespace

void GetLocalTime(uint32_t p) {
    std::tm t;
    int ms;
    now_tm(true, t, ms);
    put_systemtime(p, t, ms);
}
void GetSystemTime(uint32_t p) {
    std::tm t;
    int ms;
    now_tm(false, t, ms);
    put_systemtime(p, t, ms);
}
uint32_t GetTimeZoneInformation(uint32_t p) {
    std::memset(guest_ptr(p), 0, 172);
    std::tm t;
    int ms;
    now_tm(true, t, ms);
    guest_write<int32_t>(p, int32_t(-t.tm_gmtoff / 60));  // Bias in minutes (UTC = local + bias)
    return 0;  // TIME_ZONE_ID_UNKNOWN
}

// --- code pages and strings (Windows-1252 as Latin-1) ------------------------------

uint32_t GetACP() { return 1252; }
uint32_t GetOEMCP() { return 437; }
uint32_t GetCPInfo(uint32_t, uint32_t info) {
    std::memset(guest_ptr(info), 0, 20);
    guest_write<uint32_t>(info, 1);  // MaxCharSize
    guest_ptr(info)[4] = '?';        // DefaultChar
    return 1;
}

uint32_t MultiByteToWideChar(uint32_t, uint32_t, uint32_t src, int32_t len, uint32_t dst, int32_t cap) {
    uint32_t n = len < 0 ? uint32_t(guest_string(src).size()) + 1 : uint32_t(len);
    if (cap == 0) return n;
    if (n > uint32_t(cap)) {
        set_last_error(122);  // ERROR_INSUFFICIENT_BUFFER
        return 0;
    }
    for (uint32_t i = 0; i < n; ++i) guest_write<uint16_t>(dst + 2 * i, guest_ptr(src)[i]);
    return n;
}

uint32_t WideCharToMultiByte(uint32_t, uint32_t, uint32_t src, int32_t len, uint32_t dst, int32_t cap, uint32_t,
                             uint32_t) {
    uint32_t n = uint32_t(len);
    if (len < 0) {
        n = 0;
        while (guest_read<uint16_t>(src + 2 * n)) ++n;
        ++n;
    }
    if (cap == 0) return n;
    if (n > uint32_t(cap)) {
        set_last_error(122);
        return 0;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t c = guest_read<uint16_t>(src + 2 * i);
        guest_ptr(dst)[i] = c < 256 ? uint8_t(c) : '?';
    }
    return n;
}

uint32_t lstrcpyA(uint32_t dst, Str src) {
    std::string s = src.str();
    std::memcpy(guest_ptr(dst), s.c_str(), s.size() + 1);
    return dst;
}

int32_t MulDiv(int32_t a, int32_t b, int32_t c) {
    if (c == 0) return -1;
    int64_t p = int64_t(a) * b;
    int64_t q = (p >= 0) == (c >= 0) ? (p + c / 2) / c : (p - c / 2) / c;  // rounded, as Windows
    return int32_t(q);
}

DF_API("KERNEL32.DLL", GetVersion);
DF_API("KERNEL32.DLL", GetCommandLineA);
DF_API("KERNEL32.DLL", GetCommandLineW);
DF_API("KERNEL32.DLL", GetEnvironmentStrings);
DF_API("KERNEL32.DLL", FreeEnvironmentStringsA);
DF_API("KERNEL32.DLL", SetEnvironmentVariableA);
DF_API("KERNEL32.DLL", SetEnvironmentVariableW);
DF_API("KERNEL32.DLL", GetModuleHandleA);
DF_API("KERNEL32.DLL", GetModuleFileNameA);
DF_API("KERNEL32.DLL", GetModuleFileNameW);
DF_API("KERNEL32.DLL", GetCurrentProcessId);
DF_API("KERNEL32.DLL", GetCurrentThreadId);
DF_API("KERNEL32.DLL", GetCurrentThread);
DF_API("KERNEL32.DLL", ExitProcess);
DF_API("KERNEL32.DLL", GetLastError);
DF_API("KERNEL32.DLL", SetLastError);
DF_API("KERNEL32.DLL", SetUnhandledExceptionFilter);
DF_API("KERNEL32.DLL", SetConsoleCtrlHandler);
DF_API("KERNEL32.DLL", GetStdHandle);
DF_API("KERNEL32.DLL", SetStdHandle);
DF_API("KERNEL32.DLL", TlsAlloc);
DF_API("KERNEL32.DLL", TlsFree);
DF_API("KERNEL32.DLL", TlsGetValue);
DF_API("KERNEL32.DLL", TlsSetValue);
DF_API("KERNEL32.DLL", InitializeCriticalSection);
DF_API("KERNEL32.DLL", DeleteCriticalSection);
DF_API("KERNEL32.DLL", EnterCriticalSection);
DF_API("KERNEL32.DLL", LeaveCriticalSection);
DF_API("KERNEL32.DLL", VirtualAlloc);
DF_API("KERNEL32.DLL", VirtualFree);
DF_API("KERNEL32.DLL", VirtualProtect);
DF_API("KERNEL32.DLL", VirtualQuery);
DF_API("KERNEL32.DLL", GlobalAlloc);
DF_API("KERNEL32.DLL", GlobalReAlloc);
DF_API("KERNEL32.DLL", GlobalFree);
DF_API("KERNEL32.DLL", GlobalLock);
DF_API("KERNEL32.DLL", GlobalUnlock);
DF_API("KERNEL32.DLL", GlobalHandle);
DF_API("KERNEL32.DLL", GlobalSize);
DF_API("KERNEL32.DLL", LocalAlloc);
DF_API("KERNEL32.DLL", LocalReAlloc);
DF_API("KERNEL32.DLL", LocalFree);
DF_API("KERNEL32.DLL", LocalLock);
DF_API("KERNEL32.DLL", LocalUnlock);
DF_API("KERNEL32.DLL", GlobalMemoryStatus);
DF_API("KERNEL32.DLL", GetTickCount);
DF_API("KERNEL32.DLL", Sleep);
DF_API("KERNEL32.DLL", GetLocalTime);
DF_API("KERNEL32.DLL", GetSystemTime);
DF_API("KERNEL32.DLL", GetTimeZoneInformation);
DF_API("KERNEL32.DLL", GetACP);
DF_API("KERNEL32.DLL", GetOEMCP);
DF_API("KERNEL32.DLL", GetCPInfo);
DF_API("KERNEL32.DLL", MultiByteToWideChar);
DF_API("KERNEL32.DLL", WideCharToMultiByte);
DF_API("KERNEL32.DLL", lstrcpyA);
DF_API("KERNEL32.DLL", MulDiv);

}  // namespace df::win32
