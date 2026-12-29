# KZODG renderer

The first version (M1): draws a PSP frame's main picture at 960x544 straight from the PSP's own memory. It is run by an
app of its own that replays recorded frames; no game is involved.

- `shaders/`: `kz_vertex.cg` and `kz_fragment.cg` with their variants. The `.gxp` files are compiled with ge-gxm's
  `tools/compile_gxp.py`.
