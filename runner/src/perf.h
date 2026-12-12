// SPDX-License-Identifier: GPL-2.0-or-later
// Where the time goes (DF_PERF=1): a report every 2 seconds of frames shown,
// time in presenting, in imported-function handlers, in delivering timer
// callbacks, and the rest (the game's own code in the emulator).
#pragma once
#include <cstdint>

namespace df {

enum class PerfBucket { Present, Api, Async, Count };

bool perf_enabled();
uint64_t perf_now_ns();
void perf_add(PerfBucket b, uint64_t ns);
void perf_count_api();
void perf_count_native();  // emulated code entered a native function (int 0xFD)
void perf_count_emu_call(uint32_t addr);  // native code called emulated code (a nested run)
void perf_report_emu_calls();  // DF_PERF: the emulated functions native code called most, at exit
void perf_count_stop();  // emulator stopped to deliver callbacks
void perf_frame();       // a frame was shown; prints the report when due

// Times a scope into a bucket (when DF_PERF is on).
struct PerfScope {
    PerfBucket b;
    uint64_t t0;
    explicit PerfScope(PerfBucket bucket) : b(bucket), t0(perf_enabled() ? perf_now_ns() : 0) {}
    ~PerfScope() {
        if (t0) perf_add(b, perf_now_ns() - t0);
    }
};

}  // namespace df
