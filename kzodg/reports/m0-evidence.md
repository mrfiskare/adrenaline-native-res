# KZODG Milestone M0 Evidence Ledger

Status: **Preliminary (HOST, Vita3K 4691, and Physical Vita Run 1a Probes 2/5 complete; Physical Vita Probe 3 + Minimal FB-Read + Probe 1 plugin pending approval of new `kzodg_probe.vpk`)**

No renderer code has been written. This ledger strictly separates **HOST**, **VITA3K**, and **PHYSICAL_VITA** evidence, records the proven root cause of the Physical Vita Run 1a crash in Probe 3, documents all Vita3K 4691 divergences found on real hardware, records the PC analysis and **ESTIMATE** for God of War `11953` at 960x544, and lists the updated probe artifacts awaiting Roland's approval.

---

## Metadata & Artifacts

- **Working repo**: `adrenaline-native-res`
  - Branch: `antigravity/kzodg-m0`
  - Base commit: `8649e61`
  - Prior local M0 commit: `8148c59`
- **Reference/library repo (unmodified)**: `ge-gxm`
  - Branch: `claude/project-thread-zqibn4`
  - Commit: `a864ca5`
  - `.deps/nativeres` pin: `8140645230b629130330e36bafb4a6d48edeffd0`
- **Vita3K pin**: Official build `4691` (commit `8041ef142`), `high-accuracy: true`, Vulkan backend, `resolution-multiplier: 1`, `disable-surface-sync: false`, `async-pipeline-compilation: false`
- **Test frame dump**: `ppsspp-framedumps` `11953` (`NPUG80325_0001 Performance regression in God Of War 1.8.0.ppdmp`), converted locally to gitignored `gow11953.gep` (`3,220,304` bytes)

### Built Artifacts

| Artifact | Size (bytes) | SHA-256 | Status |
| --- | ---: | --- | --- |
| `kzodg_probe_plugin.suprx` | `6,756` | `e6f2f6a3e0af046afb7a5fdb50affd184ceecf3f2bc7b64b3299829baa083f6a` | Probe 1 read-only user plugin (unchanged; approved for next session after Probe 3) |
| `kzodg_instanced_v.gxp` | `356` | `a13faceb3bb615f7934e68e4241aa8231298f43c93c6959614c3e7060fb8d88c` | Legacy Probe 5E shader (`5E` omitted from new VPK build) |
| `kzodg_min_fbread_f.gxp` | `188` | `8a3783120fd47d3dc13e6b5f75f9d8191fb3f0a5a65dee8010d03ea5708d201b` | New minimal `__nativecolor` read+writeback fragment shader (`GXP\0`, compiled via `compile_gxp.py` + Vita3K 4691) |
| `kzodg_probe.vpk` (Run 1a, superseded) | `501,212` | `17a60717f066ac84726b5b13673444b48ea8905d981b85d9c63bfa9d04040e65` | Superseded after Probe 3 UAF crash in Run 1a |
| **`kzodg_probe.vpk` (new, pending approval)** | **`499,959`** | **`b5daec291056698c1b5e3653ff3dd05ee767e8e53aa5e008d8583e67aba72c6c`** | **Probe 3 first + context reset + minimal fb-read test; skips completed Probe 2/5; 5E omitted** |
| `kzodg_probe_vita3k.vpk` (new) | `500,019` | `23f5beb95d67ae9ae799f18f6e45031da7cec01b01d065f112093e721e0aa833` | `FOR_VITA3K=1` build for pinned Vita3K 4691 only |

---

## HOST

### Baseline Repository Tests & Probe Unit Tests

