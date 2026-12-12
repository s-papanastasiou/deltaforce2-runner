// SPDX-License-Identifier: GPL-2.0-or-later
#include "game_patches.h"

#include <cstring>
#include <string>

#include "guest_memory.h"
#include "log.h"
#include "win32/files.h"

namespace df {

namespace {
// Df2.exe from GOG's 1.06.15 installer (linked 2000-03-06).
constexpr uint32_t kEntry = 0x4861bb, kImageSize = 0xa13000;
}  // namespace

// The main menu without the buttons that lead nowhere here (user,
// 2026-12-10): "Play on NovaWorld" and "Multiplayer Options" (multiplayer
// is not supported yet; NovaWorld's servers are long gone) and "Update
// Product" (an online updater for a server long gone). Their lines
// in Df2.pff's menu script become comments (";BUTTON=", as the script's
// own commented-out buttons), and the buttons below move up into the gaps.
// Applied as the game reads the file (win32::add_read_edit, checked
// against the expected bytes); the install is not changed.
void hide_menu_buttons() {
    const char* pff = "C:\\DF2\\Df2.pff";
    // Play on NovaWorld stays in the script as an element with no text,
    // image or action (as the menu's title line, padded with zeros): the
    // game looks it up by name (0x43a54f) and crashes without it.
    win32::add_read_edit(pff, 15595355, "BUTTON=but_mm_qmb,Main,NONE,1,A,PLAY_ON_NOVAWORLD,mm_Novaworld,172,140,FRK14N,ImageBtn01,0,0,0,1,0,0,0,0,0",
                         "BUTTON=but_mm_qmb,Main,NONE,0,D,NULL,NULL,172,140,FRK14N,NULL,0000000000000000000000000000,0,0,1,0,0,1,0,0",
                         "main menu without Play on NovaWorld");
    win32::add_read_edit(pff, 15595463, "BUTTON=but_mm_nwb,", ";UTTON=but_mm_nwb,",
                         "main menu without Multiplayer Options");
    win32::add_read_edit(pff, 15595879, "BUTTON=but_mm_upd,", ";UTTON=but_mm_upd,",
                         "main menu without Update Product");
    const std::string a = ",172,", f = ",FRK14N";
    win32::add_read_edit(pff, 15595575, "BUTTON=but_mm_mpb,Main,NONE,1,A,SETTINGS,mm_Options" + a + "200" + f,
                         "BUTTON=but_mm_mpb,Main,NONE,1,A,SETTINGS,mm_Options" + a + "140" + f,
                         "main menu: Settings moved up");
    win32::add_read_edit(pff, 15595672,
                         "BUTTON=but_mm_opb,Main,NONE,1,A,CHOOSE_SOLDIER,mm_NewSoldier" + a + "230" + f,
                         "BUTTON=but_mm_opb,Main,NONE,1,A,CHOOSE_SOLDIER,mm_NewSoldier" + a + "170" + f,
                         "main menu: Choose Soldier moved up");
    win32::add_read_edit(pff, 15595778, "BUTTON=but_mm_crb,Main,NONE,1,A,VIEW_CREDITS,mm_Credits" + a + "260" + f,
                         "BUTTON=but_mm_crb,Main,NONE,1,A,VIEW_CREDITS,mm_Credits" + a + "200" + f,
                         "main menu: View Credits moved up");
}

// 1024x768 in the Settings menu (user, 2026-12-10). The game knows seven
// modes (game_res 1 320x240, 2 400x300, 3 512x384, 4 640x480, 5 800x600,
// 6 1024x768, 7 1280x960; which the display offers is found at start,
// 0x424ed0) but its resolution choice (back 0x43f1e0, forward 0x43f230)
// stops at max_res ([0x4f2994]), which is 5 by default (0x43bb28) and kept
// with each soldier's settings. Both now stop at 6:
//   mov edx,[0x4f2994] -> mov edx,6 / nop
void allow_1024x768() {
    static const uint8_t kOld[] = {0x8b, 0x15, 0x94, 0x29, 0x4f, 0x00}, kNew[] = {0xba, 0x06, 0x00, 0x00, 0x00, 0x90};
    for (uint32_t at : {0x43f1edu, 0x43f23du}) {
        uint8_t* p = guest_ptr(at);
        if (std::memcmp(p, kOld, sizeof kOld) != 0) {
            DF_LOG("resolution choice at %08x not as expected: left as it is", at);
            return;
        }
    }
    for (uint32_t at : {0x43f1edu, 0x43f23du}) std::memcpy(guest_ptr(at), kNew, sizeof kNew);
    DF_LOG("changed: the Settings menu offers resolutions up to 1024x768");
}

// V in a mission cycles the resolution (0x41f350: forward, wrapping to 1
// past the limit; 0x41f369: back, wrapping to it) up to the same max_res,
// copied to [0x67cce8]: so it skipped 1024x768 (user, 2026-12-12: what the
// DF1 runner has). Both now use 6:
//   mov edx,[0x67cce8] -> mov edx,6 / nop
void allow_1024x768_key() {
    static const uint8_t kOld[] = {0x8b, 0x15, 0xe8, 0xcc, 0x67, 0x00}, kNew[] = {0xba, 0x06, 0x00, 0x00, 0x00, 0x90};
    for (uint32_t at : {0x41f35bu, 0x41f375u}) {
        if (std::memcmp(guest_ptr(at), kOld, sizeof kOld) != 0) {
            DF_LOG("resolution key at %08x not as expected: left as it is", at);
            return;
        }
    }
    for (uint32_t at : {0x41f35bu, 0x41f375u}) std::memcpy(guest_ptr(at), kNew, sizeof kNew);
    DF_LOG("changed: V in a mission cycles up to 1024x768");
}

void patch_game(const PeImage& img) {
    if (img.entry != kEntry || img.image_size != kImageSize) {
        DF_LOG("unknown Df2.exe build: no game changes applied");
        return;
    }
    hide_menu_buttons();
    allow_1024x768();
    allow_1024x768_key();
}

}  // namespace df
