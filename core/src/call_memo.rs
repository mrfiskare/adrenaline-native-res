//! Lists that a game calls again within one ring event, for the live capture.
//!
//! Games draw a model by calling its list, often several times a frame: in
//! Need for Speed's race 70% of the 65,000 list words a frame were read
//! before in it (Vita, 2026-12-23). The original renderer takes the draws of
//! such a list from its first call (`list_memo`). The capture needs less: it
//! looks at memory once per ring event, so the first call has everything held
//! that the second one would, if both draw with the same addresses, vertex
//! type, texture and target. What is left is the GE's state after the list.
//!
//! An entry holds until the walk ends or the GE copies memory (`clear`), which
//! may change the lists themselves. A list is only read for this when it is
//! called a second time (`Scan`). Taken are lists that set registers, load a
//! palette and draw, and nothing else: no calls, jumps, matrices or transfers.
//!
//! Remembering a list costs about as much as reading a short one. In God of
//! War's level only 93 of 2,900 calls a frame repeat, with 1,600 words, and
//! the game ran slower for it (Vita, 2026-12-28). So the memo looks at what it
//! saves (`TRIAL_CALLS`) and pauses where that is little.

use crate::command::{op, Command};
use crate::ge_state::GeState;
use crate::memory::PspMemory;
use crate::vertex::{IndexFormat, VertexFormat};

/// Lists remembered at a time (Need for Speed's race has up to 155 a frame).
/// A full memo starts over.
const ENTRIES: usize = 160;
const SLOTS: usize = 512;
const NONE: u8 = u8::MAX;
/// Registers all entries may set, together. A list has some 95 of them.
const VALUES: usize = 8 * 1024;
/// The longest list taken, in words.
const MAX_WORDS: u32 = 4096;
/// Calls after which it is decided whether to go on, the words each must have
/// saved on average, and the calls left alone if not.
const TRIAL_CALLS: u32 = 1024;
const WORTH_WORDS: u32 = 16;
const PAUSED_CALLS: u32 = 16 * TRIAL_CALLS;
const TEXTURE_FLUSH: u8 = 0xCB;

/// The registers that decide which memory a list's draws and palette loads
/// read, and where the draws go.
const INPUTS: [u8; 33] = {
    let mut inputs = [0; 33];
    let first = [
        op::BASE,
        op::CLUT_ADDRESS,
        op::CLUT_ADDRESS_UPPER,
        op::VERTEX_TYPE,
        op::TEXTURE_MAP_ENABLE,
        op::TEXTURE_MODE,
        op::TEXTURE_FORMAT,
        op::FRAMEBUFFER_POINTER,
        op::FRAMEBUFFER_WIDTH,
    ];
    let mut at = 0;
    while at < first.len() {
        inputs[at] = first[at];
        at += 1;
    }
    let mut level = 0;
    while level < 8 {
        inputs[at] = op::TEXTURE_ADDRESS_0 + level;
        inputs[at + 1] = op::TEXTURE_BUFFER_WIDTH_0 + level;
        inputs[at + 2] = op::TEXTURE_SIZE_0 + level;
        at += 3;
        level += 1;
    }
    inputs
};
/// Sets of `INPUTS`, a bit each: what addresses, palette loads and draws read.
const BY_ADDRESSES: u64 = 0b001;
const BY_PALETTES: u64 = 0b110;
const BY_DRAWS: u64 = ((1 << INPUTS.len()) - 1) & !(BY_ADDRESSES | BY_PALETTES);

/// By opcode: its bit in a set of `INPUTS`, 0 for the others.
const INPUT_BITS: [u64; 256] = {
    let mut bits = [0; 256];
    let mut at = 0;
    while at < INPUTS.len() {
        bits[INPUTS[at] as usize] = 1 << at;
        at += 1;
    }
    bits
};