- `cargo test -p nativeres-core`: **896 passed, 0 failed**
- `ge-gxm` `sh tools/build.sh host`: **142 passed, 0 failed**
- `kzodg_probe_plugin` `test_host`: **PASS** (ELF audit confirms strictly read-only imports: zero hooks, zero `taihen`, zero `sceKernelAllocMemBlock`, zero GXM)
- `kzodg_probe` `test_host` on GoW `11953` (`gow11953.gep`): **PASS**
  - `passes=17 main=3 effect=14 snaps=7 snap_bytes=565248 stalls=3`
  - `filtered: orig=75600 only=73072 merged=75371`
  - Relocated non-overlapping snapshots fit in free VRAM `0x000000..0x08c000` (`560 KiB`, `552 KiB` used, `8 KiB` spare):
    - `snap[0..4]`: pass 8, stall 7227, `0x161a00 / 161800 / 161880 / 161900 / 161980 (s=1024) -> 0x000000..0x008000 (s=64)` `64x64` (`8,192 B` each)
    - `snap[5]`: pass 10, stall 73357, `0x162000 (s=512) -> 0x00a000 (s=256)` `256x256` (`262,144 B`)
    - `snap[6]`: pass 16, stall 74565, `0x162000 (s=512) -> 0x04a000 (s=256)` `256x256` (`262,144 B`, tracks `0xea` TRXKICK clobber)

### GoW `11953` Main-Pass Pixel & Layer Breakdown at 960x544

One full-screen 960x544 layer = `522,240` pixels. Total main-buffer (`0x0408c000`) primitives: **`9,222` PRIMs** (`27,888` triangles, `7,342,613` px = **`14.060` layers**).

| Category | Pass(es) | PRIMs | Triangles | 960x544 Pixels | Full-Screen Layers | Notes / Blend Mode |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| **Opaque** | `P08` | `6,430` | `16,163` | `1,511,390` | **`2.894`** | No blend, no alpha test, no fb-read |
| **Blended (fixed-function)** | `P08` + `P16` | `2,064` | `8,462` | `4,689,411` | **`8.979`** | Sum of sub-rows below |
| - `bl(SRC_ALPHA, ONE, ADD)` | `P08` | `297` | — | `1,212,845` | `2.322` | Additive particles/FX |
| - `bl(ZERO, 1-SRC_COLOR, ADD)` | `P08` | `1,084` | — | `1,209,620` | `2.316` | `714 + 370` PRIMs (multiplicative) |
| - `bl(SRC_ALPHA, 1-SRC_ALPHA, ADD)` | `P08` | `658` | — | `1,651,588` | `3.163` | `550 + 108` PRIMs (standard alpha) |
| - `bl(ONE, ONE, ADD)` | `P16` | `9` | — | `529,920` | `1.015` | Bloom composite |
| - `bl(SRC_ALPHA, 1-SRC_ALPHA, ADD)` | `P16` | `16` | — | `85,438` | `0.164` | HUD overlay |
| **Alpha-tested (`GEQUAL 128`)** | `P08` | `409` | `2,043` | `75,743` | **`0.145`** | Uses fragment `discard` |
| **Framebuffer-read (`__nativecolor`)** | `P08` + `P10` | `310` | `680` | `542,869` | **`1.040`** | Detailed analysis below |
| - Group 1: `FIXA=0x666666, FIXB=0x999999, ADD` | `P10` | `256` | `512` | `512,692` | `0.982` | `STENCIL_TEST EQUAL ref=16 mask=16`, `KEEP` |
| - Group 2: `SRC_ALPHA, ONE, ADD` | `P08` | `34` | `68` | `26,945` | `0.052` | `STENCIL_TEST GEQUAL ref=16 mask=255`, `zpass=REPLACE`, `cm=0xff0000` |
| - Group 3: `SRC_ALPHA, 1-SRC_ALPHA` / `ONE` | `P08` | `20` | `100` | `3,232` | `0.006` | `STENCIL_TEST ALWAYS`, `zpass=REPLACE ref=16`, `am=0x00` |
| **Depth-clear-only** | `P08` | `9` | `540` | `523,200` | **`1.002`** | `clear=1, cm=ffffff, am=ff, depth_write=1` |

### ESTIMATE: Main Pass Fill-Rate Subtotal from Physical Vita Probe 2 (NOT the Gate)

