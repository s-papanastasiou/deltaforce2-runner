// SPDX-License-Identifier: GPL-2.0-or-later
// COM objects (DirectDraw, DirectSound, ...) for the game.
//
// An object is 8 bytes of guest memory: its function table pointer and an
// id. The table holds one thunk per method, named "Interface::Method"
// (handlers registered with DF_API_AS take `this` as their first argument).
// The C++ side of the object lives in a map from the guest address.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace df::win32 {

constexpr uint32_t S_OK = 0, E_NOINTERFACE = 0x80004002, E_NOTIMPL = 0x80004001, E_FAIL = 0x80004005,
                   E_INVALIDARG = 0x80070057, E_OUTOFMEMORY = 0x8007000E;

struct ComObject {
    uint32_t guest = 0;  // the object's address, as the game sees it
    uint32_t refs = 1;
    virtual ~ComObject() = default;
};

// A function table for `iface` with the given methods, in order (IUnknown's
// three first). Built once per interface.
uint32_t com_vtable(const std::string& dll, const std::string& iface, const std::vector<std::string>& methods);

// Make the guest side of `obj` with function table `vtable`; returns its address.
uint32_t com_new(std::shared_ptr<ComObject> obj, uint32_t vtable);
// The same object seen through another interface (another table): a new
// guest address sharing the C++ object and reference count.
uint32_t com_alias(const std::shared_ptr<ComObject>& obj, uint32_t vtable);
std::shared_ptr<ComObject> com_get(uint32_t self);
template <typename T>
std::shared_ptr<T> com_as(uint32_t self) {
    return std::dynamic_pointer_cast<T>(com_get(self));
}
uint32_t com_addref(uint32_t self);
uint32_t com_release(uint32_t self);  // forgets the object at 0

// A GUID in guest memory, as "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}".
std::string guid_string(uint32_t p);

}  // namespace df::win32