/// Commands a remembered list may hold: those that only set their register,
/// and the ones `Scan` follows.
const fn may_hold(opcode: u8) -> bool {
    !matches!(
        opcode,
        op::JUMP
            | op::BOUNDING_BOX_JUMP
            | op::CALL
            | op::RET
            | op::END
            | op::SIGNAL
            | op::FINISH
            | op::OFFSET_ADDRESS
            | op::ORIGIN
            | op::BONE_MATRIX_NUMBER
            | op::BONE_MATRIX_DATA
            | op::WORLD_MATRIX_NUMBER..=op::TEXGEN_MATRIX_DATA
            | op::TRANSFER_START
    )
}

/// A list's last palette load. None: what the register held before the list.
#[derive(Clone, Copy)]
struct Load {
    address: Option<u32>,
    upper: Option<u32>,
    data: u32,
}

/// What a list does, read from its words.
#[derive(Clone, Copy)]
struct Scan {
    /// Of `INPUTS`: read before the list sets them.
    reads: u64,
    /// Draws without having set the vertex type and an index address: only
    /// vertices without indices will do.
    needs_no_indices: bool,
    sets_vertices: bool,
    sets_indices: bool,
    flushes: bool,
    draws: u32,
    palette: Option<Load>,
    /// The registers after the list, as commands: where in `CallMemo::values`.
    values: (u16, u16),
}

#[derive(Clone, Copy)]
enum Known {
    /// Called once, not back yet (or it called another list).
    Called,
    Once,
    /// No list to take.
    Unfit,
    Read(Scan),
}

#[derive(Clone, Copy)]
struct Entry {
    /// Where the list starts, and its RET.
    start: u32,
    end: u32,
    /// Before its last walk.
    offset: u32,
    inputs: [u32; INPUTS.len()],
    /// After it.
    vertex_address: u32,
    index_address: u32,
    known: Known,
}

impl Entry {
    const EMPTY: Self =
        Self { start: 0, end: 0, offset: 0, inputs: [0; INPUTS.len()], vertex_address: 0, index_address: 0, known: Known::Called };
}

/// What a list taken from its first call leaves to its caller.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Repeated {
    pub words: u32,
    pub draws: u32,
    pub flushes: bool,
    /// The last palette load, to be done again: `CLUT_ADDRESS`,
    /// `CLUT_ADDRESS_UPPER` and `CLUT_LOAD`.
    pub palette: Option<[u32; 3]>,
}

/// The lists called since the last `clear`. About 65 KiB.
pub struct CallMemo {
    count: usize,
    /// The entry being walked.
    open: Option<u8>,
    slots: [u8; SLOTS],
    entries: [Entry; ENTRIES],
    values: [u32; VALUES],
    used: usize,
    /// Since the last `take_counts`: lists called, those not walked again, and
    /// the words of these.
    counts: [u32; 3],
    /// Calls of this trial and words saved in it; calls to leave alone still.
    trial: (u32, u32),
    paused: u32,
}

impl Default for CallMemo {
    fn default() -> Self {
        Self::new()
    }
}

fn slot_of(address: u32) -> usize {
    // Lists start at multiples of 16 bytes or more.
    ((address >> 4) ^ (address >> 13)) as usize % SLOTS
}

impl CallMemo {
    pub const fn new() -> Self {
        Self { count: 0, open: None, slots: [NONE; SLOTS], entries: [Entry::EMPTY; ENTRIES], values: [0; VALUES], used: 0, counts: [0; 3], trial: (0, 0), paused: 0 }
    }

    /// Memory may have changed, or will be looked at anew.
    pub fn clear(&mut self) {
        self.open = None;
        self.used = 0;
        if self.count != 0 {
            self.count = 0;
            self.slots.fill(NONE);
        }
    }

    /// Lists called, those of them not walked again, and the words of these,
    /// since the last time.
    pub fn take_counts(&mut self) -> [u32; 3] {
        core::mem::take(&mut self.counts)
    }

