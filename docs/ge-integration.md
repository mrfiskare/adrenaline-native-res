# ge-gxm integration and benchmark protocol

## Build and update

`ge-gxm.lock` names one full Git revision from the independent ge-gxm repository.
The opt-in build fetches a clean checkout into `target/ge-gxm/source`, runs
ge-gxm's build with its own Cargo lock and transitive NativeRes revision, and
links through `include/ge.h` and `include/ge_gxm.h`. No renderer source is copied
into this fork. The target adapter contains only submission and presentation glue.

Use the NativeRes SDK environment (WSL on Windows), with VitaSDK and PSPDEV on
`PATH`, Python 3, Git, and Rust `nightly-2026-10-01` with `rust-src`:

```sh
sh scripts/build-plugin.sh                              # upstream reference path
GE_GXM=1 sh scripts/build-plugin.sh                     # experimental secondary backend
python3 scripts/ge-gxm-dependency.py host               # ge-gxm and adapter host tests
python3 scripts/ge-gxm-dependency.py update FULL_SHA    # test candidate, link, then update pin
```

To test a committed but unpublished revision without updating the lock, set
`GE_GXM_REPOSITORY=../ge-gxm` and `GE_GXM_CANDIDATE=FULL_SHA` when running the
host checks and the opt-in plugin build. The override fetches the exact commit
from the local repository; it never compiles that repository's working tree.

The update command leaves the lock unchanged if the candidate's host tests or
target build fail. Run it in an isolated checkout; it executes the candidate's
build scripts. Review the pin and generated `target/ge-gxm/source/build/vita/nativeres-dependency.json`.
It records source/tree and transitive revisions, SDK compiler and Rust versions,
archive and bridge hashes, and the conformance VPK and executable hashes. The
GXM archive is repacked with deterministic headers; VPK container timestamps
can differ even when its executable matches. Use identical SDK binaries and
build paths for strict byte comparison. The existing Docker base and PSP SDK
download are moving inputs; preserve the SDK image digest or toolchain bundle
alongside accepted artifacts. A Git pin alone cannot recreate an older SDK.

Run the pinned ge-gxm conformance VPK on Vita3K **4691** (`8041ef142`) and on a
physical Vita when authorized. See ge-gxm's `tools/replay_vita3k.py` and ge-bench's
`bench.py gxm --on vita --vpk … --build FULL_SHA`. Review compatibility and the
milestone gate before promoting a dependency update. Roll back by restoring the
previous `ge-gxm.lock` and rebuilding with the same tools. Keep the upstream
license and third-party notices when distributing the linked experimental build.

## Why frames fall back

In a `GE_GXM=1` build, `ux0:data/nativeres/log.txt` gets these lines per game session after 120
frames and every 1200, up to 18000. The counts are totals since the session started, the times are since the
report before:

```text
OK: ge-gxm capture frames=1200 accepted=1100 rejected=100: list waiting 90, no draws 10
OK: ge-gxm renderer asked=1200 drawn=700 failed=0 not_shown=0 last_failure: rc=0 at=0 fault=0x00000000 miss=0x00000000 filter=1
OK: ge-gxm times since the last report, average/longest us: submit 9000/21000 (560), GPU wait 2000/9000 (300), capture 3000/8000, most pages 700
OK: ge-gxm work per frame: 900 draws (12.0 loads) in 300 submissions, 9.0 scenes, 0.0 copies, 0.0 readbacks (0.0 of depth) of 0 pixels, 0.0 waits of 0 us in all, 200 KB vertices, 900 KB textures (3.5 decoded), 0.0 buffers made room
OK: ge-gxm submit per frame: 9000 us in the backend's draws, waits included; its thread ran 41000 us
OK: ge-gxm capture per frame: 20 copies of pages by the CPU (90 KB), 6 by DMA (400 KB), 30 of lines (4 KB), 0 us waiting for video memory
OK: ge-gxm GE state asked for instead of reading the list in 700 frames, 0 answers too late; 22 checked, 0 differed (register 00: 000000, the GE's 000000); 400 us each on the PSP
OK: ge-gxm lists called per frame: 340, of them 250 as before in the frame (47500 words not read again)
OK: ge-gxm capture of one frame in 8: 3000 us for 12 events; 500 us copying by the CPU, 900 us by DMA, 20 us lines; its thread ran 2500 us per frame of the game
OK: ge-gxm GE state: 3 answers from the PSP, the last corrected 0 registers
OK: ge-gxm 544 KB of video memory in 1 frames taken from the PSP, as the game drew it in frames ge-gxm did not draw
OK: ge-gxm read what the capture lacked 2 times, 150 KB in all, last at 0893f100
OK: ge-gxm memory rewritten between draws in 40 frames: 900 times, 0 changes left out
```