> **ESTIMATE ONLY**: This combines 960x544 layer counts above with real PS Vita Probe 2 slopes (222 MHz GPU, 30 reps). It excludes vertex/draw-call overhead across ~606 draws (which overlaps partially with pixel work) and does **not** replace the physical Vita Probe 3 gate measurement.

| Term | Layers | Unit Cost (Vita Probe 2, 222 MHz) | CDRAM Subtotal (ms) | Notes |
| --- | ---: | ---: | ---: | --- |
| Base scene (1 scene, CDRAM color + MAIN depth nols) | — | fixed | `~1.23` | MAIN color + MAIN depth nols: `~2.19 ms` |
| Opaque | `2.894` | `0.030 ms/L` | `~0.09` | Textured CDRAM opaque slope |
| Blended (fixed-function) | `8.979` | `0.533 ms/L` | `~4.79` | `960_tex_blend_cdram_8888` slope (MAIN: base+slope `~4.5–5.5 ms`) |
| Alpha-tested (`discard`) | `0.145` | `3.135 ms/L` | `~0.45` | `960_tex_atest_cdram_8888` slope |
| Framebuffer-read (`quick_tex_read_f`) | `1.040` | `12.617 ms/L` | **`~13.12`** | Dominated by `P10` (`0.982 L = ~12.39 ms`) |
| **Fill subtotal ESTIMATE** | `14.060` | — | **`~19.7 ms`** | MAIN color ESTIMATE: **`~21–22 ms`** |

Adding vertex/draw-call overhead for ~606 draws gives a rough total main-pass **ESTIMATE** of **`~20–30 ms`**, dominated by the `1.040`-layer `__nativecolor` pass (`quick_tex_read_f`). The new minimal `__nativecolor` test (`kzodg_min_fbread_f.gxp`) separates framebuffer readback cost from the rest of `quick_tex_read_f`.

### Framebuffer-Read Fixed-Function Blending Analysis (General GE Rules Only)

| Group | Pass / PRIMs / Layers | Exact Fixed-Function Equivalent With Color-Buffer Alpha Stencil? | Reason (General GE Rule) |
| --- | --- | --- | --- |
| 1 | `P10`, `256` PRIMs, `0.982 L` | **NO** | `STENCIL_TEST EQUAL ref=16 mask=16` (`KEEP`). GXM fixed-function blending cannot evaluate a masked equality test `(dst.a & 16) == 16` against color-buffer alpha. However, the blend equation itself (`0.4*S + 0.6*D`) *is* expressible in fixed-function GXM via premultiplied RGB and `DST_FACTOR=SRC_ALPHA`, so moving GE stencil to hardware S8D24 stencil would eliminate this `0.982`-layer framebuffer read. |
| 2 | `P08`, `34` PRIMs, `0.052 L` | **NO** | `bl(SRC_ALPHA, ONE, ADD)` with `STENCIL_TEST GEQUAL ref=16 mask=255`, `zpass=REPLACE`, `cm=0xff0000`. GXM fixed-function blending cannot test `dst.a >= 16` on color alpha and cannot simultaneously use shader `.a` as `SRC_ALPHA` while writing a different constant `ref=16` to `dst.a`. Hardware S8D24 stencil resolves both. |
| 3 | `P08`, `20` PRIMs, `0.006 L` | **NO** | `bl(SRC_ALPHA, 1-SRC_ALPHA)` (10x) / `bl(SRC_ALPHA, ONE)` (10x), `STENCIL_TEST ALWAYS`, `zpass=REPLACE ref=16`, `am=0x00`. Shader `.a` is consumed by `SRC_ALPHA`, so GXM fixed-function blending cannot simultaneously write constant `16/255` into `dst.a`. Hardware S8D24 stencil resolves this too. |

### Orange Sky Triangles in `11953` (Report Only — Not Fixed)

