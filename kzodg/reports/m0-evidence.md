# KZODG Milestone M0 Evidence Ledger

Status: **M0 Complete (`STOP`, `52.10 ms`) | M0.5 Complete (`CHOOSE`, `B4 b2b = 22.17 ms`, `B5 b2b = 31.52 ms`) | M0.6 Ready on PC (`VITA3K CHECK: PASS`, Awaiting Vita Approval for `723593a7...`)**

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
| `kzodg_probe_vita3k.vpk` (Run 1b) | `500,019` | `23f5beb95d67ae9ae799f18f6e45031da7cec01b01d065f112093e721e0aa833` | **PASS** (deterministic across repeat runs) |
| `kzodg_probe.vpk` (M0.5, superseded `c593c5c`) | `516,828` | `149c6034cf69f938b03d81634c122bf11f893a3e95114d7d6abf34348db51a78` | Not approved: reused `ge-gxm`'s `DF32` surface |
| `kzodg_probe_vita3k.vpk` (M0.5, superseded `c593c5c`) | `516,853` | `b73658bb7236a72940bb5509c1fd60c728212f078a097fd0835d6a786b0f0d0f` | Superseded by `84a26571...` |
| `kzodg_probe.vpk` (M0.5 final) | `520,314` | `2614b8be7ef413425d1b400bc4659239207934a9cf0aea371f78a67e211b1ec4` | **PASS** on physical Vita (`DONE rc=0 cleanup=0`, `VALID`) |
| `kzodg_probe_vita3k.vpk` (M0.5 final) | `520,307` | `84a26571d50de7b69d5162ea6b9c7742fd7ef725f5b970cb16cae0b01fb6256d` | **PASS** in Vita3K 4691 (incl. stencil proof & PNG check) |
| `kzodg_probe.vpk` (M0.6) | `532,125` | `723593a7e2d21a6823890523ff870c6302798f0a65ddaec79863adfeab748079` | Ready — awaiting Roland's approval before physical Vita run |
| `kzodg_probe_vita3k.vpk` (M0.6) | `532,156` | `37f35acd94d56a903e7aab8c410d208855de0cba4fc3a37f2c95868c74dd175d` | **PASS** in Vita3K 4691 (`GOW_STENCIL_B6 VALID`, `B6 mean_x100=463`) |

#### M0.5 New `.gxp` Shaders (compiled from `kzodg/probes/app/shaders/*.cg`, `COMPILE_GXP_RC=0`, `GXP\0`)

| Shader | Size (bytes) | SHA-256 |
| --- | ---: | --- |
| `kzodg_fbread_inc_f.gxp` | `284` | `d9d70414a4c276ab82f5ec3d77422fc845249c97de610e7e5c36764aa5570887` |
| `kzodg_flat_col_f.gxp` | `204` | `9c5a8c8d019cd3eac783603a0347ebf1434b259d967c3ddd75dee160afdfd75f` |
| `kzodg_simple_fbread_f.gxp` | `432` | `4e5b9a6fb5a6f6d74a433a38dd180f95a03f154dc0cfe71b57ae9a672e653792` |
| `kzodg_simple_tex_atest_f.gxp` | `476` | `17eef54967d346764cf6375eb39148c5ce3bc8962dd809ecb4c9939f731ef2bf` |
| `kzodg_simple_tex_f.gxp` | `336` | `c35bd202261e0f5114630ca961a9ed30242003e0da8f464c088b34e792535a2a` |
| `kzodg_simple_tex_fog_atest_f.gxp` | `572` | `9960c661ac6bbbc03f7039b9b1d808a75e293e6aa323d190757c814c842f68bf` |
| `kzodg_simple_tex_fog_f.gxp` | `444` | `5b332ed3e8e9c7a2ece4701566d4a00923a167b09a405c339cf881f1fcbe48a2` |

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

| Config | L0 (µs) | L1 (µs) | L2 (µs) | L4 (µs) | L8 (µs) | Slope (µs/L)* | `L1 - L0` Upper Bound |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `960_min_fbread_cdram_8888` | `842` | `1,521` | `1,582` | `1,561` | `1,685` | `23.4` (unreliable*) | **`~0.68 ms`** (`679 µs`) |
| `960_min_fbread_main_8888` | `864` | `4,019` | `4,059` | `4,091` | `4,163` | `20.6` (unreliable*) | **`~3.16 ms`** (`3,155 µs`) |

- Both passed `0`-draw sentinel (`112233`) and `1`-layer readback (`e0a040`) (`px_fails=0 rc=0`).
- **Correction (overstated earlier claim removed)**: Earlier versions of this ledger claimed the framebuffer read itself was `"almost free (~0.02 ms/layer)"` and `"539x/611x faster"`. That is **not proven**: `23 µs` for `522,240` pixels is faster than an opaque flat layer (`28.6 µs`), so lower layers were likely removed as hidden (HSR) because `kzodg_min_fbread_f` returned the input unchanged. `L1 - L0` only gives an upper bound: **`~0.68 ms` CDRAM** (`1,521 - 842 µs`) and **`~3.16 ms` MAIN** (`4,019 - 864 µs`). M0.5 Part A re-measures this with a shader that increments RGB by `+1/255` per layer and verifies all `N` layers ran.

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
- **Hypothesis (corrected)**: Probe 2's cheap textured blend (`532.9 µs/L` CDRAM, `218.7 µs/L` MAIN slope) used `nativeres_texture_tint_f`, **not** `quick_short_f`. Therefore, blaming `ge-gxm`'s `quick_short_f` / `quick_short_tested_f` shader ALU for the gap between `main_only` (`38.79 ms` CDRAM / `39.05 ms` MAIN) and the `~6.6 ms` Probe 2 fill subtotal (`+ vertex 11.6 ms`) is a **hypothesis** until `quick_short_f` is timed directly against `nativeres_texture_tint_f` in M0.5 Part A.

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

---

## M0.5 PC Preparation (NO Physical Vita Run Yet)

### Shader-Swap Design (Zero Changes to `ge-gxm`)

