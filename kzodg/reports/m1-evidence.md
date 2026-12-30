# KZODG M1: evidence

One recorded frame each: God of War 11953 (merged main picture), Underground
Rivals race 17522 ULUS10007_0001. 960x544, medians. No game was running, effect
passes are not included. In both runs below the race lacks slope LOD (677 draws)
and sprites in 3D (18).

## PHYSICAL_VITA, 29 December 2026, 333/222/222/111 MHz

Renderer: 3f34f78, `kzodg_m1.vpk` SHA-256
`e4bdae14b73e45c68dad60a40d5dd9ec039d8f55b77be468e63b55961fed1068`, one run.

| ms | God of War | Race |
|---|---|---|
| Two cores, per picture (96 pictures, a sixteenth of the texture bytes checked) | 22.2 | 38.3 |
| GPU, of it vertices | 21.1, 7.8 | 21.4, 5.0 |
| Copy the list | 2.5 | 3.2 |
| Group, alone / beside the other core | 17.1 / 20.5 | 14.3 / 19.2 |
| Issue alone, textures trusted / sixteenth / all bytes | 17.9 / 19.3 / 35.2 | 30.2 / 33.5 / 55.5 |
| Issue beside the other core | 22.0 | 38.1 |
| First picture's CPU time, of it textures | 66.8, 49.1 | 119.9, 77.4 |

- Every repeat gives the same picture (crc e8239cc7, 51c9a2bb). Against Vita3K's
  236 and 529 of 522,240 pixels are more than 24 levels apart.
- Checking texture bytes costs 17 to 19 us per KiB, not the modelled 10.5.
- M0.7's hang did not come back when its scenes ran again one by one. Its cause
  is still unknown.
- From M0.7's log: 607 sceGxmDraw calls took 8.6 ms, 14 us each.

Mid-frame copies: `kzodg/probes/midcopy` 4d01256, `EBOOT.PBP` SHA-256
`6cc2bc405ba37a3f6a3085da03ebd7480c0f97287d4e5049880ce25d460e1ddf`, one run in
the Adrenaline installed there (8.0.2 with modified kernel, user and vsh modules).

- 24 variants (inline, spliced by call, spliced by jump; TEXSYNC nowhere, before,
  after, both; next draw covering at once or not), 20 turns each: no wrong pixel
  in any copy, main picture unchanged.
- Six copies, 303,104 bytes, add 0.64 ms to a frame. The clock stayed 222/111.
- One made-up pattern in a list of its own. Not shown: copies spliced into a
  game's list while the game is still writing it.

### Second build, the same evening

Only the changed part of a state is made again, and a texture is looked up once
per picture: b3206de, `kzodg_m1.vpk` SHA-256
`4b58d283d1f34a8e7ae45b7abf18f49e935ee848912e2a30b1aa255a138e85b2`, one run, same
clocks, picture file identical byte for byte. Adrenaline's nightly eb8fe66 had
replaced the modified 8.0.2 in between, so the two runs differ in that too.

| ms (first build) | God of War | Race |
|---|---|---|
| Two cores, per picture | 21.4 (22.2) | 30.75 (38.3) |
| GPU, of it vertices | 21.1, 7.8 | 21.0, 4.7 |
| Group, alone / beside the other core | 16.9 / 20.3 | 14.3 / 19.2 |
| Reading the list without writing groups | 8.1 | 8.3 |
| Issue alone, textures trusted / sixteenth / all bytes | 16.5 / 17.8 / 33.7 | 23.3 / 26.5 / 48.0 |
| Issue beside the other core | 20.3 (22.0) | 30.5 (38.1) |
| Issue, trusted: textures / vertices / pixel states / draw calls | 2.3 / 4.4 / 1.5 / 7.6 | 4.1 / 4.7 / 1.3 / 14.1 |
| First picture's CPU time | 66.8 | 114.6, textures 75.4 |

- Keeping the indices in cached memory doesn't make grouping faster (16.9, 14.7).
- The slowest picture in the sixteenth mode, issue alone, took 43.3 and 73.2 ms:
  not explained yet.

### Third build, 30 December, 02:03: nothing missing

