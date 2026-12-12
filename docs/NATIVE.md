# Native code for speed

Game functions are rewritten in C++ only where the emulator is too slow
(the goal is speed, not decompilation). Each follows the original
instruction by instruction and is checked against it with `DF_VERIFY=N`
(every Nth call run both ways from the same machine state; registers,
MMX/x87 state and all game-visible memory compared). The framework is
DF1's (`game/native.cpp`); see the Delta Force runner's docs/NATIVE.md for
how it came about.

## What differs from DF1

- **No relocations** in Df2.exe, so DF1's trick of moving variables out of
  the code section (`move_code_data`) is not possible. The assembly module
  in `_text` (0x48f000..0x494d00) keeps its working variables in its code
  page (0x490230..0x4902f3) and patches constants into its instructions on
  every call: the native versions keep both in locals and leave the
  variables in memory as the original does. `CodeData` declares such
  ranges, so that `DF_VERIFY` compares them (it restores the code section
  but does not compare it).
- Immediates the original patches into its own code are not written (dead
  code once native). Immediates it patches into *other* functions that stay
  emulated would need `cpu_write_code` (so Unicorn drops their translations);
  so far each such function re-patches them itself first.

## Converted (2026-12-10)

| Function | What | Mission time before |
|---|---|---|
| `0x4902fe` (+ `0x490e8d`, `0x490e06`) `game/terrain.cpp` | voxel terrain ray caster | 50% |
| `0x491012` `game/texture.cpp` | texture row through a colour ramp | 28% after the first |
| `0x47a5c0` `game/present.cpp` | frame copy to the locked surface | 16% at 1024x768 |
| `0x490729`, `0x490a79` `game/terrain.cpp` | flat-map ray casters (plain, lit) | 7% and 10% at 1024x768 |
| `0x48fe70` `game/span.cpp` | textured, shaded, depth-tested span | 15% at 1024x768 after those |
| `0x48fb09`, `0x48fcdb`, `0x48f4f6` `game/span.cpp` | unshaded, translucent, flat-shaded spans | 15%, 8%, 4% in busy missions |
| `0x499028` `game/mixer.cpp` | the sound mixer (music, 16 channels) | 4%, and ~4% of slow-path stores |

