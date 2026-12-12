// SPDX-License-Identifier: GPL-2.0-or-later
#include "handles.h"

#include <map>

#include "../log.h"
#include "api.h"

namespace df::win32 {

namespace {

std::map<uint32_t, std::shared_ptr<Object>> g_handles;
uint32_t g_next = 0x100;

}  // namespace

uint32_t handle_new(std::shared_ptr<Object> obj) {
    uint32_t h = g_next;
    g_next += 4;
    g_handles[h] = std::move(obj);
    return h;
}

std::shared_ptr<Object> handle_get(uint32_t h) {
    auto it = g_handles.find(h);
    return it == g_handles.end() ? nullptr : it->second;
}

bool handle_close(uint32_t h) { return g_handles.erase(h) != 0; }

// --- KERNEL32 handle functions ---------------------------------------------------

uint32_t CloseHandle(uint32_t h) {
    if (handle_close(h)) return 1;
    set_last_error(6);  // ERROR_INVALID_HANDLE
    return 0;
}

uint32_t CreateEventA(uint32_t, uint32_t manual, uint32_t initial, Str name) {
    auto e = std::make_shared<Event>();
    e->manual_reset = manual != 0;
    e->signaled = initial != 0;
    if (!name.null()) DF_TRACE("CreateEventA(%s)", name.str().c_str());
    return handle_new(e);
}

uint32_t SetEvent(uint32_t h) {
    auto e = handle_as<Event>(h);
    if (!e) return 0;
    e->signaled = true;
    return 1;
}

// One game thread for now: an event that is not set will never be, so a
// wait on it with a timeout times out, and an infinite one is reported.
uint32_t WaitForSingleObject(uint32_t h, uint32_t timeout) {
    constexpr uint32_t kWaitObject0 = 0, kWaitTimeout = 0x102, kWaitFailed = 0xFFFFFFFF;
    auto obj = handle_get(h);
    if (!obj) return kWaitFailed;
    if (auto e = std::dynamic_pointer_cast<Event>(obj)) {
        if (e->signaled) {
            if (!e->manual_reset) e->signaled = false;
            return kWaitObject0;
        }
        if (timeout == 0xFFFFFFFF) cpu_fatal(current_regs(), "WaitForSingleObject: infinite wait on an unset event");
        return kWaitTimeout;
    }
    cpu_fatal(current_regs(), "WaitForSingleObject on a %s", obj->kind());
}

DF_API("KERNEL32.DLL", CloseHandle);
DF_API("KERNEL32.DLL", CreateEventA);
DF_API("KERNEL32.DLL", SetEvent);
DF_API("KERNEL32.DLL", WaitForSingleObject);

}  // namespace df::win32
