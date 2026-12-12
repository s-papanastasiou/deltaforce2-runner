// SPDX-License-Identifier: GPL-2.0-or-later
#include "async.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include "../cpu.h"
#include "../log.h"
#include "window.h"

namespace df::win32 {

namespace {

using Clock = std::chrono::steady_clock;

struct Timer {
    uint32_t callback = 0, user = 0, delay_ms = 1;
    bool periodic = false;
    Clock::time_point due;
};

std::mutex g_mu;
std::condition_variable g_cv;
std::map<uint32_t, Timer> g_timers;  // id -> timer
uint32_t g_next_id = 1;
std::atomic<bool> g_flag{false};
std::thread g_thread;
// Written on the game thread, read by the timer thread too.
std::atomic<bool> g_in_async{false};
std::atomic<int> g_cs_depth{0};

// Raises the flag whenever the earliest timer is due, and stops the CPU
// (at its next block boundary) when the game can take the callbacks. Every
// millisecond again until async_run has run them: a stop that came while
// the CPU was not running is lost.
void timer_thread() {
    std::unique_lock lock(g_mu);
    for (;;) {
        if (g_timers.empty()) {
            g_cv.wait(lock);
            continue;
        }
        auto next = Clock::time_point::max();
        for (auto& [id, t] : g_timers) next = std::min(next, t.due);
        if (Clock::now() >= next) {
            g_flag = true;
            if (!g_in_async.load(std::memory_order_relaxed) && g_cs_depth.load(std::memory_order_relaxed) == 0)
                cpu_request_stop();
            g_cv.wait_for(lock, std::chrono::milliseconds(1));  // until async_run clears it
            continue;
        }
        g_cv.wait_until(lock, next);
    }
}

}  // namespace

bool async_pending() { return g_flag.load(std::memory_order_relaxed) && !g_in_async && g_cs_depth == 0; }

void async_run() {
    window_keepalive();
    if (g_in_async || g_cs_depth) return;
    g_in_async = true;
    g_flag = false;
    for (;;) {
        // Take one due timer at a time: a callback may add or kill timers.
        uint32_t id = 0, cb = 0, user = 0;
        {
            std::lock_guard lock(g_mu);
            auto now = Clock::now();
            for (auto& [tid, t] : g_timers)
                if (t.due <= now) {
                    id = tid;
                    cb = t.callback;
                    user = t.user;
                    if (t.periodic) {
                        t.due += std::chrono::milliseconds(t.delay_ms);
                        if (t.due < now - std::chrono::milliseconds(100)) t.due = now;  // far behind: catch up
                    }
                    break;
                }
            if (id) {
                auto it = g_timers.find(id);
                if (!it->second.periodic) g_timers.erase(it);
            }
        }
        if (!id) break;
        // TimeProc(uID, uMsg, dwUser, dw1, dw2)
        cpu_call(cb, {id, 0, user, 0, 0});
    }
    g_in_async = false;
    g_cv.notify_all();
}

void async_sleep(uint32_t ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        const auto now = Clock::now();
        if (now >= end) break;
        auto next = end;
        const bool can_run = !g_in_async && g_cs_depth == 0;
        if (can_run) {
            std::lock_guard lock(g_mu);
            for (auto& [id, t] : g_timers) next = std::min(next, t.due);
        }
        if (next > now) std::this_thread::sleep_until(next);
        if (can_run && Clock::now() < end + std::chrono::milliseconds(1)) async_run();
    }
}

void cs_enter() { ++g_cs_depth; }
void cs_leave() {
    if (g_cs_depth.load(std::memory_order_relaxed) > 0) --g_cs_depth;
}

uint32_t timer_add(uint32_t delay_ms, uint32_t callback, uint32_t user, bool periodic) {
    std::lock_guard lock(g_mu);
    if (!g_thread.joinable()) {
        g_thread = std::thread(timer_thread);
        g_thread.detach();
    }
    uint32_t id = g_next_id++;
    Timer t;
    t.callback = callback;
    t.user = user;
    t.delay_ms = std::max<uint32_t>(delay_ms, 1);
    t.periodic = periodic;
    t.due = Clock::now() + std::chrono::milliseconds(t.delay_ms);
    g_timers[id] = t;
    g_cv.notify_all();
    return id;
}

bool timer_kill(uint32_t id) {
    std::lock_guard lock(g_mu);
    return g_timers.erase(id) != 0;
}

}  // namespace df::win32
