# GE benchmark milestones

All results below report **Host**, **Vita3K build 4691 (`8041ef142`)**, and
**Physical PS Vita (Adrenaline 8.0.2)** separately.

## M0 — stock Adrenaline and original NativeRes (full matrix)

Physical PS Vita, 2026-12-20. Stock Adrenaline 8.0.2 (`AdrenalineUser` NID
`accfe15f`; installed stock binary hash not captured). Vita firmware 3.65
(reported as 3.74), VitaCompanion 1.12, PSP 222/111 MHz; `envprobe` measured
333/111/222/111 MHz (CPU/GPU/bus/xbar, `clocks_stable=1`, `gpu_busy=1`), and
in-game recordings measured 444/222/222 MHz (CPU/GPU/bus). Original NativeRes
revision `0ace4bece44b53f8e7cbb6ef4c217b5b562693ac`. Built with Rust
`1.101.0-nightly (21b707e3f 2026-09-30)`, VitaSDK GCC 10.3.0, PSP GCC 15.2.0.
Machine-readable record: [m0-baseline.json](milestones/m0-baseline.json)
(full six-scene live matrix, 2 repetitions each, plus ABCCBA overhead on
`heavy`, `fps60`, and `fallback`). Earlier single-scene snapshot:
[m0-heavy.json](milestones/m0-heavy.json).

### M0 ABCCBA overhead (two trials each, 20 s PSP-side window from s 31)

| Scene | Stock fps / draw ms | NativeRes fps / draw ms (vs stock) | Recorder fps / draw ms (vs stock) |
| --- | --- | --- | --- |
| `heavy` | 33.139, 33.139 / 30.157, 30.153 | 32.118, 32.118 / 31.117, 31.115 (+3.187%) | 32.118, 32.118 / 31.119, 31.118 (+3.195%) |
| `fps60` | 59.94, 59.94 / 10.689, 10.690 | 59.94, 59.94 / 11.102, 11.110 (+3.896%) | 59.94, 59.94 / 11.107, 11.108 (+3.910%) |
| `fallback` | 59.94, 59.94 / 7.174, 7.174 | 59.94, 59.94 / 7.384, 7.382 (+2.913%) | 59.94, 59.94 / 7.381, 7.385 (+2.913%) |

### M0 live recordings (30 s warmup + 30 s sample, two repetitions each)

| Scene | Game fps (frames) | Native fps (distinct) | Fallbacks | Repeats | Native p95 / p99 ms | Capture CPU mean us |
| --- | --- | --- | ---: | ---: | --- | ---: |
| `heavy` | 32.119 (964) / 32.116 (964) | 32.139 (965) / 32.127 (964) | 0 / 0 | 834 / 834 | 33.39, 33.40 / 33.44, 33.42 | 3447.2 / 3454.8 |
| `fps60` | 59.940 (1798) / 59.940 (1798) | 59.940 (1798) / 59.940 (1798) | 0 / 0 | 0 / 0 | 16.79, 16.79 / 16.86, 16.85 | 1382.6 / 1378.3 |
| `fps30` | 29.970 (899) / 29.970 (899) | 29.970 (900) / 29.969 (900) | 0 / 0 | 899 / 899 | 34.00, 34.01 / 34.22, 34.23 | 1412.8 / 1419.5 |
| `fps20` | 19.980 (599) / 19.980 (599) | 19.993 (600) / 19.993 (600) | 0 / 0 | 1199 / 1198 | 50.70, 50.67 / 50.87, 50.83 | 1443.0 / 1431.6 |
| `mixed` | 36.686 (1099) / 36.686 (1099) | 36.682 (1100) / 36.682 (1100) | 0 / 0 | 699 / 698 | 50.30, 50.27 / 50.71, 50.63 | 1400.1 / 1401.1 |
| `fallback` | 59.940 (1798) / 59.940 (1798) | 35.948 (900) / 35.948 (900) | 898 / 898 | 0 / 0 | 16.74, 16.74 / 17.24, 17.19 | 896.4 / 900.8 |

Artifacts (SHA-256): `off-adrenaline-native-res.suprx`
`7808bf5f1507a8931bbd9137c33d458e5dbbdc8ae893734f4807b4e838cb580c`,
`on-adrenaline-native-res.suprx`
`dd22325aa605b535f65642f73694f62cae2571330ebeada7d7105e4db9d03a23`,
`nativeres.prx`
`3f22f5dc15e5a0ff9ac7b74d58a6a0bfa43c9605ebb4efcffe6f75504f6d87ba`.

