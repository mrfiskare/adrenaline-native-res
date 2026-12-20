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

## Later comparisons

| Milestone | Required comparison |
| --- | --- |
| `ge-cache`, `ge-fast`, `ge-present` | Each candidate vs the preceding milestone and paired stock; must meet cadence, fallback, distinct-frame, and correctness gates |

Use the [collection and gate protocol](ge-integration.md) for all future runs.