- **First draw that goes wrong**: **`prim#1037` (`word=13458`, `0x0404001a`, `VADDR=0x080ce240`)**, in the **main pass (`P08`)**.
- Part of a 24-draw alpha-tested (`ALPHA_TEST GEQUAL 128`, `bl=0`) triangle-strip batch (`prim#1037..1060`, `word=13458..13816`, `TBP0=0x080cc240`, `CLUT4` `256x32` swizzled, `TBW0=256`, `CBP=0x080cc200`, `VTYPE=0x0001b9`, `TEXSCALE=(1.0, 1.0)`, `TEXOFFSET=(0.1950, 0.0)`).
- `CBP=0x080cc200` contains opaque orange colors at indices `8..15` (`0xff084577`, `0xff07477b`, `0xff06477c`, `0xff084679` in ABGR); the `256x32` swizzled block at `0x080cc240` holds `8,054` zero nibbles and only `51` pixels with `idx >= 8` (`alpha=0xff`), while vertex `v0..v25` `col4444` alpha ramps from `0` to `15`.
- On a tighter sky error mask these 24 draws hit `1,591 / 1,662` (`95.7%`) error pixels (masking them out raised PSNR from `27.77 dB` to `33.78 dB`). On the broader `R_diff > 40, R > 60, B < 40, y < 140` mask (`2,102` px) they hit `1,640 / 2,102` (`78.0%`, IoU `21.6%`).
- **Pixel / gate impact**: `9,322` px at 480x272 (`7,125` unique) = **`37,288` px at 960x544 = `0.071` full-screen layers** (`< 0.25 ms` even at alpha-test cost). Does **not** noticeably affect gate timing.

---

## VITA3K (official build 4691, commit `8041ef142`, `high-accuracy: true`)

> **WARNING**: Vita3K runs on the PC host GPU (Vulkan) and does **NOT** represent PS Vita hardware speed or memory bandwidth. All Vita3K timings (`emu_only=1`) are excluded from Milestone M0 speed and gate decisions.

### Initial Build (`kzodg_probe_vita3k.vpk` `4c7c0c4e...`, superseded)

- `VITA3K CHECK: PASS`, `INIT rc=0`, `PROBE_SUMMARY rc2=0 rc5=0 rc3=0`, `DONE rc=0 cleanup=0`
- Probe 2: `34` configs, `px_fails=0`
- Probe 5A (`0B`): `LOW_NIBBLE_FIRST`, `0/256` mismatches
- Probe 5B (`0C`): `5/5` supported cases `ok=1`; `transfer_convert_8888_to_565` flagged `emu_unsupported=1` (Vita3K 4691 logs `Unhandled format conversion from 0x60000 to 0x30000`)
- Probe 5C (`0E`): `PROBE5_0E sprites_ok=64/64 bg_ok=8/8 mismatches=0`
- Probe 3: `P3_VERIFY_MERGED_1X exact=130560/130560 max_diff=0`, `mrg_cd_scenes=1`, `mrg_mn_scenes=1`, `merged_1x vs full_1x` PSNR `99.99 dB`, `full_1x`/`merged_1x` vs PSP ref PSNR `27.77 dB`, `merged_2x_down` vs PSP ref `27.13 dB`

### New Build (`kzodg_probe_vita3k.vpk` `23f5beb9...`, Probe 3 First + Context Reset + Minimal FB-Read)

Command: `python kzodg/probes/app/run_vita3k.py` (`fast=1`, `dump_pixels=1`, `vita3k_build=1`, runtime `13.5s`, exit `0`).

