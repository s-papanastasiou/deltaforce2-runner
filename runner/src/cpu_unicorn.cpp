// SPDX-License-Identifier: GPL-2.0-or-later
// Unicorn CPU backend (structure and pitfalls as in the Fantasy General
// runner, docs/RUNNER.md there):
//  * guest memory is mapped with uc_mem_map_ptr, so host code sees the same
//    bytes (guest_memory.h);
//  * the game is entered at CPL 3 through an `iretd` from a ring-0 stub;
//  * no CPU exception is used for routine work: after one hooked #GP, QEMU's
//    "exception in progress" state turns the next fault into a double fault.
//    Imports are `int FEh`, which reaches the interrupt hook without a fault.
#include <unicorn/unicorn.h>

#include <cstdarg>
#include <cstring>

#include "cpu.h"
#include "guest_memory.h"
#include "game/native.h"
#include "log.h"
#include "perf.h"
#include "win32/api.h"
#include "win32/async.h"
#include "profile.h"

namespace df {

FpuState raw_fpu_read();
void raw_fpu_write(const FpuState& f);

namespace {

// The FPU/MMX state as native code sees it, kept on the host between
// emulated stretches: chains of native calls (a polygon's span fillers,
// ~950,000 a second, each reading and writing all MMX registers) then
// transfer it once instead of per call. Written to Unicorn before any
// emulated code runs (fpu_leave) and read again after (fpu_forget).
FpuState g_fpu;
bool g_fpu_valid = false, g_fpu_dirty = false;

void fpu_forget() { g_fpu_valid = false; }
void fpu_leave() {  // emulated code is about to run
    if (g_fpu_dirty) raw_fpu_write(g_fpu);
    g_fpu_dirty = false;
    g_fpu_valid = false;
}


// System area layout (offsets from mem::kSysBase).
constexpr uint32_t kGdtOff = 0x0000;
constexpr uint32_t kStubOff = 0x0100;        // ring-0 entry stub: iretd
constexpr uint32_t kRing0StackOff = 0x1000;  // grows down from here (TEB above)
constexpr uint16_t kSelRing0Code = 0x08, kSelRing0Data = 0x10;
constexpr int kGdtEntries = 8;
constexpr uint64_t kNeverStop = ~0ull;

uc_engine* g_uc = nullptr;
void* g_exit_jmp[5];
int g_exit_code = 0;
uint32_t g_invalid_addr = 0;
int g_invalid_type = 0;
uint64_t g_count = 0;

void check(uc_err err, const char* what) {
    if (err != UC_ERR_OK) {
        DF_LOG("unicorn: %s: %s", what, uc_strerror(err));
        std::abort();
    }
}

const int kRegIds[10] = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_ESI,
                         UC_X86_REG_EDI, UC_X86_REG_EBP, UC_X86_REG_ESP, UC_X86_REG_EIP, UC_X86_REG_EFLAGS};

Regs read_regs() {
#ifdef DF_UNICORN_REGS32
    // Patched Unicorn: all ten in one call (crossings into native code
    // read and write them each time, ~65,000 times a second in a mission).
    uint32_t w[10];
    check(uc_x86_regs32_read(g_uc, w), "read registers");
    return Regs{w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]};
#else
    uint64_t v[10] = {};
    void* p[10];
    for (int i = 0; i < 10; ++i) p[i] = &v[i];
    check(uc_reg_read_batch(g_uc, const_cast<int*>(kRegIds), p, 10), "read registers");
    Regs r;
    uint32_t* dst[10] = {&r.eax, &r.ebx, &r.ecx, &r.edx, &r.esi, &r.edi, &r.ebp, &r.esp, &r.eip, &r.eflags};
    for (int i = 0; i < 10; ++i) *dst[i] = uint32_t(v[i]);
    return r;
#endif
}

void write_regs(const Regs& r) {
    const uint32_t src[10] = {r.eax, r.ebx, r.ecx, r.edx, r.esi, r.edi, r.ebp, r.esp, r.eip, r.eflags};
    uint64_t v[10];
    void* p[10];
    for (int i = 0; i < 10; ++i) { v[i] = src[i]; p[i] = &v[i]; }
    check(uc_reg_write_batch(g_uc, const_cast<int*>(kRegIds), p, 10), "write registers");
}

