#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run kzodg_probe_vita3k.vpk (M0.7) in pinned official Vita3K build 4691 (8041ef142)."""
import hashlib
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import time
import zlib

HERE = pathlib.Path(__file__).resolve().parent
KZODG_ROOT = HERE.parent.parent.parent.parent  # agent-antigravity/kzodg
GXM_TOOLS = KZODG_ROOT / "ge-gxm" / "tools"
# Another PC: KZODG_VITA3K names the emulator, KZODG_GOW_GEP and KZODG_NFS_GEP converted recordings.
NFS_GEP = os.environ.get("KZODG_NFS_GEP")
BUILD_DIR = HERE / "build"
VPK = BUILD_DIR / "kzodg_probe_vita3k.vpk"
PROFILE = BUILD_DIR / "vita3k-profile"
RUN_DIR = BUILD_DIR / "vita3k-run"

VITA3K_EXE = pathlib.Path(os.environ.get("KZODG_VITA3K") or r"C:\Git\ge-replacement\ge-gxm\build\vita3k-stock-4691\Vita3K.exe")
GOW_DUMP = pathlib.Path(r"C:\Git\_reference\ppsspp-framedumps-full\dumps\11953 NPUG80325_0001 Performance regression in God Of War 1.8.0.ppdmp")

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


def write_png_rgb(path: pathlib.Path, w: int, h: int, rgba_le: bytes) -> None:
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    raw = bytearray()
    row_bytes = w * 4
    for y in range(h):
        raw.append(0)
        row = rgba_le[y * row_bytes:(y + 1) * row_bytes]
        for x in range(0, row_bytes, 4):
            raw.extend(row[x:x + 3])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    path.write_bytes(png)


def decode_pixf_to_pngs(pixels_path: pathlib.Path, out_dir: pathlib.Path) -> list[str]:
    names = {
        0: "gow_b1.png", 1: "gow_b5.png", 2: "gow_b6.png", 3: "gow_b7.png",
        10: "nfs_b1.png", 11: "nfs_b5.png", 12: "nfs_b6.png", 13: "nfs_b7.png",
        20: "gow_pipe_same.png", 21: "gow_pipe_small.png", 30: "nfs_pipe_same.png", 31: "nfs_pipe_small.png",
    }
    saved: list[str] = []
    if not pixels_path.is_file():
        return saved
    data = pixels_path.read_bytes()
    off = 0
    while off + 16 <= len(data):
        magic, idx, h, w = struct.unpack_from("<IIII", data, off)
        off += 16
        if magic != 0x46584950:
            break
        if w == 0:
            w = 480
        size = w * h * 4
        if off + size > len(data):
            break
        pixels = data[off:off + size]
        off += size
        if idx in names:
            out_path = out_dir / names[idx]
            write_png_rgb(out_path, w, h, pixels)
            saved.append(f"{names[idx]}({w}x{h})")
    return saved