`capture per frame` says how the capture got a frame's memory. Pages that a frame used side by side are
copied at once two frames later (`UsedPages` in `core/src/ge_capture.rs`), by DMA from 16 KB on: many
small copies by the CPU mean that the frames differ too much for that, or hold nearly as much as fits.
While the renderer needs longer for a frame than the game for several, those it can't draw are not copied:
the capture only follows the GE's state in them, and copies whole frames again before the renderer asks
(`core/src/capture_pacing.rs`). The log then says how many of the frames that were.
The same goes for frames that the game has already gone on from.
Once a whole frame waits, one that would come too late to take its place isn't copied either, if another will be
in time for the drawing after. So the log should show less than two copied frames for each one drawn.
That is done most where a frame that isn't copied takes the game clearly less time than a copied one, which the
capture tries at every 128th frame if none was left out before.
A frame that is only followed and couldn't be read whole is counted, but doesn't take the picture from ge-gxm.
Of such a frame only the GE's state after it matters. If the game sends one list and waits for it before it
shows the frame, the capture doesn't read that list but asks the PSP side for the state (`core/src/state_asks.rs`,
`GE state asked for instead of reading the list`). Before the first such frame and after every 32 it reads the
list too and compares; a difference or a late answer stops it for a while, longer each time.
In such a frame the capture asks the PSP side for the video memory that the last whole frame read, and every few
frames for what the whole frames before it read (`core/src/kept_vram.rs`): what nobody asks for in 16 frames is stale,
and the next whole frame would wait for it and may be lost (`read failed`).
What the game draws in a frame left out is only in the PSP's video memory, while ge-gxm would go on showing
an older buffer of its own there. So a place that a frame reads but doesn't draw into is given back to the PSP's
memory if a frame was left out since ge-gxm drew it and the PSP's bytes there aren't the known ones
(`core/src/drawn_pages.rs`, `KB of video memory in N frames taken from the PSP`). It has the PSP's resolution until
the game draws it again. Not covered: a buffer that a frame draws over without reading or clearing it.
If the renderer asks sooner than expected, it leaves the old frame that waits and draws the next one instead,
two or three frames of the game later (`display passes waited for a newer frame`).

The game waits for the capture at most 50 ms. If a frame takes longer (`sync timeout`), the capture leaves
out the frames finished meanwhile and goes on with the game's current one (`caught up`), at the cost of a
frame or two until the GE's state is known again. Without that, one long hang kept it behind for seconds.
`its longest event` says what took longest, by the types in `core/src/event_ring.rs`.

`lists called per frame`: a list that is called again before the game's next event, with the same
addresses, vertex type, texture and target, is not read again: its memory is held since the first call, and
the GE's registers are left as it left them (`core/src/call_memo.rs`). Lists that call others, upload
matrices or copy memory are always read. Where this saves little, as in God of War's level with 2,900 calls of
different lists a frame, it pauses and tries again after 16,384 calls; the log then counts few lists as before.

