# KZODG Milestone M0 Evidence Ledger

Status: **Preliminary (HOST and Vita3K 4691 complete; PHYSICAL_VITA not run)**

No renderer code has been written. This ledger records the baseline tests, built probe binaries, HOST results, pinned Vita3K 4691 verification results, and the pending physical Vita test plan for Milestone M0 (`kzodg_probe_plugin` and `kzodg_probe`).

---

## Metadata & Artifacts

- **Working repo**: `adrenaline-native-res`
  - Branch: `antigravity/kzodg-m0`
  - Base commit: `8649e61`
- **Reference/library repo (unmodified)**: `ge-gxm`
  - Branch: `claude/project-thread-zqibn4`
  - Commit: `a864ca5`
  - `.deps/nativeres` pin: `8140645230b629130330e36bafb4a6d48edeffd0`
- **Vita3K pin**: Official build `4691` (commit `8041ef142`), `high-accuracy: true`, Vulkan backend, `resolution-multiplier: 1`, `disable-surface-sync: false`, `async-pipeline-compilation: false`
- **Test frame dump**: `ppsspp-framedumps` `11953` (`NPUG80325_0001 Performance regression in God Of War 1.8.0.ppdmp`), converted locally to gitignored `gow11953.gep` (`3,220,304` bytes)

### Built Artifacts

| Artifact | Size (bytes) | SHA-256 | Notes |
| --- | ---: | --- | --- |
| `kzodg_probe_plugin.suprx` | `6,756` | `e6f2f6a3e0af046afb7a5fdb50affd184ceecf3f2bc7b64b3299829baa083f6a` | Probe 1 read-only user plugin (`-Wl,--defsym,__sce_headroom=0x2000`) |
| `kzodg_instanced_v.gxp` | `356` | `a13faceb3bb615f7934e68e4241aa8231298f43c93c6959614c3e7060fb8d88c` | Probe 5E instanced vertex shader (`GXP\0`, compiled via `compile_gxp.py` + Vita3K 4691) |
| `kzodg_probe.vpk` | `501,212` | `17a60717f066ac84726b5b13673444b48ea8905d981b85d9c63bfa9d04040e65` | Physical Vita build (no Vita3K patches) |
| `kzodg_probe_vita3k.vpk` | `501,284` | `4c7c0c4ef1c35a4303b9d0adbbdd6fe1d44d2b7075b65a3d8a609fbdbd4577d1` | `FOR_VITA3K=1` build for pinned Vita3K 4691 only |

---

## HOST

### Baseline Repository Tests

- `cargo test -p nativeres-core`: **896 passed, 0 failed**
- `ge-gxm` `sh tools/build.sh host`: **142 passed, 0 failed**

### Probe 1 (`kzodg_probe_plugin`)

- `test_host`: **PASS**
- ELF symbol audit (`arm-vita-eabi-readelf -s`): strictly read-only imports (`sceDisplayGetFrameBuf`, `sceDisplayWaitVblankStart`, `sceKernelGetFreeMemorySize`, `sceKernelGetMemBlockInfoByAddr`, `scePowerGet*ClockFrequency`, `sceKernelCreateThread`/`StartThread`/`DelayThread`/`GetProcessTimeWide`, `sceClibMemset`/`Snprintf`, `sceIoMkdir`/`Open`/`Write`/`Close`). Zero hooks, zero `taihen`, zero `sceKernelAllocMemBlock`, zero GXM imports.

### Probes 2, 3, 5 (`kzodg_probe`)

- `test_host` (including GoW `11953` `gow11953.gep`): **PASS**
- Universal GE display-list analyzer (`pass_filter.h`) on GoW `11953`:
  - `passes=17 main=3 effect=14 snaps=7 snap_bytes=565248 stalls=3`
  - `filtered: orig=75600 only=73072 merged=75371`
  - Relocated non-overlapping compacted snapshots fit within free VRAM `0x000000..0x08c000` (`560 KiB`, `552 KiB` used, `8 KiB` spare):
    - `snap[0]`: pass 8, stall 7227, `0x161a00 (s=1024) -> 0x000000 (s=64)` `64x64` (`8,192 B`)
    - `snap[1]`: pass 8, stall 7227, `0x161800 (s=1024) -> 0x002000 (s=64)` `64x64` (`8,192 B`)
    - `snap[2]`: pass 8, stall 7227, `0x161880 (s=1024) -> 0x004000 (s=64)` `64x64` (`8,192 B`)
    - `snap[3]`: pass 8, stall 7227, `0x161900 (s=1024) -> 0x006000 (s=64)` `64x64` (`8,192 B`)
    - `snap[4]`: pass 8, stall 7227, `0x161980 (s=1024) -> 0x008000 (s=64)` `64x64` (`8,192 B`)
    - `snap[5]`: pass 10, stall 73357, `0x162000 (s=512) -> 0x00a000 (s=256)` `256x256` (`262,144 B`)
    - `snap[6]`: pass 16, stall 74565, `0x162000 (s=512) -> 0x04a000 (s=256)` `256x256` (`262,144 B`, tracks `0xea` TRXKICK clobber from pass 9 into `0x18a000..0x1ec200`)