def ensure_gep(dump_path: pathlib.Path, gep_path: pathlib.Path) -> None:
    if gep_path.is_file():
        return
    sys.path.insert(0, str(GXM_TOOLS))
    import ppplay
    body, about = ppplay.convert(dump_path.read_bytes())
    gep_path.write_bytes(body)
    print(f"Converted {dump_path.name} -> {gep_path.name} ({len(body)} bytes, disp=0x{about['display']['address']:08x})")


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
    gow_gep = pathlib.Path(os.environ.get("KZODG_GOW_GEP") or BUILD_DIR / "gow11953.gep")
    ensure_gep(GOW_DUMP, gow_gep)

    data_dir = PROFILE / "ux0" / "data"
    app_dir = PROFILE / "ux0" / "app" / "KZODG0001"
    data_dir.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(app_dir, ignore_errors=True)

    log_path = data_dir / "kzodg0001.log"
    for p in (log_path, data_dir / "kzodg0001.stop", data_dir / "kzodg0001.dump_pixels",
              data_dir / "kzodg0001.pixels", data_dir / "kzodg0001_nfs.gep"):
        p.unlink(missing_ok=True)

    shutil.copyfile(gow_gep, data_dir / "kzodg0001.gep")
    if NFS_GEP:
        shutil.copyfile(NFS_GEP, data_dir / "kzodg0001_nfs.gep")
    (data_dir / "kzodg0001.fast").write_bytes(b"1\n")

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
            deadline = t0 + 550.0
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
            for p in (data_dir / "kzodg0001.fast", data_dir / "kzodg0001.gep", data_dir / "kzodg0001_nfs.gep"):
                p.unlink(missing_ok=True)

    elapsed = time.monotonic() - t0
    log_text = log_path.read_text(errors="replace") if log_path.is_file() else ""
    (RUN_DIR / "kzodg0001.log").write_text(log_text, encoding="utf-8")
    pixels_path = data_dir / "kzodg0001.pixels"
    saved_pngs = decode_pixf_to_pngs(pixels_path, RUN_DIR)
    pixels_path.unlink(missing_ok=True)
    print(f"Vita3K finished in {elapsed:.1f}s (exit={proc.returncode})")
    if saved_pngs:
        print("Saved local PNGs:", ", ".join(saved_pngs))
    print("=== GUEST LOG ===")
    print(log_text)

    log_lines = log_text.splitlines()

    def pic_val(mode: str, key: str):
        prefix = f"M05_PIC tag=gow mode={mode} "
        for line in log_lines:
            if line.startswith(prefix) and f"{key}=" in line:
                return line.split(f"{key}=", 1)[1].split()[0]
        return None

    def pic_ok(mode: str) -> bool:
        v = pic_val(mode, "nonblack")
        if not v or "/" not in v:
            return False
        nb = v.split("/", 1)[0]
        return nb.isdigit() and int(nb) > 0

    b5_mean = pic_val("B5_realistic", "mean_x100")
    b6_mean = pic_val("M06_B6", "mean_x100")
    b6_closer = (b5_mean is not None and b6_mean is not None and int(b6_mean) < int(b5_mean))

    checks = {
        "INIT": "INIT rc=0" in log_text,
        "GOW_EXACT": any(l.startswith("M05_VERIFY_1X tag=gow ") and "exact=130560/130560" in l for l in log_lines),
        "GOW_CRC": any(l.startswith("M05_CRC_CHECK tag=gow ") and "crc_match=1" in l for l in log_lines),
        "GOW_STENCIL_B6": any(l.startswith("M05_STENCIL_PROOF tag=gow mode=M06_B6 ") and "pass=1 status=VALID" in l for l in log_lines),
        "GOW_PICS": all(pic_ok(m) for m in ("B1_base", "B5_realistic", "M06_B6")),
        "B6_CLOSER_TO_B1": b6_closer,
        "M06_GPU_DONE": "M06_GPU tag=gow done rc=0" in log_text,
        "CPU_B1": any(l.startswith("M06_CPU_B1 ") for l in log_lines),
        "CPU_B2": any(l.startswith("M06_CPU_B2 ") for l in log_lines),
        "CPU_B3": any(l.startswith("M06_CPU_B3 mode=dedup ") for l in log_lines),
        "CPU_B4": any(l.startswith("M06_CPU_B4 ") for l in log_lines),
        "CPU_B5": any(l.startswith("M06_CPU_B5 case=b5_b6_full ") for l in log_lines),
        "CPU_B1_B2_RAW": any(l.startswith("M06_CPU_B1 ") and "prims=9451 " in l and "tris=41966 " in l for l in log_lines)
                         and any(l.startswith("M06_CPU_B2 ") and "prims=9451 " in l and "tris=41966 " in l and "ovf=0 " in l for l in log_lines),
        "CPU_MATCH_LOGGED": any(l.startswith("M06_CPU_MATCH ") for l in log_lines),
        "M06_CPU_DONE": "M06_CPU done rc=0" in log_text,
        "M07_GOW": "M07_PIPE tag=gow done rc=0" in log_text and "M07_SAME tag=gow same=1 " in log_text,
        "M07_NFS": not NFS_GEP or ("M07_PIPE tag=nfs done rc=0" in log_text and "M07_SAME tag=nfs same=1 " in log_text
                                   and "M06_GPU tag=nfs done rc=0" in log_text),
        "DONE": "DONE rc=0 cleanup=0" in log_text,
    }
    print(f"B5 mean_x100={b5_mean} vs B6 mean_x100={b6_mean}")
    print("CHECKS:", checks)
    ok = all(checks.values())
    print("VITA3K CHECK:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