`capture of one frame in 8` times the copies in every eighth frame. The rest of its time is reading the lists, or other
threads' turns: much less run than taken means that the capture waited for a core.

A frame with several reasons counts for each; the six most frequent are named
(`core/src/fallback_reasons.rs` lists them all). `no draws` is normal for CPU-drawn pictures such as
movies. `list waiting` means capture is stuck behind a list whose end it never saw. Such a list, and
what waits behind it from earlier frames, is dropped once the GE is known to be past it: its id is used again, a
GE state is saved, restored or read (only possible while no list runs), or events were lost. A list that holds up
others for 3 frames makes the capture ask for that state. The renderer draws
only the newest accepted frame, so `drawn` can stay below `accepted` without a failure. `at` says where the last failure happened: 1 begin, 2 state sync, 3 a display list,
4 end of the scene, 5 no surface for the address shown, 6 bringing that surface up to date. The first five failures, and later ones of
another kind, also get two ERROR lines with the frame's buffers. `submit` is ge-gxm's CPU work for a
frame, which the display loop waits for; a snapshot holds 4096 pages of 1 KiB. `work per frame` splits
`submit` up: `loads` bring pixels in from PSP memory, `copies` are for draws that sample the buffer they
draw into, and each `readback` makes ge-gxm wait for the GPU. Buffers that `made room` went back to PSP
memory because the memory for them was full. When ge-gxm asks for PSP RAM the capture
does not hold, it gets what the game has there now instead of an error; `read what the capture lacked`
counts that, and only appears when it happened. `rc` is ge-gxm's code: -3 memory it could not read, -24 a
buffer not held, -25 no room for buffers, -26 no render target, -27 no depth buffer. The capture follows the GE's
registers on its own. When it may have lost them (events lost, a sync timeout, a list that ran into
something else) it asks the PSP side for the real ones, and frames stay `state unknown` until the answer
or for 120 frames (after lost events it asks at once, and a GE state saved while unsure is asked for again when it
comes back); every 600 frames it asks anyway. For `other target` and
`shown a frame late`, up to four `shows ... drawn into` lines name the buffer shown and those drawn into.

A game may send a frame's lists before it shows the one before. After two such frames in a row the renderer
shows the buffer the frame drew whole, a frame earlier than the game does; `shown a frame late` counts the rest.
Textures in RAM leave 1,024 pages of the snapshot to lists and vertices, and those that find no room are read
when they are drawn. `snapshot full` means that even those 1,024 were too few; the GE's registers stay known.

`asked` counts how often Adrenaline's display loop started a scene to draw into, `filter` is the Graphics
Filtering it uses (0 Original, 1 Bilinear, -1 settings not found). With Original the loop has no scene,
so `asked` stays 0 and nothing is drawn whatever is captured. NativeRes therefore gives the loop
Bilinear in memory while a game runs and keeps the user's choice for the settings file, also where
its entry couldn't be added to Adrenaline's Settings (`core/src/filter_keeper.rs`).

The `memory rewritten` line appears only if a game changed bytes that an earlier draw of the same frame had
used: vertices or glyphs written to one place again, a buffer filled anew for each upload. The frame then
holds the pages in several versions, and each draw reads the one the GE read. `changes left out` counts
changes there was no room for (512 steps and 4096 pages a frame): draws before them show the newer bytes.

What this can't see: memory is looked at once per ring event, so bytes are in time only if the capture
handles an event before the game writes there again. A game that waits for the GE with a sync call waits for
the capture too. One that waits in another way, or a sync that times out, can be ahead, and a draw then sees
newer bytes. Textures are looked at again only after the list flushed the GE's texture cache, less and less
often while they stay the same, and at most 1 MiB a frame. Pages in video memory have one version.

`cargo run --release -p nativeres-core --example ge_capture_bench` times the capture on a PC with made-up
scenes and prints a digest of what it sealed, for comparing two revisions (`fuzz 500` for random frames).

