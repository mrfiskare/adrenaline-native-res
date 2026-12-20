# GE benchmark milestones

## M0 — stock Adrenaline and original NativeRes

Physical Vita, 2026-12-20. Stock Adrenaline 8.0.2; the NativeRes startup log
identified `AdrenalineUser` NID `accfe15f`. The installed stock binary's hash
was not captured. Vita firmware 3.65 (reported as 3.74), VitaCompanion 1.12,
PSP 222/111 MHz. The recorder measured 444/222/222 MHz for Vita CPU/GPU/bus;
the stock application's probe is not a measurement of Adrenaline's Vita
clocks. The original NativeRes source was `0ace4bece44b53f8e7cbb6ef4c217b5b562693ac`.
The paired workload was the unchanged ge-bench `heavy` scene (64 rotating,
textured cubes), not a retail game. The baseline builds used Rust
`1.101.0-nightly (21b707e3f 2026-09-30)`, VitaSDK GCC 10.3.0 and PSP GCC 15.2.0.

| ABCCBA setup | PSP game FPS (two trials) | Mean PSP draw time, ms (two trials) |
| --- | ---: | ---: |
| Stock Adrenaline | 33.167 / 33.167 | 30.155 / 30.154 |
| Original NativeRes | 32.118 / 32.118 | 31.117 / 31.117 |
| Original NativeRes + recorder | 32.118 / 32.118 | 31.117 / 31.113 |

The first stock and NativeRes observations were collected before changing the
integration code. The ABCCBA repetitions used the same prebuilt baseline
artifacts. A separate recorder-on 30-second window measured 32.116 game FPS,
32.127 distinct-native FPS, 964 native frames, 834 repeats, and 0 fallbacks.
Game p95/p99 was 31.731/32.154 ms; native p95/p99 was 33.397/33.423 ms.
The recorder measures software display callbacks, not panel refresh or latency.
No live command-trace or pixel correctness oracle was recorded for this scene.

[Machine-readable M0 baseline and artifact identities](milestones/m0-heavy.json).
The ge-bench raw runs `20261220-132300-overhead-heavy` and
`20261220-133442-live-heavy` were protected from local log rotation. M0 used
ge-bench's recorder patch, source and old-linker compatibility patch
(respectively SHA-256 `d0e13105104e5f3405e88347f4a14f4d253b203a054008a0cebee2f98659e9de`,
`d6f78f365cdf83734cb3db70d8d5d51c1769578e8ac8f540613f69e47e093900`,
`9c8f124a022b252b1941852254ce78da3c47e81cc09dae66c521accda39ca8df`).

## M1 — pinned ge-gxm, experimental backend

**Promotion blocked:** the fork does not yet have a live provider of sealed
GE submissions. The experimental build selects Sony's picture rather than
reporting reference NativeRes output as ge-gxm native frames. No claim is made
about improved native performance or retail-game compatibility.

- **Host:** NativeRes core 885 passed / 1 ignored; pinned ge-gxm 70 passed;
  adapter tests cover multi-list ordering, bounded submission and rejection of
  partial results; four benchmark gate tests passed. The dependency update
  command was also exercised with the pinned SHA, through Vita plugin linking.
- **Target builds:** the experimental recorder-on and recorder-off variants
  linked with no unresolved symbols. The PSP PRX hash matched M0. The ge-gxm
  revision is `9d059b0ccd5f3b71e7b77c4df4cbfb76b173db9b`, its upstream NativeRes
  pin is `8140645230b629130330e36bafb4a6d48edeffd0`. In rebuilds with the same
  toolchain, the native archives, isolated plugin object and conformance
  executable matched; the VPK packaging hash differed.
- **Vita3K 4691 (`8041ef142`, Vulkan):** pinned ge-gxm standalone conformance
  passed 292/292 at 480×272 and 960×544. The emulator crashed during shutdown
  after writing the passing result. This suite is standalone, not an
  Adrenaline runtime test. Executable (`eboot.bin`) SHA-256
  `b17299ade9e376a339bbb2a85292e50efcd16c070623e7067028c7a7ab4564bb`;
  VPK SHA-256 `aec5495a5bd46a2a9d12647e45dacce019cc83bbf5553ef8372bb47bbe830a16`.
  The ge-gxm upstream validation record also lists a physical Vita pass for a
  VPK with the same executable SHA, plus corpus mismatches; that run was not
  repeated as part of this milestone.

## Later comparisons

| Milestone | Required comparison |
| --- | --- |
| First valid live ge-gxm | Same paired stock and M0 workloads; verified new native frames; real compatibility evidence |
| ge-capture, ge-cache, ge-fast, ge-present | Each candidate vs the preceding accepted milestone and paired stock |

Use the [collection and gate protocol](ge-integration.md) to establish M0 for
the full six-scene matrix before comparing later integrations. The initial
measurements above cover `heavy` only; they do not establish p95/p99 or
scanout behavior for other workloads, games, or consoles.
