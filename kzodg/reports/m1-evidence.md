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