## Runtime boundaries

| Component | Contract |
| --- | --- |
| Sony GE and framebuffer | Original PSP GE calls still run. The experimental mode leaves the existing Sony picture selected when a frame is unavailable, inadmissible, CPU-drawn, or fails to render. It never uses the reference renderer as its fallback. |
| ge-capture | Implemented in `core/src/ge_capture.rs` (host-testable) and driven by `vita/src/ge_gxm.rs`'s capture thread (`CAPTURE_PRIORITY = 0x70`). Walks display lists via `nativeres_core::display_list::walk`, harvests immutable 1 KiB pages into a triple-buffered `SealedFrame` (`MAX_PAGES = 4096`), coalesces `EVENT_STALL_UPDATE` into the active step to avoid redundant `ge_gxm_run_memory` passes, synthesizes persistent GE state-restore lists when resetting/resyncing, and classifies CPU-drawn frames as fallback. Lines of a page read again for a later ring event are copied again, since games write lists and vertices while the GE runs them; textures are looked at again after the list flushed the GE's texture cache. If bytes in RAM that earlier draws used have changed, the page gets another version, and a `STEP_MEMORY` step says from where on it holds (`nativeres_ge_memory_version` in `vita/ge-gxm/frame.h`), so each draw reads memory as it was at that draw. What a list uploads into video memory and then calls or draws from there is read where it came from (`core/src/ge_writes.rs`), since video memory holds a later upload by then. External extensions may still override the producer via `vita::ge_gxm::register`. |
| ge-gxm | Authoritative single implementation of GE interpretation, texture/VRAM semantics, GXM drawing, and readback, linked strictly via `include/ge.h`, `include/ge_gxm.h`, and `vita/ge-gxm/frame.h`. All renderer bugfixes MUST land in the `ge-gxm` repository and be picked up by updating `ge-gxm.lock` (`scripts/ge-gxm-dependency.py update FULL_SHA`) rather than patched around in this fork. Because `ge-gxm`'s `ge_create` (~94 KiB), `ge_reset` (~84 KiB), and `ge_run_buffers` (~75 KiB nested) exceed `AdrenalineDraw`'s 64 KiB stack, all `ge-gxm` initialization and submission run synchronously on the dedicated `NativeResGeWork` thread (256 KiB stack, `WORK_PRIORITY = 0xA0`, lower than `CAPTURE_PRIORITY = 0x70`) while `AdrenalineDraw` blocks on lock-step semaphores outside Adrenaline's scene. |
| ge-cache and ge-fast | Work at `ge-gxm`'s resource and execution boundaries, upstream. Preserve GE memory visibility, invalidation, ordering, and results. Upgrade the single dependency pin instead of implementing another renderer in NativeRes. |
| ge-present | Implemented in `ge-present` (`core/src/ge_present.rs`, zero-dependency `#![no_std]` policy: `BufferPool`, `Presenter`, `PresentCounters`, bounded `max_in_flight=2`) and `vita/src/targets.rs` (`present_ge_surface`: zero-copy linear-strided `X8U8U8U8_1BGR` view directly over the `ge-gxm` GPU color surface, eliminating the 67.85 ms readback wait and 2.36 ms DMAC staging copy; `stage_ge_readback` is retained for external `register()` providers). `vita/src/ge_gxm.rs` runs on Adrenaline's `shared_ctx` (+2 MiB `free_user`, +2 MiB `free_phycont`) with async fence slot `497` and restores vita2d's default state in `vita/src/display_hooks.rs`. Warmup frame #1 logs canonical SHA-256 `evidence-in` / `evidence-out` digests (`core/src/sha256.rs`). |

The default product still uses the upstream NativeRes reference path. The
opt-in `GE_GXM=1` build replaces the reference capture/draw path with the live
`ge-capture` → `ge-gxm` (`NativeResGeWork`) → `ge-present` pipeline.
Keep the upstream reference path intact until promotion gates pass.