## M1 — live pinned `ge-gxm` backend (unoptimized baseline)

**Promotion blocked (`optimization_accepted: false`):** the live `ge-gxm` path
renders valid, non-black, deterministic 960×544 frames on physical PS Vita
hardware with lower capture overhead than M0, but native rendering throughput
is substantially slower than M0 (3.4–5.6 fps vs 20–60 fps across the six
scenes) and no live command-trace/pixel oracle comparison has been run yet.
This milestone establishes the clean, repeatable M1 live baseline for
subsequent `ge-cache`, `ge-fast`, and `ge-present` work.

- **Revision:** `f97633eab09fd670d9d9f91d1f344f85bd56cd4f`
- **Pinned `ge-gxm`:** `9d059b0ccd5f3b71e7b77c4df4cbfb76b173db9b`
  (tree `1e3ac75e9be8ad6451b17299cc98fa889bd01dc8`, transitive NativeRes pin
  `8140645230b629130330e36bafb4a6d48edeffd0`).
- **Artifacts (SHA-256):** `off-adrenaline-native-res.suprx`
  `9e7e08f5a92ce0a696c73d55cde95be7eb005fddb31132b42cef3bf9aed3c0df`,
  `on-adrenaline-native-res.suprx`
  `5a29a73290ef1cc4b2b3639e80fe2ed41bf13a888a4a2a81a1a8ddb1fd7d8354`,
  `nativeres.prx`
  `3f22f5dc15e5a0ff9ac7b74d58a6a0bfa43c9605ebb4efcffe6f75504f6d87ba` (matches M0),
  `libgegxm-deterministic.a`
  `e82cf38910080ed5f2197bb0263e3a167ad0386274dd211cf046b32d915c6c70`,
  `libgefront.a`
  `89a1499ddf7a0c1d30f75f302ed17bd6a20df70f2d31aeb6472dadedd2996810`,
  `eboot.bin`
  `b17299ade9e376a339bbb2a85292e50efcd16c070623e7067028c7a7ab4564bb`.
- **Machine-readable record:** [m1-ge-gxm.json](milestones/m1-ge-gxm.json)

### Host results

- `nativeres-core`: **890 passed, 0 failed, 1 ignored** (including `ge_capture`
  unit tests covering snapshotting, stall coalescing, state-sync emission, and
  CPU-drawn fallback classification).
- `ge-gxm` (`scripts/ge-gxm-dependency.py host`): **70 passed, 0 failed**, plus
  `frame_test` and `front_integration_test` (`draws=3 verts=9`) linked against
  `libgefront.a`.
- `scripts/test-ge-milestone.py`: **5 passed, 0 failed**.
- Both default (`sh scripts/build-plugin.sh`) and opt-in
  (`GE_GXM=1 sh scripts/build-plugin.sh`) plugin builds succeeded with zero
  unresolved symbols.

### Vita3K build 4691 (`8041ef142`) results

- Standalone `ge-gxm` conformance (`gecheck.vpk`, `eboot.bin` SHA-256
  `b17299ade9e376a339bbb2a85292e50efcd16c070623e7067028c7a7ab4564bb`):
  **`SUITE cases=292 failed=0`** (`INIT rc=0`) at 480×272 and 960×544,
  achieving parity with the physical Vita conformance run.
- Scope limitation: this validates the standalone `ge-gxm` conformance suite on
  Vita3K 4691, not the full Adrenaline runtime plugin.

### Physical PS Vita results (Adrenaline 8.0.2, firmware 3.65 / reported 3.74)

- Standalone `ge-gxm` conformance (`gecheck.vpk`, same `eboot.bin` SHA-256):
  **`SUITE cases=292 failed=0`** (`INIT rc=0`, `DONE rc=0 cleanup=0`), matching
  Vita3K 4691 (`parity: true`).
- Live Adrenaline plugin (`m1-ge-gxm`): **24/24** launches initialized cleanly
  with zero crashes and zero `ERROR:` lines:
  `OK: ge-gxm backend ready (context=dedicated, arena=4M, buffers=12M, free_user=16384K..17408K, free_phycont=5120K)`.
- First-frame pixel checks (960×544 RGB FNV-1a):
  - `heavy` frame #1 (all 6 launches): `nonblack=522240 hash=0x84eeebc06d9c072c`.
  - 16-cube scenes frame #1 (all 16 launches): `nonblack=522240 hash=0x36369ae0df9f7b8e`.
  - 16-cube scenes frame #2 (2 launches): `nonblack=522240 hash=0xcb3e5e729936b8d2`.