- `CLOCKS tag=startup cpu=444 gpu=222 bus=222 xbar=166`
- `MEMORY` flat across all stages: `at_start free_user=230686720(225280K) free_cdram=117440512(114688K) free_phycont=27262976(26624K)`; `after_gxm_init` / `before_probe3` / `p3_open_cdram` / `after_probe3` / `before_min_fbread` / `after_min_fbread` all `free_user=171966464(167936K) free_cdram=96468992(94208K) free_phycont=27262976(26624K)`
- `INIT rc=0`
- `P3_PREP_FULL rc=0 crc=8a0e6dcb nonblack=130560`
- `P3_VERIFY_MERGED_1X scenes=1 crc=8a0e6dcb nonblack=130560 exact=130560/130560 max_diff=0 mean_x100=0`
- `P3_RUN` (correctness & scene merging only; emulator timings excluded):
  - `full_cdram`: `rc=0 scenes=27 px_crc=9dd1754a px_nonblack=46045`
  - `main_only_cdram`: `rc=0 scenes=1 px_crc=8b4c073e px_nonblack=125774`
  - `main_merged_cdram`: `rc=0 scenes=1 px_crc=c5c96771 px_nonblack=130560`
  - `full_main`: `rc=0 scenes=27 px_crc=e84db952 px_nonblack=46045`
  - `main_only_main`: `rc=0 scenes=1 px_crc=8b4c073e px_nonblack=125774`
  - `main_merged_main`: `rc=0 scenes=1 px_crc=e1bfc9f9 px_nonblack=130560`
- `PROBE3_SUMMARY emu_only=1 ... mrg_cd_scenes=1 ... mrg_mn_scenes=1`
- `PROBE2_MIN_FBREAD done px_fails=0 rc=0` (both `960_min_fbread_cdram_8888` and `960_min_fbread_main_8888`, `0`-draw control and `1`-layer pixel readback `e0a040/e0a040` passed)
- `PROBE_SUMMARY rc3=0 rcfb=0`
- `DONE rc=0 cleanup=0`
- `VITA3K CHECK: PASS`

| Comparison (new Vita3K run) | PSNR (dB) | Mean abs | Max | Nonzero / Exact |
| --- | ---: | ---: | ---: | --- |
| `full_1x` vs PSP ref | `28.36` | `1.27` | `239` | `130,560 / 130,560` nonzero |
| `merged_1x` vs PSP ref | `28.36` | `1.27` | `239` | `130,560 / 130,560` nonzero |
| `merged_2x_down` vs PSP ref | `25.44` | `4.85` | `239` | `130,560 / 130,560` nonzero |
| `merged_1x` vs `full_1x` | **`99.99`** | **`0.000`** | **`0`** | **`130,560 / 130,560` exact** |

- `image_compare` (`merged_1x` vs `full_1x`, tolerance 12): `area=0 blocks=0 bias=[-0.0, -0.0, -0.0]`

---

## PHYSICAL_VITA

### Run 1a (`kzodg_probe.vpk` `17a60717...`, `fast=0`, `dump_pixels=1`, Verified `444/222/222/166 MHz`)

**Status**: Probe 2 (all 34 configs x 30 reps) and Probe 5 (`0B`, `0C`, `0E`) completed; stopped on crash in Probe 3; console fully restored to normal state (`ur0:tai/config.txt` verified unchanged, `KZODG0001` removed).

- **Startup clocks**: `cpu=444 gpu=222 bus=222 xbar=166` (every Probe 2 and Probe 5 line verified `444/222/222`)
- **Free memory**:
  - `at_start`: `free_user=227,540,992 (222,208 KiB)`, `free_cdram=117,440,512 (114,688 KiB)`, `free_phycont=27,262,976 (26,624 KiB)`
  - `after_gxm_init`: `free_user=168,820,736 (164,864 KiB)`, `free_cdram=96,468,992 (94,208 KiB)`, `free_phycont=27,262,976 (26,624 KiB)`
  - `after_probe2`: `free_user=168,820,736 (164,864 KiB)`, `free_cdram=96,468,992 (94,208 KiB)`, `free_phycont=27,262,976 (26,624 KiB)`

#### Probe 2 — Real SGX543 Fill-Rate & Memory-Placement Matrix (30 reps, fragment time `f_med_us`, `slope = (L8 - L1) / 7`)

