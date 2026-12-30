#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Embeds the renderer's compiled programs: gen_shaders.py SHADERS_DIR OUT.h"""
import pathlib, sys
src, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
lines = ["/* SPDX-License-Identifier: GPL-3.0-or-later */", "/* Made by gen_shaders.py. */"]
def put(name):
    data = (src/f"{name}.gxp").read_bytes()
    assert data[:4] == b"GXP\0", name
    lines.append(f"static const _Alignas(16) unsigned char {name}[] = {{{','.join(map(str, data))}}};")
fragments = [f"kz_{f}{t}{g}{a}{x}_f" for f in range(6) for t in range(2) if (f, t) != (0, 1) for g in range(2) for a in range(2) for x in range(2)]
fragments += [f.replace("_f", "_lod_f") for f in fragments[8:]]
fragments += [f"kz_{f}{t}{g}1{x}{l}_key_f" for l in ("", "_lod") for f in range(1 if l else 0, 6) for t in range(2) if (f, t) != (0, 1) for g in range(2) for x in range(2)]
fragments += [f"kz_{f}{t}0{a}{x}_look_f" for f in (1, 4) for t in range(2) for a in range(2) for x in range(2)]
vertices = [(f"kz_{l}{b}{c}{t}_v", l, b, c, t) for l in range(3) for b in (1, 4, 8) for c in range(2) for t in range(2)]
vertices += [(v[0].replace("_v", "_clip_v"),) for v in vertices]
for name in fragments: put(name)
for v in vertices: put(v[0])
# The place in this list is kz_program_index().
lines.append("static const unsigned char *const kz_fragment_bins[268] = {" + ",".join(fragments) + "};")
lines.append("static const unsigned char *const kz_vertex_bins[72] = {" + ",".join(v[0] for v in vertices) + "};")
out.write_text("\n".join(lines) + "\n", encoding="ascii")
