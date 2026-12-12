// SPDX-License-Identifier: GPL-2.0-or-later
// WINMM: time, multimedia timers, joystick and mixer. Wave and MIDI output
// come with sound.
#include <chrono>

#include "../log.h"
#include "api.h"
#include "async.h"

namespace df::win32 {

namespace {
auto g_t0 = std::chrono::steady_clock::now();
constexpr uint32_t MMSYSERR_NOERROR = 0, MMSYSERR_NODRIVER = 6, MMSYSERR_BADDEVICEID = 2,
                   JOYERR_UNPLUGGED = 167, TIMERR_NOCANDO = 97;
}  // namespace

uint32_t timeGetTime() {
    return uint32_t(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count());
}

uint32_t timeBeginPeriod(uint32_t) { return MMSYSERR_NOERROR; }
uint32_t timeEndPeriod(uint32_t) { return MMSYSERR_NOERROR; }

uint32_t timeGetDevCaps(uint32_t caps, uint32_t size) {
    if (size < 8) return TIMERR_NOCANDO;
    guest_write<uint32_t>(caps, 1);        // wPeriodMin
    guest_write<uint32_t>(caps + 4, 1000000);  // wPeriodMax
    return MMSYSERR_NOERROR;
}

uint32_t timeSetEvent(uint32_t delay, uint32_t resolution, uint32_t callback, uint32_t user, uint32_t flags) {
    constexpr uint32_t TIME_PERIODIC = 1, TIME_CALLBACK_EVENT_SET = 0x10, TIME_CALLBACK_EVENT_PULSE = 0x20;
    if (flags & (TIME_CALLBACK_EVENT_SET | TIME_CALLBACK_EVENT_PULSE)) {
        DF_LOG("timeSetEvent: event callbacks not supported (flags %x)", flags);
        return 0;
    }
    uint32_t id = timer_add(delay, callback, user, (flags & TIME_PERIODIC) != 0);
    DF_LOG("timeSetEvent(%u ms, callback %08x, user %x, %s) = %u", delay, callback, user,
           (flags & TIME_PERIODIC) ? "periodic" : "once", id);
    return id;
}

uint32_t timeKillEvent(uint32_t id) { return timer_kill(id) ? MMSYSERR_NOERROR : 97; }

// No joystick.
uint32_t joyGetDevCapsA(uint32_t, uint32_t, uint32_t) { return MMSYSERR_NODRIVER; }
uint32_t joyGetPosEx(uint32_t, uint32_t) { return JOYERR_UNPLUGGED; }

// No mixer device: the game's volume controls then work on its own sound.
uint32_t mixerGetDevCapsA(uint32_t, uint32_t, uint32_t) { return MMSYSERR_BADDEVICEID; }
uint32_t mixerOpen(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { return MMSYSERR_BADDEVICEID; }
uint32_t mixerClose(uint32_t) { return MMSYSERR_NOERROR; }
uint32_t mixerGetLineInfoA(uint32_t, uint32_t, uint32_t) { return MMSYSERR_BADDEVICEID; }
uint32_t mixerGetLineControlsA(uint32_t, uint32_t, uint32_t) { return MMSYSERR_BADDEVICEID; }
uint32_t mixerGetControlDetailsA(uint32_t, uint32_t, uint32_t) { return MMSYSERR_BADDEVICEID; }
uint32_t mixerSetControlDetails(uint32_t, uint32_t, uint32_t) { return MMSYSERR_BADDEVICEID; }

DF_API("WINMM.DLL", timeGetTime);
DF_API("WINMM.DLL", timeBeginPeriod);
DF_API("WINMM.DLL", timeEndPeriod);
DF_API("WINMM.DLL", timeGetDevCaps);
DF_API("WINMM.DLL", timeSetEvent);
DF_API("WINMM.DLL", timeKillEvent);
DF_API("WINMM.DLL", joyGetDevCapsA);
DF_API("WINMM.DLL", joyGetPosEx);
DF_API("WINMM.DLL", mixerGetDevCapsA);
DF_API("WINMM.DLL", mixerOpen);
DF_API("WINMM.DLL", mixerClose);
DF_API("WINMM.DLL", mixerGetLineInfoA);
DF_API("WINMM.DLL", mixerGetLineControlsA);
DF_API("WINMM.DLL", mixerGetControlDetailsA);
DF_API("WINMM.DLL", mixerSetControlDetails);

}  // namespace df::win32
