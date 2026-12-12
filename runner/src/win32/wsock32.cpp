// SPDX-License-Identifier: GPL-2.0-or-later
// WSOCK32 (Winsock 1.1). For now: the helpers that need no network, and
// sockets that cannot be created (multiplayer comes later).
#include <arpa/inet.h>

#include "../log.h"
#include "api.h"

namespace df::win32 {

namespace {
constexpr uint32_t WSAENETDOWN = 10050, WSANOTINITIALISED = 10093, INVALID_SOCKET = 0xFFFFFFFF;
uint32_t g_wsa_error = 0;
}  // namespace

uint32_t WSAStartup(uint32_t version, uint32_t data) {
    // WSADATA: wVersion, wHighVersion, szDescription[257], szSystemStatus[129],
    // iMaxSockets, iMaxUdpDg, lpVendorInfo.
    std::memset(guest_ptr(data), 0, 400);
    guest_write<uint16_t>(data, 0x0101);
    guest_write<uint16_t>(data + 2, 0x0101);
    guest_put_string(data + 4, 257, "WinSock 1.1 (df2-runner)");
    guest_put_string(data + 261, 129, "Running");
    guest_write<uint16_t>(data + 390, 256);
    guest_write<uint16_t>(data + 392, 65467);
    return 0;
}
uint32_t WSACleanup() { return 0; }
uint32_t WSAGetLastError() { return g_wsa_error; }

uint32_t ws_inet_addr(Str s) {
    in_addr a{};
    if (inet_pton(AF_INET, s.str().c_str(), &a) != 1) return 0xFFFFFFFF;  // INADDR_NONE
    return a.s_addr;  // network order, as Winsock
}

uint32_t ws_inet_ntoa(uint32_t addr) {
    static uint32_t buf = scratch_alloc(16);
    char text[16];
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&addr);
    std::snprintf(text, sizeof text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    guest_put_string(buf, 16, text);
    return buf;
}

uint32_t ws_htonl(uint32_t v) { return __builtin_bswap32(v); }
uint32_t ws_ntohl(uint32_t v) { return __builtin_bswap32(v); }
uint32_t ws_htons(uint32_t v) { return __builtin_bswap16(uint16_t(v)); }
uint32_t ws_ntohs(uint32_t v) { return __builtin_bswap16(uint16_t(v)); }

uint32_t ws_gethostname(uint32_t buf, int32_t len) {
    guest_put_string(buf, uint32_t(std::max(len, 0)), "df2-runner");
    return 0;
}

// Names are not resolved: no network yet (WSAHOST_NOT_FOUND).
uint32_t ws_gethostbyname(Str name) {
    DF_LOG("gethostbyname(%s): not resolved", name.str().c_str());
    g_wsa_error = 11001;
    return 0;
}

uint32_t ws_socket(uint32_t af, uint32_t type, uint32_t proto) {
    DF_LOG("socket(%u, %u, %u): no network yet", af, type, proto);
    g_wsa_error = WSAENETDOWN;
    return INVALID_SOCKET;
}

DF_API("WSOCK32.DLL", WSAStartup);
DF_API("WSOCK32.DLL", WSACleanup);
DF_API("WSOCK32.DLL", WSAGetLastError);
DF_API_AS("WSOCK32.DLL", "inet_addr", ws_inet_addr);
DF_API_AS("WSOCK32.DLL", "inet_ntoa", ws_inet_ntoa);
DF_API_AS("WSOCK32.DLL", "htonl", ws_htonl);
DF_API_AS("WSOCK32.DLL", "ntohl", ws_ntohl);
DF_API_AS("WSOCK32.DLL", "htons", ws_htons);
DF_API_AS("WSOCK32.DLL", "ntohs", ws_ntohs);
DF_API_AS("WSOCK32.DLL", "gethostname", ws_gethostname);
DF_API_AS("WSOCK32.DLL", "socket", ws_socket);
DF_API_AS("WSOCK32.DLL", "gethostbyname", ws_gethostbyname);

}  // namespace df::win32