// From the interrupt hook: the same, but a new EIP does not make Unicorn
// leave and restart its execution loop (patched Unicorn; after the hook it
// takes the next block from the registers anyway). Native functions and
// API calls return this way, thousands of times a frame.
void write_regs_from_interrupt(const Regs& r) {
#ifdef DF_UNICORN_REGS32
    const uint32_t w[10] = {r.eax, r.ebx, r.ecx, r.edx, r.esi, r.edi, r.ebp, r.esp, r.eip, r.eflags};
    check(uc_x86_regs32_write_intr(g_uc, w), "write registers");
#else
    const uint32_t src[10] = {r.eax, r.ebx, r.ecx, r.edx, r.esi, r.edi, r.ebp, r.esp, r.eip, r.eflags};
    uint64_t v[10];
    void* p[10];
    for (int i = 0; i < 10; ++i) { v[i] = src[i]; p[i] = &v[i]; }
#ifdef DF_UNICORN_INTR_WRITE
    check(uc_reg_write_batch_intr(g_uc, const_cast<int*>(kRegIds), p, 10), "write registers");
#else
    check(uc_reg_write_batch(g_uc, const_cast<int*>(kRegIds), p, 10), "write registers");
#endif
#endif
}

void encode_descriptor(uint8_t* p, uint32_t base, uint32_t limit, uint8_t access, bool big) {
    bool pages = limit > 0xFFFFF;
    if (pages) limit >>= 12;
    p[0] = uint8_t(limit);
    p[1] = uint8_t(limit >> 8);
    p[2] = uint8_t(base);
    p[3] = uint8_t(base >> 8);
    p[4] = uint8_t(base >> 16);
    p[5] = access;
    p[6] = uint8_t(((limit >> 16) & 0x0F) | (pages ? 0x80 : 0) | (big ? 0x40 : 0));
    p[7] = uint8_t(base >> 24);
}

void on_interrupt(uc_engine*, uint32_t intno, void*) {
    fpu_forget();  // emulated code ran since
    Regs r = read_regs();
    // EIP is past the `int n` instruction.
    if (intno == 0xFE && r.eip - 2 >= mem::kThunkBase && r.eip - 2 < mem::kThunkEnd) {
        win32::dispatch(r, r.eip - 2);
        fpu_leave();
        write_regs_from_interrupt(r);
        return;
    }
    if (intno == 0xFD && (perf_count_native(), game::native_call(r, r.eip - 2))) {
        fpu_leave();
        write_regs_from_interrupt(r);
        return;
    }
    if (intno == 3) cpu_fatal(r, "breakpoint (int 3) at %08x", r.eip - 1);
    cpu_fatal(r, "CPU exception or interrupt %u", intno);
}

bool on_invalid_memory(uc_engine*, uc_mem_type type, uint64_t address, int, int64_t, void*) {
    g_invalid_addr = uint32_t(address);
    g_invalid_type = type;
    return false;  // stop: reported by cpu_run
}

void on_count(uc_engine*, uint64_t, uint32_t, void*) { ++g_count; }

// Start of every translated block, only with DF_PROFILE (profile.h):
// sample, and stop if callbacks are due (win32/async.h).
void on_block_profile(uc_engine* uc, uint64_t pc, uint32_t, void*) {
    profile_block(uint32_t(pc));
    if (win32::async_pending()) uc_emu_stop(uc);
}

// Run from `begin` until EIP reaches `until`, delivering due callbacks
// whenever the emulator stops on their account.
void run_until(uint64_t begin, uint64_t until, const char* what, uint32_t what_addr) {
    for (;;) {
        fpu_leave();
        uc_err err = uc_emu_start(g_uc, begin, until, 0, 0);
        fpu_forget();
        Regs now = read_regs();
        if (err == UC_ERR_READ_UNMAPPED || err == UC_ERR_WRITE_UNMAPPED || err == UC_ERR_FETCH_UNMAPPED)
            cpu_fatal(now, "%s%08x: access to unmapped memory at %08x (type %d)%s", what, what_addr, g_invalid_addr,
                      g_invalid_type, std::getenv("DF_DEBUG_MEM") ? "" : " (address only with DF_DEBUG_MEM=1)");
        if (err != UC_ERR_OK) cpu_fatal(now, "%s%08x: %s", what, what_addr, uc_strerror(err));
        if (now.eip == until) return;
        {
            perf_count_stop();
            PerfScope perf(PerfBucket::Async);
            win32::async_run();
        }
        begin = now.eip;
    }
}

}  // namespace