#### M1 ABCCBA overhead (compared against stock and M0)

| Scene | Stock fps / draw ms | M1 NativeRes fps / draw ms | vs stock | vs M0 draw ms |
| --- | --- | --- | ---: | ---: |
| `heavy` | 33.167, 33.139 / 30.154, 30.155 | 32.517, 32.517 / 30.719, 30.717 | +1.869% | -1.279% |
| `fps60` | 59.94, 59.94 / 10.690, 10.689 | 59.94, 59.94 / 10.897, 10.892 | +1.918% | -1.904% |
| `fallback` | 59.94, 59.94 / 7.174, 7.173 | 59.94, 59.94 / 7.276, 7.277 | +1.436% | -1.443% |

M1 recorder overhead closely matched recorder-off (`+1.870%` on `heavy`,
`+1.890%` on `fps60`, `+1.464%` on `fallback`), roughly halving M0's PSP-side
draw-time overhead because `ge-capture` coalesces stall updates and avoids the
upstream frame builder on the capture thread.

#### M1 live recordings (same matrix and conditions as M0)

| Scene | Game fps (frames) | Native fps (distinct) | Fallbacks | Repeats | Native p95 / p99 ms | Capture CPU mean us |
| --- | --- | --- | ---: | ---: | --- | ---: |
| `heavy` | 32.495 (974) / 32.499 (975) | 3.950 (118) / 3.975 (120) | 0 / 0 | 0 / 0 | 264.56, 261.43 / 266.00, 264.74 | 1605.5 / 1605.0 |
| `fps60` | 59.940 (1798) / 59.940 (1798) | 5.576 (168) / 5.574 (167) | 0 / 0 | 0 / 0 | 189.66, 188.15 / 192.94, 190.60 | 627.4 / 629.7 |
| `fps30` | 29.970 (899) / 29.970 (899) | 5.585 (167) / 5.565 (167) | 0 / 0 | 0 / 0 | 188.91, 187.47 / 191.94, 190.02 | 631.8 / 631.2 |
| `fps20` | 19.980 (599) / 19.980 (599) | 5.585 (168) / 5.569 (167) | 0 / 0 | 0 / 0 | 188.49, 188.27 / 191.57, 190.26 | 636.5 / 635.4 |
| `mixed` | 36.686 (1099) / 36.686 (1099) | 5.574 (167) / 5.565 (167) | 0 / 0 | 0 / 0 | 188.28, 188.08 / 191.51, 191.09 | 629.4 / 629.8 |
| `fallback` | 59.940 (1798) / 59.940 (1798) | 3.379 (85) / 3.401 (86) | 885 / 878 | 0 / 0 | 190.13, 190.50 / 5158.16, 5167.50 | 343.1 / 343.2 |

#### M1 vs M0 regression gate (`ge-milestone.py compare --cadence-only`)

- **Game cadence & overhead:** improved on `heavy` (`+1.24%` game fps,
  `-1.28%` draw ms vs M0) and reduced draw ms on `fps60` (`-1.90%`) and
  `fallback` (`-1.44%`). All fixed-rate scenes stayed locked to target cadence.
- **Native throughput (failed gate, expected for unoptimized M1):** regressed
  `native.total`, `native.interval_fps`, `native.p95`, and `native.p99` across
  all six scenes (`heavy`: 964.5 → 119 distinct frames, 32.13 → 3.96 fps;
  `fps60`: 1798 → 167.5, 59.94 → 5.57 fps; `fallback`: 900 → 85.5,
  35.95 → 3.39 fps). The `fallback` p99 (~5.16 s) reflects the 5-second
  CPU-drawn interval in the scene where Sony's picture is presented.
- **Measurement limitations:** synthetic generated scenes only (not retail
  games), software `display-setbuf` callback timing (not panel refresh or
  input-to-photon latency), and no live command-trace or pixel oracle
  comparison against PSP hardware yet.

## M2 — `ge-present`, direct presentation, async fencing, and shader fast paths