---

## VITA3K (official build 4691, commit `8041ef142`, `high-accuracy: true`)

> **WARNING**: Vita3K runs on the PC host GPU (Vulkan) and does **NOT** represent PS Vita hardware speed or memory bandwidth. All Vita3K timings (`emu_only=1`) are excluded from Milestone M0 speed and gate decisions.

Command: `python kzodg/probes/app/run_vita3k.py` (`kzodg_probe_vita3k.vpk`, `fast=1`, `dump_pixels=1`, `vita3k_build=1`, runtime `45.8s`, exit `0`).

### Lifecycle & Memory

- `CLOCKS tag=startup cpu=444 gpu=222 bus=222 xbar=166`
- `MEMORY tag=at_start rc=0 free_user=230686720(225280K) free_cdram=117440512(114688K) free_phycont=27262976(26624K)`
- `MEMORY tag=after_gxm_init rc=0 free_user=171966464(167936K) free_cdram=96468992(94208K) free_phycont=27262976(26624K)`
- `MEMORY tag=after_probe2 rc=0 free_user=171966464(167936K) free_cdram=96468992(94208K) free_phycont=27262976(26624K)`
- `MEMORY tag=after_probe3 rc=0 free_user=171966464(167936K) free_cdram=96468992(94208K) free_phycont=27262976(26624K)`
- `INIT rc=0`
- `CLEAN context / patcher / memory / terminate`
- `DONE rc=0 cleanup=0`
- `VITA3K CHECK: PASS`

### Probe 2 (Fill-rate & Memory-Placement Matrix — Correctness Only)

- `PROBE2 done configs=34 px_fails=0 rc=0` (**PASS**: all 34 configs verified pixels; timings intentionally omitted as emulator-only)

### Probe 5 (0B, 0C, 0E)

- **5A (0B — P4 nibble order)**: `PROBE5_0B order=LOW_NIBBLE_FIRST p00=ff0000ff p10=ff00ff00 mismatches=0/256` (**PASS**)
- **5B (0C — 1.5 MiB copy correctness)**: `rc_0c=0` (**PASS** on 5/5 Vita3K-supported cases; emulator timings omitted):
  - `transfer_u8888_main_to_main`: `rc=00000000 ok=1`
  - `transfer_u8888_main_to_cdram`: `rc=00000000 ok=1`
  - `transfer_alias_u565_1_5mib`: `rc=00000000 ok=1`
  - `transfer_convert_8888_to_565`: `rc=00000000 ok=0 emu_unsupported=1` (`bad=393214 first_got=aaaa first_exp=0000`) — **Vita3K 4691 gap**: emulator logs `[renderer::cmd_handle_transfer_copy]: Unhandled format conversion from 0x60000 to 0x30000` (`U8U8U8U8_ABGR -> U5U6U5_BGR`). Strict failure remains enabled on the physical Vita build (`is_vita3k_build == 0`).
  - `dmac_memcpy_1_5mib`: `rc=00000000 ok=1`
  - `cpu_memcpy_1_5mib`: `rc=0 ok=1`
- **5C (0E — Instanced sprites, 65 instances in one `sceGxmDrawInstanced` call, `indexWrap=6`)**:
  - `PROBE5_0E draw_rc=00000000 changed=130560 sprites_ok=64/64 bg_ok=8/8 mismatches=0 first=000000/000000` (**PASS**)
- `PROBE5 done rc_0b=0 rc_0c=0 rc_0e=0`

### Probe 3 (GoW `11953` Replay — Correctness & Scene Merging Only)

- `P3_VERIFY_MERGED_1X scenes=1 crc=9ec01b70 nonblack=130560 exact=130560/130560 max_diff=0 mean_x100=0`
- `P3_RUN label=full_cdram rc=0 scenes=27 px_crc=7af7e92c px_nonblack=45994`
- `P3_RUN label=main_only_cdram rc=0 scenes=1 px_crc=458b8e78 px_nonblack=124623`
- `P3_RUN label=main_merged_cdram rc=0 scenes=1 px_crc=82c4ef94 px_nonblack=130560`
- `P3_RUN label=full_main rc=0 scenes=27 px_crc=7af7e92c px_nonblack=45994`
- `P3_RUN label=main_only_main rc=0 scenes=1 px_crc=458b8e78 px_nonblack=124623`
- `P3_RUN label=main_merged_main rc=0 scenes=1 px_crc=82c4ef94 px_nonblack=130560`
- `PROBE3_SUMMARY emu_only=1 ... mrg_cd_scenes=1 ... mrg_mn_scenes=1` (all 606 draws merged into 1 single GXM scene; emulator timings and emulator `gate_*` labels do not count as hardware evidence)

