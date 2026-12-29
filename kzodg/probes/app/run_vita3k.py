#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run kzodg_probe_vita3k.vpk in pinned official Vita3K build 4691 (8041ef142).

Generates build/gow11953.gep from hrydgard/ppsspp-framedumps 11953, runs the
probe suite in fast mode with pixel dumps, verifies all probe assertions, and
compares the dumped Probe 3 frames against the PSP reference PNG.
"""
import hashlib
import math
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import time

import numpy as np
from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
KZODG_ROOT = HERE.parent.parent.parent.parent  # agent-antigravity/kzodg
GXM_TOOLS = KZODG_ROOT / "ge-gxm" / "tools"
BUILD_DIR = HERE / "build"
VPK = BUILD_DIR / "kzodg_probe_vita3k.vpk"
PROFILE = BUILD_DIR / "vita3k-profile"
RUN_DIR = BUILD_DIR / "vita3k-run"

VITA3K_EXE = pathlib.Path(r"C:\Git\ge-replacement\ge-gxm\build\vita3k-stock-4691\Vita3K.exe")
GOW_DUMP = pathlib.Path(r"C:\Git\_reference\ppsspp-framedumps-full\dumps\11953 NPUG80325_0001 Performance regression in God Of War 1.8.0.ppdmp")
GOW_REF = pathlib.Path(r"C:\Git\_reference\ppsspp-framedumps-full\ref\11953 NPUG80325_0001 Performance regression in God Of War 1.8.0-psp.png")
PPSSPP_TOOLS = pathlib.Path(r"C:\Git\_reference\PPSSPP\Tools")

EXPECTED_VITA3K = "4691-8041ef142"
CONFIG = """---
pref-path: {profile}/
initial-setup: true
show-welcome: false
check-for-updates: false
backend-renderer: Vulkan
resolution-multiplier: 1
disable-surface-sync: false
async-pipeline-compilation: false
high-accuracy: true
...
"""
PIXF = struct.Struct("<4s3I")


def psnr_db(a: np.ndarray, b: np.ndarray) -> float:
    mse = float(np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2))
    if mse == 0.0:
        return 99.99
    return 10.0 * math.log10((255.0 * 255.0) / mse)


def main() -> int:
    if not VPK.is_file():
        sys.exit(f"Missing VPK: {VPK}. Run FOR_VITA3K=1 sh build.sh first.")
    if not VITA3K_EXE.is_file():
        sys.exit(f"Missing pinned Vita3K executable: {VITA3K_EXE}")

    ver = subprocess.run([str(VITA3K_EXE), "--version"], cwd=VITA3K_EXE.parent,
                         capture_output=True, text=True, errors="replace").stdout.strip()
    if EXPECTED_VITA3K not in ver.split():
        sys.exit(f"Refusing non-pinned Vita3K build: '{ver}' (expected {EXPECTED_VITA3K})")

    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    gep_path = BUILD_DIR / "gow11953.gep"
    if not gep_path.is_file():
        sys.path.insert(0, str(GXM_TOOLS))
        import ppplay
        body, about = ppplay.convert(GOW_DUMP.read_bytes())
        gep_path.write_bytes(body)
        print(f"Converted 11953 -> {gep_path.name} ({len(body)} bytes, disp=0x{about['display']['address']:08x})")

    data_dir = PROFILE / "ux0" / "data"
    app_dir = PROFILE / "ux0" / "app" / "KZODG0001"
    data_dir.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(app_dir, ignore_errors=True)

    log_path = data_dir / "kzodg0001.log"
    px_path = data_dir / "kzodg0001.pixels"
    for p in (log_path, px_path, data_dir / "kzodg0001.stop"):
        p.unlink(missing_ok=True)

    shutil.copyfile(gep_path, data_dir / "kzodg0001.gep")
    (data_dir / "kzodg0001.fast").write_bytes(b"1\n")
    (data_dir / "kzodg0001.dump_pixels").write_bytes(b"1\n")

    if RUN_DIR.exists():
        shutil.rmtree(RUN_DIR, ignore_errors=True)
    RUN_DIR.mkdir(parents=True)
    config_path = RUN_DIR / "config.yml"
    config_path.write_text(CONFIG.format(profile=PROFILE.resolve().as_posix()), encoding="utf-8")

    print(f"Running {VPK.name} (SHA256={hashlib.sha256(VPK.read_bytes()).hexdigest()[:16]}...) in Vita3K {ver}", flush=True)
    t0 = time.monotonic()
    with (RUN_DIR / "emulator.log").open("wb") as emu_log:
        proc = subprocess.Popen(
            [str(VITA3K_EXE), "--config-location", str(config_path), "--frontend", "sdl", str(VPK.resolve())],
            cwd=RUN_DIR, stdout=emu_log, stderr=subprocess.STDOUT,
        )
        try:
            deadline = t0 + 300.0
            while time.monotonic() < deadline and proc.poll() is None:
                if log_path.is_file():
                    txt = log_path.read_text(errors="replace")
                    if "\nDONE " in txt or txt.startswith("DONE "):
                        break
                time.sleep(0.5)
            try:
                proc.wait(timeout=15.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            for p in (data_dir / "kzodg0001.fast", data_dir / "kzodg0001.dump_pixels", data_dir / "kzodg0001.gep"):
                p.unlink(missing_ok=True)

    elapsed = time.monotonic() - t0
    log_text = log_path.read_text(errors="replace") if log_path.is_file() else ""
    (RUN_DIR / "kzodg0001.log").write_text(log_text, encoding="utf-8")
    print(f"Vita3K finished in {elapsed:.1f}s (exit={proc.returncode})")
    print("=== GUEST LOG ===")
    print(log_text)

    # Parse and compare dumped PIXF images against GoW 11953 reference.
    if px_path.is_file() and GOW_REF.is_file():
        raw = px_path.read_bytes()
        shutil.copyfile(px_path, RUN_DIR / "kzodg0001.pixels")
        ref = np.asarray(Image.open(GOW_REF).convert("RGB"))[:272, :480]
        labels = {0: "full_1x", 1: "merged_1x", 2: "merged_2x_down"}
        at = 0
        imgs = {}
        while at + PIXF.size <= len(raw):
            magic, idx, rows, _ = PIXF.unpack_from(raw, at)
            if magic != b"PIXF" or rows != 272:
                break
            at += PIXF.size
            size = 480 * 272 * 4
            if at + size > len(raw):
                break
            arr = np.frombuffer(raw, np.uint8, size, at).reshape(272, 480, 4)[:, :, :3].copy()
            at += size
            imgs[idx] = arr
            name = labels.get(idx, f"idx_{idx}")
            Image.fromarray(arr).save(RUN_DIR / f"p3_{name}.png")
            diff = np.abs(arr.astype(np.int16) - ref.astype(np.int16))
            print(f"IMG {name} vs PSP ref: PSNR={psnr_db(arr, ref):.2f}dB mean_abs={diff.mean():.2f} max={diff.max()} nonzero_px={int((arr != 0).any(axis=2).sum())}/130560")
        if 0 in imgs and 1 in imgs:
            diff = np.abs(imgs[0].astype(np.int16) - imgs[1].astype(np.int16))
            exact = int((~diff.any(axis=2)).sum())
            print(f"IMG merged_1x vs full_1x: PSNR={psnr_db(imgs[0], imgs[1]):.2f}dB exact={exact}/130560 mean_abs={diff.mean():.3f} max={diff.max()}")
        if 0 in imgs and 1 in imgs and PPSSPP_TOOLS.is_dir():
            sys.path.insert(0, str(PPSSPP_TOOLS))
            import argparse, image_compare
            opts = argparse.Namespace(tolerance=12, radius=1, min_neighbors=5, block=8, block_tolerance=8.0, crop=(480, 272))
            _, _, area, blocks, bias = image_compare.compare(imgs[1].astype(np.int16), imgs[0].astype(np.int16), opts)
            print(f"IMG_COMPARE merged_1x vs full_1x: area={int(area.sum())} blocks={int(blocks.sum())} bias={[round(float(-b), 2) for b in bias]}")

    ok = (
        "INIT rc=0" in log_text
        and "P3_VERIFY_MERGED_1X" in log_text
        and "exact=130560/130560" in log_text
        and "mrg_cd_scenes=1" in log_text
        and "mrg_mn_scenes=1" in log_text
        and "PROBE2_MIN_FBREAD done px_fails=0 rc=0" in log_text
        and "DONE rc=0 cleanup=0" in log_text
    )
    print("VITA3K CHECK:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