**Promotion status (`optimization_accepted: false`):** M2 delivers a **3.6×–8.5×**
live native FPS speedup over M1 on physical PS Vita hardware (locking `fps30` and
`fps20` at full cadence, reaching **19.98 FPS** on `heavy` and **47.12 FPS** on
`fps60`), frees **+2 MiB `free_user` and +2 MiB `free_phycont`** via
`shared_ctx`, achieves **1,166/1,166** framedump baseline parity on official
Vita3K 4691 (`8041ef142`) with zero crashes and zero regressions, and proves
bit-for-bit live physical-Vita `command_trace`, `color`, and `depth` parity
against standalone `ge-gxm` (`8b51924`). `optimization_accepted` remains `false`
for three strictly documented reasons: (1) M0 throughput target is not yet fully
recovered on `heavy`/`fps60`/`mixed`/`fallback` due to CPU-bound per-triangle
setup in `ge-gxm`, (2) `ge-milestone.py compare` flags `fallback.total`
`881.5 → 894.5` (actually fixing M1's undercounting relative to M0's `898`),
and (3) cross-launch `canonical_input_sha256` varies because unrelated EBOOT
`.bss` bytes share the 1 KiB snapshot pages (`same-launch` `input` parity was
verified verbatim on `heavy-frame1.bin` and `fps60-frame1.bin`).

- **Revision:** `9477b67943843ba92ffebc1c5ba33f5035dfa028` (implementation
  `6a416db8274a2d67a3933982e13996195e0c0fa7`, lock bump `9477b67`).
- **Pinned `ge-gxm`:** `8b519242b07e857184a1a7b8c37dd8d99f52cd84`
  (tree `6d54708272a953d136ba28068f551abd2e2994da`, transitive NativeRes pin
  `8140645230b629130330e36bafb4a6d48edeffd0`). Local `ge-gxm` commits ahead of
  `fbf80a4`: `a03b6a0` (async fencing & circular arena), `7548259`
  (`pixel_fast*` + `TriSetup` + `i64` planes), `6764564`
  (`pixel_fast_lin_depth_f` + CPU polish), `8b51924` (atomic vertex+texture
  arena reservation, `scene_start` tracking, mid-frame `end(g)` drains).
- **Artifacts (SHA-256):** `off-adrenaline-native-res.suprx`
  `a60dc9a4c8601775b33f4b62bcca672425912a69da9167f91cf90248ea866a88`,
  `on-adrenaline-native-res.suprx`
  `f64d4f7572d808e4ed52fafb62694bdca17b01f18e55c986df9d5b1950d7d62a`,
  `nativeres.prx`
  `3f22f5dc15e5a0ff9ac7b74d58a6a0bfa43c9605ebb4efcffe6f75504f6d87ba` (matches M0/M1),
  `libgegxm-deterministic.a`
  `91be3229271e50f0d974089d55670f70e354ef2cca6fe638750f084c2c7af723`,
  `libgefront.a`
  `3e5d59969d9ae7dc64d3dc72f3a69ee387c7a9903152ae709d29c8534b386f09`,
  `gecheck.vpk` `480c2b472dd99acd63a1f76c3e3a8dab4d1d43617671d5997baf7b8ae1a993c2`
  (`eboot.bin` `324ec71866de9eb6911a8c8308e9efc97a57237811da81398faa1a9a6fc539a5`).
- **Machine-readable record:** [m2-ge-present.json](milestones/m2-ge-present.json)

### Host results

- `ge-present`: `cargo +nightly-2026-10-01 fmt --all -- --check` passed,
  `clippy --workspace --all-targets -- -D warnings` passed, **12/12 tests passed**.
- `nativeres-core`: **894 passed, 0 failed, 1 ignored** (including synced
  `ge_present`, `#![no_std]` `sha256` FIPS 180-4 vectors, and `ge_capture`
  canonical hash tests).
- `ge-gxm` (`scripts/ge-gxm-dependency.py host`): **73 passed, 0 failed** (0
  warnings), plus `frame_test` and `front_integration_test` (`draws=3 verts=9`).
- `ge-gxm` Python tooling (`python -m unittest discover -s tools`): **6/6 passed**.
- `scripts/test-ge-milestone.py`: **5/5 passed**.
- Default (`sh scripts/build-plugin.sh`, 836,651 B) and opt-in
  (`GE_GXM=1 sh scripts/build-plugin.sh`, 438,779 B) builds passed cleanly.

### Vita3K build 4691 (`8041ef142`) results

- Standalone `ge-gxm` conformance (`8b51924`, cold run):
  **`SUITE cases=298 failed=0`** (`INIT rc=0`, `PASS`).
- 107 exact-colour probes (`8b51924`, isolated profile):
  **105/107 exact CRC matches** (only known `pixel-14.gep` and `pixel-15.gep`
  cross-job state-leakage probes).
