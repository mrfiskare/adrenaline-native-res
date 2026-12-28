"""Writes a section ordering file for the plugin's link: the code the capture
thread runs for every PRIM batch goes first in .text, side by side.

Why: per batch the capture thread runs ~40 KB of code (the walk loop, the
draw state, the direct-draw writer, copy tasks, the block cache, memcpy),
more than the Cortex-A9's 32 KB instruction cache, and spread over the whole
~650 KB of code its lines also collide in the cache and the TLB. Linked
together they miss ~35 % less often (2026-11-17, MTX's paused race: ~120k ->
~78k I-cache refills per frame, the walk ~2 % faster). The code is the same;
only addresses change.

The functions are named by patterns over the demangled section names (crate
hashes left out), so new hashes or generic arguments don't matter; a
pattern that matches nothing is only reported. Functions generic over the
PSP memory are taken in the live capture's instantiation (VitaBlocks) only.

    python3 scripts/hot-order.py <lib.a> <out.ld> [--legacy] [--then <file>]

--then: a file with the names of more sections, one a line, to put after them.
"""
import re
import subprocess
import sys

# In the order they run in, roughly: walk, batch, direct draw, copies, memory.
HOT = [
    # The walk loop: inlined into run_queue (the live capture's NoTrace
    # instantiation only).
    r"Capture>::run_queue::<.*NoTrace>$",
    r"GeState>::upload_matrix_run$",
    r"Matrices>::upload$",
    r"ListWindow>::refill::<",
    r"capture::Both<.*>::visit::<",
    r"Recorder as .*CommandVisitor>::visit_prims::<",
    r"FrameStats>::count_prims$",
    r"recorder::prepare$",
    r"TransformCache>::get$",
    r"Catalog>::add_texture$",
    r"LightingRegisters>::gpu_ready$",
    r"recorder::count_approximations$",
    r"recorder::sample_texture::<",
    r"texture::quick_sample$",
    r"Queues>::write_direct::<",
    r"FrameBuilder>::",
    r"frame_builder::Writer<",
    r"index_memo::IndexMemo>::find$",
    r"recorder::raw_colors_if_enabled$",
    r"VertexFormat>::layout$",
    r"RawTables>::add_bones$",
    r"RawTables>::add_raw_colors$",
    r"raw_blocks::raw_transform_with",
    r"Frame>::raw_transform_of$",
    r"Lights>::(gpu|normal_rows|gpu_ready)$",
    r"recorder::convert_indices::<2",
    r"Geometry>::reserve_indices$",
    r"Geometry>::finish_raw_listed_draw$",
    r"RawArena>::reserve$",
    r"Geometry>::finish_raw_draw$",
    r"DrawStream>::(copy_task|hand_over_task)::<",
    r"copy_tasks::read_stable::<",
    r"copy_thread::wake$",
    r"recorder::queue_draw::<",
    r"display_list::block_transfer::<",
    r"ge_writes::Overlaid<.* as .*PspMemory>::",
    r"block_cache::BlockCache<.*>>?::(fill|slot_for_other)$",
    r"BlockCache<.*> as .*PspMemory>::read_words$",
    r"VitaBlocks as .*BlockSource>::",
    r"nativeres_vita::capture::(read_psp_ram|copy_psp_bytes|sample_psp_ram)$",
    r"^compiler_builtins::(mem|arm)::",
    r"^(__aeabi_mem\w*|memcpy|memset|memmove|memcmp)$",
]

# The same for a plugin with ge-gxm, whose capture (core/src/ge_capture.rs)
# takes the recorder's place: 34 KB. What it runs for every list and draw comes
# first (20 KB), what it runs for new state and pages after that.
HOT_GE = [
    r"GeCapture>::walk_front::<",
    r"ListWindow>::refill::<nativeres_core::ge_writes::",
    r"ge_writes::Overlaid<.* as .*PspMemory>::(borrow_words|read_words|read_u32)$",
    r"ge_writes::GeWrites>::(redirected_run|run_from)$",
    r"HarvestMemory<.* as .*PspMemory>::(read_words|read_u32)$",
    r"PageSnapshot>::note_used$",
    r"HarvestMemory<.*>>::refresh_lines$",
    r"SyncVisitor as .*CommandVisitor>::(enter_list|visit_prims)::<",
    r"ge_capture::harvest_vertices::<",
    r"HarvestMemory<.*>>::hold_waiting$",
    r"VertexFormat>::layout$",
    r"GeState>::upload_matrix_run$",
    r"Matrices>::upload$",
    r"SyncVisitor as .*CommandVisitor>::visit::<",
    r"SyncVisitor>::harvest_new_state::<",
    r"ge_capture::texture_bytes_for_level$",
    r"HarvestMemory<.*>>::hold_range$",
    r"ge_capture::touch_lines::<",
    r"ge_writes::Overlaid<.* as .*PspMemory>::write_u32$",
    r"ge_writes::GeWrites>::note_source$",
    r"PageSnapshot>::store$",
    r"HarvestMemory<.*>>::(copy_ahead|copy_pages|read_through)$",
    r"LiveSource as .*HarvestSource>::(read_lines|read_pages)$",
    r"nativeres_vita::platform::psp_copy$",
    r"^compiler_builtins::(mem|arm)::",
    r"^(__aeabi_mem\w*|memcpy|memset|memmove|memcmp)$",
]


def demangled(symbols, candidates):
    """Their names, by the first of these tools that knows Rust's newer names:
    binutils 2.34, which comes with some vitasdks, prints them unchanged."""
    for tool in candidates:
        try:
            known = subprocess.run([tool], input="_RNvCs1234_7mycrate3foo", capture_output=True, text=True).stdout
        except FileNotFoundError:
            continue
        if "mycrate" in known and "::foo" in known:
            return subprocess.run([tool], input="\n".join(symbols), capture_output=True, text=True, check=True).stdout.split("\n")
    sys.exit("%s: none of %s reads Rust's symbol names; binutils 2.36 or later has one that does" % (sys.argv[0], ", ".join(candidates)))


def main():
    library, out = sys.argv[1:3]
    legacy = '--legacy' in sys.argv[3:]
    headers = subprocess.run(["arm-vita-eabi-objdump", "-h", library], capture_output=True, text=True, check=True).stdout
    sections = sorted(set(re.findall(r" (\.text\.[^ \n]+)", headers)))
    names = demangled([s[len(".text."):] for s in sections], ["arm-vita-eabi-c++filt", "c++filt", "rustfilt"])
    names = [re.sub(r"\[[0-9a-f]+\]", "", name) for name in names]
    placed = []
    has_ge = any("GeCapture>::walk_front::<" in name for name in names)
    for pattern in HOT_GE if has_ge else HOT:
        regex = re.compile(pattern)
        found = [s for s, n in zip(sections, names)
                 if regex.search(n) and ("BlockCache<" not in n or "VitaBlocks" in n) and s not in placed]
        if not found:
            print(f"hot-order: nothing matches {pattern}", file=sys.stderr)
        placed.extend(found)
    if '--then' in sys.argv[3:]:
        with open(sys.argv[sys.argv.index('--then') + 1]) as file:
            placed.extend(s for s in file.read().split() if s not in placed)
    with open(out, "w") as file:
        file.write("/* Written by scripts/hot-order.py: the capture thread's per-batch code first. */\n")
        file.write("SECTIONS { .text.hot : {\n" if legacy else ".text : {\n")
        for section in placed:
            file.write(f"  *({section})\n")
        file.write("} } INSERT BEFORE .text;\n" if legacy else "}\n")
    print(f"hot-order: {len(placed)} sections first in .text", file=sys.stderr)


main()