### Image Comparisons (Probe 3 vs GoW `11953` PSP Reference)

| Comparison | PSNR (dB) | Mean abs | Max | Nonzero / Exact |
| --- | ---: | ---: | ---: | --- |
| `full_1x` vs PSP ref | `27.77` | `1.83` | `239` | `130,560 / 130,560` nonzero |
| `merged_1x` vs PSP ref | `27.77` | `1.83` | `239` | `130,560 / 130,560` nonzero |
| `merged_2x_down` vs PSP ref | `27.13` | `4.51` | `239` | `130,560 / 130,560` nonzero |
| `merged_1x` vs `full_1x` | **`99.99`** | **`0.000`** | **`0`** | **`130,560 / 130,560` exact** |

- `image_compare` (`merged_1x` vs `full_1x`, tolerance 12): `area=0 blocks=0 bias=[-0.0, -0.0, -0.0]`

---

## PHYSICAL_VITA

**Status: NOT RUN** — awaiting explicit approval from Roland to:
1. Access the physical PS Vita and run `kzodg_probe_plugin.suprx` and `kzodg_probe.vpk`.
2. Widen `ge-vita-companion/tools/vita-config.json` for title ID `KZODG0001` and its log/gep/pixels paths.
3. Confirm who currently controls the Vita.

### Unproven Items Requiring Physical Hardware

1. **Probe 1 (`kzodg_probe_plugin`)**: actual Adrenaline free memory (`user`, `cdram`, `phycont`), display framebuffer address/format/pitch, and clocks during a real PSP game.
2. **Probe 2**: real SGX543 fill-rate and memory-placement timings (CDRAM vs main, 8888 vs 565, depth load/store, P8/565/8888 textures, blend, alpha-test, `__nativecolor`).
3. **Probe 3**: real SGX543 GoW `11953` timings for `full_cdram`, `full_main`, `main_only_cdram`, `main_merged_cdram`, `main_only_main`, and `main_merged_main` at 2x quick mode.
4. **Probe 5A (0B)**: P4 nibble order on real SGX543 hardware.
5. **Probe 5B (0C)**: real `sceGxmTransferCopy` (including `transfer_convert_8888_to_565`, untested in Vita3K 4691), `sceDmacMemcpy`, and CPU `memcpy` bandwidth over 1.5 MiB.
6. **Probe 5C (0E)**: `sceGxmDrawInstanced` with `SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT` and `indexWrap=6` on real SGX543 hardware.

### Commands to Run Once Approved (Step 7)

```text
1. Probe 1 (read-only user plugin under Adrenaline):
   - Upload kzodg_probe_plugin.suprx to ux0:tai/ (or load via Adrenaline plugin entry).
   - Launch a PSP game inside Adrenaline; collect ux0:data/kzodg_probe_plugin.log.
   - Verify free memory (user/cdram/phycont), framebuffer layout, and clocks.

2. Probes 2, 3, 5 (standalone VPK — NOT kzodg_probe_vita3k.vpk):
   - Install kzodg_probe.vpk (title ID KZODG0001).
   - Upload gow11953.gep -> ux0:data/kzodg0001.gep.
   - Optional flags: remove ux0:data/kzodg0001.fast for full rep counts (30 reps on Probe 2, 10 reps on Probe 5C);
     create ux0:data/kzodg0001.dump_pixels to capture PIXF frames.
   - Launch KZODG0001; wait for DONE rc=0 cleanup=0 in ux0:data/kzodg0001.log.
   - Pull ux0:data/kzodg0001.log (and ux0:data/kzodg0001.pixels if dumped).
   - Confirm transfer_convert_8888_to_565 ok=1, P4 order, and PROBE5_0E sprites_ok=64/64 bg_ok=8/8.
```

### M0 Decision Gate (Physical Vita `main_merged` Median Only)

| Physical Vita `main_merged` time | Decision |
| --- | --- |
| `<= 28 ms` | **GO** — proceed to M1 renderer work |
| `28–45 ms` | **CHOOSE** — evaluate trade-offs with Roland before M1 |
| `> 45 ms` | **STOP** — do not build the renderer on this path |