3716237 with its shaders (1523f02), `kzodg_m1.vpk` SHA-256
`6e6ebcc268c20d961f0c5876266a24b08f7675da600813ffc8219dda70a28f79`, one run, same
clocks, finished cleanly. New: the PSP's own mip levels for 677 draws of the
race, its 18 3D sprites, new textures read once in bursts (97edd44) and
converted by Codex's NEON code (c0b618b). No draw of either recording asks for
something the renderer lacks.

| ms (second build) | God of War | Race |
|---|---|---|
| Two cores, per picture | 21.2 (21.4) | 30.7 (30.75) |
| GPU, of it vertices | 21.1, 7.8 | 22.2 (21.0), 4.7 |
| Group, alone / beside the other core | 17.7 / 21.0 | 13.9 / 18.9 |
| Issue alone, textures trusted / sixteenth / all bytes | 16.3 / 17.3 / 26.2 (33.7) | 24.0 / 26.4 / 41.4 (48.0) |
| Issue beside the other core | 19.6 | 30.5 |
| First picture's CPU time, of it textures | 40.1 (66.8), 21.0 | 73.0 (114.6), 33.1 |

- God of War's picture is identical byte for byte (e8239cc7). The race's is new
  (4e86ae37): 5,140 pixels far from the PSP-sized picture, 5,533 before.
- Slowest picture in the sixteenth mode: 29.1 and 44.5 (43.3 and 73.2 before).

### Fourth and fifth build, 30 December, early morning: the triangle check

The PSP leaves out a triangle with a corner outside its 4096 x 4096 screen. The
CPU checks that since 15b77fb. Same clocks, one run each, both finished cleanly.
Fourth: 15b77fb. Fifth: 5adc41a, SHA-256
`136565a317de3275a8d0e30464cde4bddec5725f311dea9fd387c716d390cffc`.

| ms, fifth build (fourth) | God of War | Race | Carbon, garage | Pursuit Force, curves |
|---|---|---|---|---|
| Two cores, per picture | 39.7 (72.9) | 34.3 (61.1) | 34.7 (51.8) | 227.7 (321.3) |
| Triangle check | 16.2 (44.9) | 13.2 (36.8) | 6.6 (16.9) | 93.4 (187.2) |
| Group alone | 17.3 (21.7) | 13.0 (16.1) | 23.0 (28.7) | 133.9 (135.9) |
| Issue alone, textures trusted | 18.2 (20.4) | 26.4 (26.1) | 18.0 (18.2) | 5.3 (5.4) |
| GPU | 20.9 (20.9) | 22.4 (22.3) | 24.9 (24.8) | 23.7 (23.7) |

- Slower than the third build (21.2 and 30.7): the check runs behind the
  grouping on the same core. The GPU gains nothing from it.
- It is for the picture, not for speed: without it triangles appear that the PSP
  never draws.
- Reading memory that the GPU also uses is not cached: the fourth build's check
  read indices and vertices there, about 4 us per triangle. Vita3K shows no such
  cost.
- After that, e1a9798: the check looks at 4,989 triangles instead of 11,085 (God
  of War) and 2,595 instead of 10,395 (race), and can run on a third core while
  the groups are made. NOT yet measured on the Vita.

**A recording made on a PC can be wrong.** God of War's orange sky on the Vita came
from the recording: preparing it in Vita3K on an NVIDIA chip with
`high-accuracy: true` put orange streaks into the captured effect picture. With it
off the values are the cloud's to the digit, and the sky is right.

### All recorded frames, new preparation (Vita3K in the cloud)

615 frames prepared with the captures of 15b77fb and the PSP's own picture as
reference; "right" is under 1% of the area off. 281 at 15b77fb, 293 at d4bce3f.
d4bce3f: later layers get a depth lead in steps the buffer can hold (stripes in
Juiced 2, SSX On Tour, OutRun 2006, Dissidia 012). e1a9798: two clears in a row no
longer share one stencil value (Colin McRae Dirt 2, OutRun 2006), alpha tests with
a mask.

### Sixth build, 30 December, morning: the check on a third core, corrected recording

e1a9798, SHA-256 `5fbeb6dc290742d7a822a5a99a9bd17ae6f2c8d1bf6383459d123871d11dcccf`,
333/222/222/111, one run, finished cleanly. God of War is the corrected recording,
which changes its effect pictures during the frame.

