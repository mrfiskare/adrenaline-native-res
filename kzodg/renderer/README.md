# KZODG renderer

Reads the PSP's display lists and draws the main picture at 960x544 from the PSP's own memory.

| File | Part |
|---|---|
| `kz_list.h` | Follows a running game's lists (calls, jumps, stalls, contexts) into one flat list per frame |
| `kz_keep.h` | Decides what must be copied before the game overwrites it |
| `kz_pass.h` | Plans which pictures drawn beside the screen's are needed, and which target is the main picture |
| `kz_group.h`, `kz_curve.h` | Joins draws of equal state; curved surfaces |
| `kz_cull.h` | Leaves out triangles that can't be seen or that the PSP drops |
| `kz_state.h` | PSP state to GXM state and uniforms |
| `kz_tex.h`, `kz_texfast.*`, `texconv.*` | Textures: finding, checking, converting |
| `kz_render.*`, `kz_mem.c` | Issues the draws |
| `kz_live.*` | The three threads of the plugin and what is shown |
| `shaders/` | `kz_vertex.cg`, `kz_fragment.cg` and variants. The `.gxp` are compiled with ge-gxm's `tools/compile_gxp.py`, which needs Sony's compiler |

## Tests

- `test_host.c`: rules and plans on a PC. Runs with every build.
- `main.c`: replays one recorded frame. **It never draws side pictures**, so it says nothing about glows and shadows.
- `live_test.c` (`LIVE_TEST=1 FOR_VITA3K=1 build.sh`): feeds a recorded frame to the renderer the plugin uses. One recording
  per start.
- `dump_check.c`, `dump_spot.c`: say in text what a saved frame does at a pixel.

None of these shows a fault that depends on time: a list still being written, a copy made too late, memory reused after the
frame, or a sequence of frames.