The pin is now ge-gxm `d71583c`. Since `8b51924` it holds a buffer only as tall as it can be drawn, keeps
decoded textures from frame to frame, keeps a scene within GXM's rings, binds kept textures again after a
readback, makes room for the copy that a draw into its own buffer takes, reads buffers back
faster, and keeps a draw's vertices when its texture is read into the same staging memory.
A buffer that memory needs a part of is written back whole, not strip by strip, and depth that makes room for
another buffer is written back too, because the next frame may test against it. In quick mode it transforms a
mesh's vertices four at a time and hands each one to GXM once, with indices.

This fork draws with its quick mode (`ge_quick`, `ge_gxm_set_quick`): whole meshes, sampled and blended by the
GPU at the target's own resolution. It is several times faster and shows native detail inside surfaces, but
is not exact; ge-gxm's documentation lists the differences.

The M2 optimization milestone updated `ge-gxm.lock` to
`8b519242b07e857184a1a7b8c37dd8d99f52cd84`, adding async scene fencing
(`ge_gxm_set_notification`, `ge_gxm_end_async`, `ge_gxm_fence_done`,
`ge_gxm_wait_fence`, `ge_gxm_present_surface`), a `scene_start`-safe circular
arena with atomic vertex+texture reservation and mid-frame `end(g)` drains,
fast-path opaque shaders (`pixel_fast_f`, `pixel_fast_depth_f`,
`pixel_fast_lin_depth_f`), `TriSetup`, and `i64` plane setup paths.
Physical-Vita and Vita3K 4691 results are recorded in
[ge-milestones.md](ge-milestones.md).

## Collect comparable milestones

1. Use clean ge-bench and ge-vita-companion checkouts at the revisions in
   `scripts/ge-milestone.py`. Build ge-bench's device helpers with `bench.py build`.
   Use one authorized Vita and Adrenaline version, the same clocks, power mode,
   settings, resolution, network conditions and workload inputs. Put a stable
   label for these conditions in `--conditions`. Record the installed stock
   module/build identity (and binary hash when available) in the result notes.
2. Build recorder-off and recorder-on artifacts from a committed revision in a
   disposable worktree. `--working-tree` is available only for development
   testing; accepted milestones require clean revision builds.
3. Use a new output directory for each session. The default suite uses `heavy`,
   `fps60`, `fps30`, `fps20`, `mixed`, and `fallback`, with two live repetitions.
   Reuse the same workload matrix and repetition count for the predecessor and
   candidate. Add privately owned real-game traces separately where permitted.

```sh
python3 scripts/ge-build-milestone.py --revision REV --ge-gxm --out results/m1-build
python3 scripts/ge-milestone.py collect m1 --revision FULL_SHA --renderer ge-gxm \
  --conditions LAB_SETUP_ID --artifacts results/m1-build --build results/m1-build/build.json \
  --out results/m1 --authorized
python3 scripts/ge-milestone.py compare results/m0/milestone.json results/m1/milestone.json \
  --oracle results/reviewed-oracle.json --evidence results/m1-correctness.json
```

For a reference build omit `--ge-gxm` and use `--renderer nativeres`.
On Windows build under WSL and run collection where `vitactl` reaches the Vita.
Collection delegates deployment, launch, retrieval, and restore to ge-bench
and ge-vita-companion. Ge-bench uses the **ABCCBA** order (stock, recorder off,
recorder on, mirrored) for PSP-side overhead, with the scene sampling from
second 31 for 20 seconds. Recorder-on live windows discard 30 seconds of
warmup and sample for 30 seconds. No polling inside a measured window. If
interrupted, rerun with the same pinned `bench.py restore`; don't change the
device's plugin configuration under an active session. Raw evidence and
manifests go under ignored `results/`, outside ge-bench's rotating cache;
publish only redacted result summaries and reviewed identities.

