// SPDX-License-Identifier: GPL-2.0-or-later
// Kernel object handles (files, events, threads, find searches, ...).
#pragma once
#include <cstdint>
#include <memory>

namespace df::win32 {

struct Object {
    virtual ~Object() = default;
    virtual const char* kind() const = 0;
};

constexpr uint32_t kInvalidHandle = 0xFFFFFFFF;

uint32_t handle_new(std::shared_ptr<Object> obj);
std::shared_ptr<Object> handle_get(uint32_t h);
template <typename T>
std::shared_ptr<T> handle_as(uint32_t h) {
    return std::dynamic_pointer_cast<T>(handle_get(h));
}
bool handle_close(uint32_t h);

struct Event : Object {
    bool manual_reset = false, signaled = false;
    const char* kind() const override { return "event"; }
};

}  // namespace df::win32
