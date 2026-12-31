# Work by Codex and Antigravity

Both worked on a PC, from written tasks, without the Vita and without pushing. "Taken" means it is in this branch after
review. Speeds and counts in their reports are PC counts or emulator results, never the Vita's.

| Work | Commit there | Verdict | Where, or why not |
|---|---|---|---|
| Antigravity: probes M0 to M0.6 | `0a0402e` | **Taken as the base** | Branch `antigravity/kzodg-m0`, continued here. Two gates were corrected in review: no stencil in the depth surface, and 607 joined draws timed instead of the real 3,823 |
| Codex: 1,166 frames, does the design fit | `3f40c44` | **Used** | Chose the first shaders. Its race estimate was 41 ms; the Vita needed 21 to 23 for the GPU |
| Codex: draws after joining | `8fb71c5` | **Used, with a correction** | Counted repeated uploads as splits, so its totals are too low |
| Codex: data the CPU must convert | `7e144fe` | **Used** | Texture times were estimates; checking costs 17 to 19 us per KiB on the Vita, not 10.5 |
| Codex: texture converter | `355b86c` | **Taken** in `c0b618b` | One fault found on the Vita: a jump from ARM to Thumb code |
| Codex: speed patches | `7cd2b93` | **One of several taken** | NEON curves. Reading lists in place, page versions and copy forwarding don't hold in a running game |
| Codex: splicing copies into live lists | `4522f90`, `a108bcf` | **Never reviewed, not used** | The renderer draws side pictures itself |
| Antigravity: link between PSP and Vita plugin | `92de913` | **Never reviewed, not used** | The fork's own event ring is used |
| Antigravity: framebuffer feedback study | `3441955` | **Used** | Order of the first rules |
| Antigravity: coverage of all recordings | `bbeac34` | **Used** | Found that our prepared recordings were partly wrong |
| Antigravity: live planner, three rounds | `e5bc376` | **Never reviewed, not used** | `kz_pass.h` was written for the plugin instead |
| Codex: live CPU study | `aad6c86`, `9b2dfdd`, `498eec2` | **Two of three taken** in `924774a` | The mesh copy counted more instructions than before |
| Antigravity: live faults, round 1 | `2b15e53`, `95d7d02` | **Taken** in `a27644c`, `4a1a488` | Stored stencil; room for uniforms. Its list of 17 fault classes by number of games is the best ranking we have |
| Codex: live CPU study 2 | `cbf67de`, `7fed282`, `d97b213` | **Two ideas taken, own code** in `cb728c4`, `5797e7e` | Equal vertex numbers and shorter texture keys. The third, faster index scans, wasn't taken |
| Antigravity: live faults, round 2 | `833881d`, `a6d9bc7`, third patch | **Taken** in `7d0c461` | Its plan cost God of War twice the instructions; that was removed |
| Codex: black start | `a8d607e`, `ba196cf` | **Taken** in `26ed2dd` | A precaution. The cause is unproven |
| Antigravity: live faults, round 3 | `5ad2db6`, `ac51551`, `976fffb` | **Two of three taken** in `59ad5bc` | The stencil split made 11 of 29 frames worse |

Before KZODG, for the paused ge-gxm renderer: Codex's move of CPU draws to the GPU (`a1afd9c`, merged into ge-gxm), and
Antigravity's faults of the original NativeRes renderer (`21bf48d`).

## What the rounds teach

- Studies over all recordings, ranked by number of games, helped most. Tasks about one named fault gave little.
- Three libraries were written before the design they should fit was settled, and were never used.
- PC instruction counts don't show the Vita's cost: uncached memory and GXM's own time dominate.
- Every round needed its own check here. Two found faults in our tools, two had faults in their numbers.