### Regression gates

- Stock provides game cadence and PSP draw cost. It has no native rendering
  counters. Compare the candidate to both the paired stock run and its
  predecessor, and reject stock drift, condition mismatch, and missing data.
- The live gate compares game and distinct-native cadence, p95/p99, native
  frame count, and fallback count; the default relative timing tolerance is
  5%, with no tolerance for lower median native-frame count or higher median
  fallback count. Retain all repetitions, report repeats and losses, and
  rerun noisy matches. A change that does less work is not a speedup.
- For correctness, attach a reviewed case inventory (`{"cases": {"case-id":
  {"input": "…", "command_trace": "…", "color": "…", "depth": "…"}}}`) and an
  observed result with the same structure plus `artifact`, the recorder-on
  SUPRX SHA-256. All four values are SHA-256 digests of canonical evidence:
  captured input, ordered semantic GE trace (including list boundaries and
  state/transfer events), and color/depth at agreed dimensions and sampling
  points. Use the existing ge-gxm conformance and PSP/PPSSPP reference corpus
  as pixel oracles. Keep known unsupported cases in the compatibility record;
  never drop cases to improve timing. The gate checks supplied evidence;
  it does not generate a live command trace or image oracle. Those require
  a faithful capture provider. Do not copy oracle values as observations.
- Generate the oracle by replaying the **same launch's** sealed input against
  the reviewed baseline. Match the complete `input` digest between that replay
  and live output. The optional `render_input` digest helps diagnose cross-launch
  variation from shared pages; it cannot substitute for the complete input.
  Build with `GE_GXM=1 GE_ORACLE=1` for the private capture run. It writes the
  first three successful submissions to `ux0:data/nativeres/ge-oracle-{1,2,3}.bin`
  and logs both the original frame IDs and write status. Confirm consecutive
  IDs and replay in order with retained GE/VRAM state; an incomplete or gapped
  sequence is not oracle evidence. The `F1OR` magic and two trailing depth
  words are outside the raw `input` hash. These files contain guest memory;
  keep them private, remove them after collection, and never time this build.
  The same build also records every 400th frame, rendered or not, to
  `ux0:data/nativeres/ge-frame-NN.bin` (at most 40, up to 4 MiB each), for
  looking at what a game draws on a PC. The log names each with its frame
  number and why it was rejected. The first eight frames ge-gxm fails on are
  written too, as numbers 90 to 97.
  The low 10 bits of a page's address in the
  file are the first version of memory it holds for (0: from the start).
  `sh scripts/ge-frame-replay.sh [-v] [-m MIB] FRAME.bin...` runs them through
  ge-gxm on the PC and prints what each draws, when a buffer is written back or
  given up for room, and a sketch of the buffers. It counts room as the plugin
  does (16 MiB; `-m 0` for no limit) and reuses one staging buffer for reads.
  `-c` lists what its pixels are drawn with and why quick mode needs its long
  program for some; `-n 5` replays it five times over what it drew before, to
  see whether one frame feeds the next; `-e` draws as the exact mode.
  `cargo run --release -p nativeres-replay --bin ge-oracle-input -- FRAME.bin`
  validates the capture and reports its raw input, diagnostic input, and trace
  digests for comparison with the same launch's log.
- `gebench-fallback-v1` alternates CPU-drawn and GE-drawn phases every 300 PSP
  vblanks. Half the measured game-frame count estimates the number of CPU-drawn
  opportunities. An aggregate cannot classify individual fallbacks, so the raw
  gate still applies. Match events to the scene phase to prove undercounting.
- Use `--cadence-only` for diagnosis, with no acceptance claim. Emulator runs
  are functional evidence only; display-setbuf cadence is not panel scanout
  cadence or input-to-photon latency. A first rollout must pass physical-Vita
  compatibility, with expected fallbacks labeled separately from failures.
