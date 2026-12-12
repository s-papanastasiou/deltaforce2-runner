Runs NovaLogic's *Delta Force 2* (1999, Windows) on Linux from your own GOG copy of the game, without Wine. No game files are included.

**Linux only** (64-bit, about 2022 or newer: Ubuntu 22.04+, Debian 12+, Fedora, SteamOS, ...). Unpack `deltaforce2-runner-*-linux-x86_64.tar.gz` and start `./df2-runner`; `./install-desktop-entry.sh` adds a menu entry.

**The game:** install Delta Force 2 from your GOG.com library with Heroic, Lutris or Wine (the runner finds it), or download GOG's Windows installer (`setup_delta_force_2_*.exe`) and let the launcher install it.

Started this way, the runner opens a launcher: it shows where the game is and the runner's settings (full screen or window, scaling, CRT filter, vsync, frame rate, mouse look speed, intro video); Launch starts the game and remembers them. Started with command-line options, it skips the launcher. In the game: Alt+Enter full screen, Alt+C CRT filter, Alt+S scaling. The `README.txt` in the package lists keys and options; problems are logged to `~/.local/share/df2-runner/df2-runner.log`.

**What you get**

- The game at its full 62.5 frames a second at 800x600, also in firefights.
- 800x600 and 1024x768 in a window or full screen, at any size.
- The intro video, when the `ffmpeg` program is installed.
- An optional CRT filter: DOSBox Staging's VGA monitor shaders, for the look of a late-1990s PC monitor, on 1080p, 1440p and 4K screens at 640x480 (the menus). It needs Vulkan graphics drivers.
- 1024x768 can be chosen in the game's Settings menu and with V in a mission; the main menu's dead online buttons (NovaWorld, Multiplayer Options, Update Product) are hidden.
- Experimental: frame rates above 62.5 (`--fps`), the camera interpolated between the game's ticks.

Not yet: multiplayer, the game's Direct3D driver (the software renderer is used). Not tried: joysticks.

`SHA256SUMS-*.txt` holds the package's checksum. Licence: GPL-2.0-or-later; the package contains Unicorn (GPL-2.0, with the runner's speed patch, included), SDL3 (zlib), the Inter font (SIL Open Font License 1.1), DOSBox Staging's CRT shaders (MIT) and the LZMA SDK's decoder (public domain).
