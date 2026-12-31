# KZODG

Draws a PSP game's picture a second time, at 960x544, on the Vita's GPU, while Sony's emulated graphics chip goes on as
before. It is a build of this fork's plugin (`KZODG=1 sh scripts/build-plugin.sh`) and never changes a game or a save.

**Status, 31 December 2026: paused at `955ba29`.** The project owner stopped feature work until the way of working has been
reviewed. No fixes and no new builds until then. Releases and the text for users are in the separate repository `kzodg`.

| Where | What |
|---|---|
| `renderer/` | The renderer, plain C and GXM. [Its own README](renderer/README.md) names the files |
| `probes/` | Measuring programs from before the renderer, kept because the reports quote them |
| `tools/` | Preparing recorded frames and running them in Vita3K |
| `../vita/src/kzodg.rs`, `../psp/` | The plugin around it: hooks, memory, threads, options |
| [`reports/plugin-evidence.md`](reports/plugin-evidence.md) | In games on a Vita: speed, faults, how each was found. **Start here** |
| [`reports/outside-work.md`](reports/outside-work.md) | Every contribution by Codex and Antigravity: taken, rejected, not reviewed |
| [`reports/m1-evidence.md`](reports/m1-evidence.md) | The replay app on a Vita, builds 1 to 13 |
| [`reports/m0-evidence.md`](reports/m0-evidence.md) | The measurements the design rests on |

## Never run again

`616df4d`, `0c99877` (crash at a game's start) and `fde9dcb` (broken picture). `e3c65a7` was replaced by `955ba29` before its
first run. `0e7f3d9` once stayed black before the PSP menu, cause unproven.

## Rules

- Universal behaviour of the PSP's graphics chip only. No rule may name a game.
- Host, Vita3K (build 4691) and physical-Vita results are reported apart, and each names its build.
- Recorded or saved frames hold a game's data. They never enter a repository, a release or a message.
