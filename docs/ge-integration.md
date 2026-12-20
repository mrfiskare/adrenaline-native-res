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

## Runtime boundaries

| Component | Contract |
| --- | --- |
| Sony GE and framebuffer | Original PSP GE calls still run. The experimental mode leaves the existing Sony picture selected when a frame is unavailable, inadmissible or fails to render. It never uses the reference renderer as its fallback. |
| ge-capture | A custom NativeRes extension can register a display-thread provider in `vita/src/ge_gxm.rs`. It supplies ordered complete list PCs, private bounded read/write callbacks, frame number and scanout identity. Prove freshness, complete initial state and stable memory. The adapter only accepts whole, self-contained frames from GE reset with the scanout as the first draw surface. |
| ge-gxm | Owns GE interpretation, texture and VRAM semantics, GXM drawing and readback. The producer owns and serializes the GE objects and mapped memory, and supplies a separate immediate context and exclusive use of ge-gxm's notification slot. The adapter runs from reset, closes scenes, and publishes nothing for a partial submission. |
| ge-cache and ge-fast | Work at ge-gxm's resource and execution boundaries, upstream. Preserve GE memory visibility, invalidation, ordering and results. Upgrade the single dependency pin instead of implementing another renderer in NativeRes. |
| ge-present | The return boundary is a complete image and frame identity. This first adapter synchronously stages the readback to NativeRes's existing display path. Future delivery can replace the copy and wait only with explicit ownership and completion guarantees. |

The default product still uses the upstream NativeRes reference path. That
path produces transformed draw packets; `NPSPDUMP` records first-read blocks
and an upstream-private state snapshot, not timed guest writes and the GE state
needed by ge-gxm. Neither is sufficient input for a faithful live submission.
There is **no registered live producer** in this milestone. An experimental
build currently exercises the Sony fallback when run in Adrenaline. Don't add a
producer that points callbacks into mutable PSP memory or reads stale VRAM to
make a workload appear compatible. Before enabling for gameplay, test stalls,
signals, VRAM and CPU writes, savestates, game transitions and exact scanout
selection. Preserve the upstream reference path until promotion gates pass.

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
- Use `--cadence-only` for diagnosis, with no acceptance claim. Emulator runs
  are functional evidence only; display-setbuf cadence is not panel scanout
  cadence or input-to-photon latency. A first rollout must pass physical-Vita
  compatibility, with expected fallbacks labeled separately from failures.
