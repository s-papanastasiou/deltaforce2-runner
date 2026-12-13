// SPDX-License-Identifier: GPL-2.0-or-later
// df2-runner: runs Delta Force 2's own Df2.exe on Linux.
//
//   df2-runner [--launcher] [settings options] [-- GAME ARGS]
//
// Without options (or with --launcher) the launcher window comes first
// (launcher.h); its settings are kept in ~/.local/share/df2-runner/settings.ini.
// The options are in settings.h (--help lists them).
// Environment: DF_GAME_DIR (as --game-dir), DF_TRACE=1 (log every call into
// the Windows replacement), DF_COUNT=1 (count executed instructions),
// DF_D3D=0 (no Direct3D: Hw_d3d.dll is not loaded), DF_D3D_SYNC=1 (Direct3D
// triangles drawn in the call, not on their own thread); for scripted runs
// (DF_INPUT, DF_SHOTS, DF_EXIT_AFTER) there is no launcher.
#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

#include "cpu.h"
#include "guest_memory.h"
#include "log.h"
#include "perf.h"
#include "game/native.h"
#include "game_locate.h"
#include "game_config.h"
#include "game_patches.h"
#include "inno.h"
#include "launcher.h"
#include "settings.h"
#include "pe_image.h"
#include "win32/api.h"
#include "win32/files.h"
#include "win32/process.h"
#include "profile.h"

namespace {

#ifndef DF_VERSION
#define DF_VERSION "dev"
#endif

void usage() {
    std::fprintf(stderr, "usage: df2-runner [--launcher] [options] [-- GAME ARGS]\n%s"
                         "  --launcher           show the launcher (the default without options)\n"
                         "  --version            print the version\n",
                 df::settings_usage());
}

// Runs driven by a script (tests) skip the launcher.
bool scripted_run() {
    for (const char* v : {"DF_INPUT", "DF_SHOTS", "DF_EXIT_AFTER", "DF_CONTROL"})
        if (const char* e = std::getenv(v); e && *e) return true;
    return false;
}

// The log file: ~/.local/share/df2-runner/df2-runner.log, rewritten each run.
void open_log() {
    if (char* pref = SDL_GetPrefPath("", "df2-runner")) {
        df::log_open(std::string(pref) + "df2-runner.log");
        SDL_free(pref);
    }
}

// Errors go to a message box too, except in runs without a person at the
// screen (scripts, offscreen).
bool quiet_errors() {
    const char* v = std::getenv("SDL_VIDEO_DRIVER");
    return scripted_run() || (v && (std::string(v) == "offscreen" || std::string(v) == "dummy"));
}

// The game could not be started: log, show, leave.
int fail(const std::string& text) {
    df::set_error(text);
    DF_LOG("%s", text.c_str());
    df::report_errors(quiet_errors());
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace df;
    for (int i = 1; i < argc && std::string(argv[i]) != "--"; ++i)
        if (std::string(argv[i]) == "--version") {
            std::printf("df2-runner %s\n", DF_VERSION);
            return 0;
        }
    // Wayland: the window belongs to the desktop entry of this name
    // (runner/linux/install-desktop-entry.sh).
    SDL_SetHint(SDL_HINT_APP_ID, "deltaforce2-runner");
    open_log();
    // --unpack-installer SETUP.exe DIR: the launcher's install, without it.
    if (argc == 4 && std::string(argv[1]) == "--unpack-installer") {
        const std::string err = inno_unpack_app(argv[2], argv[3], nullptr);
        if (!err.empty()) std::fprintf(stderr, "df2-runner: %s\n", err.c_str());
        return err.empty() ? 0 : 1;
    }
    // The launcher: started without options or with --launcher. Only then
    // are its saved settings used; options given with --launcher override them.
    bool want_launcher = argc == 1 && !scripted_run();
    for (int i = 1; i < argc && std::string(argv[i]) != "--"; ++i)
        if (std::string(argv[i]) == "--launcher") want_launcher = true;
    Settings st = want_launcher ? load_settings() : Settings{};
    // Older switches, still honoured: DF_MOUSE_SENS (factor), DF_VSYNC=1.
    if (const char* e = std::getenv("DF_MOUSE_SENS"); e && *e)
        st.mouse_sens = std::clamp(int(std::strtof(e, nullptr) * 100 + 0.5f), 10, 300);
    if (const char* e = std::getenv("DF_VSYNC"); e && *e == '1') st.vsync = true;

    std::string game_args;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i], error;
        if (parse_setting(argc, argv, i, st, error)) {
            if (!error.empty()) {
                std::fprintf(stderr, "df2-runner: %s\n", error.c_str());
                return 2;
            }
        } else if (a == "--launcher") {
        } else if (a == "--") {
            for (++i; i < argc; ++i) game_args += (game_args.empty() ? "" : " ") + std::string(argv[i]);
        } else {
            usage();
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }
    DF_LOG("df2-runner %s", DF_VERSION);
    if (const char* t = std::getenv("DF_TRACE"); t && *t == '1') g_trace = true;