| Config | L0 (µs) | L1 (µs) | L2 (µs) | L4 (µs) | L8 (µs) | Slope (µs/L) | Pixel Check (`L1`) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `960_flat_cdram_8888` | `864` | `1,209` | `1,193` | `1,275` | `1,409` | `28.6` | PASS (`e0a040`, L0 sentinel `112233`) |
| `960_flat_main_8888` | `853` | `2,167` | `2,214` | `2,348` | `2,371` | `29.1` | PASS (`e0a040`, L0 sentinel `112233`) |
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
| `960_tex_fbread_cdram_8888` | — | `14,341` | `27,045` | `52,460` | `102,663` | **`12,617.4`** | PASS (`df9f40` vs `e0a040`) |
| `960_tex_fbread_main_8888` | — | `14,945` | `27,538` | `52,785` | `103,059` | **`12,587.7`** | PASS (`df9f40` vs `e0a040`) |
| `480_flat_cdram_8888` | `711` | `822` | `817` | `847` | `800` | `-3.1` | PASS (`e0a040`, L0 sentinel `112233`) |
| `480_flat_main_8888` | — | `1,037` | `1,002` | `980` | `1,072` | `5.0` | PASS (`e0a040`) |
| `480_tex_blend_cdram_8888` | — | `903` | `1,101` | `1,423` | `1,924` | `145.9` | PASS (`e0a040`) |
| `480_tex_blend_main_8888` | — | `1,683` | `1,705` | `1,787` | `2,220` | `76.7` | PASS (`e0a040`) |

\* Real Vita `SCE_GXM_COLOR_FORMAT_U5U6U5_BGR` writes `0x00e508` (B high 5, G mid 6, R low 5), whereas Vita3K 4691 reverses R/B (`0x00451c`). Fixed in `probe2.c` (`p2_pack_565_col_bgr`).

Key hardware takeaways from Probe 2:
- **0-draw controls**: `960_flat_cdram_8888` `864 µs`, `960_flat_main_8888` `853 µs`, `480_flat_cdram_8888` `711 µs`; sentinel `112233` preserved untouched.
- **Depth load/store (S8D24)**: CDRAM color + CDRAM depth adds **`+0.92 ms`** (`1,223 -> 2,142 µs`); CDRAM color + MAIN depth adds **`+2.46 ms`** (`1,233 -> 3,690 µs`); MAIN color + MAIN depth adds **`+2.83 ms`** (`2,190 -> 5,020 µs`).
- **8888 vs 565 color**: 565 saves `~0.05 ms` on CDRAM (`1,209 -> 1,158 µs`) and `~0.59 ms` on MAIN (`2,167 -> 1,577 µs`) for 1 opaque layer; fixed-function textured blend slope on CDRAM is essentially equal (`532.9` vs `544.7 µs/L`).
- **Alpha-test (`discard`, `quick_short_tested_f`)**: **`3.14 ms/L`** CDRAM, **`2.98 ms/L`** MAIN.
- **Framebuffer read (`__nativecolor`, `quick_tex_read_f`)**: **`12.62 ms/L`** CDRAM, **`12.59 ms/L`** MAIN (memory placement barely matters; shader/readback itself dominates).

#### Probe 5 — Real SGX543 Results

- **5A (`0B` — P4 nibble order)**: `LOW_NIBBLE_FIRST`, `p00=ff0000ff p10=ff00ff00 mismatches=0/256` (**PASS**, matches Vita3K)
- **5B (`0C` — 1.5 MiB copy speed, 10 reps, 6/6 `ok=1`)**:
  - `transfer_u8888_main_to_cdram`: `med=1,227 µs`, `max=1,376 µs`, **`1,222 MiB/s`**
  - `dmac_memcpy_1_5mib`: `med=1,620 µs`, `max=1,625 µs`, **`925 MiB/s`**
  - `transfer_convert_8888_to_565`: `med=1,812 µs`, `max=2,001 µs`, **`413 MiB/s`** (`ok=1` — works on real Vita!)
  - `transfer_u8888_main_to_main`: `med=2,210 µs`, `max=2,456 µs`, **`678 MiB/s`**
  - `transfer_alias_u565_1_5mib`: `med=2,416 µs`, `max=2,713 µs`, **`620 MiB/s`**
  - `cpu_memcpy_1_5mib` (uncached): `med=19,257 µs`, `max=19,259 µs`, **`77 MiB/s`**