bool cpu_init() {
    uc_err err = uc_open(UC_ARCH_X86, UC_MODE_32, &g_uc);
    if (err != UC_ERR_OK) {
        DF_LOG("unicorn: cannot create the CPU: %s", uc_strerror(err));
        return false;
    }
    check(uc_mem_map_ptr(g_uc, mem::kNullGuard, mem::kSize - mem::kNullGuard, UC_PROT_ALL,
                         guest_base() + mem::kNullGuard),
          "map game memory");

    uint8_t* gdt = guest_ptr(mem::kSysBase + kGdtOff);
    encode_descriptor(gdt + kSelRing0Code, 0, 0xFFFFFFFF, 0x9A, true);  // DPL0 code
    encode_descriptor(gdt + kSelRing0Data, 0, 0xFFFFFFFF, 0x92, true);  // DPL0 data
    encode_descriptor(gdt + (sel::kCode & ~7), 0, 0xFFFFFFFF, 0xFA, true);  // DPL3 code
    encode_descriptor(gdt + (sel::kData & ~7), 0, 0xFFFFFFFF, 0xF2, true);  // DPL3 data
    encode_descriptor(gdt + (sel::kTeb & ~7), kTebAddr, 0xFFF, 0xF2, true); // DPL3 data: TEB
    guest_ptr(mem::kSysBase + kStubOff)[0] = 0xCF;                          // iretd

    uc_x86_mmr gdtr{0, mem::kSysBase + kGdtOff, kGdtEntries * 8 - 1, 0};
    check(uc_reg_write(g_uc, UC_X86_REG_GDTR, &gdtr), "set GDTR");
    uint64_t cr0 = 0;
    check(uc_reg_read(g_uc, UC_X86_REG_CR0, &cr0), "read CR0");
    cr0 = (cr0 | 0x31) & ~(0x80000000ull | 0x0Cull);  // PE, ET, NE; no paging, FPU on
    check(uc_reg_write(g_uc, UC_X86_REG_CR0, &cr0), "set CR0");
    // SSE for any MMX/SSE the game or its runtime probes (OSFXSR).
    uint64_t cr4 = 0;
    check(uc_reg_read(g_uc, UC_X86_REG_CR4, &cr4), "read CR4");
    cr4 |= 0x200;
    check(uc_reg_write(g_uc, UC_X86_REG_CR4, &cr4), "set CR4");

    uc_hook h;
    check(uc_hook_add(g_uc, &h, UC_HOOK_INTR, reinterpret_cast<void*>(on_interrupt), nullptr, 1, 0),
          "hook interrupts");
    // A block hook only for DF_PROFILE: callbacks stop the CPU from their
    // own thread (cpu_request_stop); a hook on every block cost ~6%.
    if (profile_enabled())
        check(uc_hook_add(g_uc, &h, UC_HOOK_BLOCK, reinterpret_cast<void*>(on_block_profile), nullptr, 1, 0),
              "hook blocks");
    profile_start();
    // Only on request: with any memory hook installed, Unicorn sends every
    // write down its slow path (about 3x slower in a mission). Without it a
    // bad access still stops the game, only without its address.
    if (std::getenv("DF_DEBUG_MEM"))
        check(uc_hook_add(g_uc, &h, UC_HOOK_MEM_INVALID, reinterpret_cast<void*>(on_invalid_memory), nullptr, 1, 0),
          "hook invalid memory");
    if (const char* c = std::getenv("DF_COUNT"); c && *c == '1')
        check(uc_hook_add(g_uc, &h, UC_HOOK_CODE, reinterpret_cast<void*>(on_count), nullptr, 1, 0),
              "hook instructions");
    unsigned major, minor;
    uc_version(&major, &minor);
    DF_LOG("unicorn %u.%u", major, minor);
    return true;
}

