#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run kzodg_probe_vita3k.vpk (M0.5) in pinned official Vita3K build 4691 (8041ef142)."""
import hashlib
import pathlib
import shutil
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
KZODG_ROOT = HERE.parent.parent.parent.parent  # agent-antigravity/kzodg
GXM_TOOLS = KZODG_ROOT / "ge-gxm" / "tools"
BUILD_DIR = HERE / "build"
VPK = BUILD_DIR / "kzodg_probe_vita3k.vpk"
PROFILE = BUILD_DIR / "vita3k-profile"
RUN_DIR = BUILD_DIR / "vita3k-run"

VITA3K_EXE = pathlib.Path(r"C:\Git\ge-replacement\ge-gxm\build\vita3k-stock-4691\Vita3K.exe")
GOW_DUMP = pathlib.Path(r"C:\Git\_reference\ppsspp-framedumps-full\dumps\11953 NPUG80325_0001 Performance regression in God Of War 1.8.0.ppdmp")
NFS_DUMP = pathlib.Path(r"C:\Git\_reference\ppsspp-framedumps-full\dumps\21780 ULUS10114_0001 Need for Speed Carbon.ppdmp")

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
    gow_gep = BUILD_DIR / "gow11953.gep"
    nfs_gep = BUILD_DIR / "nfs21780.gep"
    ensure_gep(GOW_DUMP, gow_gep)
    include_nfs = NFS_DUMP.is_file()
    if include_nfs:
        ensure_gep(NFS_DUMP, nfs_gep)

    data_dir = PROFILE / "ux0" / "data"
    app_dir = PROFILE / "ux0" / "app" / "KZODG0001"
    data_dir.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(app_dir, ignore_errors=True)

    log_path = data_dir / "kzodg0001.log"
    for p in (log_path, data_dir / "kzodg0001.stop", data_dir / "kzodg0001.dump_pixels",
              data_dir / "kzodg0001.pixels", data_dir / "kzodg0001_nfs.gep"):
        p.unlink(missing_ok=True)

    shutil.copyfile(gow_gep, data_dir / "kzodg0001.gep")
    if include_nfs and nfs_gep.is_file():
        shutil.copyfile(nfs_gep, data_dir / "kzodg0001_nfs.gep")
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
            for p in (data_dir / "kzodg0001.fast", data_dir / "kzodg0001.gep", data_dir / "kzodg0001_nfs.gep"):
                p.unlink(missing_ok=True)

    elapsed = time.monotonic() - t0
    log_text = log_path.read_text(errors="replace") if log_path.is_file() else ""
    (RUN_DIR / "kzodg0001.log").write_text(log_text, encoding="utf-8")
    print(f"Vita3K finished in {elapsed:.1f}s (exit={proc.returncode})")
    print("=== GUEST LOG ===")
    print(log_text)

    log_lines = log_text.splitlines()
    checks = {
        "INIT": "INIT rc=0" in log_text,
        "M05A": "M05A done px_fails=0 rc=0" in log_text,
        "GOW_EXACT": any(l.startswith("M05_VERIFY_1X tag=gow ") and "exact=130560/130560" in l for l in log_lines),
        "GOW_CRC": any(l.startswith("M05_CRC_CHECK tag=gow ") and "crc_match=1" in l for l in log_lines),
        "GOW_DONE": "M05_FRAME tag=gow done rc=0" in log_text,
        "DONE": "DONE rc=0 cleanup=0" in log_text,
    }
    if include_nfs:
        checks["NFS_CRC"] = any(l.startswith("M05_CRC_CHECK tag=nfs ") and "crc_match=1" in l for l in log_lines)
        checks["NFS_DONE"] = "M05_FRAME tag=nfs done rc=0" in log_text
    print("CHECKS:", checks)
    ok = all(checks.values())
    print("VITA3K CHECK:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