- Full 1,166 PPSSPP framedump corpus (`8b51924`, `e94a1c21`):
  **`294 exact`, `768 close` (1,062 pass), `71 wrong`, `5 refused`, `0 crashed`,
  `28 no reference`**; depth **`1,002 exact`, `9 within one` (1,011 pass),
  `98 different`, `57 not compared`**; **`954` both pass**; **`0` batch
  failures**. Zero colour and zero depth regressions vs baseline. Summed guest
  render time (descriptive): **2,232.7 s** vs 3,086 s previously.
  *(Note: the earlier run on `6764564` caught 260 new `rc=-6` arena-overflow
  refusals and 3 Hammerin Hero crashes; both were fixed in `8b51924`.)*
- Standalone `oracle.vpk` (`8b51924`) replay of captured `heavy-frame1.bin` and
  `fps60-frame1.bin`: exact `input` and `color` match with live plugin
  (`heavy`: `color=c27e1ca0…`, `fps60`: `color=8807ce7e…`); Vita3K Vulkan
  `depth` hashes differ from physical Vita SGX543 (`e49e567b…` / `7248c725…`).

### Physical PS Vita results (Adrenaline 8.0.2, firmware 3.65 / reported 3.74)

- Standalone `ge-gxm` conformance (`8b51924`):
  **`SUITE cases=298 failed=0`** (`INIT rc=0`, `DONE rc=0 cleanup=0`).
  146-common-case `render-readback` medians improved from **97.59 ms → 57.91 ms**
  (480×272) and **308.08 ms → 171.81 ms** (960×544).
- Standalone `oracle-vita.vpk` (`8b51924`) vs live `m2-final` plugin:
  **100% bit-for-bit match on `command_trace`, `color`, and `depth`**:
  - `heavy-frame1`: `trace=e638cc62…`, `color=c27e1ca0…`, `depth=763bc54a…`,
    `fnv1a=0x84eeebc06d9c072c`.
  - `fps60-frame1`: `trace=538be08b…`, `color=8807ce7e…`, `depth=25e80e1f…`,
    `fnv1a=0x36369ae0df9f7b8e`.
- Live Adrenaline plugin (`m2-ge-present`): **24/24** launches initialized cleanly
  with **0 errors/warnings**:
  `context=shared, arena=4M, buffers=12M, free_user=18432K..19456K, free_phycont=7168K`
  (**+2 MiB `free_user`, +2 MiB `free_phycont`** vs M1).

#### M2 ABCCBA overhead (compared against stock, M0, and M1)

| Scene | Stock fps / draw ms | M2 NativeRes fps / draw ms | vs stock | vs M0 draw ms | vs M1 draw ms |
| --- | --- | --- | ---: | ---: | ---: |
| `heavy` | 33.17, 33.14 / 30.153, 30.156 | 32.37, 32.37 / 30.864, 30.865 | +2.355% | -0.808% | +0.477% |
| `fps60` | 59.94, 59.94 / 10.690, 10.689 | 59.94, 59.94 / 10.940, 10.942 | +2.353% | -1.486% | +0.427% |
| `fallback` | 59.94, 59.94 / 7.174, 7.173 | 59.94, 59.94 / 7.298, 7.302 | +1.763% | -1.124% | +0.323% |

#### M2 live recordings (same matrix and conditions as M0/M1)

| Scene | Game fps (frames) | Native fps (distinct) | Fallbacks | Repeats | Native p50 / p95 / p99 ms | 1% low fps | Capture CPU mean us |
| --- | --- | --- | ---: | ---: | --- | ---: | ---: |
| `heavy` | 32.354 (971) / 32.354 (971) | 19.980 (599) / 19.981 (599) | 0 / 0 | 0 / 0 | 50.01, 50.03 / 51.37, 51.38 / 52.11, 51.96 | 19.13 / 19.20 | 1592.4 / 1594.4 |
| `fps60` | 59.940 (1798) / 59.940 (1798) | 47.321 (1419) / 46.926 (1407) | 0 / 0 | 227 / 259 | 18.22, 18.25 / 33.08, 33.06 / 43.13, 43.04 | 22.59 / 22.85 | 645.0 / 641.3 |
| `fps30` | 29.970 (899) / 29.970 (899) | 29.972 (899) / 29.971 (899) | 0 / 0 | 899 / 899 | 33.35, 33.39 / 34.73, 34.77 / 35.42, 35.35 | 28.16 / 28.04 | 667.0 / 671.9 |
| `fps20` | 19.980 (599) / 19.980 (599) | 19.981 (600) / 19.981 (600) | 0 / 0 | 1199 / 1199 | 50.04, 50.02 / 51.67, 51.71 / 52.42, 52.28 | 19.00 / 19.07 | 657.7 / 653.3 |
| `mixed` | 36.686 (1099) / 36.686 (1099) | 32.754 (983) / 32.054 (962) | 0 / 0 | 766 / 789 | 32.34, 32.63 / 50.64, 50.68 / 51.39, 51.56 | 19.37 / 19.29 | 650.3 / 649.6 |
| `fallback` | 59.940 (1798) / 59.940 (1798) | 28.051 (703) / 28.765 (721) | 896 / 893 | 128 / 101 | 18.34, 18.24 / 33.36, 33.07 / 36.61, 35.86 | 0.78 / 0.78 | 350.3 / 350.9 |

