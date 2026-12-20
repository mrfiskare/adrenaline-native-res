# Agent guide

Read [the integration and benchmark protocol](docs/ge-integration.md) and
[the milestone record](docs/ge-milestones.md) before changing GE capture, rendering, or presentation.
Do not promote a candidate with missing command or pixel evidence, more fallbacks, or fewer distinct native frames.

## Vita3K

- Use only the official Vita3K build pinned in [ge-gxm's `tools/vita3k.py`](https://github.com/mrfiskare/ge-gxm/blob/master/tools/vita3k.py) (build 4691,
  `8041ef142`). That script downloads and verifies it. Never use another Vita3K found on the machine, modified or
  not: results are only comparable between runs of the same build, and contributors can only repeat those from an
  official one.
- Report host, Vita3K and physical-Vita results separately, and name the Vita3K build.
- To move to a newer Vita3K, change the pin in ge-gxm and measure its documented results again. Do not do it in passing.
