// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-ins for the game's own DLLs that Df2.exe imports directly:
//   netsock.dll  (GOG's copy forwards to Netsocknl.dll) - multiplayer over TCP/IP
//   Netcomm.dll  - voice chat
//   iBrowse.dll  - NovaWorld's in-game web browser
// Multiplayer is future work: for now these answer as if there were no
// network, no microphone and no page to show, and single player runs.
// Every export is __cdecl (a plain `ret` in each DLL, checked with
// objdump), so the caller removes the arguments and a stand-in may ignore
// them.
//
// NovaLogic never documented these DLLs: each answer is chosen from what
// Df2.exe does with the result at its call sites (noted per function).
// The first call of each is logged with its first stack words.
#include <set>
#include <string>

#include "../log.h"
#include "api.h"

namespace df::win32 {

namespace {

void first_call(const char* name) {
    static std::set<std::string> seen;
    if (!seen.insert(name).second) return;
    const Regs& r = current_regs();
    DF_LOG("%s(%08x, %08x, %08x, %08x): stand-in, no network", name, guest_read<uint32_t>(r.esp + 4),
           guest_read<uint32_t>(r.esp + 8), guest_read<uint32_t>(r.esp + 12), guest_read<uint32_t>(r.esp + 16));
}

}  // namespace

// Each stand-in returns 0 unless noted. A function whose answer has not been
// checked against the game's code is marked "unchecked".
#define DF_STANDIN(DLL, NAME, NOTE)          \
    static uint32_t NAME() {               \
        first_call(#NAME);                 \
        return 0;                          \
    }                                      \
    DF_API_CDECL(DLL, NAME)

// --- iBrowse.dll ---------------------------------------------------------------

// ("HANDLE", buf, 15) at 0x43c2bb: buf already holds the player's name and
// the result is ignored; buf left as it is = no cookie, the name stays.
DF_STANDIN("IBROWSE.DLL", ibrowse_GetCookieValue, "checked");
DF_STANDIN("IBROWSE.DLL", ibrowse_GetMetaValue, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_GetTitle, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_Init, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_SetCallback, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OpenURL, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_Render, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_Invalidate, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnChar, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnKeyDown, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnKeyUp, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnLMouseDown, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnLMouseUp, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnRMouseDown, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnRMouseUp, "unchecked");
DF_STANDIN("IBROWSE.DLL", ibrowse_OnMouseMove, "unchecked");

// --- netsock.dll (multiplayer; future work) -------------------------------------

DF_STANDIN("NETSOCK.DLL", netsock_CancelJoin, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_Close, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_CloseSession, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_CloseTCPIP, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_CreatePlayer, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_DestroyPlayer, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_EnableServerCompression, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_EnumSessions, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_GameCycleNotify, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_GetMessage, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_GetPlayerIPAddress, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_GetPlayerName, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_GetRecvPort, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_GetServerId, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_HostSession, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_Init, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_InitTCPIP, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_JoinSession, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_SendPacket, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_SendToClient, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_SendToServer, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_SetDynamicPortUsage, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_SetOnlineAppIDString, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_SetPorts, "multiplayer");
DF_STANDIN("NETSOCK.DLL", netsock_StopEnumSessions, "multiplayer");

// --- Netcomm.dll (voice chat; future work) ----------------------------------------

DF_STANDIN("NETCOMM.DLL", netcomm_AddPlayer, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_Break, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_ClientInit2, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_EnableFullDuplex, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_EnableVoxRecording, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_MutePlayers, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_PlaybackInit, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_PlaybackShutdown, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_PlayerSendAudio, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_RegisterClient, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_RegisterMessageCallback, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_RegisterServer, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_RegisterVuCallback, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_RemovePlayer, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_SelectMic, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_ServerInit2, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_SetAudioGain, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_SetNovaworldPort, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_SetPlaybackVolume, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_SetVoxThreshold, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_Shutdown, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_StartMeteredRecording, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_StopAudio, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_UnMutePlayers, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_VoxPlayerSendAudio, "multiplayer");
DF_STANDIN("NETCOMM.DLL", netcomm_VoxStopAudio, "multiplayer");

// --- DirectPlay (DPLAYX.DLL, by ordinal; __stdcall) ------------------------------------

// Not installed: DPERR_UNAVAILABLE (MAKE_HRESULT(1, 0x877, 250), Wine's dplay.h).
constexpr uint32_t kDpErrUnavailable = 0x887700FA;
uint32_t DirectPlayCreate(uint32_t, Out<uint32_t> dp, uint32_t) {
    DF_LOG("DirectPlayCreate: not available (multiplayer)");
    dp.set(0);
    return kDpErrUnavailable;
}
uint32_t DirectPlayLobbyCreateA(uint32_t, Out<uint32_t> lobby, uint32_t, uint32_t, uint32_t) {
    DF_LOG("DirectPlayLobbyCreateA: not available (multiplayer)");
    lobby.set(0);
    return kDpErrUnavailable;
}
DF_API("DPLAYX.DLL", DirectPlayCreate);
DF_API("DPLAYX.DLL", DirectPlayLobbyCreateA);

// --- ole32 ---------------------------------------------------------------------------

// The game creates only DirectPlay through COM (0x47ef89: CLSID_DirectPlay
// D1EB6D20-8923-11D0-9D97-00A0C90A43CB): as if it were not installed,
// REGDB_E_CLASSNOTREG (Wine's winerror.h).
uint32_t CoInitialize(uint32_t) { return 0; }  // S_OK
uint32_t CoCreateInstance(uint32_t clsid, uint32_t, uint32_t, uint32_t, Out<uint32_t> obj) {
    DF_LOG("CoCreateInstance(%08x-...): class not registered", guest_read<uint32_t>(clsid));
    obj.set(0);
    return 0x80040154;
}
DF_API("OLE32.DLL", CoInitialize);
DF_API("OLE32.DLL", CoCreateInstance);

}  // namespace df::win32