    if (want_launcher) {
        switch (run_launcher(st)) {
        case LauncherResult::Quit: return 0;
        case LauncherResult::Launch: save_settings(st); break;
        case LauncherResult::NoWindow: break;  // as if run with the options
        }
        if (std::getenv("DF_LAUNCHER_SHOTS")) return 0;
    }
    set_settings(st);

    const std::string game_dir = locate_game_dir(st.game_dir);
    const std::string exe = game_exe_in(game_dir);
    if (exe.empty()) {
        if (game_dir.empty())
            return fail("Delta Force 2 was not found. Start df2-runner without options for the launcher (it can "
                        "install the game from GOG's installer), or give the game's folder with --game-dir.");
        return fail("Df2.exe was not found in " + game_dir + " (choose the game's folder in the launcher, or "
                    "with --game-dir).");
    }
    if (!guest_memory_init()) return fail("Cannot set up the game's memory.");
    PeImage img;
    if (!pe_load(exe, img)) return fail("Cannot load " + exe + ".");
    patch_game(img);
    {
        uint32_t code_lo = 0, code_hi = 0;
        for (const PeSection& sec : img.sections)
            if (sec.name == ".text" || sec.name == "_text" || sec.name == "_TEXT") {
                if (!code_lo || sec.addr < code_lo) code_lo = sec.addr;
                code_hi = std::max(code_hi, sec.addr + sec.size);
            }
        game::native_install(code_lo, code_hi, img.image_base + img.image_size);
    }
    if (!win32::bind_imports(img)) return fail("This Df2.exe needs Windows functions the runner does not have.");
    win32::process_init(game_dir, img.image_base, game_args);
    win32::files_init(game_dir);
    prepare_game_config(st.hardware);
    if (!cpu_init()) return fail("Cannot start the CPU emulator.");

    // Initial stack as Windows leaves it: a return address (here: straight
    // into ExitProcess) with the exit code argument slot above it.
    Regs r;
    r.eip = img.entry;
    r.esp = mem::kStackTop - 16;
    guest_write<uint32_t>(r.esp, win32::thunk_for("KERNEL32.DLL", "ExitProcess"));
    guest_write<uint32_t>(r.esp + 4, 0);
    r.ebx = kPebAddr;
    r.eax = img.entry;

    auto t0 = std::chrono::steady_clock::now();
    int code = cpu_run(r);
    game::native_report();
    perf_report_emu_calls();
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (uint64_t n = cpu_instructions())
        DF_LOG("%.3f s, %llu instructions (%.1f M/s)", secs, (unsigned long long)n, n / secs / 1e6);
    DF_LOG("game exited with code %d", code);
    profile_write();
    report_errors(quiet_errors());
    // Leave without running static destructors: the emulated game's objects
    // (surfaces, sound buffers) refer to each other in no safe order.
    std::fflush(nullptr);
    std::_Exit(code);
}
