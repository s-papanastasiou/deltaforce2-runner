# Notes on Df2.exe

## Install layout (GOG 1.06.15, `setup_delta_force_2_1.06.15_(10721).exe`)

GOG's installer is Inno Setup; `innoextract -I app` gives the game folder
(532 MB): `Df2.exe` (the game), `Df2.pff` (162 MB) and `Terrains.pff`
(315 MB) data archives, `Df2music.sbf` (music), `DF2INTRO.BIK` (intro,
Bink 1 `BIKf`, 640x480, 15 fps, 22 kHz stereo, 1:30; FFmpeg decodes it),
`BINKPLAY.EXE` (plays it), `Hw_d3d.dll` (Direct3D renderer, loaded on
request), `Netsock.dll`/`Netsocknl.dll`/`Netcomm.dll` (network, voice),
`Ibrowse.dll` (NovaWorld's in-game browser), `Cmprssh0.dll`, `Df2med.exe`
(mission editor), `Pack.exe`, the updaters, DirectPlay/IPX wrappers and the
manuals (`DF2MAN.PDF`, `DF2MED.PDF`, `DF2STRAT.PDF`). `df2.cd` and `cc.bin`
take the place of the CD.

## Executable

- Win32 PE, GUI, i386, image base `0x400000`, entry `0x4861bb`, linked
  2000-03-06 with Microsoft's linker 6.0 (Visual C++ 6), **not Watcom** as
  the first game: `__cdecl`/`__stdcall`/`__thiscall`, the MSVC runtime.
- **No relocations** (stripped): it must load at `0x400000`.
- Sections: `.text` `0x401000` (`0x8d53b`), `_text` `0x48f000` (`0x5d00`)
  and `_TEXT` `0x495000` (`0x16c0c`) (two more code sections: assembly
  modules), `.rdata` `0x4ac000`, `.data` `0x4af000` (file data `0x31000`,
  the rest up to `.rsrc` is zero-filled), `.rsrc` `0xe12000`.
- Window class `NLGAMECLASS`, title "Delta Force 2,  V1.06.15"; window
  procedure `0x477d40`.

## Imports (227)

KERNEL32 80, USER32 32, GDI32 10, WINMM 24 (MIDI streams, waveOut, timers),
MSACM32 6, DDRAW 1, DSOUND 1, ole32 2, DPLAYX 2 and WSOCK32 by ordinal, and
the game's own DLLs: netsock 25, Netcomm 26, iBrowse 16.

## Start-up as seen in the runner

Window, two periodic timers (50 ms `0x4784c0`, 100 ms `0x47bed0`),
`gethostbyname(nw2.novaworld.net)`, DirectSound (primary 22 kHz 16-bit
stereo), `LoadLibraryA(HW_D3D.DLL)` (loaded: it asks the DLL what it can
do, for the Settings menu's Driver choice),
`binkplay.exe DF2INTRO.BIK /r/D208/U1/C` through `CreateProcessA` (the
runner plays it with ffmpeg: STATUS), DirectDraw 640x480 (asks 24-bit, then 32-bit), then the
soldier screen.

The Visual C++ runtime tries `LCMapStringW` (`0x489756`) and
`GetEnvironmentStringsW` (`0x48b484`) once and uses the A versions when they
return 0, as on Windows 98.

- The game manual (keys, weapons): `docs/Delta Force 2 - Manual.pdf`, local only
  (.gitignore). Controls page: scope S / right mouse, night goggles N,
  binoculars B, fire Ctrl / left mouse, 3rd person F5, grenade 9.