- **5C (`0E` — Instanced sprites)**: **fails on hardware, cause unknown** (`draw_rc=00000000 changed=130560 sprites_ok=0/64 bg_ok=0/8 mismatches=72 first=000000/201818`). Left out of the new `kzodg_probe.vpk` build; real frames have only 1–11 sprites per draw so it does not affect the M0 gate.

#### Divergences Between Vita3K 4691 and Physical Vita

1. **`U5U6U5_BGR` color target channel order**: Real Vita writes `0x00e508` (B high, R low); Vita3K 4691 writes `0x00451c` (R high, B low).
2. **`transfer_convert_8888_to_565` (`sceGxmTransferCopy`)**: Works on real Vita (`ok=1`, `413 MiB/s`); unimplemented in Vita3K 4691.
3. **Probe 5E instancing (`sceGxmDrawInstanced`, `indexWrap=6`)**: Writes `000000` (`0/64` sprites) on real Vita; passes (`64/64` + `8/8`) in Vita3K 4691.
4. **Dangling `ctx->fragmentProgram` on `sceGxmSetFragmentTexture`**: Real Vita `SceGxm` dereferences `ctx->fragmentProgram` and aborts; Vita3K 4691 ignores it, masking the UAF bug.
5. **0-draw render targets**: Real Vita preserves the `112233` sentinel; Vita3K 4691 zeroes the target on begin.

#### Proven Crash Root Cause (Run 1a, Probe 3)

- **Root cause**: **Use-after-free of `ctx->fragmentProgram` across shared `SceGxmContext`** (NOT a bug in `ge-gxm`).
- **Mechanism**:
  1. `probe5_0e` allocated `vp` (`0x81300148`) and `fp` (`0x81300278`) from `Newlib heap` (`0x81300000..0x83300000`), bound them to `g_gpu.ctx` (`0x70100000`), and freed them at the end of `run_probe5_0e()` without resetting `g_gpu.ctx` — leaving `ctx+0x044 = 0x81300278` dangling (`ctx+0x224 = 0x81300148` dangling, `ctx+0x0a0` holding stale `p5b-tex`/`p5b-pal`).
  2. `probe3` then `malloc()`ed guest/VRAM buffers and `ge-gxm` structures/shaders, reusing and overwriting `0x81300278`.
  3. On `probe3`'s first scene, `ge-gxm/src/gxm.c:begin() -> context()` (`0x8104ecf2`) called `sceGxmSetFragmentTexture(ctx, 1, &g->reciprocals)` before calling `sceGxmSetFragmentProgram()`.
  4. Sony's `SceGxm` (`0xe00816c0`) at **`pc = 0xe0085b88` (`SceGxm + 0x44c8`)** wrote the 4 valid descriptor words of `g->reciprocals` (`{0x03fe0090, 0x6c0ff07f, 0x73701000, 0x80000000}`) into `ctx+0x0b0`, dereferenced dangling `ctx->fragmentProgram` (`0x81300278`), read corrupted pointer **`r3 = 0x87000000`**, and faulted reading **`[r3 + 0x1c]` = `DFAR = 0x8700001c`** (`DFSR = 0x000000f5`, ARM Data Abort Translation Fault).