    /// The list at `start` (physical) was called. If it does what it did at
    /// an earlier call, the GE's state is as after it, except for the palette.
    /// Else it is to be walked. The walk stops at `stall` (0: nowhere).
    pub fn enter(&mut self, start: u32, stall: u32, ge: &mut GeState, memory: &mut impl PspMemory) -> Option<Repeated> {
        self.counts[0] = self.counts[0].wrapping_add(1);
        if self.paused != 0 {
            self.paused -= 1;
            return None;
        }
        if self.trial.0 == TRIAL_CALLS {
            let (calls, saved) = core::mem::take(&mut self.trial);
            if saved < calls * WORTH_WORDS {
                self.clear();
                self.paused = PAUSED_CALLS;
                return None;
            }
        }
        self.trial.0 += 1;
        if let Some(open) = self.open.take() {
            // It calls a list itself, or its walk broke off.
            self.entries[open as usize].known = Known::Unfit;
        }
        let mut slot = slot_of(start);
        while self.slots[slot] != NONE {
            let index = self.slots[slot] as usize;
            if self.entries[index].start == start {
                let repeated = self.repeat(index, stall, ge, memory);
                if repeated.is_none() && matches!(self.entries[index].known, Known::Read(_)) {
                    // As it is called now it may come again.
                    self.open(index, ge);
                }
                return repeated;
            }
            slot = (slot + 1) % SLOTS;
        }
        if self.count == ENTRIES {
            self.clear();
            slot = slot_of(start);
        }
        self.slots[slot] = self.count as u8;
        self.entries[self.count].start = start;
        self.entries[self.count].known = Known::Called;
        self.open(self.count, ge);
        self.count += 1;
        None
    }

    fn open(&mut self, index: usize, ge: &GeState) {
        let entry = &mut self.entries[index];
        entry.offset = ge.offset;
        for (value, opcode) in entry.inputs.iter_mut().zip(INPUTS) {
            *value = ge.register(opcode);
        }
        self.open = Some(index as u8);
    }

    /// The RET at `end` was run.
    pub fn returned(&mut self, end: u32, ge: &GeState) {
        let Some(index) = self.open.take() else { return };
        let entry = &mut self.entries[index as usize];
        (entry.vertex_address, entry.index_address) = (ge.vertex_address, ge.index_address);
        if matches!(entry.known, Known::Called) {
            entry.end = end;
            let is_plain = end >= entry.start && (end - entry.start) / 4 < MAX_WORDS;
            entry.known = if is_plain { Known::Once } else { Known::Unfit };
        }
    }

    fn repeat(&mut self, index: usize, stall: u32, ge: &mut GeState, memory: &mut impl PspMemory) -> Option<Repeated> {
        if let Known::Once = self.entries[index].known {
            self.entries[index].known = self.scan(index, memory).map_or(Known::Unfit, Known::Read);
        }
        let entry = &self.entries[index];
        let Known::Read(scan) = entry.known else { return None };
        let mut reads = scan.reads;
        let mut is_same = entry.offset == ge.offset && !(scan.needs_no_indices && ge.vertex_format().index_format() != IndexFormat::None);
        while reads != 0 && is_same {
            let input = reads.trailing_zeros() as usize;
            is_same = entry.inputs[input] == ge.register(INPUTS[input]);
            reads &= reads - 1;
        }
        if !is_same || (entry.start..=entry.end).contains(&stall) {
            return None;
        }
        let palette = scan.palette.map(|Load { address, upper, data }| {
            [address.unwrap_or(ge.register(op::CLUT_ADDRESS)), upper.unwrap_or(ge.register(op::CLUT_ADDRESS_UPPER)), data]
        });
        let (from, to) = scan.values;
        for &value in &self.values[from as usize..to as usize] {
            let command = Command(value);
            if ge.register(command.opcode()) != command.data() {
                ge.set_register(command);
            }
        }
        if scan.sets_vertices {
            ge.vertex_address = entry.vertex_address;
        }
        if scan.sets_indices {
            ge.index_address = entry.index_address;
        }
        let words = (entry.end - entry.start) / 4 + 1;
        self.counts[1] = self.counts[1].wrapping_add(1);
        self.counts[2] = self.counts[2].wrapping_add(words);
        self.trial.1 += words;
        Some(Repeated { words, draws: scan.draws, flushes: scan.flushes, palette })
    }

