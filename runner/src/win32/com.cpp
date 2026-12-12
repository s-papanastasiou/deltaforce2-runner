// SPDX-License-Identifier: GPL-2.0-or-later
#include "com.h"

#include <map>

#include "../guest_heap.h"
#include "../guest_memory.h"
#include "../log.h"
#include "api.h"

namespace df::win32 {

namespace {

std::map<uint32_t, std::shared_ptr<ComObject>> g_objects;  // guest address -> object
std::map<std::string, uint32_t> g_vtables;

}  // namespace

uint32_t com_vtable(const std::string& dll, const std::string& iface, const std::vector<std::string>& methods) {
    if (auto it = g_vtables.find(iface); it != g_vtables.end()) return it->second;
    uint32_t vt = scratch_alloc(4 * uint32_t(methods.size()));
    for (size_t i = 0; i < methods.size(); ++i)
        guest_write<uint32_t>(vt + 4 * uint32_t(i), make_thunk(dll, iface + "::" + methods[i]));
    g_vtables[iface] = vt;
    return vt;
}

uint32_t com_new(std::shared_ptr<ComObject> obj, uint32_t vtable) {
    uint32_t g = heap_alloc(16);
    guest_write<uint32_t>(g, vtable);
    guest_write<uint32_t>(g + 4, 0x434F4D00);  // "COM"
    obj->guest = g;
    g_objects[g] = std::move(obj);
    return g;
}

uint32_t com_alias(const std::shared_ptr<ComObject>& obj, uint32_t vtable) {
    uint32_t g = heap_alloc(16);
    guest_write<uint32_t>(g, vtable);
    guest_write<uint32_t>(g + 4, 0x434F4D01);
    g_objects[g] = obj;
    ++obj->refs;
    return g;
}

std::shared_ptr<ComObject> com_get(uint32_t self) {
    auto it = g_objects.find(self);
    return it == g_objects.end() ? nullptr : it->second;
}

uint32_t com_addref(uint32_t self) {
    auto o = com_get(self);
    return o ? ++o->refs : 0;
}

uint32_t com_release(uint32_t self) {
    auto o = com_get(self);
    if (!o) return 0;
    if (o->refs > 0) --o->refs;
    uint32_t left = o->refs;
    if (left == 0) {
        for (auto it = g_objects.begin(); it != g_objects.end();) {
            if (it->second == o) {
                heap_free(it->first);
                it = g_objects.erase(it);
            } else {
                ++it;
            }
        }
    }
    return left;
}

std::string guid_string(uint32_t p) {
    if (!p) return "(null)";
    char buf[48];
    std::snprintf(buf, sizeof buf, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", guest_read<uint32_t>(p),
                  guest_read<uint16_t>(p + 4), guest_read<uint16_t>(p + 6), guest_ptr(p)[8], guest_ptr(p)[9],
                  guest_ptr(p)[10], guest_ptr(p)[11], guest_ptr(p)[12], guest_ptr(p)[13], guest_ptr(p)[14],
                  guest_ptr(p)[15]);
    return buf;
}

}  // namespace df::win32