First mission walk (headless, 640x480): ~26 frames/s all emulated, ~47
with the ray caster, 57-62.5 (the game's cap) with both. Both verified
(`DF_VERIFY=1` and `=10` over the walk, no difference).

First mission walk at 1024x768: ~22 frames/s with the first two, ~31
with the frame copy; 800x600: 48-58.

The profile counts a native's time under its address, including the game
code and Windows calls it makes (the frame copy's share is mostly the
surface's Unlock, i.e. the runner's present).

With the flat-map ray casters (tools/bench.sh): 1024x768 41.6 frames/s,
800x600 62.0 (the cap), 640x480 544G instructions (633G before). The lit
one runs about once in four frames: checked with DF_VERIFY=1 and
DF_VERIFY_ONLY on two maps (300+ calls each), the plain one with
DF_VERIFY=3 on five.

With the span: 1024x768 50.4 frames/s, 640x480 530G instructions. It is
called ~10 million times in the walk, nearly all from FUN_004697d0's loop
over its queued spans (`0x4698e1..0x469900`): `span_queue` (a DF_HOOK, off
under DF_VERIFY) runs that loop natively when the span function is the
native one: 516G instructions; frames/s within the noise.

Then the host profile (`tools/bench.sh prof`) showed the native ray
caster itself at half the time: its state (`State`, MMX lanes) was kept in
memory because its address went to `fetch_tile`, and the 32-bit stores
read back as 64-bit loads stalled every step. `fetch_tile` now gets a copy
and the skip-ahead is always inlined: 1024x768 60.7 frames/s (at the cap
most of the walk), 640x480 494G instructions, 27.4 s CPU (34.9 before).
Lesson: check the host profile, not only the game's, once code is native.

## Busy missions (2026-12-11)

The benchmark walk is quiet; the other quick missions (vehicles, enemies,
shooting) fell to 29-36 frames/s at 1024x768. Scratch script: each
mission 110 s, walk and fire from 45 s, three at a time, mean and worst
2-second frame rate. With the three other spans native (and in the span
queue hook): means 53-61, worst 39-49 (Front Runner, Posse, Holiday,
Payback, Play Book). The translucent span is only reached in fights:
verify it alone (DF_VERIFY=1 DF_VERIFY_ONLY=span_blend), or the game is
too slow to get there.

At 800x600 the same busy runs: all six missions mean 61.8-62.5, worst
58.2-62.3. Host profile (Front Runner, 1024x768): the native ray caster
30%, its hot spots now the tile-table and height loads (memory latency,
not stalls of ours); the emulator's share spread thin.

## SSE2 colour maths (2026-12-12)

The spans' and the flat-map ray casters' per-pixel colour maths (punpcklbw,
psrlw, pmulhw, paddw, packuswb) worked on four 16-bit lanes one at a time.
SSE2's integer instructions on an XMM register's low half give the same
bits as the MMX ones (mmx.h: v_unpack_self, v_packus_lo, ...). Busy-mission
profile (Front Runner, 1024x768), share relative to the terrain ray caster:
the three shading spans 0.22 -> 0.11, the flat-map casters 0.21 -> 0.14:
about 4% of the whole run's CPU time. Verified: span_tex_shaded 800+,
span_blend 1100+ (DF_VERIFY=1), span_flat 200+, terrain_rays_flat 100+,
terrain_rays_lit 1100+ (DF_VERIFY=1, a 150 s walk) calls. CPU time of whole
busy runs varies by ~10% between runs (the fight differs): compare profile
shares instead. perf here needs `-e cpu-clock:u` (no hardware counters).

## The sound mixer (2026-12-12)

`0x499028` (game/mixer.cpp): the music stream and 16 channels into 22 kHz
stereo, ~1,400 samples a call, ~15 calls/s. 4% of the game's time
emulated, and its 18 stores per sample into its own code section (the
channels' positions) kept the emulator's slow path busy (store_helper,
tb_invalidate_phys_page_fast, flatview_translate: ~4% of the host time).
Found with a temporary UC_HOOK_MEM_WRITE on the code sections counting
stores by EIP (40 million in a 100 s busy run, nearly all from here).

The volume code the game patches into the loop (8 bytes of lea/shl/neg
.. from the table at 0x4ab9d0, volumes -32..31, and a shl/sar) is decoded
into a multiplier and a shift. A sound's or the music's end runs the
original handler emulated up to its jump back (the music streams in short
pieces: every few hundred samples); unknown volume code and the two
reverbs (never seen: missions use no effect, the menus the filter
0x4aab83) hand over to the original for the rest of the call. Verified:
DF_VERIFY=1 1600+ calls (menus, the filter), DF_VERIFY=7 ~180 calls each in
Front Runner, Holiday and Posse (fights, sound ends). Checking every call
is slow (the whole heap is compared per call): DF_VERIFY=7 gets through a
mission. Quiet walk (tools/bench.sh cpu, 640x480), CPU seconds: before the
SSE2 change 23.4 / 23.8 / 24.2, with it 22.4 / 23.1 / 23.1, with the mixer
too 21.7 / 21.8.

## The ray casters' MMX state in XMM registers (2026-12-12)

The terrain ray casters kept the eight MMX registers as pairs of 32-bit
integers (`Lanes`): with the ray's other variables that did not fit the
host's registers (stack spills every step), and every shift checked its
count against 31 at run time. `Xmm` (mmx.h) keeps each in an XMM
register's low half and uses SSE2's shifts, which treat a large count as
MMX's do. Measured by replaying single calls from a memory snapshot, 100
times each, both forms alternately (the in-game timings were too noisy:
the game calls the tiled caster several times a frame with different
views): tiled 10-23% faster, flat 25%, lit 3-18%; outputs identical.
Quiet walk (tools/bench.sh cpu): 21.6/21.3 s -> 20.5/20.1 s. Verified
(Front Runner, busy): terrain_rays 300+ (DF_VERIFY=4), terrain_rays_lit
300+ (DF_VERIFY=2), terrain_rays_flat 100+ (and the quiet walk, DF_VERIFY=3).

Tried and dropped: software prefetch of the tile-table entry a few steps
ahead (the table is 512x512 entries of 8 bytes, a ray crosses it in 4 KB
strides): 1-7% slower at any distance, so the table mostly stays in the
host's cache and memory latency is not what limits the loop. A busy frame
takes ~90k steps above the terrain, ~28k drawn rows and ~60k coarse
skip-ahead checks (Front Runner's map has 1 << [P+0x3c] = 1: one at every
step above the terrain), and almost never fetches a tile.

## Next candidates (busy-mission profile, 2026-12-11)

`0x48f9e0` (the unshaded span's colour-table set-up, 3.5%: writes the
span's immediates, so native only together with it); compiled code `0x46aaf0` (4%), `0x469500` (4%), `0x468ab0`
(3.6%); the tile fetch `0x471c00`.

## Older candidates (1024x768 profile, 2026-12-10)


`0x499028` (4%, `_TEXT`); `0x471c00` (the tile fetch, emulated, counted
inside `0x4902fe`'s 39%). Profile with
`DF_PROFILE=45:80 DF_PROFILE_OUT=file` and `tools/profile.py file
build/functions.txt` (the function list: `tools/ghidra.sh --headless
ghidra-project DeltaForce2 -process Df2.exe -noanalysis -readOnly
-scriptPath tools/ghidra/scripts -postScript DFFunctions.java`, the
script's lines without Ghidra's log prefix).
