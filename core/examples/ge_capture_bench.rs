// SPDX-License-Identifier: GPL-3.0-or-later
//! Times the ge-gxm capture (`ge_capture`) on the PC and shows that a change
//! left its output alone.
//!
//!     cargo run --release -p nativeres-core --example ge_capture_bench [frames] [scene [time]]
//!     cargo run --release -p nativeres-core --example ge_capture_bench fuzz [seeds] [first]
//!
//! The scenes are made up here; their draws, vertices and textures per frame
//! are near what the fork logged on a Vita ("work per frame"). They hold no
//! game data. With `time` the digest is left out. Each line gives the capture's own time, what it copied out of
//! PSP memory, and a digest of every sealed frame: two revisions that print
//! the same digest captured the same bytes, steps and state.
//!
//! PC time leaves out what uncached PSP memory costs on the Vita. `vita copy`
//! estimates that from the times in `vita/src/platform.rs`: 0.45 us per 64
//! bytes, or a DMA from 16 KiB on (0.18 ms for 64 KiB). It is an estimate,
//! not a measurement, and gives small copies no fixed cost.

use std::time::Instant;

use nativeres_core::command::op;
use nativeres_core::event_ring::{EVENT_FRAMEBUFFER_FLIP, EVENT_LIST_ENQUEUE, EVENT_STALL_UPDATE};
use nativeres_core::fallback_reasons::Reason;
use nativeres_core::ge_capture::{GeCapture, HarvestSource, SealedFrame, PAGE_SIZE};
use nativeres_core::sha256::Sha256;

const RAM: u32 = 0x0800_0000;
const VRAM: u32 = 0x0400_0000;
const LISTS: u32 = 0x0880_0000;
const VERTICES: u32 = 0x0890_0000;
const TEXTURES: u32 = 0x0900_0000;
const PALETTES: u32 = 0x0980_0000;
const DMA_BYTES: usize = 16 * 1024;

/// 64 MiB of RAM and 2 MiB of VRAM, and what was read from them.
struct Memory {
    ram: Vec<u8>,
    vram: Vec<u8>,
    /// Ring events so far, and the one being handled.
    written: u32,
    handled: u32,
    copies: u64,
    bytes: u64,
    vita_us: f64,
}

impl Memory {
    /// `filled` with random bytes, else zeros.
    fn new(filled: bool) -> Self {
        let mut random = Random(1);
        let mut fill = |bytes: usize| match filled {
            true => (0..bytes / 8).flat_map(|_| random.next().to_le_bytes()).collect::<Vec<u8>>(),
            false => vec![0; bytes],
        };
        Self { ram: fill(64 << 20), vram: fill(2 << 20), written: 0, handled: 0, copies: 0, bytes: 0, vita_us: 0.0 }
    }

    fn at(&mut self, address: u32, bytes: usize) -> Option<&mut [u8]> {
        let (memory, start) = if address >= RAM { (&mut self.ram, RAM) } else { (&mut self.vram, VRAM) };
        let from = address.checked_sub(start)? as usize;
        memory.get_mut(from..from + bytes)
    }

    fn write(&mut self, address: u32, words: &[u32]) {
        let to = self.at(address, 4 * words.len()).expect("scene address");
        for (to, word) in to.chunks_exact_mut(4).zip(words) {
            to.copy_from_slice(&word.to_le_bytes());
        }
    }

    fn count(&mut self, bytes: usize) {
        self.copies += 1;
        self.bytes += bytes as u64;
        self.vita_us += if bytes >= DMA_BYTES { bytes as f64 * 180.0 / 65536.0 } else { bytes as f64 * 0.45 / 64.0 };
    }
}

impl HarvestSource for Memory {
    fn read_pages(&mut self, page_addr: u32, out: &mut [[u8; PAGE_SIZE]]) -> usize {
        // As many as there are before the end of memory.
        let end = if page_addr >= RAM { RAM + self.ram.len() as u32 } else { VRAM + self.vram.len() as u32 };
        let pages = out.len().min(end.saturating_sub(page_addr) as usize / PAGE_SIZE);
        let Some(from) = self.at(page_addr, pages * PAGE_SIZE) else { return 0 };
        out[..pages].as_flattened_mut().copy_from_slice(from);
        self.count(pages * PAGE_SIZE);
        pages
    }

