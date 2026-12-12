// SPDX-License-Identifier: GPL-2.0-or-later
// The CPU: the game's code runs in the Unicorn x86 emulator (cpu_unicorn.cpp).
//
// The game runs at CPL 3 in a flat 32-bit address space (CS 1Bh, DS/ES/SS
// 23h, FS 3Bh -> the thread's TEB, as on Windows). Calls to imported
// functions land on `int FEh` thunks (win32/api.cpp); nothing else is
// trapped yet.
#pragma once
#include <cstdint>
#include <initializer_list>

namespace df {

struct Regs {
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0, esi = 0, edi = 0, ebp = 0, esp = 0;
    uint32_t eip = 0, eflags = 0x202;
};

namespace sel {
constexpr uint16_t kCode = 0x1B, kData = 0x23, kTeb = 0x3B;
}

// Guest addresses of the system structures (in the system area).
constexpr uint32_t kTebAddr = 0x11000;
constexpr uint32_t kPebAddr = 0x12000;

// Once, after guest_memory_init().
bool cpu_init();
// Run from `start` until the game exits; returns its exit code.
int cpu_run(const Regs& start);
// Leave cpu_run() from inside a handler (ExitProcess, fatal errors).
[[noreturn]] void cpu_exit(int code);
// From any thread: stop the CPU at its next block boundary, so that the run
// loop delivers due callbacks (win32/async.h). Lost if it is not running.
void cpu_request_stop();

// Call a game function (__stdcall: `args` pushed right to left) from inside
// a handler, run it until it returns, and return its EAX. Every register is
// as before afterwards. Used for window procedures and other callbacks.
uint32_t cpu_call(uint32_t addr, const uint32_t* args, int nargs);
inline uint32_t cpu_call(uint32_t addr, std::initializer_list<uint32_t> args) {
    return cpu_call(addr, args.begin(), int(args.size()));
}

// Run game code with registers `r` until EIP reaches `until` (nested, from
// inside a handler); `r` becomes the registers then. The CPU's registers
// are left as they are at that point.
void cpu_run_guest(Regs& r, uint32_t until);

// Change code bytes so the CPU sees it (drops translated code there).
void cpu_write_code(uint32_t addr, const void* data, uint32_t len);

// Drop translated code for [lo, hi) after its bytes were changed directly.
void cpu_flush_code(uint32_t lo, uint32_t hi);

// The MMX registers and the x87 state they share.
struct FpuState {
    uint64_t mm[8] = {};   // MM0..MM7 (mantissas of the x87 registers)
    uint16_t exp[8] = {};  // their exponent fields, kept as they are
    uint16_t fpsw = 0, fptag = 0;
    uint16_t fpcw = 0x37f;  // read only: cpu_fpu_write leaves the control word
};
// Kept on the host while native code runs (each emulated stretch writes it
// back first): cheap to call often. A read after a write gives back what
// was written, FPTAG included; Unicorn keeps only "empty" per register and
// computes the rest when read: cpu_fpu_sync() first for that view.
FpuState cpu_fpu_read();
void cpu_fpu_write(const FpuState& f);
void cpu_fpu_sync();  // write it to the emulator and read it from there next time

// Call a __cdecl game function from native code with the registers `at`
// (ESP: where the caller's stack is; the call goes below it), run it until
// it returns, and return the registers then. The CPU's registers are as
// before afterwards.
Regs cpu_call_regs(const Regs& at, uint32_t addr, std::initializer_list<uint32_t> args);

// Stop with a report: message, registers, a few stack words. Never returns.
[[noreturn]] void cpu_fatal(const Regs& r, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

// Instructions executed so far (only counted with DF_COUNT=1, else 0).
uint64_t cpu_instructions();

}  // namespace df
