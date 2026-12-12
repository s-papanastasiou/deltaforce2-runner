// SPDX-License-Identifier: GPL-2.0-or-later
#include "process.h"

#include "../cpu.h"
#include "../guest_memory.h"

namespace df::win32 {

namespace {

ProcessInfo g_proc;

uint32_t put_scratch_string(const std::string& s) {
    uint32_t a = scratch_alloc(uint32_t(s.size()) + 1, 1);
    guest_put_string(a, uint32_t(s.size()) + 1, s);
    return a;
}

}  // namespace

void process_init(const std::string& game_dir, uint32_t image_base, const std::string& args) {
    g_proc.game_dir = game_dir;
    g_proc.image_base = image_base;

    std::string cmd = std::string(kExeNameWin) + (args.empty() ? "" : " " + args);
    g_proc.cmdline_a = put_scratch_string(cmd);
    g_proc.cmdline_w = scratch_alloc(uint32_t(cmd.size() + 1) * 2, 2);
    for (size_t i = 0; i < cmd.size(); ++i)
        guest_write<uint16_t>(g_proc.cmdline_w + 2 * uint32_t(i), static_cast<unsigned char>(cmd[i]));

    // Environment block: NAME=value\0 ... \0
    const char* env[] = {"PATH=C:\\WINDOWS;C:\\WINDOWS\\SYSTEM", "TEMP=C:\\WINDOWS\\TEMP",
                         "TMP=C:\\WINDOWS\\TEMP", "WINDIR=C:\\WINDOWS"};
    std::string block;
    for (const char* e : env) block.append(e).push_back('\0');
    block.push_back('\0');
    g_proc.environment = scratch_alloc(uint32_t(block.size()), 4);
    std::memcpy(guest_ptr(g_proc.environment), block.data(), block.size());

    // TEB (fields the Watcom runtime and SEH use) and an empty PEB.
    std::memset(guest_ptr(kTebAddr), 0, 0x1000);
    std::memset(guest_ptr(kPebAddr), 0, 0x1000);
    guest_write<uint32_t>(kTebAddr + 0x00, 0xFFFFFFFF);       // SEH chain: end
    guest_write<uint32_t>(kTebAddr + 0x04, mem::kStackTop);   // stack base
    guest_write<uint32_t>(kTebAddr + 0x08, mem::kStackBase);  // stack limit
    guest_write<uint32_t>(kTebAddr + 0x18, kTebAddr);         // self
    guest_write<uint32_t>(kTebAddr + 0x20, 1);                // process id
    guest_write<uint32_t>(kTebAddr + 0x24, 1);                // thread id
    guest_write<uint32_t>(kTebAddr + 0x30, kPebAddr);
    guest_write<uint32_t>(kPebAddr + 0x08, image_base);
}

const ProcessInfo& process() { return g_proc; }

}  // namespace df::win32
