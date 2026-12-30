#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepares recordings that need the PSP's chip (drawn effect pictures, copies
out of video memory) for the renderer's replay app, in the pinned Vita3K 4691:
prepare_run.py VITA3K GE_GXM_DIR PPSSPP_FRAMEDUMPS_DIR OUT_DIR [--workers N] [--skip DIR]

Needs probes/app built with FOR_VITA3K=1 PROBE_DEFS=-DPROBE_ONLY_PREPARE. ge-gxm stands
in for the chip. The picture to compare to is the PSP's own; `chip_area` says how
far ge-gxm's is from it (per cent, as coverage_run.py judges): where that is large,
what it supplied may be wrong as well. --skip: leave out the frames prepared there.
One recording to a start: in Vita3K a second one is given textures of the first.
Call again until nothing is left to do. Never commit what it writes."""
import argparse, concurrent.futures as cf, json, pathlib, re, shutil, struct, subprocess, sys, threading, time
import numpy as np
from PIL import Image
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from coverage_run import ROOT, judge, probe

SLOTS = ("gow", "kzodg0001.gep"), ("nfs", "kzodg0001_nfs.gep")

def launch(names, a, slot):
    import ppplay
    home = a.out/f"worker{slot}"; profile, run = home/"profile", home/"run"
    data = profile/"ux0"/"data"; data.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(run, ignore_errors=True); run.mkdir(parents=True)
    shutil.rmtree(profile/"ux0"/"app"/"KZODG0001", ignore_errors=True)
    for p in data.glob("kzodg0001*"): p.unlink()
    rows, live = [dict(name=n, why="") for n in names], []
    for n, row in zip(names, rows):
        if not (a.corpus/"ref"/f"{n}-psp.png").is_file(): row["why"] = "no reference"; continue
        try: gep, _ = ppplay.convert((a.corpus/"dumps"/f"{n}.ppdmp").read_bytes())
        except Exception as e: row["why"] = f"converter: {e}"; continue
        _, memory, _, _, writes, blobs, _, _ = struct.unpack_from("<8I", gep)
        if memory > 8 << 20 or writes > 60000 or blobs > 12 << 20: row["why"] = f"too large: {memory} {writes} {blobs}"; continue
        (data/SLOTS[len(live)][1]).write_bytes(gep); live.append(row)
    if not live: return rows
    (data/"kzodg0001.fast").write_bytes(b"1")
    (run/"config.yml").write_text(probe.CONFIG.format(profile=profile.resolve().as_posix()), encoding="utf-8")
    log = data/"kzodg0001.log"
    with (run/"emulator.log").open("wb") as out:
        p = subprocess.Popen([str(a.vita3k), "--config-location", str((run/"config.yml").resolve()), "--frontend", "sdl", str(ROOT/"probes"/"app"/"build"/"kzodg_probe_vita3k.vpk")], cwd=run, stdout=out, stderr=subprocess.STDOUT)
        end = time.monotonic() + 45
        while time.monotonic() < end and p.poll() is None and not (log.is_file() and "\nDONE " in log.read_text(errors="replace")): time.sleep(0.2)
        try: p.wait(5)
        except subprocess.TimeoutExpired: p.kill(); p.wait()
    text = log.read_text(errors="replace") if log.is_file() else ""
    for (tag, _), row in zip(SLOTS, live):
        m = re.search(rf"PREPARED tag={tag} (.*)", text)
        if not m: row["why"] = "lost"; continue
        row.update({k: int(v) for k, v in re.findall(r"\b(rc|captures|capture_bytes|copies|stale_rows)=(-?\d+)", m[1])})
        made = data/f"kzodg0001_{tag}.kzm"
        if row["rc"] or not made.is_file(): row["why"] = f"rc {row['rc']}"; continue
        kzm = bytearray(made.read_bytes()); size = 480*272*4
        chip = np.frombuffer(bytes(kzm[-size:]), "u1").reshape(272, 480, 4)
        psp = np.zeros((272, 480, 4), "u1"); psp[..., 3] = 255
        im = np.asarray(Image.open(a.corpus/"ref"/f"{row['name']}-psp.png").convert("RGB"))[:272, :480]
        psp[:im.shape[0], :im.shape[1], :3] = im
        kzm[-size:] = psp.tobytes()
        to = a.out/"kzm"/f"{row['name']}.kzm"; to.write_bytes(kzm)
        row["chip_area"] = judge(chip.repeat(2, 0).repeat(2, 1), to)["area"]
    for p in data.glob("kzodg0001*"): p.unlink()
    return rows

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for n in ("vita3k", "gxm", "corpus", "out"): p.add_argument(n, type=pathlib.Path)
    p.add_argument("--workers", type=int, default=4); p.add_argument("--skip", type=pathlib.Path); p.add_argument("--only", type=pathlib.Path)
    p.add_argument("--seconds", type=float, default=1e9, help="start nothing new after this time")
    a = p.parse_args(); a.vita3k = a.vita3k.resolve(); a.out = a.out.resolve(); (a.out/"kzm").mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(a.gxm.resolve()/"tools"))
    journal = a.out/"prepared.jsonl"
    done = {json.loads(l)["name"] for l in journal.read_text().splitlines()} if journal.is_file() else set()
    if a.skip: done |= {q.stem for q in a.skip.glob("*.kzm")}
    names = [n for n in (a.only.read_text().splitlines() if a.only else sorted(q.stem for q in (a.corpus/"dumps").glob("*.ppdmp"))) if n and n not in done]
    todo, lock, began, left = [[n] for n in names], threading.Lock(), time.monotonic(), [len(names)]
    def work(slot):
        while True:
            with lock:
                if not todo or time.monotonic() - began > a.seconds: return
                batch = todo.pop(0)
            rows = launch(batch, a, slot)
            with lock, journal.open("a") as f:
                for r in rows:
                    if r["why"] == "lost" and len(batch) > 1: todo.append([r["name"]]) # alone, in case the other one took it along
                    else: f.write(json.dumps(r) + "\n"); left[0] -= 1
    with cf.ThreadPoolExecutor(a.workers) as pool: list(pool.map(work, range(a.workers)))
    why = {}
    for l in journal.read_text().splitlines() if journal.is_file() else []: k = json.loads(l)["why"].split(":")[0] or "ready"; why[k] = why.get(k, 0) + 1
    print(left[0], "to do;", why)
