# Project status and how to pick it up

Last updated 2026-12-13.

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
- **Frame rates above 62.5** (user request, 2026-12-12): DF1's experimental
  `--fps N` (63-240; launcher Display tab, "120 (experimental)": the
  label was dropped after the user's try on a screen, then put back with
  a note that it needs a fast CPU, user, 2026-12-13;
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
  extra frame is skipped when there is no time). Tried on a screen by
  the user (2026-12-12): works as expected.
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
- **Frames-per-second counter** (user request, 2026-12-12): Alt+F, off at
  start (`video.cpp`, draw_fps_counter). Window pixels, top right, SDL's
  8x8 debug font scaled to the window (2x at 1080 rows), drawn after the
  CRT filter; frames shown per half second, --fps's extra frames
  included; not in DF_SHOTS. Tried on a screen by the user: works.
- **Direct3D renderer** (user request, 2026-12-13): the game's Settings
  Driver "Full Screen (Hardware)" (df2.cfg `video_type = 2`; 1 software,
  0 windowed) loads `Hw_d3d.dll`, its DirectX 6 renderer. On by default:
  `DF_D3D=0` leaves the DLL unloaded (the game then offers no hardware).
  - Renderer setting (user, 2026-12-13; default software again the
    same day, hardware being slower): `hardware` (launcher Display >
    Renderer, `--hardware`, settings.ini `renderer`)
    is written into df2.cfg's video_type before each start
    (`game_config.cpp`; software keeps 0 or 1). No df2.cfg yet (the game
    writes it only when it quits): one is made with video_type and
    game_res 5, 800x600 (the game's default is 640x480); the game takes
    the rest from its defaults. Checked: fresh start, switching, a file
    without video_type, a chosen game_res kept.
  - Textures (user, 2026-12-13): the DLL sets MAGFILTER and MINFILTER
    LINEAR on every texture and never MIPFILTER (no mip levels either);
    the runner forces point sampling unless `--smooth-textures` (launcher
    Display > Textures, settings.ini `textures`), in `prepare`.
  - Loading: `pe_load_at` (relocations, exports) at 0xE20000 (Df2.exe
    ends at 0xE13000; the DLL's preferred 0x10000000 is in the heap),
    DllMain run; GetProcAddress for its exports; GetModuleHandleA(DDRAW)
    answered (the DLL bails out without it).
  - DirectDraw: IDirectDraw4 / IDirectDrawSurface4 on the same objects
    (124-byte DDSURFACEDESC2 when the caller's dwSize says so), stored
    pixel formats (textures 1555 and 4444, depth 24-in-32 at the top),
    AddAttachedSurface (depth buffer), GetDDInterface,
    GetDeviceIdentifier, DirectDrawEnumerateA/ExA, GetForegroundWindow,
    SetRect. IDirectDraw4 reports 16 MB of video memory (8 MB for the
    rest): the DLL offers a mode only if three screens of it fit, so 8 MB
    stopped it at 800x600 (0x100018c0).
  - `win32/d3d.cpp`: IDirect3D3 (EnumDevices RGB then HAL as Wine,
    FindDevice, EnumZBufferFormats, CreateDevice, CreateViewport),
    IDirect3DDevice3 (render and texture stage states, SetTexture,
    DrawPrimitive / DrawIndexedPrimitive of pre-transformed vertices:
    points, lines, triangle lists, strips, fans), IDirect3DViewport3
    (Clear2 in render-target coordinates), IDirect3DTexture2. Textures:
    the surface converted to ARGB8888 when its `version` (bumped by Lock,
    Blt, BltFast) changed.
  - `win32/d3d_raster.cpp`: Direct3D 6 rules (pixel centres at whole
    coordinates, top-left fill, 1/16-pixel positions), perspective-correct
    colour and texture coordinates, depth test/write against the game's
    depth buffer (the CPU writes the terrain's depths before BeginScene:
    Df2.exe's own 32-bit depths, about z * 2^32, copied as they are at
    0x464120; so the 24 depth bits are the word's top 24, mask
    0xFFFFFF00, as on the cards of the day. Wine's 0x00FFFFFF read them
    wrong: objects showed through the hills in front of them),
    point/bilinear, wrap/mirror/clamp, texture stages, specular, vertex
    fog, alpha test, blending. Spans per row from the edge equations;
    triangles with a bounding box of 8192 pixels or more go to up to 8
    threads in interleaved 8-row bands (the same picture: rows of one
    triangle do not overlap). Offline benchmark: full-screen blended
    bilinear layer 23.7 -> 4.1 ns a pixel.
  - Fast state calls: SetRenderState and SetTextureStageState (vtable
    slots 22 and 40) point to x86 stubs in guest memory that store into
    the device's state arrays (also guest memory) and return; the rest
    jump to the original thunk. Not with DF_TRACE (every call traced).
    The stubs have a guest page of their own: next to the arrays they
    write, every call made Unicorn throw away and retranslate them.
  - Render thread: a draw call copies its vertices and state into a
    command; one thread draws them in order. d3d_finish() before
    anything touches pixels (Lock, Blt, BltFast, Flip, presenting,
    freeing a surface, Clear, SetRenderTarget). Textures go as shared
    buffers. The worker spins 10 us before sleeping (none with 4 CPUs
    or fewer; the CPUs counted are those the process may use). DF_D3D_SYNC=1 draws
    in the call. Same pixels as in the call (gun identical; the sky's
    stars and snow move). CPU over the 75 s walk: user 27.1 -> 30.4 s.
  - `--fps 120` on the walk: 102 -> 113 (fast state calls) -> 122
    frames/s (render thread); software 124.
  - Uncapped (`--fps 240`, the walk, 3 runs each, 2026-12-13): 138.0 ->
    157.8 frames/s with the stubs' own page and the depth copy native
    (FUN_00425320, game/depth_copy.cpp: 8% of the emulated time in this
    mode; DF_VERIFY identical). Same pixels. Tried and dropped: the DLL's
    state helpers (0x10008f00, ~75,000 calls a second) natively: one
    crossing costs as much as its three emulated calls.
  - Per frame: Flip, Clear2 (depth only), Lock the back buffer (the CPU
    copies its terrain and HUD frame in) and the depth buffer (its depths
    in: FUN_00425320, native), BeginScene, ~500 DrawPrimitive (one triangle each) with ~16 state
    calls apiece, EndScene.
  - Checked (headless): first quick mission, Front Runner and a third
    after it (mission -> End Mission -> next: device and surfaces released
    and made again), 640x480 / 800x600 / 1024x768 chosen in the game's own
    Settings, `--fps 120`, death and third-person views. 62.5 frames/s at
    800x600 (worst 62.1 on the walk); 1024x768 mean 55. Before the two
    speed-ups below, at `--fps 120` (DF_PROFILE, by return address):
    DrawPrimitive 13%, SetTextureStageState 11%, SetRenderState 6%,
    the DLL's own code the rest of its 44%.
  - Compared with Wine (Xvfb 800x600x24, own prefix, xdotool): the gun and
    scene match. The opaque black message boxes ("End Mission?", "Game
    Over") are the game's at 32 bits per pixel: the same under Wine; at
    16 bits (DF_DEPTHS=16) they are see-through as in software. The DLL
    takes the desktop's depth (GetDisplayMode before any mode is set).
  - The frame where the player dies has a red full-screen tint, a large
    blended layer (seen once at 1024x768 and once at 800x600; not
    compared with Wine or software at that exact frame).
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
