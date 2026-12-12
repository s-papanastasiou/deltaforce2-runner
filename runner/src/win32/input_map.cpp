// SPDX-License-Identifier: GPL-2.0-or-later
#include "input_map.h"

namespace df::win32 {

VkInfo vk_from_scancode(SDL_Scancode sc) {
    // Letters and digits.
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        static const uint8_t scan[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                         0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
        return {uint32_t('A' + (sc - SDL_SCANCODE_A)), scan[sc - SDL_SCANCODE_A]};
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return {uint32_t('1' + (sc - SDL_SCANCODE_1)), uint32_t(2 + (sc - SDL_SCANCODE_1))};
    if (sc == SDL_SCANCODE_0) return {'0', 0x0B};
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F10) return {uint32_t(0x70 + (sc - SDL_SCANCODE_F1)), uint32_t(0x3B + (sc - SDL_SCANCODE_F1))};
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) {
        static const uint8_t scan[9] = {0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49};
        return {uint32_t(0x61 + (sc - SDL_SCANCODE_KP_1)), scan[sc - SDL_SCANCODE_KP_1]};
    }
    switch (sc) {
    case SDL_SCANCODE_F11: return {0x7A, 0x57};
    case SDL_SCANCODE_F12: return {0x7B, 0x58};
    case SDL_SCANCODE_RETURN: return {0x0D, 0x1C};
    case SDL_SCANCODE_ESCAPE: return {0x1B, 0x01};
    case SDL_SCANCODE_BACKSPACE: return {0x08, 0x0E};
    case SDL_SCANCODE_TAB: return {0x09, 0x0F};
    case SDL_SCANCODE_SPACE: return {0x20, 0x39};
    case SDL_SCANCODE_MINUS: return {0xBD, 0x0C};
    case SDL_SCANCODE_EQUALS: return {0xBB, 0x0D};
    case SDL_SCANCODE_LEFTBRACKET: return {0xDB, 0x1A};
    case SDL_SCANCODE_RIGHTBRACKET: return {0xDD, 0x1B};
    case SDL_SCANCODE_BACKSLASH: return {0xDC, 0x2B};
    case SDL_SCANCODE_SEMICOLON: return {0xBA, 0x27};
    case SDL_SCANCODE_APOSTROPHE: return {0xDE, 0x28};
    case SDL_SCANCODE_GRAVE: return {0xC0, 0x29};
    case SDL_SCANCODE_COMMA: return {0xBC, 0x33};
    case SDL_SCANCODE_PERIOD: return {0xBE, 0x34};
    case SDL_SCANCODE_SLASH: return {0xBF, 0x35};
    case SDL_SCANCODE_CAPSLOCK: return {0x14, 0x3A};
    case SDL_SCANCODE_PAUSE: return {0x13, 0x45};
    case SDL_SCANCODE_INSERT: return {0x2D, 0x52, true};
    case SDL_SCANCODE_HOME: return {0x24, 0x47, true};
    case SDL_SCANCODE_PAGEUP: return {0x21, 0x49, true};
    case SDL_SCANCODE_DELETE: return {0x2E, 0x53, true};
    case SDL_SCANCODE_END: return {0x23, 0x4F, true};
    case SDL_SCANCODE_PAGEDOWN: return {0x22, 0x51, true};
    case SDL_SCANCODE_RIGHT: return {0x27, 0x4D, true};
    case SDL_SCANCODE_LEFT: return {0x25, 0x4B, true};
    case SDL_SCANCODE_DOWN: return {0x28, 0x50, true};
    case SDL_SCANCODE_UP: return {0x26, 0x48, true};
    case SDL_SCANCODE_NUMLOCKCLEAR: return {0x90, 0x45, true};
    case SDL_SCANCODE_KP_DIVIDE: return {0x6F, 0x35, true};
    case SDL_SCANCODE_KP_MULTIPLY: return {0x6A, 0x37};
    case SDL_SCANCODE_KP_MINUS: return {0x6D, 0x4A};
    case SDL_SCANCODE_KP_PLUS: return {0x6B, 0x4E};
    case SDL_SCANCODE_KP_ENTER: return {0x0D, 0x1C, true};
    case SDL_SCANCODE_KP_0: return {0x60, 0x52};
    case SDL_SCANCODE_KP_PERIOD: return {0x6E, 0x53};
    case SDL_SCANCODE_LCTRL: return {0xA2, 0x1D, false, 0x11};
    case SDL_SCANCODE_RCTRL: return {0xA3, 0x1D, true, 0x11};
    case SDL_SCANCODE_LSHIFT: return {0xA0, 0x2A, false, 0x10};
    case SDL_SCANCODE_RSHIFT: return {0xA1, 0x36, false, 0x10};
    case SDL_SCANCODE_LALT: return {0xA4, 0x38, false, 0x12};
    case SDL_SCANCODE_RALT: return {0xA5, 0x38, true, 0x12};
    default: return {};
    }
}

int char_from_vk(uint32_t vk, bool shift, bool caps) {
    if (vk >= 'A' && vk <= 'Z') return (shift != caps) ? int(vk) : int(vk) + 32;
    if (vk >= '0' && vk <= '9') {
        static const char shifted[] = ")!@#$%^&*(";
        return shift ? shifted[vk - '0'] : int(vk);
    }
    if (vk >= 0x60 && vk <= 0x69) return '0' + int(vk - 0x60);
    switch (vk) {
    case 0x0D: return '\r';
    case 0x1B: return 27;
    case 0x08: return 8;
    case 0x09: return '\t';
    case 0x20: return ' ';
    case 0xBD: return shift ? '_' : '-';
    case 0xBB: return shift ? '+' : '=';
    case 0xDB: return shift ? '{' : '[';
    case 0xDD: return shift ? '}' : ']';
    case 0xDC: return shift ? '|' : '\\';
    case 0xBA: return shift ? ':' : ';';
    case 0xDE: return shift ? '"' : '\'';
    case 0xC0: return shift ? '~' : '`';
    case 0xBC: return shift ? '<' : ',';
    case 0xBE: return shift ? '>' : '.';
    case 0xBF: return shift ? '?' : '/';
    case 0x6A: return '*';
    case 0x6B: return '+';
    case 0x6D: return '-';
    case 0x6E: return '.';
    case 0x6F: return '/';
    default: return 0;
    }
}

}  // namespace df::win32