- **Registers (`THREAD_REG_INFO`, `KZODG0001`)**: `r0=0x70100000`, `r1=0x00000004`, `r2=0x00000000`, `r3=0x87000000`, `r4=0x03fe0090`, `r5=0x73701000`, `r6..r9=0`, `r10=0x821eb9bc`, `r11=0x0000345c`, `r12=0x701000a8`, `sp=0x812353a4` (256 KiB stack `0x81201000..0x81241000`, no overflow), `lr=0x6c0ff07f`, `pc=0xe0085b88`, `cpsr=0xa0030010`, `DFSR=0x000000f5`, `DFAR=0x8700001c`.
- **Fault address vs memory map (`MEM_BLK_INFO`, 21 blocks)**: `0x8700001c` belongs to **no** mapped block — it sits `0x3d0001c` (`~61 MiB`) past the end of `Newlib heap` (`0x81300000..0x83300000`) and below `SceCommonDialogReserve` (`0xd0020000`). All Probe 3 allocations (`p3-arena` `16 MiB`, `p3-buf` `16 MiB` CDRAM, `p3-tex` `8 MiB`, `p3-rb` `2.125 MiB`, `SceGxmRenderTarget` `400 KiB`) succeeded and were mapped (`~113.3 MiB` of `222 MiB` user RAM).
- **Comparison with `ge-gxm/app/gpu.c`**: Identical GXM init parameters, ring sizes, mapping attributes, 16 MiB arena, and 256 KiB stack. `ge-gxm/app` uses a `64 MiB` heap (vs our `32 MiB`) and starts with a fresh `ctx` (`ctx->fragmentProgram == NULL`) without running earlier sub-probes that free bound programs. `ge-gxm` is **not** at fault and was **not** modified.
- **`Cannot allocate physical memory from [ScePhyMemPartGame]` in `TTY_INFO2`**: Global kernel ring-buffer (`klog`) 1 MiB-page fallback messages from prior activity or crash-dialog initialization (`[SceCommonDialog] Starting Init(), type 16`). Every Probe 3 allocation succeeded in `MEM_BLK_INFO`, and `after_probe2` showed `164,864 KiB` free user RAM and `94,208 KiB` free CDRAM. The new build additionally logs `before_probe3`, `p3_open_*`, and checks every alloc/map/create call explicitly.

#### Fix Applied in New `kzodg_probe.vpk` (`b5daec29...`)

1. Run **Probe 3 first** in a fresh process (`main.c`), before any other sub-probe.
2. Add `probe_gpu_reset_context()` (`sceGxmFinish`, `sceGxmDestroyContext`, zero `hostMem`, `sceGxmCreateContext`) and call it at the end of `p3_ctx_close()` and `run_probe2_min_fbread()` so `ctx->fragmentProgram` is always `NULL` between `Prep -> 3A/3C -> 3B/3D -> min_fbread`.
3. Add explicit error logging on every alloc/map/create failure and log `MEMORY tag=before_probe3` and `p3_open_*`.
4. Add `main_vx_med_us` / `main_vx_max_us` and `total_vx_max_us` to `P3_RUN` output.
5. Add standalone `run_probe2_min_fbread()` (`kzodg_min_fbread_f.gxp`, minimal `__nativecolor` read+writeback shader, 1/2/4/8 layers CDRAM & MAIN, 30 reps).
6. Fix `p2_pack_565_col_bgr()` expectation to real Vita (`0x00e508`, keeping `0x00451c` only under `FOR_VITA3K_BUILD`).
7. Omit `probe5.c` (`5E` instancing) from the new build; do not repeat finished Probe 2 (34 configs) or Probe 5 measurements.

### Pending Physical Vita Session (Awaiting Roland's Approval of `b5daec29...`)

1. **`kzodg_probe.vpk`** (`SHA-256 b5daec291056698c1b5e3653ff3dd05ee767e8e53aa5e008d8583e67aba72c6c`): one start with `gow11953.gep`. Runs Probe 3 first (Prep + 3A/3C + 3B/3D, 5 reps each, flushing every line immediately) then `run_probe2_min_fbread()` (30 reps).
2. **`kzodg_probe_plugin.suprx`** (`SHA-256 e6f2f6a3e0af046afb7a5fdb50affd184ceecf3f2bc7b64b3299829baa083f6a`, unchanged and still approved): run in the same session **only after** Probe 3 ends cleanly (God of War + Need for Speed).

### M0 Decision Gate (Physical Vita `main_merged` Median Only)

| Physical Vita `main_merged` time | Decision |
| --- | --- |
| `<= 28 ms` | **GO** — proceed to M1 renderer work |
| `28–45 ms` | **CHOOSE** — evaluate trade-offs with Roland before M1 |
| `> 45 ms` | **STOP** — do not build the renderer on this path |
