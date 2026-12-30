#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs build/kzodg_m1_vita3k.vpk in the pinned official Vita3K 4691 (8041ef142):
run_vita3k.py VITA3K [GOW.kzm] [RACE.kzm] [RACE.gep]   ("-" leaves one out)
Pictures and log go to build/run. Vita3K's times say nothing about a Vita."""
import os, pathlib, re, shutil, struct, subprocess, sys, time, zlib
HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/"probes"/"app"))
import run_vita3k as probe
exe = pathlib.Path(sys.argv[1]).resolve()
vpk = HERE/"build"/("kzodg_m1_vita3k_live.vpk" if os.environ.get("KZODG_LIVE") else "kzodg_m1_vita3k.vpk")
version = subprocess.run([str(exe), "--version"], cwd=exe.parent, capture_output=True, text=True, errors="replace").stdout
if probe.EXPECTED_VITA3K not in version.split():
    sys.exit(f"not the pinned Vita3K: {version}")
# Each choice of recordings has its own folders, so that runs can go side by side.
kind = os.environ.get("KZODG_LIVE", "") + "_".join(n for n, p in zip(("gow", "nfs", "hunt"), sys.argv[2:]) if p != "-") or "none"
profile, run = HERE/"build"/f"profile_{kind}", HERE/"build"/f"run_{kind}"
data = profile/"ux0"/"data"
data.mkdir(parents=True, exist_ok=True)
shutil.rmtree(run, ignore_errors=True); run.mkdir()
shutil.rmtree(profile/"ux0"/"app"/"KZODG0001", ignore_errors=True)
for p in data.glob("kzodg0001*"): p.unlink()
for name, path in zip(("gow", "nfs", "hunt"), sys.argv[2:]):
    if path != "-": shutil.copyfile(path, data/f"kzodg0001_{name}.{'gep' if name == 'hunt' else 'kzm'}")
(data/"kzodg0001.fast").write_bytes(b"1"); (data/"kzodg0001.dump_pixels").write_bytes(b"1")
config = run/"config.yml"
config.write_text(probe.CONFIG.format(profile=profile.as_posix()), encoding="utf-8")
log = data/"kzodg0001.log"
with (run/"emulator.log").open("wb") as out:
    p = subprocess.Popen([str(exe), "--config-location", str(config), "--frontend", "sdl", str(vpk)], cwd=run, stdout=out, stderr=subprocess.STDOUT)
    end = time.monotonic() + 100
    while time.monotonic() < end and p.poll() is None and not (log.is_file() and "\nDONE " in log.read_text(errors="replace")):
        time.sleep(0.3)
    try: p.wait(10)
    except subprocess.TimeoutExpired: p.kill(); p.wait()
text = log.read_text(errors="replace") if log.is_file() else ""
(run/"kzodg0001.log").write_text(text)
print(text)
pixels = data/"kzodg0001.pixels"
if pixels.is_file():
    d, at = pixels.read_bytes(), 0
    while at + 16 <= len(d):
        _, i, h, w = struct.unpack_from("<4I", d, at); at += 16
        probe.write_png_rgb(run/{40: "gow.png", 41: "race.png"}.get(i, f"{i}.png"), w, h, d[at:at + w*h*4]); at += w*h*4
for p in data.glob("kzodg0001*"): p.unlink()
sys.exit(0 if re.search(r"DONE rc=0 cleanup=0", text) else 1)
