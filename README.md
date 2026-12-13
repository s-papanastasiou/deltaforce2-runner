# Delta Force 2 port

Goal: run NovaLogic's *Delta Force 2* (1999, Windows) on modern Linux
systems from the original GOG game files, with good performance, and with
the look of a PC from its time when wanted. The same approach as the
[Delta Force runner](https://github.com/s-papanastasiou/deltaforce-runner)
for the first game, whose code this project starts from:

1. **The runner.** The game's own `Df2.exe` runs in the Unicorn CPU
   emulator, with the Windows functions it uses (plus DirectDraw and
   DirectSound) supplied by SDL3 (`runner/src/win32/`).
2. **Native code where speed needs it.** Hot functions (the voxel terrain
   ray casters, texture rows, polygon spans, frame copy, sound mixer) are
   rewritten in C++ (`runner/src/game/`, docs/NATIVE.md) and checked
   against the original by running both from the same saved machine state
   (`DF_VERIFY`). The rest of the game stays emulated. Decompiling the game
   is not a goal.
3. **The period look.** An optional CRT filter (DOSBox Staging's VGA
   monitor shaders): scanlines, shadow mask and glow, at whole scales.

Where it stands: quick missions and the first campaign mission play
(menus, briefings, intro video, sound and music, scope, night vision,
binoculars, third-person views, saving), and the game holds its full 62.5
frames a second at 800x600, also in firefights. The game's Direct3D
renderer works too, drawn by the runner in C++ (launcher: Renderer,
Hardware). A fresh start opens full screen, with the game's software
renderer at 800x600 and no CRT filter. Not yet: multiplayer, a joystick (untried), and a
campaign played through to the end. See `docs/STATUS.md`.

<p align="center">
  <img src="docs/screenshots/quick-missions.png" alt="Quick Missions screen" width="49%">
  <img src="docs/screenshots/mission.png" alt="First quick mission, 800x600" width="49%">
</p>
<p align="center"><em>The Quick Missions screen, and the first quick mission at 800x600, both in the runner.</em></p>

**No game files are in this repository.** Everything is read from a legally
owned install. Anything derived from the game is git-ignored; the two
screenshots above are the only exception.

## Building from source

```sh
tools/setup_tooling.sh     # patched Unicorn (and other tools) -> tools/vendor/
tools/run.sh               # build the runner (build/), open the launcher, start the game
tools/build_release.sh     # the Linux release package (Ubuntu 22.04 container) -> dist/
tools/bench.sh cpu|fps|prof|verify   # speed and correctness runs (scripted walk, offscreen)
```

Building needs (Fedora): `gcc-c++ cmake ninja-build SDL3-devel unicorn-devel glslang`
(Debian/Ubuntu: `glslang-tools`). `tools/setup_tooling.sh` also builds a
patched Unicorn (faster in a mission), which the runner uses when present.
The launcher installs the game from GOG's Windows installer
(`setup_delta_force_2_*.exe`) itself (`src/inno.cpp`; LZMA from
`runner/third_party/lzma/`, public domain): no innoextract.
The intro video is played with the `ffmpeg` program (`ffmpeg-free` on
Fedora) when it is installed; without it the game starts at its menus.

**The launcher** (started without options, or with `--launcher`) finds the
game (Heroic, GOG, Lutris and Wine folders, or a folder you choose), can
install it from GOG's installer (`setup_delta_force_2_*.exe`, found in
`~/Downloads` or chosen) into `~/.local/share/df2-runner/game`, and sets
the runner's options: full screen or window, scaling, the CRT filter
(Vulkan), vsync, frame rate, mouse look speed, intro video. Each setting is
a command-line option (`df2-runner --help`). Saves and the game's settings
go to `~/.local/share/df2-runner/drive-c/DF2`; the install is never
changed. In the game: Alt+Enter full screen, Alt+C CRT filter, Alt+S
scaling, Alt+F a frames-per-second counter.

**Changes to the game** (made as it runs; the install itself is never
modified):

- 1024x768 can be chosen in the Settings menu and with V in a mission.
- The main menu's "Play on NovaWorld", "Multiplayer Options" and "Update
  Product" buttons are hidden (no multiplayer yet; their online services
  are long gone).
- Frame rates above the game's 62.5 (experimental): with `--fps 120`
  (launcher: Display, Frame rate) frames are drawn between the game's
  ticks with the camera interpolated, one tick (16 ms) behind. Objects
  still move at 62.5 steps a second. It needs substantial processing
  power: every extra frame is drawn by the emulated game on the CPU,
  about twice the work of 62.5 frames a second, more with the Direct3D
  renderer and at 1024x768.

**Direct3D.** The game's Settings menu offers three drivers: Windowed,
Full Screen (Software) and Full Screen (Hardware). Hardware loads the
game's own Direct3D 6 renderer, `Hw_d3d.dll`: the game still draws the
terrain and the HUD itself, and the DLL draws the objects, the gun,
people and effects as textured, filtered and blended triangles. The
runner provides DirectX 6's Direct3D for it (`runner/src/win32/d3d.cpp`)
and fills the triangles in C++ (`d3d_raster.cpp`; large ones on several
threads), not on the graphics card. The launcher's Display tab has
Renderer, Software (the default) or Hardware (`--hardware`), and the
runner sets the game's driver to it at each start. The DLL asks for
bilinear filtering on every texture (it uses no mipmaps); the runner
draws them sharp by default, as the software renderer looks, and
Textures, Smooth (`--smooth-textures`) filters them. It runs at 640x480,
800x600 and 1024x768, at the game's 62.5 frames a second at 800x600. Set at 32 bits
per pixel, the game draws its message boxes ("End Mission?") opaque
instead of see-through; it does the same under Wine. Compared with Wine
(December 2026): the same picture.

> **Note:** "Hardware" is the game's name for this mode. Here nothing is
> accelerated on the graphics card: the runner draws the Direct3D
> triangles in software, on the CPU, so it is slower than the game's
> own software renderer. It still makes the game's 3D look better:
> textures are perspective-correct (and, with Smooth, filtered), and
> objects are blended.

**Compared with Wine** (Wine 11.23 Staging, December 2026, so far): after the same
steps the game writes the same save file byte for byte; the single pixels
that flicker on the gun while turning, the daylight night-vision ellipse
and the scope's off-centre circle are the original's own (the same under
Wine). Picture and CPU use not compared yet.

Third-party files: `runner/shaders/` (MIT, DOSBox Staging), `runner/third_party/`
(Inter font, OFL; stb_truetype, public domain/MIT; LZMA SDK decoder, public
domain), each with its notes.
See `docs/STATUS.md` for where things stand and `docs/NOTES.md` for what is
known about the executable.