#### Remaining bottleneck

Post-optimization exclusive stage profiling shows `render_total_us` is **99%+
CPU-bound `worker_submit_excl_us`** (`39.91 ms` on `heavy`, `10.97 ms` on
`fps60`), with GPU fence waits at `0–32 µs` and zero-copy presentation bind at
`3–4 µs`. Next milestone (`ge-fast`) should batch per-primitive setup/draws and
reduce CPU triangle plane setup overhead inside `ge-gxm`.

## M3 — `ge-fast` candidate

**Promotion blocked.** See the [candidate record](milestones/m3-ge-fast-candidate.json).
Median raw fallback count rose from 894.5 to 895.5 versus M2; phase attribution
is missing. Native cadence still trails M0. The candidate retains the M2 lock.

The first candidate passed the built-in suite but regressed corpus cases. A
frontend/backend library swap isolated the defect to the frontend. The GE
truncates each matrix product, so caching `view × projection` changed the result
of `(world × view) × projection`. Restoring the product order recovered all four
isolated cases (one exact, three close colour; four exact depth). A new host test
exercises the cancellation case where right association loses a term.

Paired standalone physical Vita replay, one saved input per scene, 5 warmup and
30 timed iterations per run:

| Scene | Frontend only, M2 → candidate | CPU submit, M2 → candidate | Actual GXM draws | Post-submit GPU wait, M2 → candidate |
| --- | ---: | ---: | ---: | ---: |
| Heavy | 44.34 → 26.02 ms | 63.47 → 40.92 ms | 769 → 765 | 40.49 → 38.81 ms |
| FPS60 | 12.20 → 7.57 ms | 17.05 → 11.40 ms | 193 → 189 | 29.48 → 28.29 ms |

Both inputs retained identical colour and depth checksums. Draw counts come
from a `sceGxmDraw` wrapper. The linear-depth batch variant remains disabled:
it moved work to the GPU in earlier experiments. Most of the paired CPU gain
came from the frontend. CPU submission minus the null-backend frontend was
14.90 ms on Heavy and 3.83 ms on FPS60; this includes more than draw calls and
is not an exclusive stage measurement. The standalone replay uses a dedicated
context and sequential fences, so it does not measure live worker time, PSP
capture overhead, game FPS, or presentation latency.

The corrected renderer passed 308/308 built-in cases on Vita and official
Vita3K 4691. The emulator matched 105/107 probe CRCs, with the two known M2
mismatches (`pixel-14`, `pixel-15`). The three physical framedumps were all
close for colour; depth differed from the PSP reference in all three.
All 1,166 Vita3K corpus cases retained their individual M2 colour and depth
verdicts. The combined pass count was 954 and no jobs were lost in a batch.

In the paired live matrix (two repetitions), distinct native FPS was **29.97,
49.96, 29.97, 19.98, 33.49, 29.69** in Heavy, FPS60, FPS30, FPS20, Mixed and
Fallback respectively. Heavy P95/P99 decreased to 34.60/35.14 ms from M2's
51.38/52.04 ms; FPS60 P99 decreased to 35.12 ms from 43.09 ms. PSP recorder-off
draw time was 2.65%, 3.19%, and 2.43% above paired stock for Heavy, FPS60, and
Fallback respectively. A manual screenshot during the session could affect
timing. Raw results are retained locally and the screenshot is private.

The operator reported clipped upper-row cubes and transient flicker/darkening.
The preserved image shows five upper-row centres at the clear colour while
the lower row is intact. The cube trajectories stay inside the intended camera
frustum at every rotation. The workload intentionally alternates to a CPU
gradient only in Fallback; it does not schedule black flashes. The screenshot
confirms a geometric anomaly, but renderer attribution and flicker are open.
Anomaly triage (see the private observations note for the full timeline):

