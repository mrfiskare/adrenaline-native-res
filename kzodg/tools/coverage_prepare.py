#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recordings that need no preparation, for the renderer's replay app:
coverage_prepare.py GE_GXM_DIR PPSSPP_FRAMEDUMPS_DIR OUT_DIR [WORKERS]

Takes the frames that draw into the shown picture only, and copy nothing out of
video memory: what the PSP's own chip would supply to the renderer is not
needed for them, so nothing can go wrong in supplying it. Writes a .kzm each,
with the PSP's own picture to compare to, and index.csv. Never commit those."""
import concurrent.futures as cf, csv, pathlib, struct, sys
import numpy as np
from PIL import Image

HEADER = struct.Struct("<8I")
gxm, corpus, out = (pathlib.Path(a) for a in sys.argv[1:4])
sys.path.insert(0, str(gxm/"tools"))

def look(words):
    """Targets drawn to, and transfers that read video memory."""
    r, targets, copies = {}, {}, 0
    for w in words:
        op = w >> 24
        r[op] = w & 0xffffff
        if op in (4, 5, 6) and w & 0xffff:
            to = r.get(0x9c, 0) & 0x1ffff0
            targets[to] = targets.get(to, 0) + 1
        elif op == 0xea and (r.get(0xb3, 0) >> 16 & 15) == 4: copies += 1
    return targets, copies

def one(path):
    import ppplay
    row = dict(name=path.stem, why="", targets=0, words=0, memory=0, writes=0)
    try: gep, about = ppplay.convert(path.read_bytes())
    except Exception as e: return dict(row, why=f"converter: {e}")
    h = HEADER.unpack_from(gep)
    _, memory, _, words, writes, blobs, address, _ = h
    targets, copies = look(np.frombuffer(gep, "<u4", words, 32).tolist())
    row.update(targets=len(targets), words=words, memory=memory, writes=writes)
    ref = corpus/"ref"/f"{path.stem}-psp.png"
    if not ref.is_file(): return dict(row, why="no reference")
    if list(targets) != [address & 0x1ffff0]: return dict(row, why="other targets")
    if copies: return dict(row, why="copies from video memory")
    if memory > 8 << 20 or writes > 65536 or blobs > 4 << 20: return dict(row, why="too large")
    w = np.frombuffer(gep, "<u4", writes*6, 32 + memory).reshape(-1, 6) if writes else np.zeros((0, 6), "<u4")
    blob, vram = np.frombuffer(gep, "u1", blobs, 32 + memory + writes*WRITE), np.zeros(2 << 20, "u1")
    for at in w.tolist():
        f = dict(zip(FIELDS, at)); to = f["to"] & 0x1fffff
        for y in range(f["rows"]):
            d, s, n = to + y*f["pitch"], f["from"] + y*f["pitch"], f["size"]
            if d + n > len(vram) or s + n > blobs: break
            vram[d:d + n] = blob[s:s + n]
    picture = np.zeros((272, 480, 4), "u1"); picture[..., 3] = 255
    im = np.asarray(Image.open(ref).convert("RGB"))[:272, :480]
    picture[:im.shape[0], :im.shape[1], :3] = im
    (out/f"{path.stem}.kzm").write_bytes(b"KZM1" + gep[4:] + vram.tobytes() + picture.tobytes())
    return row

FIELDS, WRITE = ("at", "to", "size", "pitch", "rows", "from"), 24
if __name__ == "__main__":
    out.mkdir(parents=True, exist_ok=True)
    with cf.ProcessPoolExecutor(int(sys.argv[4]) if len(sys.argv) > 4 else 4) as pool:
        rows = list(pool.map(one, sorted((corpus/"dumps").glob("*.ppdmp")), chunksize=4))
    with (out/"index.csv").open("w", newline="", encoding="utf-8") as f:
        t = csv.DictWriter(f, rows[0].keys()); t.writeheader(); t.writerows(rows)
    why = {}
    for r in rows: why[r["why"].split(":")[0] or "ready"] = why.get(r["why"].split(":")[0] or "ready", 0) + 1
    print(why)
