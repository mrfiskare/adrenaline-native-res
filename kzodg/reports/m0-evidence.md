# KZODG Milestone M0 Evidence Ledger

Status: **M0 Complete — Gate Verdict: `STOP` (`main_merged_main = 52.10 ms > 45 ms`)**

No renderer code has been written. `ge-gxm` remains unmodified. This ledger strictly separates **PHYSICAL_VITA**, **VITA3K**, **HOST**, and **ESTIMATE** evidence across both physical Vita sessions (Run 1a Probes 2/5 + Run 1b Probe 3 / Minimal FB-Read / Probe 1 plugin in God of War and Need for Speed).

---

## Metadata & Artifacts

- **Working repo**: `adrenaline-native-res`
  - Branch: `antigravity/kzodg-m0`
  - Base commit: `8649e61`
  - Prior commits on branch: `8148c59`, `9ba20c0`
- **Reference/library repo (unmodified)**: `ge-gxm`
  - Branch: `claude/project-thread-zqibn4`
  - Commit: `a864ca5`
  - `.deps/nativeres` pin: `8140645230b629130330e36bafb4a6d48edeffd0`
- **Vita3K pin**: Official build `4691` (commit `8041ef142`), `high-accuracy: true`, Vulkan backend, `resolution-multiplier: 1`, `disable-surface-sync: false`, `async-pipeline-compilation: false`
- **Test frame dump**: `ppsspp-framedumps` `11953` (`NPUG80325_0001 Performance regression in God Of War 1.8.0.ppdmp`), converted locally to gitignored `gow11953.gep` (`3,220,304` bytes)

### Built Artifacts

| Artifact | Size (bytes) | SHA-256 | Status |
| --- | ---: | --- | --- |
| `kzodg_probe_plugin.suprx` | `6,756` | `e6f2f6a3e0af046afb7a5fdb50affd184ceecf3f2bc7b64b3299829baa083f6a` | Run 1b: ran cleanly in GoW & NFS |
| `kzodg_instanced_v.gxp` | `356` | `a13faceb3bb615f7934e68e4241aa8231298f43c93c6959614c3e7060fb8d88c` | Legacy Probe 5E shader (omitted from Run 1b VPK) |
| `kzodg_min_fbread_f.gxp` | `188` | `8a3783120fd47d3dc13e6b5f75f9d8191fb3f0a5a65dee8010d03ea5708d201b` | Minimal `__nativecolor` read+writeback shader (`GXP\0`) |
| `kzodg_probe.vpk` (Run 1a, superseded) | `501,212` | `17a60717f066ac84726b5b13673444b48ea8905d981b85d9c63bfa9d04040e65` | Probe 2/5 passed; Probe 3 crashed (UAF proven) |
| `kzodg_probe.vpk` (Run 1b) | `499,959` | `b5daec291056698c1b5e3653ff3dd05ee767e8e53aa5e008d8583e67aba72c6c` | **PASS** (`rc3=0 rcfb=0 DONE rc=0 cleanup=0`) |
| `kzodg_probe_vita3k.vpk` | `500,019` | `23f5beb95d67ae9ae799f18f6e45031da7cec01b01d065f112093e721e0aa833` | **PASS** (deterministic across repeat runs) |

---

## PHYSICAL_VITA

### M0 Decision Gate Verdict: **`STOP`** (Not Borderline)

- **Primary gate (`main_merged_main`, main memory)**: **`52.096 ms` median** (`52.301 ms` max; `7.1 ms` over `45 ms` — not borderline).
- **Why `gate_mn` applies (CDRAM fit calculation)**:
  - Both God of War and Need for Speed show **`4.0 MiB` free CDRAM steady-state**, dropping to **`2.0 MiB`** during game launch (GoW) and **continuously for 58 s during Need for Speed's intro movie**.
  - Required `2.0 MiB` movie reserve leaves **`2.0 MiB` steady-state (`0 MiB` at dip)**.
  - Main pass color (`960x544x4 = 2.00 MiB`) + S8D24 depth (`960x576x4 = 2.11 MiB`) = **`4.11 MiB`** — **does NOT fit in CDRAM** (even `main_merged_cdram` alone is **`51.748 ms`**, also `> 45 ms` `STOP`!).
- **Vertex vs pixel overlap**: `ge-gxm` starts both timers at `sceGxmEndScene`, so `px_us` **already contains** `vx_us`. They overlap (`main_merged_main`: `vx=11.766 ms` med / `11.923 ms` max inside `px=52.096 ms` med / `52.301 ms` max).