- **Missing/clipped upper-row cubes - the ge-bench scene, not the native
  renderer (revised 2026-12-22; confirmed on the Vita).**
  After each vertical blank the scene flipped with `SETBUF_NEXTFRAME` and at
  once drew the next frame into the other buffer, which stayed on the screen
  until the following blank. The LCD therefore read a half-drawn buffer on
  every refresh. ge-bench's `tests/scanout` runs the real scene source on a
  simulated PSP display with M2's stock draw time (10.69 ms): the lower row is
  complete and the last six upper-row cubes are missing when the LCD reaches
  them, against five in the preserved screenshot. The probe that found the PSP
  framebuffer complete read each buffer when it was finished, not while the
  next frame was drawn into it. This reaches the screen only through Sony's
  picture: stock Adrenaline, which every overhead session alternates with, and
  NativeRes when it falls back. That fits the same clipping in M0 and M1.
  The scene now flips with `SETBUF_IMMEDIATE`. Vita screenshots, 20 per set:
  on stock, pictures with missing cubes went from 20 to 0 in FPS60 and from 10
  to 0 in Heavy; drawn natively (NativeRes c610115) none lacked a cube with the
  new scene, nor in FPS60 with the old one. Stock rate and draw time did not
  change (59.94 FPS, 10.69 ms; Heavy 33.2 FPS, 30.15 ms), nor did native
  throughput (one run each: FPS60 46.2 and 46.9 FPS, Heavy 20.0 and 20.0).
- **The cross-context presentation race recorded here earlier does not match
  the code.** All M2 launches logged `context=shared`: ge-gxm and the display
  use one GXM context, and the display thread submits its scene only after the
  worker has submitted the whole frame. GXM finishes a context's scenes in
  order (`core/src/frame_pool.rs` relies on it too), so the display scene
  samples a finished surface and a later redraw comes after it. M1 waited for
  each frame and showed a CPU copy, so it could not have had this race, yet
  the same clipping was reported there. If cubes are still missing in a
  natively drawn frame with the corrected scene, reopen this.
- **Darkening/brightening and black micro-flickers - unexplained.** During the
  ge-oracle instrumented FPS60 run (13:32) the operator saw black
  micro-flickers, explicitly not tearing. Missing sampler lines do not show
  that the display-pass sampler never ran: `log.txt` holds 2 KiB, the
  three oracle frames alone log about 2.2 KiB, and lines that do not fit are
  dropped. Its samples would not have settled it either, because the CPU reads
  the surface before the GPU has finished it. The scene fault above can darken
  Sony's picture, but it does not explain flicker in native frames. A possible
  lead: 2 of 40 native FPS60 screenshots (c610115) contain part of a newer
  frame whose cubes are nearly black, textured with a picture of the whole
  scene. The cause, and whether it is this flicker, are open. The
  fallback scene's 5-second CPU/GE alternation is intentional.
- **Staged-copy prototype measured and reverted.** Waiting for the frame fence
  and presenting a private copy cut native throughput (Heavy 29.97 to 18.72
  FPS; FPS60 49.96 to 29.97 FPS), because the display thread serialises with
  the GPU. No record says whether the clipping was gone with it. Without a
  race to fix, neither this nor an asynchronous copy is needed.
- **First real-game live test (2026-12-21, operator): no native output in
  any tested game, including GoW and NFS, which render natively under the
  upstream reference path; in-game performance below stock while only the
  PSP-resolution picture was shown.** The private log of the last session
  shows the backend ready and one successful submission (PSP frame #3)
  rendered entirely black, then no further submissions and zero ERROR
  lines: later frames were silently classified as fallback (CPU-drawn or
  inadmissible). Every earlier milestone validation used synthetic
  ge-bench scenes only, so real-game capture/classification was never
  exercised. This is the dominant remaining gap. Full-fallback operation still pays per-frame capture
  cost, matching the worse-than-stock performance report.
- **Fallback median +1 (894.5 to 895.5) - attributed, gate unchanged.**
  Per-5-second windowing of the recorded event timelines shows every
  fallback event inside the scene's CPU-drawn phases (about 296, 295 and
  294 per phase, with 3-4 boundary transitions), none during GE phases,
  in both repetitions. The one-event median increase is sampling-window
  alignment around three ~300-event phases, not additional fallback
  behaviour. Raw measurements are preserved and the raw gate still fails;
  promotion stays deferred accordingly.

## M3.1 — commercial gameplay benchmark foundation

**Promotion deferred.** The [`M3.1` record](milestones/m3.1-real-game-validation.json)
identifies the clean target builds and the standalone reruns. `ge-gxm.lock` remains
at `8b51924`. No regression threshold, renderer or presentation implementation changed.

### Host and target builds

