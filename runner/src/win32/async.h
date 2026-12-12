// SPDX-License-Identifier: GPL-2.0-or-later
// Work that Windows would do on other threads: multimedia timer callbacks
// (timeSetEvent), and later the game's own threads and sound callbacks.
//
// A host thread raises a flag and, when the game can be interrupted, stops
// the CPU at its next block boundary (cpu_request_stop); the run loop then
// calls async_run(), which runs the due callbacks in the game's CPU
// (cpu_call) and returns. (Checking the flag at every block, as before,
// cost about 6% of the time.) "Can be interrupted": not already in such a
// callback, and not inside one of the game's critical sections (they are
// not real locks here, so the callback must not run while the game holds
// one).
#pragma once
#include <cstdint>

namespace df::win32 {

bool async_pending();  // cheap: called per block when profiling
void async_run();      // on the game thread, between blocks
// Sleep(ms) of the game thread: the timers keep firing meanwhile (on
// Windows they run on a thread of their own), so due callbacks run during
// the wait when the game can take them, as at block boundaries.
void async_sleep(uint32_t ms);

// Critical-section depth of the game thread (kernel32.cpp).
void cs_enter();
void cs_leave();

// Multimedia timers (winmm.cpp).
uint32_t timer_add(uint32_t delay_ms, uint32_t callback, uint32_t user, bool periodic);
bool timer_kill(uint32_t id);

}  // namespace df::win32
