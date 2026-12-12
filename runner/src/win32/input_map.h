// SPDX-License-Identifier: GPL-2.0-or-later
// SDL keys -> Windows virtual-key codes and PC scan codes.
#pragma once
#include <SDL3/SDL_scancode.h>

#include <cstdint>

namespace df::win32 {

struct VkInfo {
    uint32_t vk = 0;       // 0: no Windows equivalent
    uint32_t scan = 0;     // set-1 scan code
    bool extended = false;
    uint32_t generic = 0;  // VK_SHIFT/VK_CONTROL/VK_MENU for the left/right keys, else 0
};

VkInfo vk_from_scancode(SDL_Scancode sc);
// The character TranslateMessage makes of a key (US layout), 0 if none.
int char_from_vk(uint32_t vk, bool shift, bool caps);

}  // namespace df::win32