    fn read_lines(&mut self, line_addr: u32, out: &mut [u8]) -> bool {
        let Some(from) = self.at(line_addr, out.len()) else { return false };
        out.copy_from_slice(from);
        self.count(out.len());
        true
    }

    fn event_number(&self) -> u32 {
        self.handled
    }

    fn events_written(&self) -> u32 {
        self.written
    }
}

struct Random(u64);

impl Random {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }

    fn below(&mut self, limit: u32) -> u32 {
        (self.next() >> 33) as u32 % limit
    }
}

fn cmd(opcode: u8, data: u32) -> u32 {
    (opcode as u32) << 24 | data & 0x00FF_FFFF
}

/// A display list being written.
#[derive(Default)]
struct List(Vec<u32>);

impl List {
    fn start() -> Self {
        let mut list = List::default();
        list.target(0);
        list
    }

    fn put(&mut self, opcode: u8, data: u32) {
        self.0.push(cmd(opcode, data));
    }

    fn target(&mut self, offset: u32) {
        self.put(op::FRAMEBUFFER_POINTER, offset);
        self.put(op::FRAMEBUFFER_WIDTH, 0x04_0000 | 512);
        self.put(op::FRAMEBUFFER_PIXEL_FORMAT, 3);
    }

    fn vertices(&mut self, address: u32) {
        self.put(op::BASE, address >> 8 & 0x0F_0000);
        self.put(op::VERTEX_ADDRESS, address);
    }

    fn indices(&mut self, address: u32) {
        self.put(op::BASE, address >> 8 & 0x0F_0000);
        self.put(op::INDEX_ADDRESS, address);
    }

    /// A 1 << `size` square of `format`, one level.
    fn texture(&mut self, address: u32, size: u32, format: u32) {
        self.put(op::TEXTURE_MAP_ENABLE, 1);
        self.put(op::TEXTURE_MODE, 1);
        self.put(op::TEXTURE_FORMAT, format);
        self.put(op::TEXTURE_ADDRESS_0, address);
        self.put(op::TEXTURE_BUFFER_WIDTH_0, address >> 8 & 0x0F_0000 | 1 << size);
        self.put(op::TEXTURE_SIZE_0, size << 8 | size);
        self.put(0xCB, 0);
    }

    fn palette(&mut self, address: u32, blocks: u32) {
        self.put(op::CLUT_ADDRESS, address);
        self.put(op::CLUT_ADDRESS_UPPER, address >> 8 & 0x0F_0000);
        self.put(op::CLUT_LOAD, blocks);
    }

    /// The registers a game sets again for each object: a world matrix,
    /// material, and render state.
    fn object(&mut self, seed: u32) {
        self.put(op::WORLD_MATRIX_NUMBER, 0);
        for i in 0..12 {
            self.put(op::WORLD_MATRIX_DATA, (seed as f32 + i as f32).to_bits() >> 8);
        }
        self.put(op::MATERIAL_AMBIENT, seed);
        self.put(op::MATERIAL_ALPHA, 255);
        self.put(op::ALPHA_BLEND_ENABLE, seed & 1);
        self.put(op::TEXTURE_FUNCTION, 0x100);
        for opcode in [0x54, 0x56, 0x57, 0x58, 0xC6, 0xC7, 0xD0] {
            self.put(opcode, seed & 1);
        }
    }

    fn prim(&mut self, count: u32) {
        self.put(op::PRIM, 4 << 16 | count);
    }

    fn end(mut self) -> Vec<u32> {
        self.put(op::FINISH, 0);
        self.put(op::END, 0);
        self.0
    }
}

/// Texture coordinates, colour, normal and position, all 32-bit where they
/// can be: 36 bytes.
const FULL_VERTEX: u32 = 3 | 7 << 2 | 3 << 5 | 3 << 7;
const FULL_BYTES: u32 = 36;

