# KZODG in games: evidence

PHYSICAL_VITA unless a section says otherwise. One Vita, Adrenaline 8.1.0 stable, 444 MHz CPU, 222 MHz GPU, 30 and 31
December 2026. Four games, chosen by the owner: God of War: Chains of Olympus, Need for Speed: Underground Rivals, Medal of
Honor: Heroes, Daxter. Driven by an unattended test that loads a save, plays a fixed script and takes pictures. Mostly
one run per build and game, so differences of a few percent prove nothing.

## Speed, pictures per second

| Place | Stock | `f105b3e` first complete | `26ed2dd` | `55e879b` | `3dcf6bb` newest measured |
|---|---|---|---|---|---|
| God of War, first scene | 34.7 | 19 | 31.5 | 30.8 | 29.3 |
| God of War, walk | 18 to 39 | | 23.4 | 23.8 | 23.0 |
| Need for Speed, driving | 30.0 | 22 | 30.0 | 30.1 | 30.0 |
| Medal of Honor, battle | 30 | | 30.0 | about 30 | 30.0 |
| Medal of Honor, menu after SKIRMISH | not measured | | 13.2 | 10.9 | 30 |
| Daxter, level | 30 | | 29.5 | 29.7 | 29.3 |
| Daxter, menu | not measured | | 22.4 | 24.4 | 24.8 |

Processor time per picture in `55e879b`, four stages that overlap on three cores (follow the list / group / cull / issue):
race 7.1 / 8.0 / 6.2 / 9.9 ms, God of War 15.1 / 11.7 / 8.3 / 10.4, Daxter's menu 23.9 / 21.2 / 21.4 / 15.0. GPU 14 to 29 ms.
`955ba29`, the last build before the pause, ran in all four games, debug and fast file, without a crash or a new picture
fault. Debug: God of War's first scene 30.9 and walk 23.4, Need for Speed 30.0, Daxter's menu 25.1 and level 29.3, Medal of
Honor's battle 30.0. The fast file showed no measurable gain. Its short wrong pictures weren't looked for.

## Faults seen on the Vita, and what they were

| Fault | Cause | Could a recorded frame show it? |
|---|---|---|
| Noise, wrong glows (`b82b8ad`) | Small pictures drawn in mid-frame were read after the frame, when they held something else | No |
| Level black, giving up (`5969a2f`) | Lists and models in video memory, contexts, a full texture store | Partly |
| Slabs instead of walls (`1ecaf19`) | A bounding box command moves the vertex address on | Yes, had a recording used it |
| 3D at half resolution (`3a2a12d`) | The game draws beside the screen and copies: the wrong target was taken as the main one | Yes |
| Save list flickers | Vertices overwritten after the frame; room for copies full | No |
| Every picture fails (`0b3a35c`) | The Vita refuses a stencil-only surface, Vita3K accepts it | No |
| Crash at a game's start (`616df4d`) | Read outside main memory at the end of a frame | No |
| Black before the PSP menu, once (`0e7f3d9`) | Unknown | No |
| Noise again, slower (`fde9dcb`) | Copies of the PSP's own effect pictures weren't what the frame had used | No |
| Menu at 11 to 13 pictures per second | A 1 MiB texture that is new for every picture was unpacked by the CPU | No, only its cost on the Vita |
| Loading screen jumps between two pictures (`26ed2dd` to `3dcf6bb`) | A list that doesn't clear drew over an older picture of its buffer. In `955ba29` it stands still and is right after 1.8 s; its first second still jumps | No, a sequence |
| Broken picture for 0.2 to 0.3 s after SKIRMISH | Unknown. Probably textures overwritten between list and reading; the check for that in `955ba29` never triggered there. **Open** | No |

So most faults that reached a player came from **time, memory reuse and sequences**, while the recordings test **single
frames**. That is the largest known gap in the way we test.

## Recorded frames, VITA3K 4691

615 recorded frames, compared with the PSP's own 480x272 picture. A frame counts as right when under 1 % of its 8x8
blocks have an average color that is off by more than 12 of 255 (`judge` in `tools/coverage_run.py`).

- Replay program (no side pictures): 281 at first, 358 at `3943d44`, 392 at `3871a38`.
- Renderer of the plugin, `955ba29`, the first full count: **264 right**. 314 are under 2 %, 368 under 5 %, 414 under 10 %;
  39 give no picture, where a game would keep the PSP's.

**The gap between the two is unexplained.** Against an older replay run (320 right), 100 frames were right there and wrong in
the plugin, 44 the other way round. Part of it may come from `live_test.c`, which turns a recorded frame back into live
lists. Until that is settled, neither number says how many games look right.

Limits of this number: many games use 16-bit color and dither, some reference pictures are wrong, 24 recordings had a
wrong start of video memory and were rebuilt, and Vita3K ignores clip distances, so edges off the 32 pixel tiles look too
large there (Ridge Racer's mirror).

## Memory and limits

About 42 MiB for the renderer; 4 MiB of the Vita's memory stay free by design, below that it doesn't draw. Fixed room per
frame for vertices, lists and copies. Of 1,166 recordings read on a PC, 53 needed more than the room for vertices (Antigravity's
count at `b1fddbe`, not repeated since the room was changed).