### Run 1b — Probe 3: God of War `11953` Replay (`b5daec29...`, 5 reps, Verified `444/222/222/166 MHz`)

- `INIT rc=0`, `P3_VERIFY_MERGED_1X scenes=1 crc=77b74fea nonblack=130456 exact=130560/130560 max_diff=0 mean_x100=0`
- `PROBE3_SUMMARY emu_only=0 mrg_cd_scenes=1 mrg_mn_scenes=1 gate_cd=STOP gate_mn=STOP`
- Memory flat across every stage (`164,864 KiB` user, `94,208 KiB` CDRAM, `26,624 KiB` phycont).
- `DONE rc=0 cleanup=0` (`23.9s` total runtime).

| Variant | Scenes | Reps | Total `px` med / max (ms) | Main `px` med / max (ms) | Total `vx` med / max (ms) | Main `vx` med / max (ms) | `rep0` Main `px` (ms) | Spread* (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `full_cdram` | `27` | `5` | `100.441 / 100.649` | `61.744 / 62.070` | `31.533 / 32.126` | `17.048 / 17.451` | — | `0.326` (main med–max) |
| `full_main` | `27` | `5` | `107.605 / 112.051` | `66.060 / 70.670` | `30.810 / 31.845` | `17.103 / 17.384` | — | `4.610` (main med–max) |
| `main_only_cdram` | `1` | `5` | `38.789 / 39.126` | `38.789 / 39.126` | `11.617 / 11.791` | `11.617 / 11.791` | `39.126` | `0.337` (med–max) |
| `main_only_main` | `1` | `5` | `39.047 / 39.237` | `39.047 / 39.237` | `11.605 / 11.765` | `11.605 / 11.765` | `39.220` | `0.190` (med–max) |
| **`main_merged_cdram`** | **`1`** | `5` | **`51.748 / 51.847`** | **`51.748 / 51.847`** | `11.689 / 12.088` | `11.689 / 12.088` | `51.535` | `0.312` (`rep0`–max) |
| **`main_merged_main`** | **`1`** | `5` | **`52.096 / 52.301`** | **`52.096 / 52.301`** | `11.766 / 11.923` | `11.766 / 11.923` | `51.687` | `0.614` (`rep0`–max) |

\* `probe3.c` logs `med` and `max` across the 5 reps (plus `rep0` per-scene `P3_SCENE`); it does not print `min` separately.

Key per-scene breakdown inside `full_*` (matching `main_only` & `main_merged`):
- `P3_SCENE n=6` (`0408c000`, `104` draws): `vx=2.33 / px=7.13 ms` (CDRAM), `vx=2.21 / px=8.34 ms` (MAIN)
- `P3_SCENE n=16` (`0408c000`, `437` draws): `vx=9.16 / px=30.49 ms` (CDRAM), `vx=9.07 / px=30.84 ms` (MAIN) — compares to earlier `f394b51` **`37.4 ms`** (`435` draws, different GoW frame, profile overhead included)
- `P3_SCENE n=19` (`0408c000`, `1` draw = `P10` `quick_tex_read_f`): `vx=0.90 / px=12.32 ms` (CDRAM), `vx=0.96 / px=13.27 ms` (MAIN) — matches `main_merged - main_only` (`12.96 ms` CDRAM, `13.05 ms` MAIN) and Run 1a Probe 2 prediction (`12.39 ms`)
- `P3_SCENE n=27` (`0408c000`, `16` draws, HUD): `vx=0.84 / px=4.23 ms` (CDRAM), `vx=0.87 / px=8.30 ms` (MAIN)

### Run 1b — Minimal Framebuffer-Read Isolation (`kzodg_min_fbread_f.gxp`, 30 reps, Verified `444/222/222 MHz`)

| Config | L0 (µs) | L1 (µs) | L2 (µs) | L4 (µs) | L8 (µs) | Slope (µs/L) | vs `quick_tex_read_f` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `960_min_fbread_cdram_8888` | `842` | `1,521` | `1,582` | `1,561` | `1,685` | **`23.4`** | **`0.19%`** of `12,617.4 µs/L` (**539x faster**) |
| `960_min_fbread_main_8888` | `864` | `4,019` | `4,059` | `4,091` | `4,163` | **`20.6`** | **`0.16%`** of `12,587.7 µs/L` (**611x faster**) |

- Both passed `0`-draw sentinel (`112233`) and `1`-layer readback (`e0a040`) (`px_fails=0 rc=0`).
- **Conclusion**: **The `__nativecolor` framebuffer read itself is virtually free on SGX543 (`~0.02 ms/layer`)**. **`99.8%` of the `12.6 ms/layer` cost in `quick_tex_read_f` is the rest of `quick_read_f.cg`'s shader ALU/branching.** (MAIN adds a fixed `~2.5 ms` surface load/store penalty over CDRAM on `L1`, not per-layer.)

### Run 1b — Probe 1 (`kzodg_probe_plugin.suprx` `e6f2f6a3...`, Read-Only Under Stock Adrenaline)

Both games ran cleanly from XMB -> menu -> level/race (plus NFS's full intro movie) and closed Adrenaline cleanly.

| Game | Samples | Phase | Free User RAM | Free CDRAM | Free Phycont | Steady Clocks (CPU/GPU/Bus/Xbar) | Framebuffer |
| --- | ---: | --- | ---: | ---: | ---: | --- | --- |
| **God of War: Chains of Olympus** | `63` | XMB / menu / gameplay | `31.0 MiB` (`31,744 KiB`) | `4.0 MiB` (`4,096 KiB`), **dips to `2.0 MiB`** at `t=45.8s, 56.1s` | `23.0 MiB` (`23,552 KiB`) | **`333 / 222 / 222 / 111 MHz`** | `480x272@512 fmt=0 base=0x74000000` |
| **Need for Speed: Underground Rivals** | `125` | XMB / menu / race | `31.0 MiB` (`31,744 KiB`) | `4.0 MiB` (`4,096 KiB`), **dips to `2.0 MiB`** at launch + **continuously `t=117.8–175.7s` (58 s intro movie)** | `23.0 MiB` (`23,552 KiB`) | **`333 / 222 / 222 / 111 MHz`** | `480x272@512 fmt=0 base=0x74000000` |

- **PSP RAM blocks confirmed in both games**: `0x70000000` (`32 MiB`), `0x72000000` (`16 MiB`), `0x73000000` (`16 MiB`), `0x74000000` (`1 MiB`, active `pspemu` framebuffer).
- **Clock impact**:
  - **GPU (`222 MHz`) and Bus (`222 MHz`)** match our standalone Probe 2/3 measurements.
  - **CPU (`333 MHz` vs `444 MHz`)** is **25% slower** in stock Adrenaline than our standalone app.
  - **Xbar (`111 MHz` vs `166 MHz`)** is **33% slower** in stock Adrenaline than our standalone app — memory-bus-bound work and CPU list parsing will be slower in real games unless clocks are raised.
- **Note on save states**: `STATE91`/`STATE90` were not loaded because stock Adrenaline has no `nativeres.prx` loaded; walking the playbooks covered XMB, menu, movie, and level/race safely in one start each (`STATE00`/`STATE90`/`STATE91` verified untouched).

### Run 1a — Probe 2 Matrix (34 configs x 30 reps, Verified `444/222/222/166 MHz`)

| Config | L0 (µs) | L1 (µs) | L2 (µs) | L4 (µs) | L8 (µs) | Slope (µs/L) | Pixel Check (`L1`) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `960_flat_cdram_8888` | `864` | `1,209` | `1,193` | `1,275` | `1,409` | `28.6` | PASS (`e0a040`, L0 `112233`) |
| `960_flat_main_8888` | `853` | `2,167` | `2,214` | `2,348` | `2,371` | `29.1` | PASS (`e0a040`, L0 `112233`) |
| `960_flat_cdram_565` | — | `1,158` | `1,201` | `1,283` | `1,291` | `19.0` | `00e508` vs `00451c`* |
| `960_flat_main_565` | — | `1,577` | `1,624` | `1,690` | `1,852` | `39.3` | `00e508` vs `00451c`* |
| `960_flat_cdram_dcdram_nols` | — | `1,223` | `1,203` | `1,272` | `1,372` | `21.3` | PASS (`e0a040`) |
| `960_flat_cdram_dcdram_ls` | — | `2,142` | `2,175` | `2,375` | `2,531` | `55.6` | PASS (`e0a040`) |
| `960_flat_cdram_dmain_nols` | — | `1,233` | `1,218` | `1,257` | `1,374` | `20.1` | PASS (`e0a040`) |
| `960_flat_cdram_dmain_ls` | — | `3,690` | `3,770` | `3,736` | `3,850` | `22.9` | PASS (`e0a040`) |
| `960_flat_main_dmain_nols` | — | `2,190` | `2,238` | `2,248` | `2,413` | `31.9` | PASS (`e0a040`) |
| `960_flat_main_dmain_ls` | — | `5,020` | `5,060` | `5,097` | `5,228` | `29.7` | PASS (`e0a040`) |
| `960_tex_pt_cdram_c8888_tcd` | — | `1,262` | `1,327` | `1,391` | `1,484` | `31.7` | PASS (`e0a040`) |
| `960_tex_bl_cdram_c8888_tcd` | — | `1,285` | `1,301` | `1,371` | `1,490` | `29.3` | PASS (`e0a040`) |
| `960_tex_pt_cdram_c8888_tmn` | — | `1,310` | `1,335` | `1,373` | `1,522` | `30.3` | PASS (`e0a040`) |
| `960_tex_bl_cdram_c8888_tmn` | — | `1,255` | `1,302` | `1,333` | `1,479` | `32.0` | PASS (`e0a040`) |
| `960_tex_pt_main_c8888_tcd` | — | `2,185` | `2,230` | `2,346` | `2,428` | `34.7` | PASS (`e0a040`) |
| `960_tex_pt_main_c8888_tmn` | — | `2,519` | `2,585` | `2,682` | `2,688` | `24.1` | PASS (`e0a040`) |
| `960_tex_bl_cdram_565_tcd` | — | `1,217` | `1,275` | `1,339` | `1,428` | `30.1` | PASS (`e7a242`) |
| `960_tex_bl_cdram_565_tmn` | — | `1,265` | `1,297` | `1,247` | `1,485` | `31.4` | PASS (`e7a242`) |
| `960_tex_bl_cdram_p8_tcd` | — | `1,255` | `1,232` | `1,360` | `1,464` | `29.9` | PASS (`e0a040`) |
| `960_tex_bl_cdram_p8_tmn` | — | `1,275` | `1,254` | `1,291` | `1,445` | `24.3` | PASS (`e0a040`) |
| `960_flat_blend_cdram_8888` | — | `1,575` | `1,837` | `2,597` | `3,941` | `338.0` | PASS (`e0a040`) |
| `960_flat_blend_main_8888` | — | `4,044` | `4,099` | `4,130` | `4,650` | `86.6` | PASS (`e0a040`) |
| `960_tex_blend_cdram_8888` | — | `1,696` | `2,121` | `3,236` | `5,426` | `532.9` | PASS (`e0a040`) |
| `960_tex_blend_main_8888` | — | `4,221` | `4,468` | `4,818` | `5,752` | `218.7` | PASS (`e0a040`) |
| `960_tex_blend_cdram_565` | — | `1,591` | `2,103` | `3,238` | `5,404` | `544.7` | `00e508` vs `00451c`* |
| `960_tex_blend_main_565` | — | `2,662` | `2,770` | `3,259` | `5,465` | `400.4` | `00e508` vs `00451c`* |
| `960_tex_atest_cdram_8888` | — | `4,624` | `7,771` | `14,117` | `26,572` | `3,135.4` | PASS (`e0a040`) |
| `960_tex_atest_main_8888` | — | `6,348` | `9,149` | `14,838` | `27,218` | `2,981.4` | PASS (`e0a040`) |
| `960_tex_fbread_cdram_8888` | — | `14,341` | `27,045` | `52,460` | `102,663` | `12,617.4` | PASS (`df9f40`) |
| `960_tex_fbread_main_8888` | — | `14,945` | `27,538` | `52,785` | `103,059` | `12,587.7` | PASS (`df9f40`) |
| `480_flat_cdram_8888` | `711` | `822` | `817` | `847` | `800` | `-3.1` | PASS (`e0a040`, L0 `112233`) |
| `480_flat_main_8888` | — | `1,037` | `1,002` | `980` | `1,072` | `5.0` | PASS (`e0a040`) |
| `480_tex_blend_cdram_8888` | — | `903` | `1,101` | `1,423` | `1,924` | `145.9` | PASS (`e0a040`) |
| `480_tex_blend_main_8888` | — | `1,683` | `1,705` | `1,787` | `2,220` | `76.7` | PASS (`e0a040`) |

\* Real Vita `SCE_GXM_COLOR_FORMAT_U5U6U5_BGR` writes `0x00e508` (B high, R low); Vita3K 4691 reverses R/B (`0x00451c`).

### Run 1a — Probe 5 Results

- **5A (`0B` P4 nibble order)**: `LOW_NIBBLE_FIRST`, `0/256` mismatches (**PASS**).
- **5B (`0C` 1.5 MiB copy, 10 reps, 6/6 `ok=1`)**: `transfer_u8888_main_to_cdram` `1.227 ms` (`1,222 MiB/s`), `dmac_memcpy` `1.620 ms` (`925 MiB/s`), `transfer_convert_8888_to_565` `1.812 ms` (`413 MiB/s`, `ok=1`), `transfer_u8888_main_to_main` `2.210 ms` (`678 MiB/s`), `transfer_alias_u565` `2.416 ms` (`620 MiB/s`), uncached `cpu_memcpy` `19.257 ms` (`77 MiB/s`).
- **5C (`0E` instancing)**: **fails on hardware, cause unknown** (`0/64` sprites, wrote `000000`). Omitted from Run 1b.

### Proven Run 1a Crash Root Cause & Restoration

- **Root cause**: `ctx->fragmentProgram` (`ctx+0x044 = 0x81300278`) use-after-free left dangling by `probe5_0e`, dereferenced by Sony's `SceGxm` (`pc=0xe0085b88`, `r3=0x87000000`, `DFAR=0x8700001c`, `DFSR=0x000000f5`) during `ge-gxm/src/gxm.c:context()` -> `sceGxmSetFragmentTexture()`. Fixed in Run 1b by running Probe 3 first and adding `probe_gpu_reset_context()`. `ge-gxm` was not at fault and was not modified.
- **Console restoration (Run 1b)**: `ur0:tai/config.txt` verified byte-identical (SHA-256 `be42b5d142cfe1b902aa2f5f48d3bfa05920d07d04a6f0fbfdca72fdc6c17556`), `ur0:tai` (`34` entries), `ux0:pspemu/seplugins` (`8` entries), `ux0:pspemu/PSP/SAVESTATE` (`3` entries: `STATE00`/`STATE90`/`STATE91`) identical; `kzodg_probe_plugin.suprx`, `gebench-guard.suprx`, `KZODG0001`, `VITACT001`, and the approved old crash dump removed.

### Vita3K 4691 Divergences Found on Hardware

1. `U5U6U5_BGR` color target: real Vita `0x00e508` (B high) vs Vita3K `0x00451c` (R high).
2. `transfer_convert_8888_to_565`: real Vita `ok=1` (`413 MiB/s`) vs unimplemented in Vita3K 4691.
3. Probe 5E instancing (`indexWrap=6`): real Vita fails (`000000`) vs Vita3K passes (`64/64+8/8`).
4. `sceGxmSetFragmentTexture` dangling `ctx->fragmentProgram`: real Vita aborts vs Vita3K ignores it.
5. 0-draw render targets: real Vita preserves `112233` sentinel vs Vita3K zeroes on begin.

---

## ESTIMATE

### 1. Why Real `main_merged_main` (`52.10 ms`) Exceeded the `20–30 ms` Fill Estimate

- Fill subtotal (`~19.7 ms` CDRAM / `~21–22 ms` MAIN) predicted **`P10` (`12.39 ms`)** almost exactly (`12.32 ms` CDRAM / `13.27 ms` MAIN measured!).
- The remaining gap is inside **`main_only` (`38.79 ms` CDRAM / `39.05 ms` MAIN vs `~6.6 ms` fill subtotal)**: **`~32 ms` is vertex (`11.6 ms`) + per-draw / shader ALU overhead** across `578` draws inside `ge-gxm`'s `quick_short_f` / `quick_short_tested_f` shaders.

### 2. Hardware S8D24 Stencil + Fixed-Function `P10` Estimate

Using measured `main_merged` (`51.75 ms` CD / `52.10 ms` MN), replacing `P10` (`12.32 ms` CD / `13.27 ms` MN) with fixed-function blend (`0.982 L` -> `0.52 ms` CD / `0.22 ms` MN slope), and showing S8D24 load/store deltas (`+0.92 ms` CD/CD, `+2.46 ms` CD/MN, `+2.83 ms` MN/MN):

| Scenario | CDRAM (ms) | MAIN (ms) |
| --- | ---: | ---: |
| `P10` -> fixed-func + hw S8D24 (1 merged scene, no extra l/s) | `~39.95` | `~39.04` |
| `P10` -> fixed-func + hw S8D24 (with 1 extra S8D24 l/s) | `~40.87` (CD/CD) / `~42.41` (CD/MN) | `~41.87` (MN/MN) |
| If `P08` fb-read (`0.058 L`) also moves to S8D24 (`-0.70 / -0.72 ms`) | `~39.25` (1 sc) / `~40.17` (l/s) | `~38.32` (1 sc) / `~41.15` (l/s) |

- **Takeaway**: Moving GE stencil to hardware S8D24 + fixed-function `P10` **cannot by itself** reach `33.3 ms` (`30 fps`) while `main_only` (`578` draws) stays at `39.0 ms` under `ge-gxm`'s current `quick_*_f.cg` shaders.
- **What breaks if a game later reads alpha**: Any subsequent texture sample, `TRXKICK` copy, display read, or alpha-reading blend/test sees stale/wrong `color.a` instead of the GE stencil bits stored in S8D24.
- **General rule for when hardware S8D24 stencil is safe**: Use hardware S8D24 stencil **only** when the target's alpha channel is never read back externally (no subsequent texture sample, `TRXKICK`, display, or color-alpha blend/test depends on it) and stencil bits are consumed solely by GE stencil test/ops within that target — otherwise flush/sync stencil back into `color.a` before the external read.

### 3. Plan B Summary (Per `> 45 ms` Gate Rule — Requires Separate Approval)

- Drawing at `960x544` directly on the PSP's GE chip (paused by Roland on 29 Dec 07:10; needs a new decision).
- Prior handover **ESTIMATE**: median `28 ms` (`23 ms` earlier), `61%` of `949` recorded 3D frames under `33.3 ms`; God of War estimated `36–49 ms` with older rates. Video memory capacity (`edram=200000` unverified) and per-draw cost remain unmeasured.

---

## HOST

- `cargo test -p nativeres-core`: **896 passed, 0 failed**
- `ge-gxm` `sh tools/build.sh host`: **142 passed, 0 failed**
- `kzodg_probe_plugin` `test_host`: **PASS** (strictly read-only imports)
- `kzodg_probe` `test_host` on GoW `11953`: **PASS** (`passes=17 main=3 effect=14 snaps=7 snap_bytes=565248 stalls=3`, `filtered: orig=75600 only=73072 merged=75371`)
- **GoW `11953` main-pass 960x544 layers (`9,222` PRIMs, `14.060 L`)**: opaque `2.894 L`, blended `8.979 L`, alpha-tested `0.145 L`, fb-read `1.040 L` (`P10` `0.982 L`, `P08` `0.052 L` + `0.006 L`), depth-clear-only `1.002 L`.
- **Orange sky triangles in `11953` (report only, not fixed)**: first draw `prim#1037` (`word=13458`, `P08` main pass, 24-draw alpha-tested `CLUT4` strip batch `prim#1037..1060`, `TBP0=0x080cc240`, orange `CBP=0x080cc200`), `37,288` px at 960x544 (`0.071 L`, `< 0.25 ms`).

---

## VITA3K (official build 4691, commit `8041ef142`, `high-accuracy: true`)

> Emulator timings (`emu_only=1`) are excluded from M0 gate decisions.

- **New build `kzodg_probe_vita3k.vpk` (`23f5beb9...`) — Repeat Determinism Check**:
  - Run 1 (`13.5s`, exit `0`): `VITA3K CHECK: PASS`, `exact=130560/130560`, `mrg_cd_scenes=1`, `mrg_mn_scenes=1`, `PROBE2_MIN_FBREAD done px_fails=0 rc=0`, `DONE rc=0 cleanup=0`.
  - Run 2 (`12.8s`, exit `0`): **`130,560 / 130,560 exact` (`mean=0.000`, `max=0`)** vs Run 1 across `full_1x`, `merged_1x`, and `merged_2x_down`, identical CRCs (`8a0e6dcb`, `c5c96771`, `e1bfc9f9`).
  - **Why PSNR changed (`27.77 -> 28.36 dB` at 1x, `27.13 -> 25.44 dB` at 2x)**: NOT random run-to-run drift. The earlier build (`4c7c0c4e...`) ran Probe 3 on a **dirty `SceGxmContext`** left behind by Probe 2 and Probe 5 (freed `p5b-tex`/`p5b-pal`/`vp`/`fp` slots; `main_merged_cdram` CRC differed `82c4ef94` vs `c5c96771`). The new build (`23f5beb9...`) runs Probe 3 first on a fresh zeroed context and resets it between sub-runs.