int cpu_run(const Regs& start) {
    if (__builtin_setjmp(g_exit_jmp) != 0) return g_exit_code;

    // Enter at CPL 3 the way a kernel does: load the data segments, then
    // iretd with a frame of EIP, CS, EFLAGS, ESP, SS.
    uint64_t v;
    v = kSelRing0Data; check(uc_reg_write(g_uc, UC_X86_REG_SS, &v), "load ring-0 SS");
    v = kSelRing0Code; check(uc_reg_write(g_uc, UC_X86_REG_CS, &v), "load ring-0 CS");
    const std::pair<int, uint16_t> segs[] = {
        {UC_X86_REG_DS, sel::kData}, {UC_X86_REG_ES, sel::kData}, {UC_X86_REG_FS, sel::kTeb}, {UC_X86_REG_GS, 0}};
    for (auto [id, s] : segs) {
        v = s;
        check(uc_reg_write(g_uc, id, &v), "load data segment");
    }
    const uint32_t frame[5] = {start.eip, sel::kCode, start.eflags, start.esp, sel::kData};
    const uint32_t sp = mem::kSysBase + kRing0StackOff - sizeof frame;
    std::memcpy(guest_ptr(sp), frame, sizeof frame);
    Regs r = start;
    r.esp = sp;
    r.eflags = 0x2;
    r.eip = mem::kSysBase + kStubOff;
    write_regs(r);

    run_until(r.eip, kNeverStop, "in the game, started at ", start.eip);
    cpu_fatal(read_regs(), "the game's code ran into the end of memory");
}

uint32_t cpu_call(uint32_t addr, const uint32_t* args, int nargs) {
    // A callback returns to kCallReturn, where the nested emulation stops
    // (Unicorn 2 allows uc_emu_start from inside a hook).
    constexpr uint32_t kCallReturn = mem::kThunkEnd - 4;
    guest_ptr(kCallReturn)[0] = 0xF4;  // hlt: never executed
    const Regs saved = read_regs();
    uint32_t sp = (saved.esp - 64) & ~3u;  // below anything the interrupted code uses
    for (int i = nargs - 1; i >= 0; --i) {
        sp -= 4;
        guest_write<uint32_t>(sp, args[i]);
    }
    sp -= 4;
    guest_write<uint32_t>(sp, kCallReturn);
    Regs r = saved;
    r.esp = sp;
    r.eip = addr;
    write_regs(r);
    run_until(addr, kCallReturn, "in a callback to ", addr);
    Regs after = read_regs();
    if (after.esp != sp + 4 + 4 * uint32_t(nargs))
        DF_LOG("callback to %08x left the stack unbalanced (%d bytes)", addr, int(after.esp - (sp + 4 + 4 * nargs)));
    write_regs(saved);
    return after.eax;
}

Regs cpu_call_regs(const Regs& at, uint32_t addr, std::initializer_list<uint32_t> args) {
    constexpr uint32_t kCallReturn = mem::kThunkEnd - 4;
    guest_ptr(kCallReturn)[0] = 0xF4;
    const Regs saved = read_regs();
    uint32_t sp = (at.esp - 64) & ~3u;
    for (auto it = std::rbegin(args); it != std::rend(args); ++it) {
        sp -= 4;
        guest_write<uint32_t>(sp, *it);
    }
    sp -= 4;
    guest_write<uint32_t>(sp, kCallReturn);
    Regs r = at;
    r.esp = sp;
    r.eip = addr;
    write_regs(r);
    perf_count_emu_call(addr);
    const ProfileNative prof(0);  // samples in the called game code count as its own
    run_until(addr, kCallReturn, "in a call from native code to ", addr);
    const Regs after = read_regs();
    write_regs(saved);
    return after;
}

void cpu_run_guest(Regs& r, uint32_t until) {
    // Unicorn stops at `until` only in code translated for this run: code
    // already translated there (a return address in the game) would run on.
    uc_ctl_remove_cache(g_uc, until, uint64_t(until) + 1);
    perf_count_emu_call(r.eip);
    write_regs(r);
    run_until(r.eip, until, "in game code run from a handler at ", r.eip);
    r = read_regs();
}