- `ge-bench` adds checkpointed playbooks for both commercial titles. It records
  monotonic event brackets, uses Vita-side timed button/stick release, and can
  retrieve and import fresh GB1 logs without treating them as phase-synchronized.
  The ge-bench software verification and its 14 device-runner tests passed;
  ge-vita-companion passed 35 host tests.
- Clean recorder-off/on Vita and PSP artifacts built for M0, the current fork
  with the M2 renderer pin, and the same fork with the exact M3 renderer override.
  All artifact hashes matched their manifests. The M0 artifacts matched the
  historical M0 hashes. This verifies build identities, not deployed game identities.
- Candidate host tests: ge-gxm **77/77** plus the frontend integration test;
  ge-present **12/12**, ge-fast **3/3**, milestone Python tests **7/7**.

### Vita3K and physical Vita

- **Vita3K 4691 (`8041ef142`):** standalone M3 **308/308** cases passed across both
  supported scales; app presented, emulator exited abnormally during shutdown.
  No new PSP probe or framedump corpus run. Historical M3 evidence remains
  105/107 probes, 1,166 unchanged verdict pairs, 954 combined passes, zero lost jobs.
- **Physical Vita:** standalone M3 **308/308** after one retry with a longer
  timeout (306 seconds on the completed attempt; `DONE rc=0 cleanup=0`). The
  harness uninstalled its standalone test app. This did not exercise Adrenaline.
- Read-only inspection verified both bubble IDs from installed `param.sfo`
  metadata. Neither was on the local launch allowlist. VitaCompanion 1.12 has
  no screen or foreground-app query, and no existing Vita video feed was
  available. Its controller commands were inspected and exercised against
  fake services, but input delivery through Adrenaline was not verified.
- The existing synthetic-session journal matched a managed taiHEN block, but
  its PSP plugin-list backup preceded two additional NativeRes entries found on
  the device. Stock calibration and live deployment were not run: restoring
  that backup wholesale would remove independent configuration changes. The
  existing plugin configuration and both games' files and saves were left intact.

### Commercial-game comparisons (primary ten-second windows)

| Configuration | God of War: Chains of Olympus — movement | Need for Speed: Underground Rivals — acceleration |
|---|---|---|
| A. Stock Adrenaline | Not run (0/3) | Not run (0/3) |
| B. Original NativeRes (M0) | Not run (0/3) | Not run (0/3) |
| C. Fork, M2 renderer | Not run (0/3) | Not run (0/3) |
| D. Fork, M3 renderer | Not run (0/3) | Not run (0/3) |

No new FPS, frametime, phase, loading or visual correctness claims follow from
these trials. In particular, a 960×544 display buffer can contain a scaled PSP
picture. The playbook report separates setbuf native, repeated and fallback
pictures when a valid GB1 recording exists; current GB1 data does not timestamp
playbook phases or prove source resolution. Require both native presentation
evidence and separate visual/trace checks at matched gameplay phases.

### Fallback gate and next project

Offline gate rerun from retained physical logs: M2 raw fallback counts
`896, 893`; M3 `895, 896`; medians **894.5 → 895.5**, still a failure.
This reruns the gate, not hardware acquisition. The M3 attribution places
those logged events in CPU-drawn phases, consistent with window alignment;
it does not clear the raw count gate or measure the separate presentation
ownership hazard. No async staging or fence-poll timing was acquired in M3.1.

First establish a reversible clean PSP profile and a visual checkpoint
observer. Then diagnose live **ge-capture admission/classification** on both
games, based on the historical black submission followed by fallback-only
behavior. The synthetic corruption once attributed to **ge-present
ownership/fencing** is now attributed to the test scene (see M3). Then measure capture
copies, texture decode/upload, geometry/submission, GPU time and feedback or
target switches before choosing a performance optimization. The commercial
costs are currently unranked; there is no evidence to prioritize ge-cache.

## Later comparisons

The follow-up [commercial-game physical-Vita report](https://github.com/mrfiskare/ge-bench/blob/f90059232be94bcec811a25f2626ddeadbeda417/docs/commercial-game-benchmarks.md)
records assisted stock gameplay for both games and the M0 launch-path and recovery findings.
It does not establish native resolution or comparable frame measurements. M2 remains pinned and
the M3 fallback gate is unchanged.

| Milestone | Required comparison |
| --- | --- |
| `ge-cache`, `ge-fast` | Each candidate vs M2 and paired stock; must meet cadence, fallback, distinct-frame, and correctness gates |

Use the [collection and gate protocol](ge-integration.md) for all future runs.