/// What a frame's list is, and how many parts the game sends it in.
type Scene = (&'static str, fn(u32) -> Vec<u32>, usize);

/// ge-bench's `heavy`: 850 small draws, few textures.
fn heavy(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    list.put(op::VERTEX_TYPE, FULL_VERTEX);
    let mut vertices = VERTICES;
    for draw in 0..850 {
        if draw % 40 == 0 {
            list.texture(TEXTURES + (draw / 40 % 4) * 0x8000, 7, 5);
        }
        list.object(draw + frame);
        list.vertices(vertices);
        list.prim(4);
        vertices += 4 * FULL_BYTES;
        if draw % 212 == 211 {
            vertices = VERTICES;
        }
    }
    list.end()
}

/// Models as strips: eight PRIMs in a row go on in one vertex buffer.
fn strips(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    list.put(op::VERTEX_TYPE, FULL_VERTEX);
    let mut vertices = VERTICES;
    for object in 0..150 {
        list.texture(TEXTURES + (object % 12) * 0x8000, 7, 5);
        list.palette(PALETTES + (object % 12) * 1024, 32);
        list.object(object + frame);
        list.vertices(vertices);
        for _ in 0..8 {
            list.prim(14);
        }
        vertices += 8 * 14 * FULL_BYTES;
    }
    list.end()
}

/// A title screen: few draws, 860 KiB of textures.
fn title(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    list.put(op::VERTEX_TYPE, FULL_VERTEX);
    for draw in 0..91 {
        list.texture(TEXTURES + (draw % 13) * 0x1_0000, 8, 5);
        list.object(draw + frame);
        list.vertices(VERTICES + draw * 4 * FULL_BYTES);
        list.prim(4);
    }
    list.end()
}

/// A title screen's draws, all from one small vertex buffer the game fills
/// again before each.
fn reuse(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    list.put(op::VERTEX_TYPE, FULL_VERTEX);
    for draw in 0..91 {
        list.texture(TEXTURES + (draw % 13) * 0x1_0000, 8, 5);
        list.object(draw + frame);
        list.vertices(VERTICES);
        list.prim(4);
    }
    list.end()
}

/// Indexed level geometry: 16-bit indices, 300 vertices a draw.
fn level(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    list.put(op::VERTEX_TYPE, FULL_VERTEX | 2 << 11);
    for draw in 0..120 {
        list.texture(TEXTURES + (draw % 20) * 0x8000, 7, 5);
        list.object(draw + frame);
        list.vertices(VERTICES + draw * 300 * FULL_BYTES);
        list.indices(PALETTES + 0x1_0000 + draw * 1200);
        for _ in 0..4 {
            list.prim(150);
        }
    }
    list.end()
}

/// An action game's scene: thousands of short strips, each with its address,
/// of models that lie packed in RAM, with small textures and palettes. Now
/// and then a list and a strip's vertices are uploaded to one place in VRAM
/// and called there.
fn models(frame: u32) -> Vec<u32> {
    const SCRATCH: u32 = 0x0410_0000;
    /// Texture coordinates of 16 bits, colour, normal of 8, position.
    const TYPE: u32 = 2 | 7 << 2 | 1 << 5 | 3 << 7;
    const BYTES: u32 = 24;
    let mut list = List::start();
    list.put(op::VERTEX_TYPE, TYPE);
    for object in 0..400 {
        if object % 3 == 0 {
            let from = PALETTES + 0x4_0000 + object / 3 * 512;
            list.put(op::TRANSFER_SOURCE, from);
            list.put(op::TRANSFER_SOURCE_WIDTH, from >> 8 & 0xFF_0000 | 256);
            list.put(op::TRANSFER_DESTINATION, SCRATCH + object % 9 * 512);
            list.put(op::TRANSFER_DESTINATION_WIDTH, SCRATCH >> 8 & 0xFF_0000 | 256);
            list.put(op::TRANSFER_SOURCE_POSITION, 0);
            list.put(0xEC, 0);
            list.put(op::TRANSFER_SIZE, 127);
            list.put(op::TRANSFER_START, 1);
            list.put(op::BASE, SCRATCH >> 8 & 0x0F_0000);
            list.put(op::CALL, SCRATCH + object % 9 * 512);
        }
        if object % 2 == 0 {
            list.texture(TEXTURES + object / 2 * 0x1000, 6, 5);
            list.palette(PALETTES + object / 2 * 1024, 32);
        }
        list.object(object + frame);
        // A third of a model's strips are out of sight.
        let mut vertices = VERTICES + object * 4096;
        for strip in 0..23 {
            if (strip + object) % 3 != 0 {
                list.vertices(vertices);
                list.prim(4 + strip % 5);
            }
            vertices += (4 + strip % 5) * BYTES;
        }
    }
    list.end()
}

/// The models `race` calls, a kilobyte apart: 90 lists of some 190 words.
const MODELS: u32 = 0x088C_0000;

/// As Need for Speed's track: 340 calls of 90 lists, a matrix before each.
fn race(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    for call in 0..340 {
        list.object(call + frame);
        list.put(op::BASE, MODELS >> 8 & 0x0F_0000);
        list.put(op::CALL, MODELS + call * 7 % 90 * 1024);
    }
    list.end()
}

fn write_models(memory: &mut Memory) {
    for model in 0..90 {
        let mut list = List(Vec::new());
        for part in 0..5 {
            list.put(op::VERTEX_TYPE, FULL_VERTEX);
            list.texture(TEXTURES + (model + part) % 40 * 0x8000, 7, 5);
            list.palette(PALETTES + (model + part) % 40 * 1024, 32);
            for opcode in 0x54..0x5C {
                list.put(opcode, model + part);
            }
            for opcode in [0x21, 0x22, 0x23, 0xC6, 0xC7, 0xC9, 0xDB, 0xDE, 0xDF, 0xE0, 0xE1, 0xE7] {
                list.put(opcode, part & 1);
            }
            list.vertices(VERTICES + (model * 5 + part) * 40 * FULL_BYTES);
            list.prim(20);
            list.prim(20);
        }
        list.put(op::RET, 0);
        memory.write(MODELS + model * 1024, &list.0);
    }
}

/// The lists `parts` calls: 2,900 of 12 words, 64 bytes apart.
const PARTS: u32 = 0x088E_0000;

/// As God of War's level: many calls of short lists, hardly one of them twice.
fn parts(frame: u32) -> Vec<u32> {
    let mut list = List::start();
    for call in 0..2900 {
        if call % 10 == 0 {
            list.object(call / 10 + frame);
        }
        list.put(op::BASE, PARTS >> 8 & 0x0F_0000);
        list.put(op::CALL, PARTS + call * 64);
    }
    list.end()
}

fn write_parts(memory: &mut Memory) {
    for part in 0..2900 {
        let mut list = List(Vec::new());
        list.put(op::VERTEX_TYPE, FULL_VERTEX);
        list.vertices(VERTICES + part % 1500 * 6 * FULL_BYTES);
        for opcode in 0x54..0x5A {
            list.put(opcode, part);
        }
        list.prim(6);
        list.put(op::RET, 0);
        assert!(list.0.len() <= 16);
        memory.write(PARTS + part * 64, &list.0);
    }
}

/// The lists `models` uploads: a matrix each.
fn write_uploads(memory: &mut Memory) {
    for upload in 0..134u32 {
        let mut words = vec![cmd(op::BONE_MATRIX_NUMBER, 0)];
        words.extend((0..48).map(|i| cmd(op::BONE_MATRIX_DATA, ((upload + i) as f32).to_bits() >> 8)));
        words.push(cmd(op::RET, 0));
        memory.write(PALETTES + 0x4_0000 + upload * 512, &words);
    }
}

const SCENES: &[Scene] = &[("models", models, 1), ("heavy", heavy, 1), ("stalls", heavy, 40), ("strips", strips, 1), ("title", title, 1), ("text", title, 91), ("reuse", reuse, 91), ("level", level, 1), ("race", race, 1), ("parts", parts, 1)];

/// Indices below 300 for `level`.
fn write_indices(memory: &mut Memory) {
    let words: Vec<u32> = (0..120 * 300u32).map(|i| (i * 2 % 300) | (i * 2 + 1) % 300 << 16).collect();
    memory.write(PALETTES + 0x1_0000, &words);
}

struct Capture {
    /// Frames that touched more memory than a snapshot holds.
    full: u32,
    capture: Box<GeCapture>,
    frame: Box<SealedFrame>,
    digest: Sha256,
}

/// Not on the stack: a sealed frame is over 4 MiB.
fn boxed_frame() -> Box<SealedFrame> {
    let layout = std::alloc::Layout::new::<SealedFrame>();
    // Safe: all fields are integers, booleans and enums with a 0 value.
    let mut frame = unsafe {
        let memory = std::alloc::alloc_zeroed(layout).cast::<SealedFrame>();
        assert!(!memory.is_null());
        Box::from_raw(memory)
    };
    frame.clear();
    frame
}

impl Capture {
    fn new() -> Self {
        Self { full: 0, capture: Box::new(GeCapture::new()), frame: boxed_frame(), digest: Sha256::new() }
    }

    fn event(&mut self, memory: &mut Memory, event_type: u32, args: [u32; 4]) -> bool {
        memory.handled = memory.handled.wrapping_add(1);
        memory.written = memory.written.max(memory.handled);
        self.capture.handle_ring_event(event_type, args, &mut self.frame, memory)
    }

    /// The sealed frame into the digest, and ready for the next one.
    fn seal(&mut self) {
        let frame = &self.frame;
        if frame.snapshot.overflowed() {
            // Never drawn, and which pages still fitted says nothing.
            self.full += 1;
            self.digest.update(b"full");
            return self.frame.clear();
        }
        // What the draws read, not all that was copied: that depends on when
        // it was. A frame that lacks some of its memory is never drawn.
        if frame.rejected & Reason::ReadFailed.bit() == 0 {
            self.digest.update(&frame.canonical_render_input_sha256());
        }
        for word in [frame.rejected, frame.draw_count, frame.first_draw_fb, frame.needs_state_sync as u32] {
            self.digest.update(&word.to_le_bytes());
        }
        let (targets, transfers) = self.capture.finished_targets();
        for word in targets.iter().chain([&transfers]) {
            self.digest.update(&word.to_le_bytes());
        }
        self.frame.clear();
    }

    fn digest(self) -> String {
        self.digest.finalize()[..8].iter().map(|byte| format!("{byte:02x}")).collect()
    }
}

fn bench(scene: &Scene, frames: u32, only_time: bool) {
    let (name, list, parts) = *scene;
    let mut memory = Memory::new(!only_time);
    write_indices(&mut memory);
    write_uploads(&mut memory);
    write_models(&mut memory);
    write_parts(&mut memory);
    let mut capture = Capture::new();
    let mut times = Vec::new();
    let (mut pages, mut commands) = (0, 0);
    for number in 0..frames {
        let words = list(number);
        let pc = LISTS + (number & 1) * 0x8_0000;
        let stall = |part: usize| if part == parts { 0 } else { pc + 4 * (words.len() * part / parts) as u32 };
        let mut time = 0.0;
        for part in 1..=parts {
            let from = words.len() * (part - 1) / parts;
            memory.write(pc + 4 * from as u32, &words[from..words.len() * part / parts]);
            if name == "reuse" {
                memory.write(VERTICES, &[number * 100 + part as u32; FULL_BYTES as usize]);
            }
            let started = Instant::now();
            if part == 1 {
                capture.event(&mut memory, EVENT_LIST_ENQUEUE, [pc, stall(part), 1, 0]);
            } else {
                capture.event(&mut memory, EVENT_STALL_UPDATE, [1, stall(part), 0, 0]);
            }
            time += started.elapsed().as_secs_f64();
        }
        let started = Instant::now();
        assert!(capture.event(&mut memory, EVENT_FRAMEBUFFER_FLIP, [VRAM, 512, 3, 1]));
        times.push((time + started.elapsed().as_secs_f64()) * 1e6);
        assert_eq!(capture.frame.rejected, 0, "{name}");
        pages = capture.frame.snapshot.page_count();
        commands = words.len();
        if only_time {
            capture.frame.clear();
        } else {
            capture.seal();
        }
    }
    times.sort_by(f64::total_cmp);
    let n = frames as f64;
    println!(
        "{name:7} {commands:6} commands {pages:5} pages | median {:7.1} us, p95 {:7.1} | {:6.1} copies, {:7.1} KiB, vita copy {:6.0} us | {}",
        times[times.len() / 2],
        times[times.len() * 95 / 100],
        memory.copies as f64 / n,
        memory.bytes as f64 / 1024.0 / n,
        memory.vita_us / n,
        capture.digest()
    );
}

/// A list for `fuzz` to call: mostly one that `call_memo` takes.
fn callable(random: &mut Random, model: u32) -> Vec<u32> {
    let mut list = List(Vec::new());
    for _ in 0..random.below(12) {
        let at = VERTICES + random.below(8192) * 4;
        match random.below(24) {
            0..=2 => list.put(op::VERTEX_TYPE, random.next() as u32 & 0x9F_FFFF),
            3..=5 => list.vertices(at),
            6 | 7 => list.indices(at),
            8 | 9 => list.texture(at & !15, random.below(9), random.below(11)),
            10 | 11 => list.palette(at & !15, random.below(65)),
            12 => list.put(op::CLUT_LOAD, random.below(65)),
            13 => list.put([op::CLUT_ADDRESS, op::TEXTURE_ADDRESS_0, op::TEXTURE_ADDRESS_0 + 1][random.below(3) as usize], at & 0xFF_FFF0),
            14 => list.target(random.below(4) * 0x4_4000),
            15 => list.put(op::BOUNDING_BOX, 8),
            16 => list.put(op::BEZIER, 4 << 8 | 4),
            17 => list.put([op::TEXTURE_MODE, op::TEXTURE_FORMAT, op::TEXTURE_MAP_ENABLE, op::BASE][random.below(4) as usize], random.below(3)),
            18 if random.below(6) == 0 => list.object(random.below(100)),
            19 if random.below(6) == 0 && model > 0 => {
                list.put(op::BASE, MODELS >> 8 & 0x0F_0000);
                list.put(op::CALL, MODELS + random.below(model) * 1024);
            }
            _ => {
                for _ in 0..1 + random.below(3) {
                    list.prim(random.below(60));
                }
            }
        }
    }
    list.put(op::RET, 0);
    list.0
}

/// Random lists over little memory, sent in random parts while the game
/// writes on: uploads that are drawn from, buffers past the end of VRAM,
/// for every fourth seed addresses that aren't memory, vertex types of every kind. Returns the
/// digest and how many of the ten frames were too large to be compared.
fn fuzz(seed: u64, memory: &mut Memory) -> (String, u32) {
    let mut random = Random(seed);
    (memory.written, memory.handled) = (0, 0);
    let mut capture = Capture::new();
    let leaves_memory = seed % 4 == 0;
    // Games draw nearly the same every frame: half of the seeds do too.
    let mut before: [Option<Vec<u32>>; 2] = [None, None];
    for number in 0..10 {
        let mut list = List::start();
        let place = |random: &mut Random| match random.below(12) {
            0 => 0x041F_F000 + random.below(1024) * 4,
            1 => 0x0420_0000 + random.below(4096) * 16,
            2 if leaves_memory => 0x0C00_0000 - random.below(2048) * 16,
            3 if leaves_memory => 0x0700_0000,
            4..=6 => 0x0416_0000 + random.below(512) * 16,
            _ => VERTICES + random.below(8192) * 4,
        };
        // The digest's walk doesn't know where the last frame's draws ended.
        list.vertices(VERTICES);
        list.indices(VERTICES);
        // Lists to call, some written again now and then.
        let calls = seed % 3 != 0;
        for model in 0..if calls { 8 } else { 0 } {
            if number == 0 || random.below(3) == 0 {
                memory.write(MODELS + model * 1024, &callable(&mut random, model));
            }
        }
        for _ in 0..random.below(120) {
            match random.below(if calls { 14 } else { 10 }) {
                10.. => {
                    list.put(op::BASE, MODELS >> 8 & 0x0F_0000);
                    list.put(op::CALL, MODELS + random.below(8) * 1024);
                    // Now and then something the lists draw with is changed.
                    if random.below(3) == 0 {
                        let opcodes = [op::VERTEX_TYPE, op::TEXTURE_SIZE_0, op::CLUT_ADDRESS, op::TEXTURE_MAP_ENABLE];
                        list.put(opcodes[random.below(4) as usize], random.below(1 << 11));
                    }
                }
                0 => list.put(op::VERTEX_TYPE, random.next() as u32 & 0x9F_FFFF),
                1 | 2 => {
                    let at = place(&mut random);
                    list.vertices(at);
                    let at = place(&mut random);
                    list.indices(at);
                }
                3 => {
                    let at = place(&mut random);
                    list.texture(at & !15, random.below(9), random.below(11));
                    list.put(op::TEXTURE_MODE, random.below(3) << 16 | random.below(2));
                    list.put(op::TEXTURE_MAP_ENABLE, random.below(4).min(1));
                }
                4 => {
                    let at = place(&mut random);
                    list.palette(at & !15, random.below(65));
                }
                5 => {
                    let (from, to) = (place(&mut random) & !15, 0x0416_0000 + random.below(64) * 128);
                    list.put(op::TRANSFER_SOURCE, from);
                    list.put(op::TRANSFER_SOURCE_WIDTH, from >> 8 & 0xFF_0000 | 512);
                    list.put(op::TRANSFER_DESTINATION, to);
                    list.put(op::TRANSFER_DESTINATION_WIDTH, to >> 8 & 0xFF_0000 | 512);
                    list.put(op::TRANSFER_SOURCE_POSITION, 0);
                    list.put(0xEC, 0);
                    list.put(op::TRANSFER_SIZE, random.below(4) << 10 | 511);
                    list.put(op::TRANSFER_START, random.below(2));
                }
                6 => list.object(random.below(100)),
                7 => list.target(random.below(4) * 0x4_4000),
                8 => list.put(if random.below(2) == 0 { op::BEZIER } else { op::BOUNDING_BOX }, 4 << 8 | 4),
                _ => {
                    for _ in 0..1 + random.below(40) {
                        let count = if random.below(200) == 0 { 5000 } else { random.below(60) };
                        list.prim(count);
                    }
                }
            }
        }
        let words = before[number as usize % 2].take().filter(|_| seed % 8 >= 4 && random.below(8) != 0).unwrap_or(list.end());
        before[number as usize % 2] = Some(words.clone());
        let pc = LISTS + number % 2 * 0x1_0000;
        let mut from = 0;
        while from < words.len() {
            // Now and then the capture is a few events behind the game.
            let mut events = Vec::new();
            for _ in 0..1 + random.below(3) {
                if from == words.len() {
                    break;
                }
                let to = (from + 1 + random.below(words.len() as u32) as usize).min(words.len());
                memory.write(pc + 4 * from as u32, &words[from..to]);
                if calls && random.below(4) == 0 {
                    let model = random.below(8);
                    memory.write(MODELS + model * 1024, &callable(&mut random, model));
                }
                for _ in 0..random.below(4) {
                    let at = VERTICES + random.below(8192) * 4;
                    memory.write(at, &[random.next() as u32; 16]);
                }
                memory.written += 1;
                let stall = if to == words.len() { 0 } else { pc + 4 * to as u32 };
                events.push(if from == 0 { (EVENT_LIST_ENQUEUE, [pc, stall, 1, 0]) } else { (EVENT_STALL_UPDATE, [1, stall, 0, 0]) });
                from = to;
            }
            for (event_type, args) in events {
                capture.event(memory, event_type, args);
            }
        }
        capture.event(memory, EVENT_FRAMEBUFFER_FLIP, [VRAM + random.below(4) * 0x4_4000, 512, 3, 1]);
        capture.seal();
    }
    let full = capture.full;
    (capture.digest(), full)
}

fn main() {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    let number = |index: usize, default| arguments.get(index).and_then(|text| text.parse().ok()).unwrap_or(default);
    if arguments.first().is_some_and(|mode| mode == "fuzz") {
        let (first, mut memory) = (number(2, 0), Memory::new(true));
        for seed in first..first + number(1, 200) {
            let (digest, full) = fuzz(seed as u64, &mut memory);
            println!("{seed} {digest} {full}");
        }
        return;
    }
    for scene in SCENES {
        if arguments.get(1).is_none_or(|name| name == scene.0) {
            bench(scene, number(0, 300), arguments.get(2).is_some_and(|mode| mode == "time"));
        }
    }
}