| ms | God of War | Race | Carbon, garage | Pursuit Force, curves |
|---|---|---|---|---|
| Two cores, per picture | 42.7 | 32.6 | 32.4 | 234.6 |
| Three cores, per picture | 43.0 | 33.0 | 28.1 | 173.3 |
| Three cores: grouping | 22.7 | 21.0 | 27.8 | 174.8 |
| Three cores: triangle check | 12.4 | 10.4 | 5.6 | 102.7 |
| Three cores: issuing | 42.8 | 32.8 | 21.2 | 4.8 |
| Triangle check alone | 11.0 | 8.1 | 4.4 | 100.9 |
| Group alone | 17.9 | 13.0 | 23.0 | 134.1 |
| Issue alone, textures trusted | 38.1 | 25.5 | 17.8 | 4.3 |
| GPU | 21.0 | 22.1 | 24.8 | 22.9 |

- Issuing is the limit in the first two, so a third core can't help there.
- God of War's issuing took 18.2 ms with the old recording, whose effect pictures
  were the same all through the frame. The 20 ms more are most likely the app's own
  copies into video memory (1,280,000 bytes per picture), which the PSP's chip makes
  in a game. NOT yet measured apart: the next build does (`us_replay`).
- The first, the repeated, the two cores' and the three cores' picture are the same
  in all four. God of War's sky is right.

### Second recordings of a pair were wrong

`prepare_run.py` prepared two recordings to a start of Vita3K, and the second one's
effect pictures could come from textures of the first (Vita3K keeps them by
address). Seen in Assassin's Creed: a title logo from another frame. All 444 frames
with captured pictures are prepared again, one to a start. Results before this
count such frames as wrong although the renderer may be right.

### Seventh build, 30 December, morning: where God of War's issuing time goes

bb39bb4, package SHA-256 beginning `9d6e10df`, 333/222/222/111, one run, finished
cleanly.

| ms | God of War | Race | Carbon, garage | Pursuit Force, curves |
|---|---|---|---|---|
| Two cores, per picture | 43.0 | 32.9 | 32.6 | 234.8 |
| Three cores, per picture | 43.4 | 33.3 | 28.4 | 172.9 |
| Three cores: grouping | 22.8 | 20.9 | 28.1 | 174.4 |
| Three cores: triangle check | 12.4 | 10.4 | 5.6 | 103.0 |
| Group alone | 18.0 | 12.9 | 23.2 | 133.1 |
| Issue alone, textures trusted | 38.4 | 25.7 | 17.9 | 4.3 |
| of it the app's own copies | 17.4 | 0 | 0 | 0 |
| GPU | 21.4 | 22.7 | 25.2 | 23.0 |

- 17.4 of God of War's 38.4 ms are the copies into video memory that the PSP's chip
  makes in a game. Without them about 26 ms per picture: calculated, NOT measured.
- The race's issuing is mostly `sceGxmDraw` itself: 13.8 ms.

### All recorded frames, continued (Vita3K in the cloud, 615 frames)

All prepared one to a start of Vita3K. Right (under 1% of the area off): 320, 330,
342, 347, 355 at ba6cdd8, 358 with the near plane's triangles drawn apart (below). What brought it there: triangles cut by the near plane
are kept in two pieces, a palette per mip level, the far plane and depths beyond
the range (skies), blending with other factors per color, textures beside the
picture in one buffer.

- The reference is the PSP's picture. Frames of games with 16-bit pictures differ
  by the PSP's dither all over; most of what isn't "right" is that and edges.
- Vita3K has no clip distances and doesn't cut at the near plane. Driver's sky, a
  triangle in God Eater 2 and Ridge Racer's mirror are wrong there and can only be
  judged on the Vita.
- Faint layers, many over each other: the PSP's 16-bit colors swallow them, ours
  add up (a smoke cloud in Resistance Retribution). Known, left.
