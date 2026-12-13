Delta Force 2 runner for Linux
============================

Runs NovaLogic's Delta Force 2 (1999, Windows) from your own GOG copy of the
game, without Wine. No game files are included.

Requirements: a 64-bit Linux desktop from about 2022 on (Ubuntu 22.04,
Debian 12, Fedora, SteamOS or similar), and Delta Force 2 from GOG.com.
The CRT filter needs Vulkan graphics drivers.

Getting the game
----------------
Either install Delta Force 2 from your GOG.com library with Heroic, Lutris
or Wine (the runner finds it in their usual folders), or let the runner
install it: download GOG's Windows installer (setup_delta_force_2_*.exe)
and choose it in the launcher (nothing else is needed: the runner unpacks
it itself); the game goes to ~/.local/share/df2-runner/game.

Starting
--------
Unpack this archive anywhere and run ./df2-runner (or double-click it). The
launcher opens: it shows where the game is (found by itself, chosen with
Browse, or installed from GOG's installer) and the runner's settings
(display, scaling, CRT filter, vsync, frame rate, mouse look speed), each
with the command-line option it stands for. Launch starts the game and
remembers them (~/.local/share/df2-runner/settings.ini). Started with any
option, the runner skips the launcher and its saved settings (--launcher
shows it anyway).

To add Delta Force 2 to your applications menu (with an icon), run
./install-desktop-entry.sh once; ./install-desktop-entry.sh --remove takes
it out again. Run it again if you move this folder.

The game's own files are never changed: settings, saved players and
everything else the game writes go to ~/.local/share/df2-runner/drive-c/DF2.

If something goes wrong, the runner shows a message and writes details to
~/.local/share/df2-runner/df2-runner.log.

Keys
----
The game's own keys are as in its manual (Ctrl fires, S the scope, W the
next waypoint, F9/F11 views, V the screen resolution). The runner adds:

Alt+Enter   full screen on / off
Alt+C       CRT filter on / off
Alt+S       integer / fit scaling
Alt+F       frames-per-second counter on / off (top right)

Options
-------
--game-dir DIR         the Delta Force 2 install (default: found automatically)
--window               start in a window (default full screen)
--fullscreen           start full screen
--scale N              window size: N x 800x600 (default 2)
--scaling integer|fit  exact pixels with borders (default) or fill the screen
--crt                  CRT filter: DOSBox Staging's VGA monitor shaders
                       (needs Vulkan; best on 1440p or 4K screens)
--vsync                wait for the display
--fps N                frames/s, 62-240 (default 62, the game's own): more
                       are drawn between its ticks (experimental; needs a
                       fast CPU)
--mouse-sens PCT       mouse look speed (default 60)
--hardware             the game's Direct3D renderer (default: its software one)
--smooth-textures      Direct3D: filtered textures (default sharp)
--launcher             show the launcher (the default without options)
--version              print the version

Direct3D
--------
Hardware uses the game's own Direct3D renderer: the objects, people and
the gun are drawn perspective-correct and blended; textures sharp, or
filtered with Textures: Smooth (--smooth-textures). The launcher's
Display tab chooses Software (the default) or Hardware (--hardware); the
runner sets the game's Settings > Driver to it at each start. It is
slower than software. A first start puts the game at 800x600 (its own
default is 640x480). The runner
draws them itself, without the graphics card; 640x480, 800x600 and
1024x768. At 32 bits per pixel the game's message boxes are opaque, as
under Windows or Wine at that depth.

Changes to the game
-------------------
- 1024x768 can be chosen in the options menu and with V in a mission.
- The main menu's "Update to latest version" button is hidden (its online
  service is long gone).

Not tried yet: multiplayer, joysticks.

Licence
-------
The runner: GPL-2.0-or-later (LICENSE.txt). Included: Unicorn (GPL-2.0,
with the runner's speed patch), SDL3 (zlib), the Inter font (SIL Open Font
License 1.1), DOSBox Staging's CRT shaders (MIT) and the LZMA SDK's
decoder (public domain); see the LICENSE-* and OFL-* files. Source: https://github.com/s-papanastasiou/deltaforce2-runner
