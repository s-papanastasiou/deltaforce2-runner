// SPDX-License-Identifier: GPL-2.0-or-later
#include "perf.h"

#include <time.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <vector>

#include "log.h"

namespace df {

namespace {
const bool g_on = std::getenv("DF_PERF") != nullptr;
uint64_t g_ns[int(PerfBucket::Count)];
uint64_t g_frames = 0, g_api = 0, g_native = 0, g_emu = 0, g_stops = 0, g_start = 0, g_last = 0, g_worst = 0;
}  // namespace

bool perf_enabled() { return g_on; }

uint64_t perf_now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000u + uint64_t(ts.tv_nsec);
}

void perf_add(PerfBucket b, uint64_t ns) { g_ns[int(b)] += ns; }
void perf_count_api() { ++g_api; }
void perf_count_stop() { ++g_stops; }
void perf_count_native() { ++g_native; }
std::map<uint32_t, uint64_t>& emu_calls() {
    static std::map<uint32_t, uint64_t> m;
    return m;
}
void perf_count_emu_call(uint32_t addr) {
    ++g_emu;
    if (g_on) ++emu_calls()[addr];
}
void perf_report_emu_calls() {
    if (!g_on) return;
    std::vector<std::pair<uint64_t, uint32_t>> v;
    for (auto& [a, n] : emu_calls()) v.push_back({n, a});
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first > y.first; });
    for (size_t i = 0; i < v.size() && i < 12; ++i)
        DF_LOG("perf: emulated %08x called from native code %llu times", v[i].second, (unsigned long long)v[i].first);
}

void perf_frame() {
    if (!g_on) return;
    ++g_frames;
    const uint64_t now = perf_now_ns();
    if (!g_start) g_start = now;
    if (g_last && now - g_last > g_worst) g_worst = now - g_last;  // the slowest frame: a stutter the average hides
    g_last = now;
    const uint64_t span = now - g_start;
    if (span < 2000000000u) return;
    auto pct = [&](PerfBucket b) { return 100.0 * double(g_ns[int(b)]) / double(span); };
    const double other = 100.0 - pct(PerfBucket::Present) - pct(PerfBucket::Api) - pct(PerfBucket::Async);
    DF_LOG("perf: %.1f frames/s | present %.0f%% | api %.0f%% (%.0f calls/s) | callbacks %.0f%% (%.0f stops/s) | "
           "game code %.0f%% (%.0f crossings/s into native code, %.0f back) | slowest frame %.0f ms",
           double(g_frames) * 1e9 / double(span), pct(PerfBucket::Present), pct(PerfBucket::Api),
           double(g_api) * 1e9 / double(span), pct(PerfBucket::Async), double(g_stops) * 1e9 / double(span), other,
           double(g_native) * 1e9 / double(span), double(g_emu) * 1e9 / double(span), double(g_worst) / 1e6);
    for (auto& v : g_ns) v = 0;
    g_frames = g_api = g_native = g_emu = g_stops = g_worst = 0;
    g_start = now;
}

}  // namespace df
