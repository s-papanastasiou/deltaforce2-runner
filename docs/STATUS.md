# Project status and how to pick it up

Last updated 2026-12-12.

## Where things stand

- 2026-12-10: project set up from the Delta Force runner
  (`~/git/deltaforce-port`, GitHub `deltaforce-runner` v0.8.0): its
  runner, tools and release scripts, renamed (`df2-runner`, data in
  `~/.local/share/df2-runner/`, the game seen as `C:\DF2\DF2.EXE`). DF1's
  native game code (`runner/src/game/` renderers) and game patches were
  removed: they are for the other executable. The native-code framework
  (`game/native.cpp`, `DF_VERIFY`) stays.
- `Df2.exe` starts, goes through the soldier screen, main menu, quick
  missions and briefing into the first quick mission ("Six of One"), where
  walking works (headless, offscreen, scripted clicks and keys). Sound and
  music play (the user has played; see the music timer lesson below).
- **Speed** (first mission walk, headless, Ryzen 7 9700X): ~26 frames/s
  all emulated; **57-62.5 (the game's cap)** with the terrain ray caster
  and the texture row sampler native (docs/NATIVE.md, verified).
- Ghidra project: `tools/ghidra/import.sh` (MSVC, Ghidra's own analysis)
  -> `ghidra-project/DeltaForce2.gpr`. tools/ghidra.sh's GhidraMCP port is
  the same as DF1's: one Ghidra GUI at a time.
- New handlers for DF2: the Visual C++ runtime's KERNEL32 functions
  (`win32/kernel32_crt.cpp`: heaps, locale strings, version, startup info,
  modules, mutexes), `OpenFile`, `SetEndOfFile`, `SetWindowLongA`. Checked
  against Microsoft's documentation and Wine's source.
- Multiplayer is future work (user, 2026-12-10): netsock, Netcomm and
  iBrowse (the game's own DLLs, all `__cdecl`: `DF_API_CDECL`) answer as
  if there were no network (`win32/gamedlls.cpp`); DirectPlay and
  `CoCreateInstance` (only used for DirectPlay) report it not installed.
- Imports still without a handler: waveOut and MIDI streams, MSACM32,
  `mciSendCommandA`. Not called so far. A call to one stops the runner and
  names it.
- Main menu without "Play on NovaWorld", "Multiplayer Options" and "Update
  Product" (user, 2026-12-10): `game_patches.cpp` edits Df2.pff's menu
  script as the game reads it (lines commented out, the rest moved up);
  the install is not changed. NovaWorld's line must stay: the game looks
  the button up by name (0x43a54f, with Quick Missions and Campaigns) and
  crashes without it, so it becomes an element with no text or action.
- **CRT filter** (2026-12-12, headless, DF_CRT_SHOTS in the first quick
  mission): DF1's code works unchanged at 800x600 and 1024x768. The same
  choice of look per screen rows per game line as DF1 (800x600: 1440p
  vga-1080p, 4K vga-1440p; 1024x768: 4K vga-1080p; fewer than 2 rows
  drawn plainly); even scanlines; colour balance neutral (mean of the
  picture within 5-8% of the unfiltered frame per channel at 800x600, 11%
  each at 1024x768: brightness, no tint).
  Then each look only at its own size (user, 2026-12-12): vga-1080p on a
  1080-row screen at 2 rows per game line, vga-1440p on 1440 at 3,
  vga-4k on 2160 at 4 (DOSBox Staging's crt-auto counts,
  auto_shader_switcher.cpp); anything else plain. So 640x480 everywhere,
  512x384 also on 1080p, 800x600 and up never. The screen is the
  display's mode height in pixels, for a window too. The launcher greys
  out "VGA monitor" on other screens and names the sizes it applies to;
  a change of look is logged (`crt: ...`). Checked with DF_CRT_SHOTS:
  menus filtered at 1080p/1440p/4K, the 800x600 mission plain at all.
- **Frame rates above 62.5** (user request, 2026-12-12): DF1's experimental
  `--fps N` (63-240; launcher Display tab, "120 (experimental)";
  `game/frames.cpp`). Df2.exe has DF1's main loop shape (FUN_00468ab0:
  tick [s+0x24] per 16 ms, one draw [s+0x28], Sleep(0) when idle) and
  camera (FUN_00413dd0 -> 0xbf2b48, x y z and three angles, from the
  viewed object's +0x24..+0x38 or the third-person/fly-by modes). In a
  mission (draw 0x465e40) more frames are drawn after the Sleep(0), the
  camera and viewed object blended between the last two ticks (16 ms
  behind); put back after each draw (the tick's sound listener reads the
  camera), and after an extra frame also the frame counter 0x67d3ec, the
  drawn flag 0x67d410 and the fly-by spot 0xbf2b60. Hooks installed only
  with the option. Headless: 125 frames/s on the walk (two per tick: one
  extra at most fits before the next), extra frames between their ticks'
  cameras (2852 of 2853, the other a view switch), third person works,
  the game's pace unchanged (same spot and picture at 75 s as at 62.5).
  Busy fight at 800x600 with the frame log on: mean 90, worst 58 (an
  extra frame is skipped when there is no time). Not yet tried on a
  screen.
- **Intro video** (2026-12-11): when the game starts `binkplay.exe
  DF2INTRO.BIK`, CreateProcessA plays the file itself (movie.cpp): two
  `ffmpeg` processes (picture as raw BGRA, sound as 44.1 kHz float),
  frames timed from the Bink header's rate, the sound on its own SDL
  stream; Escape, Space, Return or a click skips. It returns a process
  that has ended (the game polls GetExitCodeProcess every 500 ms). No
  ffmpeg or `--no-intro`: refused as before. Scripted runs skip it unless
  DF_INTRO=1; DF_FFMPEG names another ffmpeg. ffmpeg is killed, not
  terminated, at the end: on SIGTERM it first finishes its write into the
  full pipe.
- **Installing without innoextract** (user request, 2026-12-12): the
  launcher unpacks GOG's installer itself (`src/inno.cpp`, on a thread,
  progress in %, Cancel; also `--unpack-installer SETUP.exe DIR`). Only
  Inno Setup data version 5.5.7 (Unicode, one .exe) is read, as GOG's
  Delta Force and Delta Force 2 installers are: the layout follows
  innoextract 1.9's sources; LZMA1/LZMA2 from the LZMA SDK 26.06
  (`runner/third_party/lzma/`, public domain; the release may need no
  library but libc and SDL3, so not the system's liblzma); SHA-1 of every
  file checked; the CALL/JMP filter of executables undone. Checked against
  innoextract 1.9 on both installers: the same files, bytes and
  modification times (DF2 47 files, DF1 30); a damaged byte in the data
  and a non-installer are refused; the launcher's install and Cancel tried
  headless. ~10 s for DF2 (innoextract with the system's liblzma: 5 s).
- Launcher: Delta Force 2 / 1999, saves in drive-c/DF2, "Intro video"
  (Play / Skip, says whether ffmpeg is there).
- Not done: Ghidra annotations; docs/NOTES.md is thinner than DF1's.
  README and release notes brought up to date (2026-12-12): launcher,
  changes to the game, what was compared with Wine.

## Testing without a person at the keyboard

As in DF1: `SDL_VIDEO_DRIVER=offscreen SDL_AUDIO_DRIVER=dummy
DF_EXIT_AFTER=15 DF_SHOTS="14:shot.png" build/df2-runner --game-dir DIR`.
The log is `~/.local/share/df2-runner/df2-runner.log`; `DF_TRACE=1` logs
every Windows call (and the imports without a handler) to stderr.

## Lessons that are not obvious from the code

- DF1's lessons (in its `docs/STATUS.md`) mostly apply to the runner code
  shared with it.
- **Test runs: stop them with `DF_EXIT_AFTER` or `timeout -s KILL`**, never
  plain `timeout`: SIGTERM becomes SDL's quit event, the game gets
  WM_CLOSE and shuts down cleanly (looks like the game quitting by itself).
- **Timer callbacks during Sleep**: on exit the game sleeps 2 x 500 ms
  (twice) while its 100 ms music timer is meant to keep filling the 200 ms
  looping DirectSound buffer (with silence). Callbacks only ran between
  blocks, so the buffer looped its last 200 ms for ~2 s (user report,
  2026-12-10). `Sleep` now runs due callbacks while it waits
  (`async_sleep`). Check sound with `SDL_AUDIO_DRIVER=disk
  SDL_AUDIO_DISK_OUTPUT_FILE=file` (float stereo 44.1 kHz).
- **Speckles on the gun while turning** (user report, 2026-12-11): single
  pixels on the gun show the scene behind and change as the view moves.
  The original does the same: identical with all game code emulated
  (DF_NO_NATIVE=1), and Df2.exe under Wine on the real CPU shows the same
  pattern (Xvfb, own WINEPREFIX, XTest input; scratch copy of the game
  folder with real copies of df2.cfg and df2plyrs.sav; Xvfb's screen the
  size of the game's mode, e.g. 800x600x24: on a bigger screen Wine draws
  the 800x600 mission garbled). The gun's polygons
  leave one-pixel gaps. Not a runner bug.
- **Other quick missions** (2026-12-10, headless, 640x480): Front Runner,
  Posse, Play Book, Holiday (night), Payback all load, render and run at
  55-62 frames/s with no unhandled calls.
- **Campaign and gear check** (2026-12-12, headless, 800x600): Operation
  Common Resolve's first mission (Cold Storage) briefs, loads and plays;
  scope, night goggles, binoculars, 3rd person (F5, F2 back) work; Escape
  ends the mission (Y) and the game rewrites df2plyrs.sav byte for byte as
  the original under Wine does after the same steps. Night vision on Holiday
  (night) lights an ellipse of the view. In daylight the goggles show a
  solid green ellipse and the scope's circle sits right of the crosshair:
  the original does the same (Wine, and with DF_NO_NATIVE=1). Finishing a
  campaign mission (progress to the next) not tested: too long to script.
- No 1280x960 (user, 2026-12-12): no point for this art.
- **1024x768**: the game has 1024x768 and 1280x960 modes but its Settings
  choice stops at `max_res` (5, 800x600); game_patches.cpp lets it go to
  6. 1280x960 is left out (the display list has no 1280x960 and it would be
  slower still).
  V in a mission ("Cycle Video Resolution", manual) stopped at the same
  limit (copied to 0x67cce8; 0x41f35b, 0x41f375): now also 6, as DF1's V
  (2026-12-12; headless: 800x600 -> 1024x768 -> 320x240 ..., the mission
  drawn right at 1024x768).
- Headless test runs while the user plays: `XDG_DATA_HOME` elsewhere (own
  settings, saves, log) and a separate build directory.
- Wine's GitLab refuses automated fetches; its GitHub mirror
  (`raw.githubusercontent.com/wine-mirror/wine/master/...`) works for
  checking how a Windows function behaves.

## Next steps

1. Speed: the next candidates in docs/NATIVE.md (busy missions at 1024x768:
   mean 53-61, worst 39-49 frames/s; 800x600 at the cap); check other missions (other maps, night
   vision, scope). Benchmark: tools/bench.sh (fps at 1024x768, cpu and
   instr at 640x480, verify); 2026-12-10: fps 60.7, instr 494G.
2. Ghidra annotations for `Df2.exe` (MSVC: Ghidra's own analysis; the DF1
   Watcom cspec does not apply).
4. Measure speed against Wine; native code where it is needed.