- A surface drawn twice near the eye, the second time in part, could differ in its
  last depth bits, because triangles next to a cut one were drawn the same way as
  that one (a dark patch on DTM Race Driver's road). Now only the cut ones are, in
  up to five runs per group. It costs draws: 5 more per frame on average, 598 instead
  of 548 in one God of War frame. Splitting only where two groups use the same vertices
  saved half of them, but five frames lost what they had gained (Assassin's Creed 0.7%
  off, 3.3% with it).
- Reflections (shade mapping) took a normal's length wrong where the world matrix
  stretches a model: Driver's car was up to 30 levels too bright. Fixed at 32f1afb.

### Eighth and ninth build, 30 December: a crash only the Vita shows

Run 8 is 23f99b8 (`d7667bdc`), run 9 is 32f1afb (`71383c17`), 333/222/222/111.

| ms, run 8 | God of War | Race | Carbon, garage | Pursuit Force, curves |
|---|---|---|---|---|
| Two cores, per picture | 43.9 | 33.5 | 33.6 | 239.9 |
| Three cores, per picture | 44.2 | 34.0 | 28.9 | 177.8 |
| Group alone | 18.3 | 13.1 | 23.5 | 137.7 |
| Triangle check alone | 11.7 | 8.7 | 4.9 | 101.4 |
| Issue alone, textures trusted | 39.1 | 26.4 | 18.2 | 3.0 |
| GPU | 21.8 | 22.7 | 25.2 | 22.5 |

- Run 9's race: 33.6 and 34.1 ms, every picture equal to run 8's. Driver's dark sky
  is right on the Vita (run 8, first picture).
- Run 8 stopped in Driver's repeated pictures, run 9 in God Eater 2's first one.
- Run 9's crash, PROVEN from its dump: the texture converter is ARM code and left for
  `memset`, which is Thumb, with a jump. For that the linker (GNU ld 2.34) makes a stub
  that holds an absolute address and no relocation. The Vita loaded the program 0x12000
  higher than linked, so the jump ended in the middle of another function. Reached only
  by some textures that are larger than their data. Now it is a call, and the build
  stops if the linker makes such a stub.
- Driver stopped for another reason, still unknown: replayed in an ARM emulator, its
  frame never reaches that jump (God Eater 2 and Ridge Racer do), and no dump was found.

### Tenth build, 30 December: complete, and what a draw costs

bf28c5e (`7ef54147`), 333/222/222/111, finished cleanly, God Eater 2 and Driver too.

| ms | Race | Ridge Racer | God Eater 2 | Driver |
|---|---|---|---|---|
| Two cores, per picture | 33.7 | 15.2 | 27.2 | 75.4 |
| Three cores, per picture | 34.2 | 15.2 | 16.2 | 62.1 |
| Group alone | 13.3 | 3.5 | 12.4 | 43.5 |
| Triangle check alone | 8.7 | 2.9 | 11.1 | 24.0 |
| Issue alone, textures trusted | 26.5 | 4.6 | 6.8 | 42.6 |
| GPU | 22.7 | 16.7 | 16.7 | 27.1 |

One draw, us, median of 400 empty ones: 5.5 with nothing changed before it. Set
again before each: pixel uniforms +6.9, vertex uniforms +4.6, depth function +3.7,
vertex stream +3.5, texture +0.4; all of them 21.4, with a precomputed draw 16.9.

- Driver's car is right now (within 2 levels), God Eater 2 has no stray triangle,
  Ridge Racer's mirror stays inside its frame.
- Ridge Racer's HUD was missing on the Vita only. Its vertices are floats with depth
  -1, just outside the PSP's range. GXM cuts there, Vita3K doesn't. Changed after this
  run, NOT yet seen on the Vita.
- After this run: groups start their vertex stream at fixed places in memory, so
  neighbours share one. Streams set per picture: God of War 523 to 123, the race 797
  to 131, Driver 1,129 to 148. Pictures are the same. Gain on the Vita NOT measured.
- All 615 frames in Vita3K with both changes: 358 right, as before. One Burnout
  Dominator frame gave no picture twice with others running beside it, and drew the
  same as before in four runs on its own.
- The race's check value in the cloud is ee062842 (4,889 far pixels) since 8901e5b.

### Eleventh build, 30 December: shared vertex streams

326b496 (`50004476`), 333/222/222/111, finished cleanly. In brackets run 10, for God
of War run 8.

| ms | God of War | Race | Ridge Racer | God Eater 2 | Driver |
|---|---|---|---|---|---|
| Two cores, per picture | 43.2 (43.9) | 31.3 (33.7) | 16.6 (15.2) | 26.9 (27.2) | 75.1 (75.4) |
| Three cores, per picture | 43.6 (44.2) | 31.9 (34.2) | 16.6 (15.2) | 16.0 (16.2) | 61.7 (62.1) |
| Group alone | 17.9 | 13.3 | 3.4 | 12.1 | 43.2 |
| Triangle check alone | 11.7 | 8.7 | 3.0 | 11.1 | 24.0 |
| Issue alone, textures trusted | 38.5 (39.1) | 24.5 (26.5) | 4.3 (4.6) | 6.4 (6.8) | 39.7 (42.6) |
| GPU | 21.8 | 22.8 | 18.1 (16.7) | 16.6 | 26.6 |

- Ridge Racer's HUD is there: 8,131 far pixels, 18,033 before. It costs 1.4 ms of GPU.
- No other picture changed, but 18 pixels in Driver.

After this run, NOT measured yet:
- Curves weighted with NEON (Codex, 5287c76).
- Vertices we make ourselves are kept in cached memory while they are checked, and
  copied to the GPU's once.
- Lights are worked out and sent only when they change: God of War 390 to 118 times
  a picture, Driver 994 to 395.
- A game's indices, and vertices this CPU has to read, are fetched in one go: an
  uncached byte costs as much as a burst. Driver mixes about 2,400 a picture.
- 615 frames in Vita3K: 358 right, as before.

Codex's other patches, not taken: reading the list in place (its words are uncached,
the copy costs 3.3 ms for the race's whole list), page versions of video memory (24 KiB
fewer bytes checked in God of War, none in the race or Driver, and in a game the PSP's
chip writes there unseen), reading copied textures from their source (in a game the
PSP's chip makes those copies, they cost us nothing).

### Twelfth build, 30 December: faster curves and vertices, and Driver stops again

e85d4a2 (`14f6c523`), 333/222/222/111. In brackets run 11, for Pursuit Force and
Carbon run 8. Every picture equals the earlier run's.

| ms | God of War | Race | Pursuit Force | Carbon | Driver |
|---|---|---|---|---|---|
| Two cores, per picture | 44.1 (43.2) | 31.6 (31.3) | 182.6 (239.9) | 32.6 (33.6) | - |
| Three cores, per picture | 44.5 (43.6) | 32.1 (31.9) | 137.6 (177.8) | 27.5 (28.9) | - |
| Group alone | 18.1 (17.9) | 12.8 (13.3) | 97.5 (137.7) | 21.9 (23.5) | 33.5 (43.2) |
| Triangle check alone | 11.7 | 8.6 | 80.6 (101.4) | 4.8 | 23.5 (24.0) |
| Issue alone, textures trusted | 39.3 (38.5) | 24.7 (24.5) | 3.1 | 16.6 (18.2) | 41.3 (39.7) |

- Reading vertices in bursts and NEON curves pay. Keeping the lights did not: vertex
  uniforms cost 6 to 12% more, though a third fewer bytes are written. Comparing 92
  registers a draw is the likely cause. Now the list's changes say whether a light's
  register changed. Not measured yet.
- Driver stopped in "each step alone", like in run 8; runs 10 and 11 passed. No crash
  dump, and the watchdog wrote nothing within 60 s, though it should after 20. So the
  whole app stood still, or the log file blocked every thread that wanted to write.
  The log was read over FTP every 8 s. Cause UNKNOWN.
- To tell them apart, the log has a thread of its own now, a second file
  (`kzodg_alive.txt`) says every 4 s where the app is, and the app keeps the console
  awake, which it did not before.

### Thirteenth build, 30 December: Driver six times in a row

bc634ab (`d422e1d0`), 333/222/222/111, finished cleanly, no dump. All six Drivers
completed with the same picture in all four stages; no pixel changed anywhere.

| ms (run 12, Driver per picture run 11) | God of War | Race | Driver |
|---|---|---|---|
| Two cores, per picture | 41.9 (44.1) | 31.4 (31.6) | 64.4 (75.1) |
| Three cores, per picture | 42.3 (44.5) | 31.9 (32.1) | 51.5 (61.7) |
| Issue alone, textures trusted | 37.3 (39.3) | 24.5 (24.7) | 37.0 (41.3) |
| of it vertex uniforms | 4.1 (5.9) | 6.0 (6.2) | 10.8 (14.4) |
| Copies the PSP's chip makes in a game | 17.5 | - | - |

- God of War without those copies: about 24 ms, CALCULATED, not measured.
- Driver is limited by grouping on one core (51.4 with the third core beside it), then
  issuing (42.1). The GPU needs 26.3.
- Why Driver stopped twice is still not proven: the log's own thread and not reading
  the log over FTP came together, and the renderer changed too. The next run reads the
  log every 8 s again, on purpose.
