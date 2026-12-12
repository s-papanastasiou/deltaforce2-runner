// SPDX-License-Identifier: GPL-2.0-or-later
#include "profile.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "log.h"

namespace df {

namespace {

struct Config {
    bool on = false, manual = false;
    double from = 0, to = 1e30;
    std::string out = "profile.txt";
};

const Config& config() {
    static const Config c = [] {
        Config c;
        const char* e = std::getenv("DF_PROFILE");
        if (!e || !*e) return c;
        c.on = true;
        if (std::string(e) == "manual") c.manual = true, c.to = 1e30;
        double a = 0, b = 0;
        if (std::sscanf(e, "%lf:%lf", &a, &b) == 2) c.from = a, c.to = b;
        if (const char* o = std::getenv("DF_PROFILE_OUT"); o && *o) c.out = o;
        return c;
    }();
    return c;
}

std::atomic<bool> g_tick{false}, g_active{false}, g_written{false}, g_manual_on{false};
std::atomic<uint32_t> g_native{0};
std::mutex g_mu;
std::map<uint32_t, uint64_t> g_samples;
uint64_t g_total = 0;

void record(uint32_t pc) {
    std::lock_guard<std::mutex> l(g_mu);
    ++g_samples[pc];
    ++g_total;
}

}  // namespace

bool profile_enabled() { return config().on; }

void profile_start() {
    if (!config().on) return;
    DF_LOG("profile: sampling game code from %.0f s%s, to %s", config().from,
           config().to < 1e29 ? (" to " + std::to_string(int(config().to)) + " s").c_str() : "", config().out.c_str());
    std::thread([] {
        const auto t0 = std::chrono::steady_clock::now();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::microseconds(250));
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (t < config().from) continue;
            if (t >= config().to) {
                g_active = false;
                profile_write();
                return;
            }
            g_active = !config().manual || g_manual_on.load();
            if (!g_active) continue;
            if (const uint32_t n = g_native.load(std::memory_order_relaxed))
                record(n);
            else
                g_tick.store(true, std::memory_order_relaxed);
        }
    }).detach();
}

void profile_block(uint32_t pc) {
    if (!g_tick.load(std::memory_order_relaxed)) return;
    g_tick.store(false, std::memory_order_relaxed);
    if (g_active.load(std::memory_order_relaxed)) record(pc);
}

void profile_native(uint32_t addr) { g_native.store(addr, std::memory_order_relaxed); }

ProfileNative::ProfileNative(uint32_t addr) : prev(g_native.load(std::memory_order_relaxed)) {
    if (config().on) profile_native(addr);
}
ProfileNative::~ProfileNative() {
    if (config().on) profile_native(prev);
}

void profile_resume() {
    if (!config().manual) return;
    g_manual_on = true;
    DF_LOG("profile: on");
}

void profile_pause_write(const std::string& file) {
    if (!config().manual) return;
    g_manual_on = false;
    std::lock_guard<std::mutex> l(g_mu);
    if (FILE* f = std::fopen(file.c_str(), "w")) {
        for (auto& [pc, n] : g_samples) std::fprintf(f, "%08x %llu\n", pc, (unsigned long long)n);
        std::fclose(f);
    }
    DF_LOG("profile: off, %llu samples to %s", (unsigned long long)g_total, file.c_str());
    g_samples.clear();
    g_total = 0;
}

void profile_write() {
    if (config().manual) return;
    if (!config().on || g_written.exchange(true)) return;
    std::lock_guard<std::mutex> l(g_mu);
    FILE* f = std::fopen(config().out.c_str(), "w");
    if (!f) {
        DF_LOG("profile: cannot write %s", config().out.c_str());
        return;
    }
    for (auto& [pc, n] : g_samples) std::fprintf(f, "%08x %llu\n", pc, (unsigned long long)n);
    std::fclose(f);
    DF_LOG("profile: %llu samples to %s", (unsigned long long)g_total, config().out.c_str());
}

}  // namespace df
