// SPDX-License-Identifier: GPL-2.0-or-later
#include "api.h"

#include <map>
#include <vector>

#include "../log.h"
#include "../pe_image.h"
#include "window.h"
#include "../perf.h"

namespace df::win32 {

namespace {

struct Api {
    int nargs = 0;
    Handler fn = nullptr;
    bool cdecl = false;
};

struct Thunk {
    std::string dll, name;  // name "#N" for an unnamed ordinal
    const Api* api = nullptr;
};

std::map<std::string, Api>& registry() {
    static std::map<std::string, Api> m;  // key "DLL!name"
    return m;
}

std::vector<Thunk> g_thunks;
const Regs* g_current = nullptr;

// Ordinals of the functions Df2.exe imports by ordinal (Winsock 1.1 as in
// wsock32.dll; DirectPlay's exports).
const std::map<std::pair<std::string, uint16_t>, const char*> kOrdinals = {
    {{"WSOCK32.DLL", 1}, "accept"},       {{"WSOCK32.DLL", 2}, "bind"},
    {{"WSOCK32.DLL", 3}, "closesocket"},  {{"WSOCK32.DLL", 4}, "connect"},
    {{"WSOCK32.DLL", 5}, "getpeername"},  {{"WSOCK32.DLL", 6}, "getsockname"},
    {{"WSOCK32.DLL", 7}, "getsockopt"},   {{"WSOCK32.DLL", 8}, "htonl"},
    {{"WSOCK32.DLL", 9}, "htons"},        {{"WSOCK32.DLL", 10}, "inet_addr"},
    {{"WSOCK32.DLL", 11}, "inet_ntoa"},   {{"WSOCK32.DLL", 12}, "ioctlsocket"},
    {{"WSOCK32.DLL", 13}, "listen"},      {{"WSOCK32.DLL", 14}, "ntohl"},
    {{"WSOCK32.DLL", 15}, "ntohs"},       {{"WSOCK32.DLL", 16}, "recv"},
    {{"WSOCK32.DLL", 17}, "recvfrom"},    {{"WSOCK32.DLL", 18}, "select"},
    {{"WSOCK32.DLL", 19}, "send"},        {{"WSOCK32.DLL", 20}, "sendto"},
    {{"WSOCK32.DLL", 21}, "setsockopt"},  {{"WSOCK32.DLL", 22}, "shutdown"},
    {{"WSOCK32.DLL", 23}, "socket"},      {{"WSOCK32.DLL", 51}, "gethostbyaddr"},
    {{"WSOCK32.DLL", 52}, "gethostbyname"}, {{"WSOCK32.DLL", 57}, "gethostname"},
    {{"WSOCK32.DLL", 111}, "WSAGetLastError"}, {{"WSOCK32.DLL", 115}, "WSAStartup"},
    {{"WSOCK32.DLL", 116}, "WSACleanup"}, {{"WSOCK32.DLL", 101}, "WSAAsyncSelect"},
    {{"DPLAYX.DLL", 1}, "DirectPlayCreate"}, {{"DPLAYX.DLL", 2}, "DirectPlayEnumerateA"},
    {{"DPLAYX.DLL", 3}, "DirectPlayEnumerateW"}, {{"DPLAYX.DLL", 4}, "DirectPlayLobbyCreateA"},
    {{"DPLAYX.DLL", 5}, "DirectPlayLobbyCreateW"}, {{"DPLAYX.DLL", 9}, "DirectPlayEnumerate"},
};

uint32_t add_thunk(const std::string& dll, const std::string& name) {
    uint32_t index = uint32_t(g_thunks.size());
    uint32_t addr = mem::kThunkBase + 4 * index;
    if (addr + 4 > mem::kThunkEnd - 4) {  // the last 4 bytes: cpu_call's return address
        DF_LOG("too many imported functions");
        std::abort();
    }
    auto it = registry().find(dll + "!" + name);
    g_thunks.push_back({dll, name, it == registry().end() ? nullptr : &it->second});
    uint8_t* p = guest_ptr(addr);
    p[0] = 0xCD;  // int FEh
    p[1] = 0xFE;
    p[2] = 0xF4;  // hlt: never reached
    p[3] = 0x90;
    return addr;
}

}  // namespace

Registrar::Registrar(const char* dll, const char* name, int nargs, Handler fn, bool cdecl) {
    registry()[std::string(dll) + "!" + name] = Api{nargs, fn, cdecl};
}

bool bind_imports(const PeImage& img) {
    int missing = 0;
    for (const PeImport& imp : img.imports) {
        std::string name = imp.name;
        if (name.empty()) {
            auto it = kOrdinals.find({imp.dll, imp.ordinal});
            name = it != kOrdinals.end() ? it->second : "#" + std::to_string(imp.ordinal);
        }
        uint32_t addr = add_thunk(imp.dll, name);
        guest_write<uint32_t>(imp.iat, addr);
        if (!g_thunks.back().api) {
            ++missing;
            DF_TRACE("no handler yet: %s!%s", imp.dll.c_str(), name.c_str());
        }
    }
    DF_LOG("bound %zu imports, %d without a handler yet", img.imports.size(), missing);
    return true;
}

uint32_t thunk_for(const std::string& dll, const std::string& name) {
    for (size_t i = 0; i < g_thunks.size(); ++i)
        if (g_thunks[i].dll == dll && g_thunks[i].name == name) return mem::kThunkBase + 4 * uint32_t(i);
    if (registry().find(dll + "!" + name) == registry().end()) return 0;
    return add_thunk(dll, name);
}

uint32_t make_thunk(const std::string& dll, const std::string& name) {
    for (size_t i = 0; i < g_thunks.size(); ++i)
        if (g_thunks[i].dll == dll && g_thunks[i].name == name) return mem::kThunkBase + 4 * uint32_t(i);
    return add_thunk(dll, name);
}

const Regs& current_regs() { return *g_current; }

void dispatch(Regs& r, uint32_t thunk) {
    const uint32_t index = (thunk - mem::kThunkBase) / 4;
    if (index >= g_thunks.size()) cpu_fatal(r, "call into the thunk area at %08x", thunk);
    // A copy: handlers may add thunks (COM tables), which moves g_thunks.
    const Thunk t = g_thunks[index];
    window_keepalive();
    perf_count_api();
    PerfScope perf(PerfBucket::Api);
    const uint32_t ret = guest_read<uint32_t>(r.esp);
    if (!t.api) {
        uint32_t a[4];
        for (int i = 0; i < 4; ++i) a[i] = guest_read<uint32_t>(r.esp + 4 + 4 * i);
        cpu_fatal(r, "not implemented: %s!%s, called from %08x (stack args %08x %08x %08x %08x)", t.dll.c_str(),
                  t.name.c_str(), ret, a[0], a[1], a[2], a[3]);
    }
    uint32_t args[16] = {};
    for (int i = 0; i < t.api->nargs && i < 16; ++i) args[i] = guest_read<uint32_t>(r.esp + 4 + 4 * i);

    Regs saved = r;
    g_current = &saved;
    uint32_t result = t.api->fn(args);
    g_current = nullptr;

    if (g_trace) {
        // Repeats of the same call from the same place (polling loops)
        // become one line with a count.
        static uint32_t last_thunk = 0, last_ret = 0, last_result = 0, repeats = 0;
        if (thunk == last_thunk && ret == last_ret && result == last_result) {
            ++repeats;
            goto traced;
        }
        if (repeats) DF_TRACE("  (repeated %u more times)", repeats);
        repeats = 0;
        last_thunk = thunk;
        last_ret = ret;
        last_result = result;
        char buf[256];
        int n = 0;
        for (int i = 0; i < t.api->nargs && i < 8; ++i)
            n += std::snprintf(buf + n, sizeof buf - n, "%s%x", i ? ", " : "", args[i]);
        buf[n] = 0;
        DF_TRACE("%08x %s!%s(%s) = %x", ret, t.dll.c_str(), t.name.c_str(), buf, result);
    }
traced:
    r.eax = result;
    r.esp += 4 + (t.api->cdecl ? 0 : 4 * t.api->nargs);
    r.eip = ret;
}

void set_last_error(uint32_t e) { guest_write<uint32_t>(kTebAddr + 0x34, e); }
uint32_t get_last_error() { return guest_read<uint32_t>(kTebAddr + 0x34); }

}  // namespace df::win32