- **Mechanism**: Link-time `-Wl,--wrap=sceGxm*` wrappers (`25` wrapped symbols, including `sceGxmShaderPatcherRegisterProgram` / `sceGxmShaderPatcherUnregisterProgram`, `Create*`/`Release*Program`, scene begin/end, state setters, uniform reservation, and `sceGxmDraw`) implemented inside `kzodg/probes/app/probe_swap.c`. `ge-gxm` remains completely clean and unmodified.
- **1-scene recorder**: Captures one live `main_merged` scene (`scale=2`, `quick`, MAIN memory) from `ge-gxm` into an in-memory command stream + uniform blob (preserving cached uniforms across consecutive same-FP draws when `ge-gxm` omits redundant `ReserveFragmentDefaultUniformBuffer` calls).
- **Modes timed at `333/222/222/111 MHz`** (with only `B1` repeated at `444/222/222/166 MHz`):
  - `B1_base`: original `ge-gxm` fragment programs + uniforms (CRC-verified against the live buffer on the visible `960x544` rect row-by-row after a `0x00000000` full-screen clear).
  - `B2_no_frag`: `SCE_GXM_FRAGMENT_PROGRAM_DISABLED` (vertex + tiling cost).
  - `B3_flat`: `kzodg_flat_col_f.gxp` for every GE draw.
  - `B4_lower_bound`: `kzodg_simple_tex_f.gxp` (`tex2Dproj * color`) for textured draws, `kzodg_flat_col_f.gxp` for untextured, and `P10` converted to fixed-function `ONE + SRC_ALPHA` blend on a **dedicated MAIN-memory `S8D24` depth-stencil surface** (`2,228,224` B, `stride=1024`, `th=544`, matching `ge-gxm`'s background depth and force load/store modes). **Correction**: earlier commit `c593c5c` wrongly claimed `B4`/`B5` used an `S8D24` plane, but `emit_recorded_scene()` actually reused `ge-gxm`'s `SCE_GXM_DEPTH_STENCIL_FORMAT_DF32` surface (`ge-gxm/src/surfaces.c:139`), which has **no stencil plane**. `B1`–`B3` keep the original `DF32` surface; `B4`/`B5` now allocate and use their own `S8D24` surface with `cmpMask=0xff`.
  - `B5_realistic`: as `B4`, but draws requiring fog, alpha test, or non-`P10` framebuffer read keep matching minimal shaders (`kzodg_simple_tex_fog_f`, `kzodg_simple_tex_atest_f`, `kzodg_simple_tex_fog_atest_f`, `kzodg_simple_fbread_f`); `fallback` draws (`pixel_quick_textured_f`) keep their original shader.
- **Timing split**: `M05_SINGLE` now logs `min/med/max` for `cpu_*` (CPU recording/submission time before `sceGxmEndScene`), `vx_*` and `px_*` (**measured from `sceGxmEndScene`**, matching `ge-gxm`'s `52.10 ms`), and `tot_px_*` (total including CPU). `M05_B2B` logs `per_pic_us`, `cpu_per_pic_us`, `wait_per_pic_us`, and `limit=CPU|GPU` (`60` pics on Vita, `8` in Vita3K fast mode, `ahead=4`).
- **Stencil proof & picture check**: Before timing `B4`, GoW renders `B4` untimed with `skip_p10`, `p10_ref=0x20`, and `p10_ref=0x10`; `changed_0x20 == 0 && changed_0x10 > 0` must hold or `B4`/`B5` are logged `INVALID`. After timing `B1`, `B3` (GoW), `B4`, and `B5`, the target is cleared and drawn once to log `M05_PIC` (`crc`, `nonblack`, `mean_x100`, `max_diff` vs `B1`), saving `B1`/`B4`/`B5` locally as `PIXF` (gitignored PNGs on PC).
- **Part A (`run_probe_m05_a`, `960x544`, MAIN, `0/1/2/4/8` layers, `30` reps)**: `quick_short_f`, `quick_short_tested_f`, and `nativeres_texture_tint_f` (all alpha-blended so no layer can be HSR-culled), `kzodg_fbread_inc_f` (`+1/255` per channel per layer, exact pixel match proves all `N` layers ran), and `P10` fixed-function blend + hardware S8D24 stencil (`ls` and `nols`).

### Exact Draw-Category Counts (`M05_CATS`) & `B5` Inaccuracies

| Frame | `scenes` | `draws` | `helper` | `fallback` | `plain` | `tex` | `fog` | `atest` | `fog_atest` | `p10_s8d24` | `fbread_other` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **GoW `11953`** | `1` | `607` | `13` | `1` | `1` | `83` | `483` | `4` | `10` | `8` | `4` |
| **NFS Carbon `21780`** | `1` | `303` | `1` | `18` | `7` | `77` | `122` | `4` | `74` | `0` | `0` |

- GoW `M05_READ_DRAW` identified all `12` `quick_textured_read_f` draws:
  - `idx=540..543` (`4` draws, `P08`): `p10=0`, `st=(-1,256,1,0)`, `ao=(0,0,16)` (writes GE stencil value `16` into `color.a`).
  - `idx=579..586` (`8` draws, `P10`): `p10=1`, `st=(16,16,1,16)`, `sf=df=(0,0,0)`, `ao=(1,0,0)` (constant-factor blend, `KEEP` stencil).
- **Draws/features still NOT drawn accurately in `B5`**:
  1. GE texture functions (`DECAL`, `BLEND`, `ADD`, `REPLACE` alpha rules) are simplified to `tex2Dproj * color`.
  2. Specular color add (`vSpecular`) and 2x RGB doubling (`part.z`) are omitted.
  3. GE 8-bit color truncation/dithering and `least` / `fixedSource` / `alpha` overrides are omitted.
  4. Fragment-level sub-tile pixel scissor is omitted (`uScissorClip` stays in the vertex shader).
  5. `P08`'s `4` stencil-write fb-read draws (`idx=540..543`) use `kzodg_simple_fbread_f` (minimal alpha-blend `__nativecolor`) instead of writing `alpha=16` stencil bits into the target; `P10`'s `8` draws (`idx=579..586`) test against a synthetic `0x10` stencil plane written during the initial helper draw with fixed-function `ONE + SRC_ALPHA` blend.
  6. `fallback` draws (`1` in GoW, `18` in NFS, using `pixel_quick_textured_f`, `ubuf=304`) keep their original shader unchanged.

### HOST & VITA3K Results (M0.5 Final Build)

- **HOST (`test_host`)**:
  - GoW `11953`: **PASS** (`passes=17 main=3 effect=14 snaps=7 snap_bytes=565248 stalls=3`, `orig=75600 only=73072 merged=75371`).
  - NFS Carbon `21780` (`nfs21780.gep`, `2,198,780 B`, `writes=2`, `blobs=5,120`): **PASS** (`passes=3 main=2 effect=1 snaps=0`, `orig=32727 only=11168 merged=32713`).
- **VITA3K 4691 (`kzodg_probe_vita3k.vpk`, `84a26571...`, `37.0s`, exit `0`) — `VITA3K CHECK: PASS`** *(emulator timings excluded from hardware gate)*:
  - `INIT rc=0`, `DONE rc=0 cleanup=0`, memory flat across every stage (`167,936 KiB` user, `94,208 KiB` CDRAM, `26,624 KiB` phycont).
  - `M05A done px_fails=0 rc=0`: all `30/30` entries `px_ok=1` (`layers=0` `112233`, blended `L1` `c89444`, `P10_LS` `c89345`/`c79444`, `P10_NOLS` `6d6654`/`6d6653`, and `m05a_fbread_inc_main` exact on `L1=050709`, `L2=080a0c`, `L4=0e1012`, `L8=1a1c1e`).
  - **Dedicated `S8D24` allocation**: `M05_S8D24 stride=1024 th=544 bytes=2228224 orig_fmt=00044000 fload=0 fstore=4 rc=0` (both GoW & NFS).
  - **GoW `11953` stencil proof**: `M05_STENCIL_PROOF tag=gow pass=1 status=VALID crc_nop10=f3416fe6 crc_0x20=f3416fe6 changed_0x20=0 crc_0x10=2c260f0a changed_0x10=495130` (`94.8%` of visible `522,240` px).
  - GoW `11953` 1x/CRC: `M05_VERIFY_1X scenes=1 exact=130560/130560 max_diff=0`, `M05_CRC_CHECK tag=gow w=960 h=544 stride=1024 live=f1480dbf b1=f1480dbf crc_match=1`.
  - NFS Carbon `21780` 1x/CRC: `M05_VERIFY_1X scenes=1 exact=130560/130560 max_diff=0`, `M05_CRC_CHECK tag=nfs w=960 h=544 stride=1024 live=7f949a8a b1=7f949a8a crc_match=1`.
  - **Picture checks (`M05_PIC`, `960x544 = 522,240` px)**:

    | Frame | Mode | CRC | `nonblack` | `mean_x100` vs `B1` | `max_diff` vs `B1` |
    | --- | --- | --- | ---: | ---: | ---: |
    | GoW `11953` | `B1_base` | `f1480dbf` | `522,240 / 522,240` | `0` | `0` |
    | GoW `11953` | `B3_flat` | `96cb0f45` | `522,240 / 522,240` | `19,345` | `254` |
    | GoW `11953` | `B4_lower_bound` | `2c260f0a` | `522,240 / 522,240` | `1,705` | `255` |
    | GoW `11953` | `B5_realistic` | `6aee5731` | `522,240 / 522,240` | `1,726` | `255` |
    | NFS `21780` | `B1_base` | `7f949a8a` | `502,694 / 522,240` | `0` | `0` |
    | NFS `21780` | `B4_lower_bound` | `9d8f5490` | `500,186 / 522,240` | `2,753` | `234` |
    | NFS `21780` | `B5_realistic` | `b2d11b46` | `501,820 / 522,240` | `2,608` | `224` |

  - **Visual inspection (local gitignored PNGs, never pushed)**: All 6 pictures (`gow_b1.png`, `gow_b4.png`, `gow_b5.png`, `nfs_b1.png`, `nfs_b4.png`, `nfs_b5.png`) show complete scenes with no missing geometry. `B4`/`B5` are darker than `B1` due to omitted `part.z` 2x RGB doubling; GoW `B4`/`B5` also show the full-screen `P10` blur (`495,130` px shaded by hardware `S8D24` stencil `EQUAL 0x10`) under the crisp HUD. Note: NFS `21780` is a Crew House garage menu scene (303 draws, 0 stencil), not a race frame.

### ESTIMATE (PC Estimate for GoW `11953` `B4` & `B5` — NOT the Gate Verdict)

From physical Vita Run 1b (`main_merged_main = 52.10 ms`, `main_only_main = 39.05 ms`, `vx = 11.77 ms` overlapping, `P10 = 13.27 ms` MAIN, `P08 = ~0.72 ms` slope-adjusted, Probe 2 `nativeres_texture_tint_f` MAIN blend `0.219 ms/L`) and M0.5 `M05_CATS`:

| Mode | Under ALU Hypothesis (single / b2b) | If State/Cache-Bound (single / b2b) | Notes |
| --- | ---: | ---: | --- |
| **`B4` (`LOWER BOUND`)** | `~17–25 ms` / `~15–22 ms` | `~25–35 ms` | Replaces `quick_short_*` (`578` draws) with `tex*color` + `P10` (`8` draws) to fixed-func + hw S8D24; omits fog, alpha test, and `P08` fb-read |
| **`B5` (`REALISTIC`)** | `~19–30 ms` / `~17–27 ms` | `~27–38 ms` | Adds `483` fog draws, `14` alpha-test (`discard`) draws, `4` minimal `P08` fb-read draws, and `1` `pixel_quick_textured_f` fallback draw |

- **Clock caveat**: Stock Adrenaline runs at **`333/222/222/111 MHz`** (`XBAR 111 MHz` is 33% slower than Run 1b's `166 MHz`, and CPU is 25% slower). Memory-bus-bound main-memory reads/writes could push real Vita numbers toward the upper end of each range.
- **Status**: **ESTIMATE only** (pre-run). See **PHYSICAL_VITA — M0.5** below for actual hardware measurements and verdict.

---

## PHYSICAL_VITA — M0.5 (`kzodg_probe.vpk` `2614b8be...`, Single Start, 0 Retries, `111.3s`)

### Verdict by Fixed Rule: **`CHOOSE`** (No Renderer Code Before Roland Decides)

- At **`333/222/222/111 MHz`** in MAIN memory (`60` pictures back to back, `ahead=4`, `limit=GPU`):
  - **GoW `B4` (`LOWER BOUND`)**: **`22.165 ms`** (`<= 33.3 ms`, so NOT final stop).
  - **GoW `B5` (`REALISTIC`)**: **`31.516 ms`** (`> 28.0 ms`, so NOT automatic GO).
  - **Estimated `B5` with remaining inaccuracies fixed** (below): **`~32.1–34.1 ms` b2b** (main pass alone; the 14 effect passes are drawn by the PSP's GE chip in the approved plan, not extra Vita GPU rendering work — only copying/uploading snapshots and showing them costs Vita time).

### Validity Checks & Console Restoration

- Pre-start height check confirmed `P3_SCENE` height `272` PSP lines (`544` at 2x) for both GoW (`512x272`) and NFS (`480x272`).
- `INIT rc=0`, `M05A done px_fails=0 rc=0` (`30/30` passed; `m05a_fbread_inc_main` exact: `L1=212325`, `L2=404244`, `L4=7e8082`, `L8=fafcfe`), `DONE rc=0 cleanup=0`.
- Memory flat across every stage (`164,864 KiB` user, `94,208 KiB` CDRAM, `26,624 KiB` phycont).
- Dedicated `S8D24`: `M05_S8D24 stride=1024 th=544 bytes=2228224 orig_fmt=00044000 fload=0 fstore=4 rc=0` (both GoW & NFS).
- **Hardware stencil proof**: `M05_STENCIL_PROOF tag=gow pass=1 status=VALID crc_nop10=7b40d298 crc_0x20=7b40d298 changed_0x20=0 crc_0x10=59ab5b73 changed_0x10=488115` (`93.5%` of `522,240` px).
- **`B1` vs live CRC**: GoW `live=cad4f0d4 b1=cad4f0d4 crc_match=1`; NFS `live=cf144b32 b1=cf144b32 crc_match=1`.
- **Clocks**: `333/222/222/111 MHz` everywhere except `gow_444` (`444/222/222/166 MHz`). All `M05_B2B` runs report **`limit=GPU`**.
- **Real Vita pictures (`M05_PIC`, `960x544 = 522,240` px + visual inspection of 6 local gitignored PNGs)**: all complete with no missing geometry (GoW `B1` clean with no orange sky triangles; `B4`/`B5` darker from omitted `part.z` 2x doubling, GoW `B4`/`B5` blurred by `P10` over `488,115` px under crisp HUD):
  - GoW: `B1` `cad4f0d4` (`522,021/522,240`), `B3` `77fc4ea6` (`522,240/522,240`, `mean_x100=19024`, `max_diff=255`), `B4` `59ab5b73` (`522,038/522,240`, `mean_x100=858`, `max_diff=234`), `B5` `09d8a572` (`522,045/522,240`, `mean_x100=884`, `max_diff=234`).
  - NFS: `B1` `cf144b32` (`508,598/522,240`), `B4` `263a4b5d` (`506,589/522,240`, `mean_x100=2592`, `max_diff=234`), `B5` `cb15bb4d` (`507,869/522,240`, `mean_x100=2446`, `max_diff=224`).
- **Console restored & verified**: `KZODG0001` uninstalled, `ux0:data/kzodg0001*` deleted, `ur0:tai/config.txt` byte-identical (`be42b5d142cfe1b902aa2f5f48d3bfa05920d07d04a6f0fbfdca72fdc6c17556`), `ur0:tai`/`seplugins`/`SAVESTATE` listings identical, `PC-QUIET.txt` removed.

### Part A — Cost per Layer (`960x544`, MAIN, `30` reps, `333/222/222/111 MHz`)

| Config | L0 (µs) | L1 (µs) | L2 (µs) | L4 (µs) | L8 (µs) | `(L8-L1)/7` (ms/L) | Steady `(L8-L4)/4` (ms/L) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `m05a_quick_short_blend_main` | `939` | `4,318` | `5,356` | `9,313` | `17,406` | **`1.87`** | **`2.02`** |
| `m05a_quick_short_tested_blend_main` | `915` | `6,603` | `9,445` | `15,432` | `27,704` | **`3.01`** | **`3.07`** |
| `m05a_nr_tex_tint_blend_main` | `916` | `4,631` | `4,633` | `5,158` | `6,093` | **`0.21`** | **`0.23`** |
| `m05a_fbread_inc_main` | `966` | `4,348` | `4,389` | `6,701` | `12,245` | **`1.13`** | **`1.39`** |
| `m05a_p10_ff_s8d24_ls_main` | `902` | `7,753` | `7,838` | `7,880` | `8,113` | `0.05` (ls-dominated) | `0.06` |
| `m05a_p10_ff_s8d24_nols_main` | `925` | `2,675` | `2,768` | `3,408` | `5,585` | **`0.42`** | **`0.54`** |

- **Hypothesis confirmed**: `quick_short_f` (`2.02 ms/L` steady) is **`~8.7×` slower** than `nativeres_texture_tint_f` (`0.23 ms/L` steady), directly explaining the old `39.05 ms` `main_only` (on `11.8 L` of main geometry).
- **`__nativecolor` read cost**: `m05a_fbread_inc_main` (`1.39 ms/L` steady, every layer pixel-verified) is **`~9×` cheaper** than `quick_tex_read_f`'s `12.59 ms/L` — `~89%` of `quick_tex_read_f` is shader ALU, while the framebuffer read/write itself is `~1.4 ms/L` in MAIN memory.
- **MAIN `S8D24` force load+store**: `ls L1 = 7.75 ms` vs `nols L1 = 2.68 ms` -> **`~5.08 ms`** penalty per scene that forces MAIN `S8D24` load+store.

### God of War `11953` — `B1` to `B5` (MAIN, `30` reps single / `60` pics `ahead=4` b2b, next to Run 1b `52.10 ms`)

| Mode (Clocks) | CPU min/med/max (ms) | `vx` min/med/max (ms)* | `px` min/med/max (ms)* | `tot_px` med (ms) | B2B `per_pic` (ms) | B2B `cpu` / `wait` (ms) | Limit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Run 1b `main_merged_main` (`444/222/222/166`) | — | `— / 11.77 / 11.92` | `— / 52.10 / 52.30` | — | — | — | — |
| Live `P3_SCENE` (`333/222/222/111`) | — | `12.43` | `52.62` | — | — | — | — |
| **`B1_base`** (`333/222/222/111`) | `14.37 / 14.50 / 14.66` | `12.87 / 13.11 / 13.35` | `53.71 / 54.03 / 54.40` | `68.49` | **`46.18`** | `15.09 / 31.09` | `GPU` |
| **`B2_no_frag`** (`333/222/222/111`) | `9.55 / 9.65 / 9.76` | `11.62 / 11.76 / 12.05` | `17.25 / 17.42 / 17.73` | `27.09` | — | — | — |
| **`B3_flat`** (`333/222/222/111`) | `10.52 / 10.62 / 10.78` | `11.70 / 11.93 / 12.33` | `18.61 / 18.81 / 19.11` | `29.41` | — | — | — |
| **`B4_lower_bound`** (`333/222/222/111`) | `11.42 / 11.52 / 11.66` | `11.92 / 12.10 / 12.40` | `28.07 / 28.34 / 28.74` | `39.86` | **`22.17`** | `13.15 / 9.01` | `GPU` |
| **`B5_realistic`** (`333/222/222/111`) | `14.53 / 14.67 / 14.83` | `12.83 / 13.00 / 13.37` | `38.39 / 38.57 / 38.87` | `53.25` | **`31.52`** | `15.71 / 15.81` | `GPU` |
| **`B1_base`** (`444/222/222/166`) | `13.10 / 13.22 / 13.32` | `12.39 / 12.62 / 12.82` | `53.01 / 53.23 / 53.52` | `66.42` | **`45.62`** | `13.79 / 31.83` | `GPU` |

\* `vx` and `px` are measured from `sceGxmEndScene` (matching Run 1b's `52.10 ms`). `B5` is **`31.8%` faster** than `B1` back to back (`31.52` vs `46.18 ms`), and the `B4 -> B5` jump is **`+9.35 ms` b2b** (`+10.23 ms` single `px`).

### Need for Speed `21780` (Garage Menu — NOT a Race, No Racing Conclusion)

| Mode (`333/222/222/111`) | CPU med (ms) | `vx` med (ms) | `px` min/med/max (ms) | `tot_px` med (ms) | B2B `per_pic` (ms) | B2B `cpu` / `wait` (ms) | Limit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Live `P3_SCENE` | — | `5.61` | `25.08` | — | — | — | — |
| **`B1_base`** | `7.26` | `6.00` | `25.23 / 25.44 / 25.90` | `32.73` | **`22.52`** | `8.13 / 14.39` | `GPU` |
| **`B4_lower_bound`** | `6.24` | `5.65` | `14.45 / 14.60 / 14.94` | `20.86` | **`12.26`** | `7.84 / 4.41` | `GPU` |
| **`B5_realistic`** | `7.25` | `6.02` | `22.27 / 22.68 / 23.31` | `29.97` | **`19.95`** | `8.15 / 11.80` | `GPU` |

### ESTIMATE — Cost to Fix Remaining `B5` Inaccuracies & Options

| Remaining `B5` Inaccuracy | Estimated Added Cost (b2b) | Basis |
| --- | ---: | --- |
| **2× RGB color doubling (`part.z = 2.0`, makes picture darker)** | **`+0.3 to +1.0 ms`** (compile-time `2x` half variant) | 0 extra uniforms (`saturate(c.rgb * 2.0h)`); `+1.5–3.0 ms` if runtime uniform |
| GE texture functions (`TCC_RGB`, `DECAL`/`BLEND`/`ADD`) | `+0.1 to +0.5 ms` | Per-mode shader variants |
| Specular color add (`vSpecular`) | `+0.2 to +0.8 ms` | Only on specular-enabled draws |
| Fragment sub-tile scissor | `~0.0 ms` | Already covered by vertex `uScissorClip` |
| Exact `P10` fixed factor + real `P08` `S8D24` stencil writes | `~0.0 to +0.3 ms` | 1 merged scene (`P08` drops `__nativecolor` for fixed-func `REPLACE`; `+2.5–5.1 ms` if forced `S8D24` l/s) |
| GE 8-bit color truncation/dithering | `0.0 ms` (GPU rounding) | `+8–15 ms` if bit-exact `floor(c*255)` is forced |
| **Total added to `B5` (`31.52 ms`)** | **`+0.6 to +2.6 ms`** | **`B5_fixed` ESTIMATE = `~32.1–34.1 ms` b2b (main pass alone)** |

- **Verdict impact**: **`CHOOSE` holds** — `B5_fixed` sits right at/above `33.3 ms` for the main pass alone (note: in the approved plan, the 14 effect passes are **not** extra work for the Vita's GPU because the PSP's GE chip draws them; only copying/uploading snapshots and showing them costs time on the Vita).
- **Options for Roland**:
  1. **Stop GXM/SGX 960×544 GoW-30fps**: `B5_fixed` `~32.1–34.1 ms` b2b main pass alone.
  2. **One targeted micro-probe on the `+9.35 ms` `B4 -> B5` fog gap**: test non-`precise` fog + `2x` doubling + shared/vertex fog to check if `B5_fixed` can drop toward `~24–27 ms` b2b.
  3. **Proceed to M1 with a lower target** (e.g., 20–25 fps GoW / 30 fps lighter games, or lower resolution such as `720x408`).
  4. **Revisit Plan B** (PSP GE at `960x544`, separate approval).

---

## M0.6 (Pre-Vita PC & Vita3K Verification — Awaiting Roland's Approval)

Throwaway probe code only (`kzodg/probes/app`), `ge-gxm` untouched (`a864ca5`), zero renderer code. Built for physical Vita at `333/222/222/111 MHz` (`kzodg_probe.vpk`: `532,125` B, SHA-256 `723593a7e2d21a6823890523ff870c6302798f0a65ddaec79863adfeab748079`). **Do NOT run on the physical Vita until Roland approves this SHA-256.**

### Pixel Shader Instruction Counts & Hashes (GXP Header `0x3c` Primary / `0x44` Secondary)

| Shader | Size (B) | Primary | Secondary | PA | Tmp | SHA-256 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| `kzodg_b6_p10_fix_f.gxp` | `368` | `8` | `0` | `112` | `6` | `62ed5dd1d85d1afbfa784e34553f8bf08df434e2103bf2705a0cdd48e4020ebe` |
| `kzodg_b6_replace_rgb_f.gxp` | `320` | `6` | `0` | `112` | `4` | `8e78cb93019f4dd2f3bc27f82da28362131323e81542a1dfe06bb1a4a6cf31ac` |
| `kzodg_b6_tex_2x_f.gxp` | `368` | `9` | `0` | `112` | `6` | `a8272cc4192ba8da219772c6a48eafcab758c80a1516bdeba177f32e566f261a` |
| `kzodg_b6_tex_atest_2x_f.gxp` | `508` | `18` | `1` | `112` | `6` | `f3c00177bc1c1ab444a9e1bedc1fb0f2be26f5c99db261a8796789c7d093df2d` |
| `kzodg_b6_tex_f.gxp` | `336` | `6` | `0` | `112` | `6` | `c35bd202261e0f5114630ca961a9ed30242003e0da8f464c088b34e792535a2a` |
| `kzodg_b6_tex_rgb_2x_f.gxp` | `368` | `9` | `0` | `112` | `6` | `393e30f95db89a273e6538ad6dbdeaf8c2244f5fc71748fe06c40ad461c6a01b` |
| `kzodg_b6_vxfog_tex_2x_f.gxp` | `392` | `10` | `0` | `112` | `8` | `a5fe909fd4b08f061daf0e0d1b851c2eaaed7654091ae4e41e68d5d335038e9d` |
| `kzodg_b6_vxfog_tex_atest_2x_f.gxp` | `532` | `19` | `1` | `112` | `8` | `bcd756afe0b32588476aeb7c495b98f0d9561ed857cb77640c81b267095d3cd0` |
| `kzodg_b6_vxfog_tex_rgb_2x_f.gxp` | `392` | `10` | `0` | `112` | `8` | `d76c8be0f133757a1fd64e2f720e3c5bed1e1f940b48ec27d77813463e9f68cf` |
| `kzodg_simple_tex_fog_noprecise_f.gxp` | `444` | `11` | `1` | `112` | `7` | `1675f87fdc003897edd2cf7ca5a7ffd04202eddbb012650c13d0815f07526964` |
| `kzodg_vxfog_tex_f.gxp` | `360` | `7` | `0` | `112` | `8` | `03ddad6b97c9627f7fc1ce99dfd43787cd270860a51c7a3f012202740d646f01` |
| `kzodg_simple_tex_fog_f.gxp` (M0.5) | `444` | `11` | `1` | `112` | `7` | `5b332ed3e8e9c7a2ece4701566d4a00923a167b09a405c339cf881f1fcbe48a2` |
| `kzodg_simple_tex_f.gxp` (M0.5) | `336` | `6` | `0` | `112` | `6` | `c35bd202261e0f5114630ca961a9ed30242003e0da8f464c088b34e792535a2a` |
| `kzodg_simple_tex_atest_f.gxp` (M0.5) | `476` | `15` | `1` | `112` | `6` | `17eef54967d346764cf6375eb39148c5ce3bc8962dd809ecb4c9939f731ef2bf` |
| `kzodg_simple_tex_fog_atest_f.gxp` (M0.5) | `572` | `20` | `2` | `112` | `7` | `9960c661ac6bbbc03f7039b9b1d808a75e293e6aa323d190757c814c842f68bf` |
| `kzodg_simple_fbread_f.gxp` (M0.5) | `432` | `15` | `0` | `112` | `6` | `4e5b9a6fb5a6f6d74a433a38dd180f95a03f154dc0cfe71b57ae9a672e653792` |
| `kzodg_flat_col_f.gxp` (M0.5) | `204` | `1` | `0` | `112` | `2` | `9c5a8c8d019cd3eac783603a0347ebf1434b259d967c3ddd75dee160afdfd75f` |
| `kzodg_fbread_inc_f.gxp` (M0.5) | `284` | `10` | `0` | `112` | `0` | `d9d70414a4c276ab82f5ec3d77422fc845249c97de610e7e5c36764aa5570887` |
| `kzodg_min_fbread_f.gxp` (M0) | `188` | `1` | `0` | `112` | `0` | `8a3783120fd47d3dc13e6b5f75f9d8191fb3f0a5a65dee8010d03ea5708d201b` |
| `nativeres_texture_tint_f.gxp` | `308` | `2` | `1` | `112` | `2` | `5f8e1c6a8e921e323efd4c08d7722b5a8e14887eb4d4804709cb833410043bfe` |
| `quick_short_f.gxp` (`ge-gxm`) | `560` | `12` | `9` | `112` | `6` | `1c2102c78cf221c8940220010021643f83a87c2ad0ef8b24148f996a40fdae69` |
| `quick_short_fog_f.gxp` (`ge-gxm`) | `656` | `17` | `10` | `112` | `7` | `7c27256fdc9eaf69f091e58b53e5cdc49c6ee4fb4140ef86bfa198a560ec3297` |
| `quick_short_tested_f.gxp` (`ge-gxm`) | `688` | `21` | `10` | `112` | `6` | `b2c2cf39854d7601e23adcb8a8cbe360f4834a8fc824d884b5357b1da6fd92b9` |
| `quick_short_fog_tested_f.gxp` (`ge-gxm`) | `784` | `26` | `11` | `112` | `7` | `3f13425c899f11d2a9a96d800f61cd34ef756542b541fd33a9642d09c4179f8d` |
| `quick_plain_f.gxp` (`ge-gxm`) | `548` | `14` | `8` | `112` | `5` | `5670fe75d5b40abb9fa38f9f6bc9aecefa33867a83748abe06f7983cb6ac65a6` |
| `quick_plain_tested_f.gxp` (`ge-gxm`) | `772` | `28` | `11` | `112` | `7` | `7edf9abedd56a8b900f88f250ff1565be408db901c922a7e04bc9ccbf9b2d5c9` |
| `quick_textured_f.gxp` (`ge-gxm`) | `680` | `20` | `8` | `112` | `10` | `b2c97806f60c690395f2ebcb153f6a1d67d9ed0cad1d2884c8d0aa78a35afae1` |
| `quick_textured_tested_f.gxp` (`ge-gxm`) | `928` | `36` | `12` | `112` | `12` | `2fce020fc24f863c1add89f7299237a078eceb356e56a008fa30cf74702ca391` |
| `quick_plain_read_f.gxp` (`ge-gxm`) | `1,320` | `78` | `13` | `112` | `7` | `734de7b8e24da2849515b57a80d3755a65f14da35b86874bdba4382464754d37` |
| `quick_textured_read_f.gxp` (`ge-gxm`) | `1,484` | `84` | `14` | `112` | `12` | `09dff4452231d90775063b4c748db0b21b50dc60d72cba0d7437978d83a8dc6d` |

- Removing `// shacc: precise` in `kzodg_simple_tex_fog_noprecise_f.gxp` keeps `11` prim / `1` sec instructions (`444` B) but changes 24 instruction/literal bytes (fp32 fog `1.0f` -> fp16 fog `1.0h`).
- `kzodg_b6_tex_f.gxp` is byte-identical to `kzodg_simple_tex_f.gxp` (`6` prim / `0` sec).
- Vertex-fog `COST ONLY` shaders eliminate the fog uniform completely: `kzodg_vxfog_tex_f.gxp` drops from `11/1` to `7/0` instructions, and `kzodg_b6_vxfog_tex_*_2x_f.gxp` uses `10/0` instructions.

### General Rule for Skipping Depth/Stencil Store (`SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED`)

- **Safe iff** nothing reads, samples, copies, or loads that depth/stencil buffer in any later scene or CPU sync within the same frame or a subsequent frame (e.g., a single merged main scene whose depth and stencil are discarded at frame end, and the next frame clears depth/stencil before testing).
- **Otherwise** (if `depth_loaded` occurs in a later pass, the game samples/copies depth as a texture or reads it back on the CPU, or rendering splits across multiple scenes on the same buffer without clearing), `FORCE_STORE_ENABLED` **must** remain set on the writing scene and `FORCE_LOAD_ENABLED` **must** be set on the consuming scene.

### Where Moving Fog to Vertices Differs Visibly (and 2× Clamp-Before-Fog)

1. **Triangles straddling fog near (`fog=1`) or far (`fog=0`) clip boundaries**: clamping `saturate(fog)` per vertex interpolates linearly across the triangle instead of clamping per pixel (`saturate(fog.x)`), shifting the fog boundary on large or close geometry.
2. **Perspective/color variation across large triangles**: linearly interpolating `color * fog` and `fogColor * (1 - fog)` differs slightly from per-pixel `(tex * color) * fog + fogColor * (1 - fog)` when vertex color or lighting varies steeply across depth.
3. **2× color doubling (`cdbl=1`) clamp-before-fog**: PSP GE computes `saturate(tex * color * 2) * fog + fogColor * (1 - fog)` (clamping to `1.0` *before* fog). Premultiplying `input1 = color * fog` in the vertex shader computes `saturate(tex * color * fog * 2) + fogColor * (1 - fog)` instead — failing to clamp whenever `tex * color > 0.5` and `fog < 1.0`, making fogged highlights visibly too bright. Fixing this exactly requires passing scalar `fog` as a varying (`saturate(tex * color * 2) * f + fogAdd`), still with zero fog uniform.
4. **M0.6 probe label — `COST ONLY`**: `M06_vxfog` and `M06_B6` reuse existing `TEXCOORD1` (`vColor`) and `TEXCOORD4` (`vSpecular = 0` on `quick_short_*` draws) with no fog uniform, matching the exact pixel shader instruction count and varying traffic of vertex fog while leaving fog un-applied visually (accounting for most of `B6`'s `top_mae = 7.92` vs `bot_mae = 1.34`).

### Remaining Inaccuracies in `B6`

1. Vertex fog is `COST ONLY` (adds `0` from `vSpecular`, omitting distant fog tint in `gow_b6.png`).
2. Removing `// shacc: precise` lets `shacc` iterate UVs at lower precision on real SGX hardware (to be checked visually on the real Vita `gow_b6.png`).
3. Specular: `0` main-pass PRIMs in GoW `11953` have non-zero specular (`MSPEC=0`, `LSC=0`, all active light components diffuse-only); games with real specular require a `+ vSpecular` shader variant.
4. GE 8-bit truncation/dithering (`floor(c*255)` / `-0.4/255` bias) is omitted in favor of GPU rounding; `P10` `cmpMask` uses `0xff` (exact for GoW's `0x00`/`0x10` stencil values; general GE allows arbitrary 8-bit masks); `1` `pixel_quick_textured_f` fallback draw stays as original `ge-gxm`.

### HOST (`test_host` on GoW `11953`)

- `passes=17 main=3 effect=14 snaps=7 snap_bytes=565248 stalls=3`, `filtered: orig=75600 only=73072 merged=75371`
- `cpu_b1`: `words=75600 prims=9451 verts=62514 tris=41966`
- `cpu_b2`: `draws=3823 prims=9451 verts=62514 tris=41966 indices=125898 ovf=0`
- `cpu_b3_dedup`: `list=302400 vdata=1106724 total=1409124 ranges=2684 diffs=0` (1-byte flip detected)
- `cpu_b3_raw`: `list=302400 vdata=1463376 total=1765776 ranges=9451 diffs=0`
- Result: **`kzodg_probe host tests: PASS`**

### VITA3K 4691 (`kzodg_probe_vita3k.vpk` `37f35acd...`, `24.9s`)

- **`VITA3K CHECK: PASS`** (`INIT`, `GOW_EXACT 130560/130560`, `GOW_CRC crc_match=1`, `GOW_STENCIL_B6 VALID`, `GOW_PICS`, `B6_CLOSER_TO_B1`, `M06_GPU_DONE`, `CPU_B1..B5`, `CPU_B1_B2_RAW`, `CPU_MATCH_LOGGED`, `M06_CPU_DONE`, `DONE rc=0 cleanup=0`).
- **GoW `11953` draw stats**: `draws=607`, `n_2x=512`, `n_tcc_rgb=475`, `n_replace=52`, `n_p08_stwrite=4` (`part=(1.0,1.0,2.0)`), `n_p10_ff=8` (`part=(1.0,1.0,1.0)`), `n_nontriv_fixedsrc=0`, `n_specular_prog=12` (read shader carries `vSpecular` parameter; actual GoW specular lights are `0`).
- **`M05_STENCIL_PROOF mode=M06_B6`**: `pass=1 status=VALID crc_nop10=d86d5801 crc_0x20=d86d5801 changed_0x20=0 crc_0x10=7579653b changed_0x10=926` (draw #0 clears stencil to `0x00`, `P08` writes `0x10`, `P10` tests `EQUAL 0x10` with `cmpMask=0xff`).
- **Picture comparison vs `B1` (`960x544`, local gitignored PNGs visually inspected)**:
  - `B5_realistic`: `crc=bf2cda83`, `mean_x100=2460` (`mean_signed=+14.65`, `max_diff=231`, `px>10=70.5%`, `px>40=30.7%`, `top_mae=15.98`, `bot_mae=33.23` — dark & blurred over `491,764` px by `P10`).
  - **`M06_B6`**: `crc=7579653b`, **`mean_x100=463`** (`mean_signed=-3.00`, `max_diff=142`, `px>10=15.3%`, `px>40=1.4%`, `top_mae=7.92`, **`bot_mae=1.34`** — **5.3× closer to `B1`**, crisp 2× brightness, glow localized to `P08` mask).
- **Vita3K `M05_SINGLE` / `M05_B2B` (`ahead=2`, host Vulkan/CPU — NOT SGX timing)**: `B5_realistic` `208.0 / 206.2 ms`, `B5_nostore` `212.1 / 206.3 ms`, `B5_noprecise` `213.3 / 201.3 ms`, `M06_vxfog` `203.4 / 202.9 ms`, `M06_B6` `208.9 / 195.2 ms`.
- **Vita3K `M06_CPU_B5` per-case uniform breakdown (`3` reps)**:
  - `b5_b6_full`: `med=808 us`, `draws=607`, `vub_calls=299` (`19,136` B), **`fub_calls=15` (`528` B)**
  - `b5_b5_full`: `med=909 us`, `draws=607`, `vub_calls=299` (`19,136` B), **`fub_calls=498` (`8,416` B)** — `B6` drops `483` fragment uniform reserves/copies!
  - `b5_b6_no_draw`: `med=539 us`; `b5_b6_no_ubuf_no_draw`: `med=460 us` (`vub_calls=0 fub_calls=0`); `b5_b6_memcpy_only`: `med=114 us` (`ubuf_reserve_copy_med_us=79`, `draw_call_med_us=269`).
- **Vita3K `M06_CPU_B1..B4` (`3` reps)**: `B1` `1,274 us`, `B2` `1,487 us`, `B3 raw` `2,171 us`, `B3 dedup` `4,080 us`, `B4` (`ge-gxm` walk) `30,238 us`.
- **Honest `M06_CPU_MATCH` note**: `B1` and `B2` match the exact raw `0x04` command list (`9,451` PRIMs, `41,966` tris). `ge-gxm`'s `B4` callback (`ge_run_memory` with `GE_QUICK | GE_MESHES`) reports `draws=780` (`746` `GeMesh` + `34` CPU), `max_prim=2328` (`unique_prims=776`) because `raster->primitive` increments once per **batched mesh/draw**, not per raw `0x04` `PRIM`, and `tris=36068` (`tri_delta=5,898`, `-14.1%`) because `ge-gxm` filters off-screen/clipped/degenerate triangles before invoking the draw callback.

### ESTIMATE — Real Physical Vita at `333/222/222/111 MHz` (NOT Gate)

| Stage | PC Estimate | Basis |
| --- | ---: | --- |
| **GPU `B6` b2b** (GoW `11953`, main_merged, MAIN) | **`~24.5–28.5 ms`** | M0.5 `B5 = 31.52 ms`, minus `nostore` (`-2.0..2.5 ms`), `vxfog` (`-4.0..6.5 ms`), real `P08`/`P10` (`-1.5..2.5 ms`), plus compile-time `2x` doubling (`+2.5..4.5 ms`) |
| **CPU `B1`** (command walk + state) | **`~7–12 ms`** | `75,600` words on 333 MHz Cortex-A9 with cache eviction |
| **CPU `B2`** (walk + group + index write) | **`~10–16 ms`** | `B1` + `125,898` u16 index writes, vertices untouched |
| **CPU `B3`** (byte-by-byte compare) | **`~7–14 ms` raw / `~10–18 ms` dedup** | `1.77 MB` raw / `1.41 MB` dedup + `qsort` (`9,451` ranges) |
| **CPU `B4`** (`ge-gxm` `ge_run_memory` walk) | **`~60–95 ms`** | Compared to `112 ms` measured in the real game |
| **CPU `B5`** (`B6` GXM draw issue) | **`~13.0–15.0 ms`** | M0.5 `B5` `15.71 ms` minus `483` dropped `fub` calls (`ubuf_reserve_copy` est. **`~2.0–3.5 ms`**, `15–25%`) |

**ESTIMATE of real-renderer CPU work omitted by Part B (spread across cores)**:
- Texture cache / decode / upload: `+3–8 ms` steady (`+15–30 ms` on cache misses)
- Matrix / lighting uniform packing: `+2–5 ms`
- Dynamic vertex / index dcache clean: `+1–3 ms`
- Pass split / `565 KB` VRAM snapshot copy / sync: `+2–4 ms`
- CPU-fallback draws: `+1–3 ms`
- **Total omitted CPU work**: **`+9 to +23 ms`** steady (so even a passing `B2`/`B5` probe result is **not** a 30 fps promise).

## M0.7: grouping and issuing the same draws

Build: 4895529, ge-gxm a864ca5, `kzodg_probe.vpk` SHA-256 `2d480ca27a89174e4e79edc64469d7878d2067c3fb678083603081de716c0d8b`.
Frames: God of War 11953, Underground Rivals race 17522 ULUS10007_0001. Medians of 30, back to back 60 pictures.

### PHYSICAL_VITA, 29 December 2026, 333/222/222/111 MHz: one run, INCOMPLETE

It stopped answering in the race's pipe part, after the same-stride times and
before the map of all layers. No crash dump, black screen, the system went on.
Cause unknown. The race's small step was not measured (834 draws against 835,
so little was to be gained there).

| ms | God of War | Race |
|---|---|---|
| GPU back to back, B5 / B6 / B7 | 32.2 / 29.2 / 29.4 | 21.9 / 21.7 / 21.7, limited by the CPU |
| Copy the list (C0) | 2.5 | 3.3 |
| Group, same stride / small step (C1) | 19.9 / 22.1 | 15.7 / not measured |
| Issue, same stride / small step (C2) | 44.1 / 15.1 | 24.0 / not measured |
| Draws, same stride / small step | 3,599 / 527 | 834 / 834 (count from the PC) |
| Vertex time of the raw vertices, small step | 4.8 (ge-gxm's: 12.2) | 5.5 same stride |

- The GPU takes a stream stride smaller than the vertex: the maps of all layers
  are equal to the pixel in God of War (487,594 pixels not black).
- Against the rule: both CPU stages pass, God of War's GPU lies between 28 and
  33.3 ms. Copying, grouping and issuing add up to 39.7 ms in God of War and
  43.0 in the race, so 30 fps needs them on two cores, a picture later.
- Not in these numbers: lighting, texture conversion, sprites, effect passes
  and their copies. The raw vertex programs ran without lighting. The GPU part
  still used ge-gxm's vertices.
- The race's merged list differs from the full one in 279 of 130,560 pixels, by
  17 at most.

### VITA3K 4691

All checks pass, both frames, same map in both modes. Its textures are wrong in
several places where the Vita's are right: no reference for looks.
