#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Draws many prepared recordings with the renderer in the pinned Vita3K 4691
and judges each picture against the PSP's own:
coverage_run.py VITA3K KZM_DIR RUN_DIR [--workers N] [--batch N] [--only FILE] [--part I/N]

Each worker's emulator has folders of its own; a finished frame is in
RUN_DIR/results.jsonl and is not drawn again. Our picture is brought to the
PSP's size, each 2x2 averaged. `area`: per cent of the 8x8 blocks whose mean
color is more than 12 levels off in a channel, the outer blocks left out: finer
textures and edges, which are ours to draw sharper, hardly change a mean."""
import argparse, concurrent.futures as cf, json, pathlib, re, shutil, struct, subprocess, sys, threading, time
import numpy as np
from PIL import Image
ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT/"probes"/"app"))
import run_vita3k as probe

def judge(ours, kzm):
    with open(kzm, "rb") as f:
        f.seek(-480*272*4, 2); psp = np.frombuffer(f.read(), "u1").reshape(272, 480, 4)[..., :3].astype(int)
    small = (ours[..., :3].astype(int).reshape(272, 2, 480, 2, 3).sum(axis=(1, 3)) + 2)//4
    off = np.abs(small - psp).max(axis=2)
    mean = np.abs((small - psp).reshape(34, 8, 60, 8, 3).mean(axis=(1, 3))).max(axis=2) > 12
    return dict(area=round(100*float(mean[1:-1, 1:-1].mean()), 2), far=int((off > 24).sum()), black=bool(small.max() < 8), psp_black=bool(psp.max() < 8))

def launch(names, a, slot):
    home = a.out/f"worker{slot}"; profile, run = home/"profile", home/"run"
    data = profile/"ux0"/"data"; data.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(run, ignore_errors=True); run.mkdir(parents=True)
    shutil.rmtree(profile/"ux0"/"app"/"KZODG0001", ignore_errors=True)
    for p in data.glob("kzodg0001*"): p.unlink()
    for i, n in enumerate(names): (data/f"kzodg0001_c{i:02}.kzm").symlink_to((a.kzm/f"{n}.kzm").resolve()) if a.link else shutil.copyfile(a.kzm/f"{n}.kzm", data/f"kzodg0001_c{i:02}.kzm")
    (data/"kzodg0001.fast").write_bytes(b"1"); (data/"kzodg0001.dump_pixels").write_bytes(b"1")
    (run/"config.yml").write_text(probe.CONFIG.format(profile=profile.resolve().as_posix()), encoding="utf-8")
    log = data/"kzodg0001.log"
    with (run/"emulator.log").open("wb") as out:
        p = subprocess.Popen([str(a.vita3k), "--config-location", str((run/"config.yml").resolve()), "--frontend", "sdl", str(ROOT/"renderer"/"build"/"kzodg_m1_vita3k.vpk")], cwd=run, stdout=out, stderr=subprocess.STDOUT)
        end = time.monotonic() + 40 + 10*len(names)
        while time.monotonic() < end and p.poll() is None and not (log.is_file() and "\nDONE " in log.read_text(errors="replace")): time.sleep(0.2)
        try: p.wait(5)
        except subprocess.TimeoutExpired: p.kill(); p.wait()
    text = log.read_text(errors="replace") if log.is_file() else ""
    pictures, at = {}, 0
    d = (data/"kzodg0001.pixels").read_bytes() if (data/"kzodg0001.pixels").is_file() else b""
    while at + 16 <= len(d):
        _, i, h, w = struct.unpack_from("<4I", d, at); at += 16
        if at + w*h*4 > len(d): break
        pictures[i] = np.frombuffer(d, "u1", w*h*4, at).reshape(h, w, 4); at += w*h*4
    for p in data.glob("kzodg0001*"): p.unlink()
    rows = []
    for i, n in enumerate(names):
        row = dict(name=n)
        m = re.search(rf"M1_COUNT tag=c{i:02} what=first draws=(\d+) skipped=(\d+) missing=(\w+)", text)
        if m: row.update(draws=int(m[1]), skipped=int(m[2]), missing=int(m[3], 16))
        m = re.search(rf"M1_GROUPS tag=c{i:02} .*", text)
        if m: row.update({k: int(v) for k, v in re.findall(r"(other|bad|transfers|sprites)=(\d+)", m[0])})
        m = re.search(rf"M1_FAIL tag=c{i:02} rc=(\w+)", text)
        if m: row["fail"] = m[1]
        m = re.search(rf"M1_PICTURE tag=c{i:02} what=first crc=(\w+)", text)
        if m: row["crc"] = m[1]
        if 100 + i in pictures:
            row.update(judge(pictures[100 + i], a.kzm/f"{n}.kzm"))
            Image.fromarray(pictures[100 + i][..., :3]).save(a.out/"pictures"/f"{n}.png")
        elif not m and "fail" not in row: row["lost"] = 1
        rows.append(row)
    return rows

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("vita3k", type=pathlib.Path); p.add_argument("kzm", type=pathlib.Path); p.add_argument("out", type=pathlib.Path)
    p.add_argument("--workers", type=int, default=4); p.add_argument("--batch", type=int, default=1); p.add_argument("--only", type=pathlib.Path)
    p.add_argument("--seconds", type=float, default=1e9, help="start nothing new after this time"); p.add_argument("--link", action="store_true")
    p.add_argument("--again", action="store_true", help="judge the kept pictures again")
    a = p.parse_args(); a.vita3k = a.vita3k.resolve(); a.out = a.out.resolve(); (a.out/"pictures").mkdir(parents=True, exist_ok=True)
    journal = a.out/"results.jsonl"
    done = {json.loads(l)["name"] for l in journal.read_text().splitlines()} if journal.is_file() else set()
    names = [n for n in (a.only.read_text().splitlines() if a.only else sorted(q.stem for q in a.kzm.glob("*.kzm"))) if n and n not in done]
    todo, lock, began = [names[i:i + a.batch] for i in range(0, len(names), a.batch)], threading.Lock(), time.monotonic()
    def work(slot):
        while True:
            with lock:
                if not todo or time.monotonic() - began > a.seconds: return
                batch = todo.pop(0)
            rows = launch(batch, a, slot)
            lost = [r["name"] for r in rows if r.get("lost")]
            with lock:
                with journal.open("a") as f:
                    for r in rows:
                        if not r.get("lost") or len(batch) == 1: f.write(json.dumps(r) + "\n")
                if len(batch) > 1: todo.extend([n] for n in lost)
    with cf.ThreadPoolExecutor(a.workers) as pool: list(pool.map(work, range(a.workers)))
    rows = [json.loads(l) for l in journal.read_text().splitlines()]
    if a.again:
        for r in rows:
            q = a.out/"pictures"/f"{r['name']}.png"
            if q.is_file(): r.update(judge(np.asarray(Image.open(q).convert("RGB")), a.kzm/f"{r['name']}.kzm"))
        journal.write_text("".join(json.dumps(r) + "\n" for r in rows))
    print(len(rows), "drawn,", len(names) - sum(r["name"] in set(names) for r in rows), "to do,", sum(r.get("area", 100) < 1 for r in rows), "right (under 1% of the area off),", sum("fail" in r or "lost" in r for r in rows), "without a picture")