void cpu_write_code(uint32_t addr, const void* data, uint32_t len) {
    check(uc_mem_write(g_uc, addr, data, len), "write code");
    uc_ctl_remove_cache(g_uc, addr, uint64_t(addr) + len);
}

void cpu_flush_code(uint32_t lo, uint32_t hi) { uc_ctl_remove_cache(g_uc, lo, hi); }

// One batch call each way (native functions do this per call, thousands
// of times a frame).
constexpr int kFpuRegIds[10] = {UC_X86_REG_FP0, UC_X86_REG_FP1, UC_X86_REG_FP2, UC_X86_REG_FP3, UC_X86_REG_FP4,
                                UC_X86_REG_FP5, UC_X86_REG_FP6, UC_X86_REG_FP7, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
constexpr int kFpuReadIds[11] = {UC_X86_REG_FP0, UC_X86_REG_FP1,  UC_X86_REG_FP2,   UC_X86_REG_FP3,
                                 UC_X86_REG_FP4, UC_X86_REG_FP5,  UC_X86_REG_FP6,   UC_X86_REG_FP7,
                                 UC_X86_REG_FPSW, UC_X86_REG_FPTAG, UC_X86_REG_FPCW};

FpuState raw_fpu_read() {
    FpuState f;
    uint8_t v[8][10];
    void* p[11];
    for (int i = 0; i < 8; ++i) p[i] = v[i];
    p[8] = &f.fpsw;
    p[9] = &f.fptag;
    p[10] = &f.fpcw;
    check(uc_reg_read_batch(g_uc, const_cast<int*>(kFpuReadIds), p, 11), "read FPU registers");
    for (int i = 0; i < 8; ++i) {
        std::memcpy(&f.mm[i], v[i], 8);
        std::memcpy(&f.exp[i], v[i] + 8, 2);
    }
    return f;
}

void raw_fpu_write(const FpuState& f) {
    uint8_t v[8][10];
    void* p[10];
    for (int i = 0; i < 8; ++i) {
        std::memcpy(v[i], &f.mm[i], 8);
        std::memcpy(v[i] + 8, &f.exp[i], 2);
        p[i] = v[i];
    }
    p[8] = const_cast<uint16_t*>(&f.fpsw);
    p[9] = const_cast<uint16_t*>(&f.fptag);
    check(uc_reg_write_batch(g_uc, const_cast<int*>(kFpuRegIds), p, 10), "write FPU registers");
}

FpuState cpu_fpu_read() {
    if (!g_fpu_valid) {
        g_fpu = raw_fpu_read();
        g_fpu_valid = true;
    }
    return g_fpu;
}

void cpu_fpu_write(const FpuState& f) {
    if (!g_fpu_valid) cpu_fpu_read();  // for the control word, which this leaves
    const uint16_t fpcw = g_fpu.fpcw;
    g_fpu = f;
    g_fpu.fpcw = fpcw;
    g_fpu_dirty = true;
}

void cpu_fpu_sync() {
    fpu_leave();
}

void cpu_request_stop() {
    if (g_uc) uc_emu_stop(g_uc);  // thread-safe in Unicorn (its own timeouts do this)
}

void cpu_exit(int code) {
    g_exit_code = code;
    __builtin_longjmp(g_exit_jmp, 1);
}

void cpu_fatal(const Regs& r, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    DF_LOG("FATAL: %s", buf);
    set_error(std::string("The game stopped because the runner met something it cannot do yet:\n\n") + buf);
    DF_LOG("  eax %08x ebx %08x ecx %08x edx %08x esi %08x edi %08x", r.eax, r.ebx, r.ecx, r.edx, r.esi, r.edi);
    DF_LOG("  ebp %08x esp %08x eip %08x eflags %08x", r.ebp, r.esp, r.eip, r.eflags);
    if (guest_valid(r.esp, 32)) {
        char line[160];
        int n = std::snprintf(line, sizeof line, "  stack");
        for (int i = 0; i < 8; ++i)
            n += std::snprintf(line + n, sizeof line - n, " %08x", guest_read<uint32_t>(r.esp + 4 * i));
        DF_LOG("%s", line);
    }
    cpu_exit(255);
}

uint64_t cpu_instructions() { return g_count; }

}  // namespace df