    /// Follows an entry's words from its start to its RET. None: no list to
    /// take.
    fn scan(&mut self, index: usize, memory: &mut impl PspMemory) -> Option<Scan> {
        let Entry { start, end, .. } = self.entries[index];
        let mut scan = Scan {
            reads: 0,
            needs_no_indices: false,
            sets_vertices: false,
            sets_indices: false,
            flushes: false,
            draws: 0,
            palette: None,
            values: (0, 0),
        };
        // The last word with each opcode; `is_set`: there is one.
        let (mut last, mut is_set) = ([0u32; 256], [false; 256]);
        let mut set = 0;
        let mut at = start;
        let mut words = [0u32; 16];
        while at < end {
            // A line at a time: a run of words may not go on in one piece.
            let count = ((64 - at % 64).min(end - at) / 4) as usize;
            memory.read_words(at, &mut words[..count])?;
            for &word in &words[..count] {
                let opcode = Command(word).opcode();
                if !may_hold(opcode) {
                    return None;
                }
                match opcode {
                    op::VERTEX_ADDRESS | op::INDEX_ADDRESS => {
                        scan.reads |= BY_ADDRESSES & !set;
                        scan.sets_vertices |= opcode == op::VERTEX_ADDRESS;
                        scan.sets_indices |= opcode == op::INDEX_ADDRESS;
                    }
                    op::PRIM | op::BEZIER | op::SPLINE | op::BOUNDING_BOX => {
                        scan.reads |= BY_DRAWS & !set;
                        scan.draws += (opcode != op::BOUNDING_BOX) as u32;
                        if !scan.sets_vertices {
                            return None;
                        }
                        if !scan.sets_indices {
                            let has_type = is_set[op::VERTEX_TYPE as usize];
                            if has_type && VertexFormat(Command(last[op::VERTEX_TYPE as usize]).data()).index_format() != IndexFormat::None {
                                return None;
                            }
                            scan.needs_no_indices |= !has_type;
                        }
                    }
                    op::CLUT_LOAD => {
                        scan.reads |= BY_PALETTES & !set;
                        let data = Command(word).data();
                        // A load of no blocks leaves the palette.
                        if data & 63 != 0 || data & 127 == 64 {
                            let set_to = |opcode: u8| is_set[opcode as usize].then(|| Command(last[opcode as usize]).data());
                            scan.palette = Some(Load { address: set_to(op::CLUT_ADDRESS), upper: set_to(op::CLUT_ADDRESS_UPPER), data });
                        }
                    }
                    TEXTURE_FLUSH => scan.flushes = true,
                    _ => {}
                }
                set |= INPUT_BITS[opcode as usize];
                last[opcode as usize] = word;
                is_set[opcode as usize] = true;
            }
            at += 4 * count as u32;
        }
        last[op::RET as usize] = memory.read_u32(end)?;
        is_set[op::RET as usize] = true;
        let from = self.used;
        for (&word, _) in last.iter().zip(is_set).filter(|&(_, is_set)| is_set) {
            *self.values.get_mut(self.used)? = word;
            self.used += 1;
        }
        scan.values = (from as u16, self.used as u16);
        Some(scan)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::display_list::{walk, CommandVisitor, DisplayList, WalkResult};
    use crate::memory::test_memory::TestMemory;
    use std::vec::Vec;

    const LIST: u32 = 0x0880_0000;
    const MODEL: u32 = 0x0880_1000;
    const NO_INDICES: u32 = 7 << 2 | 3 << 7;
    const INDICES: u32 = NO_INDICES | 2 << 11;

    fn cmd(opcode: u8, data: u32) -> u32 {
        (opcode as u32) << 24 | data & 0xFF_FFFF
    }

    /// What a draw or palette load sees, in the walk's order.
    #[derive(Default)]
    struct Visitor {
        memo: Option<CallMemo>,
        draws: u32,
        repeated: Vec<Repeated>,
    }

    impl CommandVisitor for Visitor {
        fn visit<M: PspMemory>(&mut self, command: Command, _ge: &GeState, _memory: &mut M) {
            self.draws += (command.opcode() == op::PRIM) as u32;
        }

        fn enter_list<M: PspMemory>(&mut self, target: u32, ge: &mut GeState, memory: &mut M) -> bool {
            let Some(repeated) = self.memo.as_mut().and_then(|memo| memo.enter(target, 0, ge, memory)) else { return false };
            self.draws += repeated.draws;
            self.repeated.push(repeated);
            true
        }

        fn list_returned(&mut self, pc: u32, ge: &mut GeState) {
            if let Some(memo) = &mut self.memo {
                memo.returned(pc, ge);
            }
        }
    }

    /// Calls `model` with the commands of `before` ahead of each call. The
    /// GE's state must be as without the memo. Returns the lists taken.
    fn repeats(model: &[u32], before: &[&[u32]]) -> Vec<Repeated> {
        let mut memory = TestMemory::default();
        let mut list = Vec::new();
        for commands in before {
            list.extend_from_slice(commands);
            list.extend([cmd(op::BASE, 0x08_0000), cmd(op::CALL, MODEL)]);
        }
        list.extend([cmd(op::FINISH, 0), cmd(op::END, 0)]);
        memory.write(LIST, &list);
        memory.write(MODEL, model);
        memory.write(MODEL + 4 * model.len() as u32, &[cmd(op::RET, 0)]);
        let [with, without] = [Some(CallMemo::new()), None].map(|memo| {
            let mut ge = GeState::new();
            let mut visitor = Visitor { memo, ..Default::default() };
            let mut executed = 0;
            let result = walk(&mut DisplayList::new(1, LIST, 0), &mut ge, &mut memory, &mut visitor, 100_000, &mut executed);
            assert!(matches!(result, WalkResult::Finished));
            (*ge.registers(), ge.vertex_address, ge.index_address, ge.offset, ge.vertex_layout().size, visitor)
        });
        assert_eq!(with.0, without.0);
        assert_eq!((with.1, with.2, with.3, with.4), (without.1, without.2, without.3, without.4));
        assert_eq!(with.5.draws, without.5.draws);
        with.5.repeated
    }

    fn model() -> Vec<u32> {
        std::vec![
            cmd(op::VERTEX_TYPE, NO_INDICES),
            cmd(op::CLUT_ADDRESS, 0x90_0000),
            cmd(op::CLUT_LOAD, 32),
            cmd(op::VERTEX_ADDRESS, 0x90_1000),
            cmd(op::PRIM, 3),
            cmd(TEXTURE_FLUSH, 0),
            cmd(op::PRIM, 5),
        ]
    }

    #[test]
    fn a_list_called_again_is_taken_from_its_first_call() {
        // What only the draws' look depends on may differ: a matrix, a colour.
        let move_it = [cmd(op::WORLD_MATRIX_NUMBER, 0), cmd(op::WORLD_MATRIX_DATA, 0x3F_8000), cmd(op::MATERIAL_AMBIENT, 9)];
        let taken = repeats(&model(), &[&[], &move_it, &[]]);
        let expected = Repeated { words: 8, draws: 2, flushes: true, palette: Some([0x90_0000, 0, 32]) };
        assert_eq!(taken, [expected; 2]);
    }

    #[test]
    fn a_register_the_list_reads_must_be_as_at_the_first_call() {
        // The texture is not the list's own. The third call is as the second.
        let texture = [cmd(op::TEXTURE_ADDRESS_0, 0x12_3450)];
        assert_eq!(repeats(&model(), &[&[], &texture, &[]]).len(), 1);
        // Neither is the palette's upper half.
        let palette = [cmd(op::CLUT_ADDRESS_UPPER, 0x09_0000)];
        assert_eq!(repeats(&model(), &[&[], &palette]).len(), 0);
        // The vertex type is, so what it was before says nothing.
        assert_eq!(repeats(&model(), &[&[], &[cmd(op::VERTEX_TYPE, 1)]]).len(), 1);
    }

    #[test]
    fn addresses_left_by_the_caller_are_not_repeated() {
        // Draws on from wherever the last list stopped.
        let goes_on = [cmd(op::VERTEX_TYPE, NO_INDICES), cmd(op::PRIM, 3)];
        assert_eq!(repeats(&goes_on, &[&[], &[], &[]]).len(), 0);
        let own_vertices = [cmd(op::VERTEX_ADDRESS, 0x90_1000), cmd(op::PRIM, 3)];
        let (without, with) = ([cmd(op::VERTEX_TYPE, NO_INDICES)], [cmd(op::VERTEX_TYPE, INDICES)]);
        assert_eq!(repeats(&own_vertices, &[&without, &without]).len(), 1);
        assert_eq!(repeats(&own_vertices, &[&with, &with]).len(), 0);
        let own_indices = [cmd(op::VERTEX_ADDRESS, 0x90_1000), cmd(op::INDEX_ADDRESS, 0x90_2000), cmd(op::PRIM, 3)];
        assert_eq!(repeats(&own_indices, &[&with, &with]).len(), 1);
    }

    #[test]
    fn lists_with_matrices_or_transfers_are_walked() {
        for opcode in [op::BONE_MATRIX_DATA, op::WORLD_MATRIX_NUMBER, op::TRANSFER_START, op::ORIGIN, op::OFFSET_ADDRESS] {
            let mut model = model();
            model.push(cmd(opcode, 0));
            assert_eq!(repeats(&model, &[&[], &[], &[]]).len(), 0, "{opcode:#x}");
        }
    }

    #[test]
    fn a_full_memo_starts_over() {
        let mut memo = CallMemo::new();
        let mut ge = GeState::new();
        let mut memory = TestMemory::default();
        for list in 0..3 * ENTRIES as u32 {
            assert_eq!(memo.enter(LIST + 16 * list, 0, &mut ge, &mut memory), None);
            memo.returned(LIST + 16 * list, &ge);
            assert!(memo.count <= ENTRIES);
        }
    }

    #[test]
    fn it_pauses_where_lists_hardly_repeat_and_tries_again() {
        let (mut memo, mut ge, mut memory) = (Box::new(CallMemo::new()), GeState::new(), TestMemory::default());
        let long: Vec<u32> = (0..40).map(|at| cmd(op::MATERIAL_AMBIENT, at)).chain([cmd(op::RET, 0)]).collect();
        memory.write(MODEL, &long);
        // One in `every` calls is of the same list, the others of new ones.
        let mut run = |calls: u32, every: u32| {
            memo.take_counts();
            for call in 0..calls {
                let start = if call % every == 0 { MODEL } else { MODEL + 0x1000 + call * 16 };
                if memo.enter(start, 0, &mut ge, &mut memory).is_none() {
                    memo.returned(start + 160, &ge);
                }
            }
            memo.take_counts()[1]
        };
        // 41 words in every second call are worth it, in every tenth not.
        assert!(run(20 * TRIAL_CALLS, 2) > 9 * TRIAL_CALLS);
        assert!(run(2 * TRIAL_CALLS, 10) > 0);
        assert_eq!(run(PAUSED_CALLS - 2 * TRIAL_CALLS, 1), 0);
        assert!(run(3 * TRIAL_CALLS, 1) > TRIAL_CALLS / 2);
        assert!(run(20 * TRIAL_CALLS, 1) > 19 * TRIAL_CALLS);
    }
}
