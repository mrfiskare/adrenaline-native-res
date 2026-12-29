// SPDX-License-Identifier: GPL-3.0-or-later
//! Pure, host-testable sealed-frame capture engine for ge-gxm (`ge-capture` boundary).
//!
//! Walks submitted PSP display lists in GE order via [`crate::display_list::walk`],
//! harvesting every touched 1 KiB page of lists, vertices, indices, textures, CLUTs,
//! and transfer sources into a bounded, self-contained [`PageSnapshot`].
//!
//! The resulting [`SealedFrame`] never aliases live PSP RAM or VRAM, so the display
//! thread can feed it synchronously to `ge-gxm` via `nativeres_ge_submit` even after
//! the game has moved on to its next frame.

use crate::call_memo::CallMemo;
use crate::command::{op, Command};
use crate::display_list::{walk, CommandVisitor, DisplayList, PlainActions, WalkResult};
use crate::ge_context::{ContextTable, CONTEXT_SLOTS};
use crate::event_ring::{
    EVENT_CALLED_LIST, EVENT_FRAMEBUFFER_FLIP, EVENT_GE_RESTORE_CONTEXT, EVENT_GE_SAVE_CONTEXT, EVENT_GE_STATE,
    EVENT_LIST_ENQUEUE, EVENT_LIST_ENQUEUE_HEAD, EVENT_STALL_UPDATE, GE_STATE_REGISTERS, GE_STATE_WORDS,
};
use crate::fallback_reasons::Reason;
use crate::frame::TextureDescriptor;
use crate::ge_state::{clut_address, GeState};
use crate::ge_writes::{GeWrites, Overlaid};
use crate::drawn_pages::{VramPages, VRAM_PAGES};
use crate::kept_vram::KeptVram;
use crate::state_asks::{Ask, AskCounts, StateAsks};
use crate::memory::{physical, PspMemory, RAM_END, RAM_START, VRAM_END, VRAM_START};
use crate::texture;
use crate::vertex::IndexFormat;

/// Maximum queued display lists (matches PSP hardware limit).
pub const QUEUE_CAPACITY: usize = 64;
/// Maximum list start/resume steps per sealed frame.
pub const MAX_STEPS: usize = 512;
/// Snapshot page size (matches `block_cache::BLOCK_SIZE`).
pub const PAGE_SIZE: usize = 1024;
/// Maximum snapshot pages per sealed frame (4 MiB). God of War's first level
/// touches about 2 MiB a frame.
pub const MAX_PAGES: usize = 4096;
/// Pages that textures and transfer sources in RAM leave free for lists and
/// vertices, which games write again for each frame. A texture that finds no
/// room is read from the game's memory when it is drawn: it rarely changes.
const RESERVED_PAGES: usize = 1024;
/// Power-of-two open-addressed hash table size for [`PageSnapshot`].
pub const HASH_SLOTS: usize = 8192;
/// Ranges a snapshot remembers to hold whole (a power of two).
const HELD_RANGES: usize = 128;
/// Safety cap on GE commands walked per list step.
pub const MAX_COMMANDS_PER_WALK: u32 = 500_000;
/// Maximum words in the synthesized state-restore prefix list.
pub const MAX_SYNC_WORDS: usize = 512;
/// Maximum words in the synthesized CLUT buffer for state restore (512 × 4 = 2 KiB).
pub const MAX_SYNC_CLUT_WORDS: usize = 512;
/// Synthetic PSP RAM address serving the state-restore prefix list (valid per ge-gxm `list.rs`).
pub const SYNC_LIST_PC: u32 = 0x0BFF_E000;
/// Synthetic PSP RAM address serving the state-restore CLUT words.
pub const SYNC_CLUT_ADDR: u32 = 0x0BFF_F000;
/// Maximum stack-resident called lists captured per frame.
pub const MAX_CALLED_LISTS: usize = 32;
/// Buffers drawn into that are remembered per frame, places uploaded to
/// among them (God of War: dozens).
const MAX_TARGETS: usize = 128;
/// Frames between two requests for the GE's own state.
const STATE_REQUEST_FRAMES: u32 = 10;
/// Answers in a row after which it is asked for again at once if the state is
/// still uncertain: one may come between a save of an uncertain state and its
/// restore, which brings that back.
const QUICK_STATE_REQUESTS: u32 = 4;
/// Frames a list may hold up others before the GE is asked where it is.
const STUCK_LIST_FRAMES: u32 = 3;
/// Frames left to the PSP while its answer is awaited. A game that never
/// waits for the GE gets none, and is drawn with what is known.
const STATE_WAIT_FRAMES: u32 = 120;
/// Buffers shown last that are remembered: a game has two or three.
const SHOWN_BUFFERS: usize = 4;
/// Frames after which it is asked for without a reason: a wrong register that
/// the game sets once would otherwise stay wrong for good.
const STATE_CHECK_FRAMES: u32 = 600;
/// Most vertex bytes of one draw that are captured.
const MAX_DRAW_BYTES: u32 = 1024 * 1024;
/// Texture bytes a frame looks at again (`TextureChecks`), at most about 3 ms
/// of copies on the Vita: 32 glyphs, each sent by itself, in a font of 32 KiB.
const MAX_RECHECKED_BYTES: usize = 1024 * 1024;
/// Uses of a texture that stays the same between two looks at it, at most.
const MAX_CHECK_WAIT: u16 = 256;
/// Textures whose looks are remembered (a power of two).
const CHECKED_TEXTURES: usize = 256;
/// What a page is copied again by (a cache line).
const LINE_SIZE: usize = 64;

pub const STEP_START: u32 = 1;
pub const STEP_RESUME: u32 = 2;
/// Puts the GE's state aside, in slot `pc` (`ge_context`), and back.
pub const STEP_SAVE: u32 = 3;
pub const STEP_RESTORE: u32 = 4;
/// From here on memory is as in version `pc` (`PageSnapshot`). `stall` isn't 0
/// if textures are among what changed.
pub const STEP_MEMORY: u32 = 5;

/// Steps of a frame kept free of new versions, for the lists themselves.
const SPARE_STEPS: usize = 64;
/// In `PageSnapshot::older`: there is none.
const NO_PAGE: u16 = u16::MAX;
/// Words in a cache line.
const LINE_WORDS: usize = LINE_SIZE / 4;

/// A transfer of at most this many bytes may upload lists or vertices.
const SMALL_TRANSFER: u32 = 32 * 1024;

/// The GE drops its texture cache (TEXFLUSH).
const TEXTURE_FLUSH: u8 = 0xCB;

const EMPTY_KEY: u32 = u32::MAX;

/// Pages of RAM.
const RAM_PAGES: usize = (RAM_END - RAM_START) as usize / PAGE_SIZE;
/// Copies of at least this many pages are DMAs (the Vita's `psp_copy`), 2.5
/// times as fast per page. Copying pages ahead is only worth it for those.
const DMA_PAGES: usize = 16;
/// At most this many pages are copied ahead at once.
const MAX_AHEAD: usize = 128;
/// Pages between two wanted ones that are copied along rather than ending the
/// copy: they cost less than another copy's start.
const MAX_GAP: usize = 4;
/// Bytes between two draws' vertices that are held along with them.
const MAX_VERTEX_GAP: u32 = 256;
const LAST_EVENT: u8 = 0x7F;
const IN_RUN: u8 = 0x80;
/// Pages a frame may need more than the one two before it.
const SPARE_PAGES: usize = 128;

/// Which pages of RAM a frame used, and in which of its events first.
///
/// Models lie side by side in memory, but a frame's draws get to them in
/// another order: page by page they would be small copies, which take most of
/// the capture's time. Where a frame used pages side by side, a later one
/// that needs the first of them probably needs the others as well.
struct UsedPages {
    /// By page: the event, counted from 1 (`LAST_EVENT`: that or a later
    /// one), 0: none. With `IN_RUN` if enough pages around it are of the same.
    events: [u8; RAM_PAGES],
    count: usize,
    /// The frame used nearly the same pages as the one two before it, and so
    /// few that some copied for nothing leave room for the rest.
    is_steady: bool,
}

impl UsedPages {
    const fn new() -> Self {
        Self { events: [0; RAM_PAGES], count: 0, is_steady: false }
    }

    fn page(address: u32) -> Option<usize> {
        (RAM_START..RAM_END).contains(&address).then(|| (address - RAM_START) as usize / PAGE_SIZE)
    }

    /// Takes the place of what it holds, of the frame two before this one.
    fn note_frame(&mut self, snapshot: &PageSnapshot) {
        let used = || {
            (0..snapshot.page_count())
                .filter(|&index| snapshot.is_used(index) && snapshot.older[index] == NO_PAGE)
                .filter_map(|index| Self::page(snapshot.addresses[index]).map(|page| (page, snapshot.first_events[index])))
        };
        let (mut count, mut again) = (0, 0);
        for (page, _) in used() {
            count += 1;
            again += (self.events[page] != 0) as usize;
        }
        let gone = self.count - again;
        self.is_steady = 8 * gone <= count && snapshot.page_count() + gone + SPARE_PAGES <= MAX_PAGES - RESERVED_PAGES;
        self.count = count;
        self.events.fill(0);
        for (page, event) in used() {
            self.events[page] = event;
        }
        if self.is_steady {
            self.mark_runs();
        }
    }

    /// Most pages looked for later are in none: that is then known at once.
    fn mark_runs(&mut self) {
        // By event: the first and last page of its run, if it has one.
        let mut runs = [None::<(usize, usize)>; LAST_EVENT as usize + 1];
        for chunk in 0..RAM_PAGES / 8 {
            if self.events[8 * chunk..8 * chunk + 8] == [0; 8] {
                continue;
            }
            for page in 8 * chunk..8 * chunk + 8 {
                let event = self.events[page];
                if event == 0 {
                    continue;
                }
                runs[event as usize] = match runs[event as usize] {
                    Some((first, last)) if page - last <= MAX_GAP + 1 => Some((first, page)),
                    ended => {
                        self.mark_run(event, ended);
                        Some((page, page))
                    }
                };
            }
        }
        for (event, run) in runs.into_iter().enumerate() {
            self.mark_run(event as u8, run);
        }
    }

    fn mark_run(&mut self, event: u8, run: Option<(usize, usize)>) {
        let Some((first, last)) = run else { return };
        if last - first + 1 >= DMA_PAGES {
            for of_page in &mut self.events[first..=last] {
                if *of_page == event {
                    *of_page |= IN_RUN;
                }
            }
        }
    }

    /// The pages used in the same event as the one at `address`, around it:
    /// the first one's address and how many.
    fn around(&self, address: u32, is_held: impl Fn(u32) -> bool) -> Option<(u32, usize)> {
        let page = Self::page(address)?;
        let event = self.events[page];
        if event & IN_RUN == 0 {
            return None;
        }
        let address_of = |page: usize| RAM_START + (page * PAGE_SIZE) as u32;
        let (mut first, mut last) = (page, page);
        for next in page + 1..RAM_PAGES.min(page + MAX_AHEAD) {
            if next - last > MAX_GAP + 1 || is_held(address_of(next)) {
                break;
            }
            if self.events[next] == event {
                last = next;
            }
        }
        for next in (0..page).rev().take(MAX_AHEAD - 1 - (last - page)) {
            if first - next > MAX_GAP + 1 || is_held(address_of(next)) {
                break;
            }
            if self.events[next] == event {
                first = next;
            }
        }
        Some((address_of(first), last - first + 1))
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct GeStep {
    pub kind: u32,
    pub pc: u32,
    pub stall: u32,
}

impl GeStep {
    pub const EMPTY: Self = Self { kind: 0, pc: 0, stall: 0 };
}

#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameDisposition {
    Fallback = 0,
    Render = 1,
}

#[derive(Clone, Copy)]
struct CalledPatch {
    address: u32,
    words: [u32; 3],
}

impl CalledPatch {
    const EMPTY: Self = Self { address: 0, words: [0; 3] };
}

/// Bounded open-addressed table of immutable 1 KiB PSP memory pages.
///
/// Clearing only resets the key array and counters (`~32 KiB` write instead of `4 MiB`).
///
/// Games write a frame's lists and vertices while the GE runs them, so a page
/// is often captured before all of it is written. Each page therefore notes how
/// many ring events the game had written when it was copied (`written`), and a
/// line read for a later event is copied again (`fresh_lines`).
///
/// The GE reads memory as it is when it gets to a command, and games use one
/// place for several draws of a frame. So a page can have several versions:
/// when bytes a step has used are found changed for a later one, the page as
/// it was is kept for the steps before, and a `STEP_MEMORY` says from where on
/// the new one holds. Pages in video memory have one version: the GE writes
/// there itself, which ge-gxm does too.
///
/// Memory is looked at once per ring event. What the game wrote is in time if
/// the capture handles the event before the game writes there again; a game
/// has to wait for the GE before it does, and that waits for the capture
/// (`RingHeader::vita_handled`), but one that waits by other means can be
/// ahead: then a draw sees newer bytes.
///
/// The pages come first and start on a cache line: large copies into them are
/// DMAs, which must not share a line with what the CPU writes meanwhile.
#[repr(C, align(64))]
pub struct PageSnapshot {
    pages: [[u8; PAGE_SIZE]; MAX_PAGES],
    keys: [u32; HASH_SLOTS],
    indices: [u16; HASH_SLOTS],
    /// Per page: the ring's event count before its `fresh_lines` were copied.
    written: [u32; MAX_PAGES],
    /// Per page: bit i, line i is as of `written`; the others are older.
    fresh_lines: [u16; MAX_PAGES],
    /// Per page: its address, the first version it holds for, and the page
    /// that holds before (`NO_PAGE`: this one does).
    addresses: [u32; MAX_PAGES],
    since: [u16; MAX_PAGES],
    older: [u16; MAX_PAGES],
    /// Per page: the words used so far, a bit each by line.
    used: [[u16; PAGE_SIZE / LINE_SIZE]; MAX_PAGES],
    /// Per page: the frame's event that used it first (`UsedPages::events`).
    first_events: [u8; MAX_PAGES],
    /// Events of the frame so far.
    event: u8,
    /// Per page: a texture has bytes in it.
    textured: [bool; MAX_PAGES],
    version: u16,
    /// This event has a version of its own; it may get one.
    is_new_version: bool,
    may_add_version: bool,
    /// A texture changed with this event's version.
    texture_changed: bool,
    /// Changes of used bytes that no version was left for.
    overwritten: u32,
    /// Ranges held whole (first page, bytes), by a hash: most draws use a
    /// texture an earlier one used, and it can have hundreds of pages.
    held: [(u32, u32); HELD_RANGES],
    /// Texture cache flushes so far, and how many there had been when a held
    /// range was last held as a texture.
    flushes: u32,
    held_flushes: [u32; HELD_RANGES],
    /// For those: the ring's event count before the oldest of their copies.
    held_written: [u32; HELD_RANGES],
    count: u16,
    overflowed: bool,
}

impl PageSnapshot {
    pub const fn new() -> Self {
        Self {
            keys: [EMPTY_KEY; HASH_SLOTS],
            indices: [0; HASH_SLOTS],
            pages: [[0; PAGE_SIZE]; MAX_PAGES],
            written: [0; MAX_PAGES],
            fresh_lines: [0; MAX_PAGES],
            addresses: [0; MAX_PAGES],
            since: [0; MAX_PAGES],
            older: [NO_PAGE; MAX_PAGES],
            used: [[0; PAGE_SIZE / LINE_SIZE]; MAX_PAGES],
            first_events: [0; MAX_PAGES],
            event: 0,
            textured: [false; MAX_PAGES],
            version: 0,
            is_new_version: false,
            may_add_version: false,
            texture_changed: false,
            overwritten: 0,
            held: [(EMPTY_KEY, 0); HELD_RANGES],
            flushes: 0,
            held_flushes: [0; HELD_RANGES],
            held_written: [0; HELD_RANGES],
            count: 0,
            overflowed: false,
        }
    }

    pub fn clear(&mut self) {
        self.keys.fill(EMPTY_KEY);
        self.held.fill((EMPTY_KEY, 0));
        self.flushes = 0;
        self.event = 0;
        self.version = 0;
        self.overwritten = 0;
        self.count = 0;
        self.overflowed = false;
    }

    pub fn page_count(&self) -> usize {
        self.count as usize
    }

    pub fn overflowed(&self) -> bool {
        self.overflowed
    }

    #[inline]
    fn slot_index(page_addr: u32) -> usize {
        let mut h = page_addr.wrapping_mul(0x9E37_79B9);
        h ^= h >> 16;
        (h as usize) & (HASH_SLOTS - 1)
    }

    /// How often memory changed within the frame, and changes left out.
    pub fn versions(&self) -> (u32, u32) {
        (self.version as u32, self.overwritten)
    }

    fn start_event(&mut self, may_add_version: bool) {
        self.event = (self.event + 1).min(LAST_EVENT);
        self.may_add_version = may_add_version;
        self.is_new_version = false;
        self.texture_changed = false;
    }

    /// The page as it was in `version`.
    pub fn find_page_in(&self, page_addr: u32, version: u32) -> Option<&[u8; PAGE_SIZE]> {
        self.index_in_version(page_addr, version).map(|index| &self.pages[index])
    }

    pub(crate) fn index_in_version(&self, page_addr: u32, version: u32) -> Option<usize> {
        let mut index = self.index_of(page_addr)?;
        while self.since[index] as u32 > version && self.older[index] != NO_PAGE {
            index = self.older[index] as usize;
        }
        Some(index)
    }

    /// Whether `count` pages from `page_addr` on, as they were in `version`,
    /// lie one after the other from the first one's place `index` on.
    fn are_side_by_side(&self, page_addr: u32, index: usize, count: usize, version: u32) -> bool {
        index + count <= self.count as usize
            && (1..count).all(|page| {
                let address = page_addr + (page * PAGE_SIZE) as u32;
                // Without versions a page is here once.
                self.addresses[index + page] == address && (self.version == 0 || self.index_in_version(address, version) == Some(index + page))
            })
    }

    /// The pages in video memory it holds, counted from its start.
    fn vram_pages(&self) -> impl Iterator<Item = usize> + '_ {
        let addresses = self.addresses[..self.count as usize].iter();
        addresses.filter(|address| (VRAM_START..VRAM_END).contains(address)).map(|address| (address - VRAM_START) as usize / PAGE_SIZE % VRAM_PAGES)
    }

    /// False: copied ahead for the draws to come (`UsedPages`), or in video
    /// memory, where it isn't noted for textures.
    fn is_used(&self, index: usize) -> bool {
        self.used[index] != [0; PAGE_SIZE / LINE_SIZE]
    }

    #[inline]
    fn note_used(&mut self, index: usize, from: usize, to: usize) {
        if from >= to {
            return;
        }
        let used = &mut self.used[index];
        let (first, last) = (from / LINE_SIZE, (to - 1) / LINE_SIZE);
        // The first line's words from `from` on, the last one's up to `to`.
        let head = u16::MAX << (from % LINE_SIZE / 4);
        let tail = u16::MAX >> (LINE_WORDS - 1 - (to - 1) % LINE_SIZE / 4);
        if first == last {
            used[first] |= head & tail;
            return;
        }
        used[first] |= head;
        used[first + 1..last].fill(u16::MAX);
        used[last] |= tail;
    }

    /// Whether `new`, for the page's bytes from `from` on, changes used ones.
    fn changes_used(&self, index: usize, from: usize, new: &[u8]) -> bool {
        let old = &self.pages[index][from..from + new.len()];
        old != new
            && old.chunks(4).zip(new.chunks(4)).enumerate().any(|(word, (old, new))| {
                let word = from / 4 + word;
                old != new && self.used[index][word / LINE_WORDS] >> (word % LINE_WORDS) & 1 != 0
            })
    }

    /// Puts `new` at `from` (a multiple of 4) in the page, in a new version
    /// of it if steps before this event used what it changes. Returns where
    /// the page is now. `fresh`: its lines this event may have used already.
    fn store(&mut self, index: usize, from: usize, new: &[u8], fresh: u16) -> usize {
        let mut index = index;
        let in_ram = self.addresses[index] >= RAM_START;
        let is_new = self.is_new_version && self.since[index] == self.version;
        if in_ram && !is_new && self.changes_used(index, from, new) {
            match self.add_version(index, fresh) {
                Some(added) => index = added,
                None => self.overwritten += 1,
            }
        }
        self.pages[index][from..from + new.len()].copy_from_slice(new);
        index
    }

    /// A copy of the page that holds from this event on.
    fn add_version(&mut self, index: usize, fresh: u16) -> Option<usize> {
        let added = self.count as usize;
        if added == MAX_PAGES || !(self.is_new_version || self.may_add_version) {
            return None;
        }
        if !self.is_new_version {
            self.version += 1;
            self.is_new_version = true;
        }
        self.texture_changed |= self.textured[index];
        self.pages.copy_within(index..index + 1, added);
        let address = self.addresses[index];
        let mut slot = Self::slot_index(address);
        while self.keys[slot] != address {
            slot = (slot + 1) & (HASH_SLOTS - 1);
        }
        self.indices[slot] = added as u16;
        self.addresses[added] = address;
        self.since[added] = self.version;
        self.older[added] = index as u16;
        // Texels stay in use: a texture held already isn't noted again.
        let kept = if self.textured[index] { u16::MAX } else { fresh };
        self.used[added] = core::array::from_fn(|line| if kept >> line & 1 != 0 { self.used[index][line] } else { 0 });
        self.first_events[added] = self.first_events[index];
        self.textured[added] = self.textured[index];
        self.written[added] = self.written[index];
        self.fresh_lines[added] = self.fresh_lines[index];
        self.count += 1;
        Some(added)
    }

    /// Where in `pages` the page is, in its newest version.
    fn index_of(&self, page_addr: u32) -> Option<usize> {
        Self::index_in(&self.keys, &self.indices, page_addr)
    }

    fn index_in(keys: &[u32; HASH_SLOTS], indices: &[u16; HASH_SLOTS], page_addr: u32) -> Option<usize> {
        let key = page_addr & !(PAGE_SIZE as u32 - 1);
        let mut slot = Self::slot_index(key);
        for _ in 0..HASH_SLOTS {
            let k = keys[slot];
            if k == key {
                return Some(indices[slot] as usize);
            }
            if k == EMPTY_KEY {
                return None;
            }
            slot = (slot + 1) & (HASH_SLOTS - 1);
        }
        None
    }

    pub fn find_page(&self, page_addr: u32) -> Option<&[u8; PAGE_SIZE]> {
        self.index_of(page_addr).map(|index| &self.pages[index])
    }

    fn find_page_mut(&mut self, page_addr: u32) -> Option<&mut [u8; PAGE_SIZE]> {
        self.index_of(page_addr).map(|index| &mut self.pages[index])
    }

    pub fn insert_page(&mut self, page_addr: u32, data: &[u8; PAGE_SIZE]) -> bool {
        if self.index_of(page_addr).is_some() {
            return true;
        }
        let Some(page) = self.room(1).first_mut() else { return false };
        page.copy_from_slice(data);
        self.add_keys(page_addr, 1);
        true
    }

    /// Adds a page that holds from the version in `address`'s low bits on (as
    /// in `SealedFrame::sorted_page_addrs`). Its older versions come first.
    pub fn insert_version(&mut self, address: u32, data: &[u8; PAGE_SIZE]) -> bool {
        let since = address % PAGE_SIZE as u32;
        if since == 0 {
            return self.insert_page(address, data);
        }
        let Some(index) = self.index_of(address) else { return false };
        self.is_new_version = true;
        self.version = since as u16;
        let Some(added) = self.add_version(index, 0) else { return false };
        self.pages[added] = *data;
        true
    }

    /// Where the next pages go, side by side: `wanted` of them, or as many as
    /// still fit (noted as an overflow).
    fn room(&mut self, wanted: usize) -> &mut [[u8; PAGE_SIZE]] {
        let fit = wanted.min(MAX_PAGES - self.count as usize);
        self.overflowed |= fit < wanted;
        self.free_pages(fit)
    }

    fn free_pages(&mut self, count: usize) -> &mut [[u8; PAGE_SIZE]] {
        let first = self.count as usize;
        &mut self.pages[first..first + count]
    }

    /// How many more pages textures in RAM may take.
    fn texture_room(&self) -> usize {
        (MAX_PAGES - RESERVED_PAGES).saturating_sub(self.count as usize)
    }

    /// Holds the `count` pages from `page_addr`, none of them held before,
    /// whose bytes are in `room` now. Returns the first one's index.
    fn add_keys(&mut self, page_addr: u32, count: usize) -> usize {
        let first = self.count as usize;
        for index in 0..count {
            let key = (page_addr & !(PAGE_SIZE as u32 - 1)) + (index * PAGE_SIZE) as u32;
            let mut slot = Self::slot_index(key);
            // Ends: there are more slots than pages.
            while self.keys[slot] != EMPTY_KEY {
                slot = (slot + 1) & (HASH_SLOTS - 1);
            }
            self.keys[slot] = key;
            self.indices[slot] = (first + index) as u16;
            self.addresses[first + index] = key;
            self.since[first + index] = 0;
            self.older[first + index] = NO_PAGE;
            self.used[first + index] = [0; PAGE_SIZE / LINE_SIZE];
            self.first_events[first + index] = self.event;
            self.textured[first + index] = false;
        }
        self.count += count as u16;
        first
    }

    fn held_slot(start: u32) -> usize {
        (start.wrapping_mul(0x9E37_79B9) >> 16) as usize & (HELD_RANGES - 1)
    }

    /// Overwrites aligned 32-bit words within an already-snapshotted or newly allocated page.
    /// Used to preserve short stack-allocated sublists from `EVENT_CALLED_LIST`.
    pub fn patch_words(&mut self, addr: u32, words: &[u32]) -> bool {
        let mut cur = physical(addr);
        for &w in words {
            if cur & 3 != 0 {
                return false;
            }
            let page_addr = cur & !(PAGE_SIZE as u32 - 1);
            let off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
            if let Some(page) = self.find_page_mut(page_addr) {
                page[off..off + 4].copy_from_slice(&w.to_le_bytes());
            } else {
                let mut blank = [0u8; PAGE_SIZE];
                blank[off..off + 4].copy_from_slice(&w.to_le_bytes());
                if !self.insert_page(page_addr, &blank) {
                    return false;
                }
            }
            cur = cur.wrapping_add(4);
        }
        true
    }

    /// Reads `len` contiguous bytes starting at physical address `phys`.
    ///
    /// Returns `(ptr, used_staging)`: when the range fits inside a single page,
    /// or its pages lie one after the other here (those copied together do),
    /// returns a direct pointer into `self.pages` with `used_staging = false`;
    /// otherwise copies across pages into `staging` and returns `(staging.as_ptr(), true)`.
    /// The bytes are those of `version`.
    pub fn read_range(&self, version: u32, phys: u32, len: usize, staging: &mut [u8]) -> Option<(*const u8, bool)> {
        if len == 0 {
            return Some((staging.as_ptr(), false));
        }
        let end = phys.checked_add(len as u32)?;
        let first_page = phys & !(PAGE_SIZE as u32 - 1);
        let last_page = (end - 1) & !(PAGE_SIZE as u32 - 1);
        if first_page == last_page {
            let page = self.find_page_in(first_page, version)?;
            let off = (phys & (PAGE_SIZE as u32 - 1)) as usize;
            return Some((page[off..].as_ptr(), false));
        }
        let index = self.index_in_version(first_page, version)?;
        let count = (last_page - first_page) as usize / PAGE_SIZE + 1;
        if self.are_side_by_side(first_page, index, count, version) {
            return Some((self.pages.as_flattened()[index * PAGE_SIZE + (phys - first_page) as usize..].as_ptr(), false));
        }
        if len > staging.len() {
            return None;
        }
        let mut done = 0usize;
        let mut cur = phys;
        while done < len {
            let page_addr = cur & !(PAGE_SIZE as u32 - 1);
            let off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
            let take = (PAGE_SIZE - off).min(len - done);
            let page = self.find_page_in(page_addr, version)?;
            staging[done..done + take].copy_from_slice(&page[off..off + take]);
            done += take;
            cur = cur.wrapping_add(take as u32);
        }
        Some((staging.as_ptr(), true))
    }

    /// Reads `len` bytes if every covering page is present (does not fail on single missing page).
    pub fn copy_into(&self, phys: u32, out: &mut [u8]) -> bool {
        let len = out.len();
        if len == 0 {
            return true;
        }
        let mut done = 0usize;
        let mut cur = phys;
        while done < len {
            let page_addr = cur & !(PAGE_SIZE as u32 - 1);
            let off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
            let take = (PAGE_SIZE - off).min(len - done);
            let Some(page) = self.find_page(page_addr) else { return false };
            out[done..done + take].copy_from_slice(&page[off..off + take]);
            done += take;
            cur = cur.wrapping_add(take as u32);
        }
        true
    }
}

const FOUND_PAGES: usize = 16;

/// The pages the last reads of a frame lay in, by page number: a game calls
/// thousands of short lists a frame, and going from one to the next and back
/// looks the same few pages up again, each time in four tables that are
/// rarely in the cache.
pub struct FoundPages {
    pages: [FoundPage; FOUND_PAGES],
    /// Reads whose page wasn't here.
    pub looked_up: u32,
}

#[derive(Clone, Copy)]
struct FoundPage {
    address: u32,
    version: u32,
    index: u32,
}

impl FoundPages {
    pub const fn new() -> Self {
        // No page has this address.
        FoundPages { pages: [FoundPage { address: u32::MAX, version: 0, index: 0 }; FOUND_PAGES], looked_up: 0 }
    }
}

impl Default for FoundPages {
    fn default() -> Self {
        Self::new()
    }
}

/// Which textures are worth another look within a frame.
///
/// A game can add glyphs to a font texture between two draws, but nothing says
/// which texture it wrote: most games drop the GE's texture cache before every draw
/// and write none. Copying all of them again would cost more than the first
/// copies, so each texture found unchanged is left alone for twice as many
/// uses as before, and one found changed is looked at whenever it may have
/// changed again.
struct TextureChecks {
    /// By a hash of the address.
    textures: [TextureCheck; CHECKED_TEXTURES],
    /// Bytes looked at again in this frame.
    bytes: usize,
}

#[derive(Clone, Copy)]
struct TextureCheck {
    address: u32,
    /// Uses to leave out after an unchanged look, and those still left.
    wait: u16,
    left: u16,
}

impl TextureChecks {
    const fn new() -> Self {
        Self { textures: [TextureCheck { address: 0, wait: 0, left: 0 }; CHECKED_TEXTURES], bytes: 0 }
    }

    fn start_frame(&mut self) {
        self.bytes = 0;
    }

    fn texture(&mut self, address: u32) -> &mut TextureCheck {
        let slot = (address.wrapping_mul(0x9E37_79B9) >> 16) as usize & (CHECKED_TEXTURES - 1);
        let texture = &mut self.textures[slot];
        if texture.address != address {
            *texture = TextureCheck { address, wait: 0, left: 0 };
        }
        texture
    }

    /// Whether to look at a texture of `bytes` that may have changed.
    fn is_due(&mut self, address: u32, bytes: usize) -> bool {
        if self.bytes + bytes > MAX_RECHECKED_BYTES {
            return false;
        }
        let texture = self.texture(address);
        if texture.left > 0 {
            texture.left -= 1;
            return false;
        }
        self.bytes += bytes;
        true
    }

    fn note(&mut self, address: u32, changed: bool) {
        let texture = self.texture(address);
        texture.wait = if changed { 0 } else { (2 * texture.wait).clamp(1, MAX_CHECK_WAIT) };
        texture.left = texture.wait;
    }
}

/// Complete, immutable frame payload handed from capture thread to display thread.
pub struct SealedFrame {
    pub frame_number: u32,
    pub display_address: u32,
    /// The shown buffer's row in pixels and pixel format, as the game gave
    /// them to sceDisplaySetFrameBuf.
    pub display_stride: u32,
    pub display_format: u32,
    pub disposition: FrameDisposition,
    /// Why the frame isn't rendered: `fallback_reasons::Reason` bits, 0 if it is.
    pub rejected: u32,
    pub session_reset: bool,
    pub needs_state_sync: bool,
    pub steps: [GeStep; MAX_STEPS],
    pub step_count: u32,
    pub sync_list: [u32; MAX_SYNC_WORDS],
    pub sync_words: u32,
    pub sync_clut: [u32; MAX_SYNC_CLUT_WORDS],
    pub sync_clut_words: u32,
    pub draw_count: u32,
    pub command_count: u32,
    pub first_draw_fb: u32,
    /// Where it draws, color and depth (`drawn_pages`).
    pub drawn: VramPages,
    pub snapshot: PageSnapshot,
}

impl SealedFrame {
    pub const fn new() -> Self {
        Self {
            frame_number: 0,
            display_address: 0,
            display_stride: 512,
            display_format: 3,
            disposition: FrameDisposition::Fallback,
            rejected: 0,
            session_reset: false,
            needs_state_sync: false,
            steps: [GeStep::EMPTY; MAX_STEPS],
            step_count: 0,
            sync_list: [0; MAX_SYNC_WORDS],
            sync_words: 0,
            sync_clut: [0; MAX_SYNC_CLUT_WORDS],
            sync_clut_words: 0,
            draw_count: 0,
            command_count: 0,
            first_draw_fb: 0,
            drawn: VramPages::new(),
            snapshot: PageSnapshot::new(),
        }
    }

    pub fn clear(&mut self) {
        self.frame_number = 0;
        self.display_address = 0;
        self.disposition = FrameDisposition::Fallback;
        self.rejected = 0;
        self.session_reset = false;
        self.needs_state_sync = false;
        self.step_count = 0;
        self.sync_words = 0;
        self.sync_clut_words = 0;
        self.draw_count = 0;
        self.command_count = 0;
        self.first_draw_fb = 0;
        self.drawn.clear();
        self.snapshot.clear();
    }

    /// Leaves the frame to Sony's picture, for `reason` too.
    pub fn reject(&mut self, reason: Reason) {
        self.rejected |= reason.bit();
        self.disposition = FrameDisposition::Fallback;
    }

    /// Reads bytes for `ge-gxm`'s `GeRead` callback, serving the synthetic state-sync
    /// list and CLUT from `sync_list`/`sync_clut` and everything else from `snapshot`,
    /// as of the last `STEP_MEMORY` (`version`, 0 before the first).
    pub fn read_sync_or_snapshot(&self, version: u32, phys: u32, len: usize, staging: &mut [u8]) -> Option<*const u8> {
        let sync_bytes = (self.sync_words as usize) * 4;
        if phys >= SYNC_LIST_PC && phys.checked_add(len as u32)? <= SYNC_LIST_PC + sync_bytes as u32 {
            let off = (phys - SYNC_LIST_PC) as usize;
            let bytes = self.sync_list.as_ptr().cast::<u8>();
            // Safe: bounds verified against `sync_bytes <= MAX_SYNC_WORDS * 4`.
            return Some(unsafe { bytes.add(off) });
        }
        let clut_bytes = (self.sync_clut_words as usize) * 4;
        if clut_bytes > 0 && phys >= SYNC_CLUT_ADDR && phys.checked_add(len as u32)? <= SYNC_CLUT_ADDR + clut_bytes as u32 {
            let off = (phys - SYNC_CLUT_ADDR) as usize;
            let bytes = self.sync_clut.as_ptr().cast::<u8>();
            // Safe: bounds verified against `clut_bytes <= MAX_SYNC_CLUT_WORDS * 4`.
            return Some(unsafe { bytes.add(off) });
        }
        self.snapshot.read_range(version, phys, len, staging).map(|(p, _)| p)
    }

    /// `read_sync_or_snapshot`, with the pages this frame's reads found last.
    /// `found` must be new for each frame, which must not change any more.
    pub fn read_noting(&self, found: &mut FoundPages, version: u32, phys: u32, len: usize, staging: &mut [u8]) -> Option<*const u8> {
        let page = phys & !(PAGE_SIZE as u32 - 1);
        let off = (phys - page) as usize;
        // The capture's own lists and palettes lie in no page of the snapshot,
        // but a page beside them could be: those go the usual way.
        if len == 0 || off + len > PAGE_SIZE || page >= SYNC_CLUT_ADDR.min(SYNC_LIST_PC) & !(PAGE_SIZE as u32 - 1) {
            return self.read_sync_or_snapshot(version, phys, len, staging);
        }
        let entry = &mut found.pages[(page as usize / PAGE_SIZE) % FOUND_PAGES];
        if entry.address != page || entry.version != version {
            let index = self.snapshot.index_in_version(page, version)?;
            *entry = FoundPage { address: page, version, index: index as u32 };
            found.looked_up += 1;
        }
        Some(self.snapshot.pages[entry.index as usize][off..].as_ptr())
    }

    /// A register as the frame found it, for the log (None: not restored,
    /// the renderer keeps its reset value).
    pub fn register_before(&self, opcode: u8) -> Option<u32> {
        let words = &self.sync_list[..(self.sync_words as usize).min(MAX_SYNC_WORDS)];
        words.iter().find(|&&word| (word >> 24) as u8 == opcode).map(|&word| word & 0x00FF_FFFF)
    }

    pub fn push_step(&mut self, step: GeStep) -> bool {
        let idx = self.step_count as usize;
        if idx >= MAX_STEPS {
            return false;
        }
        self.steps[idx] = step;
        self.step_count += 1;
        true
    }

    pub fn update_stall_or_resume(&mut self, stall: u32) -> bool {
        match self.steps[..self.step_count as usize].last_mut() {
            Some(step) if matches!(step.kind, STEP_START | STEP_RESUME) => {
                step.stall = stall;
                true
            }
            _ => self.push_step(GeStep { kind: STEP_RESUME, pc: 0, stall }),
        }
    }

    /// Lets the version of memory added by an event hold from its first step
    /// on. There were `before` steps when it began, the last with `stall`.
    fn add_memory_step(&mut self, before: usize, stall: u32) -> bool {
        let step = GeStep { kind: STEP_MEMORY, pc: self.snapshot.version as u32, stall: self.snapshot.texture_changed as u32 };
        let count = self.step_count as usize;
        // The event only moved the stall of the step before: that one ends
        // where it did, and another goes on.
        let resume = before.checked_sub(1).map(|last| &mut self.steps[last]).filter(|last| last.stall != stall).map(|last| {
            let resumed = GeStep { kind: STEP_RESUME, pc: 0, stall: last.stall };
            last.stall = stall;
            resumed
        });
        let added = 1 + resume.is_some() as usize;
        if count + added > MAX_STEPS {
            return false;
        }
        self.steps.copy_within(before..count, before + added);
        self.steps[before] = step;
        if let Some(resume) = resume {
            self.steps[before + 1] = resume;
        }
        self.step_count += added as u32;
        true
    }

    pub fn finish_last_step(&mut self) {
        if self.step_count > 0 {
            self.steps[self.step_count as usize - 1].stall = 0;
        }
    }

    /// Collects the physical addresses of all present snapshot pages into
    /// `out`, sorted, each with the first version it holds for in its low bits.
    pub fn sorted_page_addrs(&self, out: &mut [u32; MAX_PAGES]) -> usize {
        let n = self.snapshot.page_count();
        for (index, out) in out[..n].iter_mut().enumerate() {
            *out = self.snapshot.addresses[index] | self.snapshot.since[index] as u32;
        }
        out[..n].sort_unstable();
        n
    }

    /// Computes canonical SHA-256 over the sealed frame's complete input:
    /// display address, ordered steps, state-sync list/CLUT, and sorted snapshot pages.
    pub fn canonical_input_sha256(&self) -> [u8; 32] {
        let mut h = crate::sha256::Sha256::new();
        let _ = self.write_canonical_input(|bytes| {
            h.update(bytes);
            Ok::<_, core::convert::Infallible>(())
        });
        h.finalize()
    }

    /// Stream the exact bytes covered by the raw input digest to a diagnostic sink.
    pub fn write_canonical_input<E>(&self, mut write: impl FnMut(&[u8]) -> Result<(), E>) -> Result<(), E> {
        write(&self.display_address.to_le_bytes())?;
        write(&self.step_count.to_le_bytes())?;
        let sc = (self.step_count as usize).min(MAX_STEPS);
        for step in &self.steps[..sc] {
            write(&step.kind.to_le_bytes())?;
            write(&step.pc.to_le_bytes())?;
            write(&step.stall.to_le_bytes())?;
        }
        let sw = (self.sync_words as usize).min(MAX_SYNC_WORDS);
        write(&(sw as u32).to_le_bytes())?;
        for &w in &self.sync_list[..sw] {
            write(&w.to_le_bytes())?;
        }
        let cw = (self.sync_clut_words as usize).min(MAX_SYNC_CLUT_WORDS);
        write(&(cw as u32).to_le_bytes())?;
        for &w in &self.sync_clut[..cw] {
            write(&w.to_le_bytes())?;
        }
        let mut keys = [0u32; MAX_PAGES];
        let n = self.sorted_page_addrs(&mut keys);
        write(&(n as u32).to_le_bytes())?;
        for &addr in &keys[..n] {
            write(&addr.to_le_bytes())?;
            if let Some(page) = self.snapshot.find_page_in(addr, addr % PAGE_SIZE as u32) {
                write(page)?;
            }
        }
        Ok(())
    }

    /// Walks the sealed frame's display lists in GE execution order and returns
    /// `(trace_sha256, depth_addr, depth_stride)`.
    pub fn canonical_trace_sha256(&self) -> ([u8; 32], u32, u32) {
        struct EvidenceMem<'a> {
            frame: &'a SealedFrame,
            version: u32,
        }
        impl PspMemory for EvidenceMem<'_> {
            fn read_u32(&mut self, addr: u32) -> Option<u32> {
                let mut buf = [0u8; 4];
                let ptr = self.frame.read_sync_or_snapshot(self.version, physical(addr), 4, &mut buf)?;
                let mut b = [0u8; 4];
                unsafe { core::ptr::copy_nonoverlapping(ptr, b.as_mut_ptr(), 4) };
                Some(u32::from_le_bytes(b))
            }
            fn read_u16(&mut self, addr: u32) -> Option<u16> {
                let mut buf = [0u8; 2];
                let ptr = self.frame.read_sync_or_snapshot(self.version, physical(addr), 2, &mut buf)?;
                let mut b = [0u8; 2];
                unsafe { core::ptr::copy_nonoverlapping(ptr, b.as_mut_ptr(), 2) };
                Some(u16::from_le_bytes(b))
            }
            fn read_u8(&mut self, addr: u32) -> Option<u8> {
                let mut buf = [0u8; 1];
                let ptr = self.frame.read_sync_or_snapshot(self.version, physical(addr), 1, &mut buf)?;
                Some(unsafe { *ptr })
            }
            fn read_words(&mut self, addr: u32, out: &mut [u32]) -> Option<()> {
                let bytes = out.len().checked_mul(4)?;
                let mut done = 0usize;
                let mut cur = physical(addr);
                while done < bytes {
                    let page_off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
                    let take = (PAGE_SIZE - page_off).min(bytes - done);
                    let mut tmp = [0u8; PAGE_SIZE];
                    let ptr = self.frame.read_sync_or_snapshot(self.version, cur, take, &mut tmp[..take])?;
                    unsafe { core::ptr::copy_nonoverlapping(ptr, out.as_mut_ptr().cast::<u8>().add(done), take) };
                    done += take;
                    cur = cur.wrapping_add(take as u32);
                }
                Some(())
            }
        }
        struct HashVisitor {
            h: crate::sha256::Sha256,
            zbp: u32,
            zbw: u32,
        }
        impl CommandVisitor for HashVisitor {
            fn wants(&self, _opcode: u8) -> bool {
                true
            }
            fn visit<M: PspMemory>(&mut self, command: Command, _ge: &GeState, _memory: &mut M) {
                self.h.update(&command.0.to_le_bytes());
                let opcode = (command.0 >> 24) as u8;
                let data = command.0 & 0x00FF_FFFF;
                if opcode == op::DEPTH_BUFFER_POINTER {
                    self.zbp = data & 0x001F_FFF0;
                } else if opcode == op::DEPTH_BUFFER_WIDTH {
                    self.zbw = data;
                }
            }
        }
        let mut mem = EvidenceMem { frame: self, version: 0 };
        let mut ge = GeState::new();
        let mut vis = HashVisitor { h: crate::sha256::Sha256::new(), zbp: 0, zbw: 0 };
        let mut active: Option<DisplayList> = None;
        let mut saved = ContextTable::new();
        let mut commands = 0u32;
        let sw = (self.sync_words as usize).min(MAX_SYNC_WORDS);
        if sw > 0 {
            vis.h.update(&0u32.to_le_bytes());
            vis.h.update(&SYNC_LIST_PC.to_le_bytes());
            vis.h.update(&0u32.to_le_bytes());
            let mut list = DisplayList::new(0, SYNC_LIST_PC, 0);
            let _ = walk(&mut list, &mut ge, &mut mem, &mut vis, MAX_COMMANDS_PER_WALK, &mut commands);
        }
        let sc = (self.step_count as usize).min(MAX_STEPS);
        for (idx, step) in self.steps[..sc].iter().enumerate() {
            vis.h.update(&(idx as u32).to_le_bytes());
            vis.h.update(&step.kind.to_le_bytes());
            vis.h.update(&step.pc.to_le_bytes());
            vis.h.update(&step.stall.to_le_bytes());
            if step.kind == STEP_MEMORY {
                mem.version = step.pc;
            } else if step.kind == STEP_SAVE {
                saved.save(step.pc, &ge);
            } else if step.kind == STEP_RESTORE {
                saved.restore(step.pc, &mut ge);
            } else if step.kind == STEP_START && step.pc != 0 {
                let mut list = DisplayList::new(idx as i32, step.pc, step.stall);
                let res = walk(&mut list, &mut ge, &mut mem, &mut vis, MAX_COMMANDS_PER_WALK, &mut commands);
                active = if step.stall != 0 && matches!(res, WalkResult::Stalled) { Some(list) } else { None };
            } else if step.kind == STEP_RESUME {
                if let Some(ref mut list) = active {
                    list.set_stall(step.stall);
                    let res = walk(list, &mut ge, &mut mem, &mut vis, MAX_COMMANDS_PER_WALK, &mut commands);
                    if step.stall == 0 || !matches!(res, WalkResult::Stalled) {
                        active = None;
                    }
                }
            }
        }
        let depth_addr = VRAM_START | (vis.zbp & 0x001F_FFF0);
        let depth_stride = vis.zbw & 0x07FC;
        (vis.h.finalize(), depth_addr, depth_stride)
    }

    /// Diagnostic digest of the memory ranges inferred by the capture walker.
    /// This can separate unrelated page bytes (e.g. adjacent EBOOT `.bss`) in
    /// controlled workloads. It does not record the renderer's actual reads or
    /// state carried between frames; require the full snapshot for replay parity.
    pub fn canonical_render_input_sha256(&self) -> [u8; 32] {
        struct EvidenceMem<'a> {
            frame: &'a SealedFrame,
            version: u32,
        }
        impl PspMemory for EvidenceMem<'_> {
            fn read_u32(&mut self, addr: u32) -> Option<u32> {
                let mut buf = [0u8; 4];
                let ptr = self.frame.read_sync_or_snapshot(self.version, physical(addr), 4, &mut buf)?;
                let mut b = [0u8; 4];
                unsafe { core::ptr::copy_nonoverlapping(ptr, b.as_mut_ptr(), 4) };
                Some(u32::from_le_bytes(b))
            }
            fn read_u16(&mut self, addr: u32) -> Option<u16> {
                let mut buf = [0u8; 2];
                let ptr = self.frame.read_sync_or_snapshot(self.version, physical(addr), 2, &mut buf)?;
                let mut b = [0u8; 2];
                unsafe { core::ptr::copy_nonoverlapping(ptr, b.as_mut_ptr(), 2) };
                Some(u16::from_le_bytes(b))
            }
            fn read_u8(&mut self, addr: u32) -> Option<u8> {
                let mut buf = [0u8; 1];
                let ptr = self.frame.read_sync_or_snapshot(self.version, physical(addr), 1, &mut buf)?;
                Some(unsafe { *ptr })
            }
            fn read_words(&mut self, addr: u32, out: &mut [u32]) -> Option<()> {
                let bytes = out.len().checked_mul(4)?;
                let mut done = 0usize;
                let mut cur = physical(addr);
                while done < bytes {
                    let page_off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
                    let take = (PAGE_SIZE - page_off).min(bytes - done);
                    let mut tmp = [0u8; PAGE_SIZE];
                    let ptr = self.frame.read_sync_or_snapshot(self.version, cur, take, &mut tmp[..take])?;
                    unsafe { core::ptr::copy_nonoverlapping(ptr, out.as_mut_ptr().cast::<u8>().add(done), take) };
                    done += take;
                    cur = cur.wrapping_add(take as u32);
                }
                Some(())
            }
        }
        struct RenderVisitor<'a> {
            frame: &'a SealedFrame,
            h: crate::sha256::Sha256,
            tex_seen: [(u32, u32); 16],
            tex_seen_len: usize,
            version: u32,
        }
        impl RenderVisitor<'_> {
            fn hash_range(&mut self, tag: u8, addr: u32, bytes: u32) {
                self.h.update(&[tag]);
                let start = normalize_phys(addr);
                self.h.update(&start.to_le_bytes());
                self.h.update(&bytes.to_le_bytes());
                if bytes == 0 || !is_readable_phys(start) {
                    self.h.update(&[0u8]);
                    return;
                }
                let mut done = 0u32;
                let mut cur = start;
                let mut tmp = [0u8; PAGE_SIZE];
                while done < bytes {
                    let page_off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
                    let take = (PAGE_SIZE - page_off).min((bytes - done) as usize);
                    if let Some(ptr) = self.frame.read_sync_or_snapshot(self.version, cur, take, &mut tmp[..take]) {
                        self.h.update(&[1u8]);
                        let slice = unsafe { core::slice::from_raw_parts(ptr, take) };
                        self.h.update(slice);
                    } else {
                        self.h.update(&[0u8]);
                    }
                    done += take as u32;
                    cur = cur.wrapping_add(take as u32);
                }
            }
            fn hash_draw<M: PspMemory>(&mut self, ge: &GeState, count: u32, memory: &mut M) {
                if count > 0 {
                    let fmt = ge.vertex_format();
                    let v_size = ge.vertex_layout().size;
                    match fmt.index_format() {
                        IndexFormat::None => {
                            if let Some(bytes) = count.checked_mul(v_size) {
                                self.hash_range(b'V', ge.vertex_address, bytes.min(1024 * 1024));
                            }
                        }
                        index_fmt => {
                            let elem_bytes = match index_fmt {
                                IndexFormat::U8 => 1u32,
                                IndexFormat::U16 => 2u32,
                                IndexFormat::U32 => 4u32,
                                IndexFormat::None => 0,
                            };
                            if let Some(idx_bytes) = count.checked_mul(elem_bytes) {
                                self.hash_range(b'I', ge.index_address, idx_bytes);
                            }
                            if v_size > 0 {
                                for i in 0..count {
                                    let idx = match index_fmt {
                                        IndexFormat::U8 => memory.read_u8(ge.index_address.wrapping_add(i)).map(u32::from),
                                        IndexFormat::U16 => memory.read_u16(ge.index_address.wrapping_add(i * 2)).map(u32::from),
                                        IndexFormat::U32 => memory.read_u32(ge.index_address.wrapping_add(i * 4)),
                                        IndexFormat::None => Some(i),
                                    };
                                    if let Some(v) = idx {
                                        if let Some(off) = v.checked_mul(v_size) {
                                            self.hash_range(b'v', ge.vertex_address.wrapping_add(off), v_size);
                                        }
                                    } else {
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                if ge.is_texture_enabled() {
                    let base = texture::describe_current_texture(ge);
                    let max_level = ((ge.register(op::TEXTURE_MODE) >> 16) & 7).min(7);
                    for level in 0..=max_level {
                        let addr_lo = ge.register(op::TEXTURE_ADDRESS_0 + level as u8);
                        let addr_hi = ge.register(op::TEXTURE_BUFFER_WIDTH_0 + level as u8);
                        let size_reg = ge.register(op::TEXTURE_SIZE_0 + level as u8);
                        let addr = physical((addr_lo & 0x00FF_FFF0) | ((addr_hi & 0x000F_0000) << 8));
                        if addr != 0 {
                            let desc = TextureDescriptor {
                                address: addr,
                                buffer_width: addr_hi & 0x07FF,
                                width: 1 << (size_reg & 0xF).min(9),
                                height: 1 << ((size_reg >> 8) & 0xF).min(9),
                                ..base
                            };
                            let bytes = texture_bytes_for_level(&desc).min(1024 * 1024).min(memory_after(addr));
                            let key = (addr, bytes);
                            let seen = self.tex_seen[..self.tex_seen_len].contains(&key);
                            if !seen {
                                self.hash_range(b'T', addr, bytes);
                                if self.tex_seen_len < self.tex_seen.len() {
                                    self.tex_seen[self.tex_seen_len] = key;
                                    self.tex_seen_len += 1;
                                }
                            }
                        }
                        if level == 0 && max_level == 0 {
                            break;
                        }
                    }
                }
            }
            fn hash_clut(&mut self, ge: &GeState, data: u32) {
                let blocks = if data & 127 == 64 { 64 } else { data & 63 };
                if blocks == 0 {
                    return;
                }
                self.tex_seen_len = 0;
                self.hash_range(b'C', ge.clut_address(), blocks * 32);
            }
            fn hash_transfer(&mut self, ge: &GeState, data: u32) {
                self.tex_seen_len = 0;
                let bpp = if data & 1 != 0 { 4u32 } else { 2u32 };
                let sw = ge.register(op::TRANSFER_SOURCE_WIDTH);
                let mut sbase = (ge.register(op::TRANSFER_SOURCE) & 0xFF_FFF0) | ((sw & 0xFF_0000) << 8);
                if sbase & 0x0480_0000 == 0x0480_0000 {
                    sbase &= !0x0080_0000;
                }
                let sstride = match sw & 0x7F8 {
                    s if s > 0x400 => 0,
                    s => s,
                };
                let spos = ge.register(op::TRANSFER_SOURCE_POSITION);
                let (sx, sy) = (spos & 0x3FF, (spos >> 10) & 0x3FF);
                let size = ge.register(op::TRANSFER_SIZE);
                let width_bytes = ((size & 0x3FF) + 1) * bpp;
                let height = ((size >> 10) & 0x3FF) + 1;
                let srow_bytes = sstride * bpp;
                let start = sbase.wrapping_add((sy * sstride + sx) * bpp);
                if width_bytes.saturating_mul(height) <= 1024 * 1024 {
                    for row in 0..height {
                        self.hash_range(b'X', start.wrapping_add(row.saturating_mul(srow_bytes)), width_bytes);
                    }
                }
            }
        }
        impl CommandVisitor for RenderVisitor<'_> {
            fn wants(&self, _opcode: u8) -> bool {
                true
            }
            fn visit<M: PspMemory>(&mut self, command: Command, ge: &GeState, memory: &mut M) {
                self.h.update(&command.0.to_le_bytes());
                match command.opcode() {
                    op::PRIM => self.hash_draw(ge, command.data() & 0xFFFF, memory),
                    op::BEZIER | op::SPLINE => {
                        let u = command.data() & 0xFF;
                        let v = (command.data() >> 8) & 0xFF;
                        self.hash_draw(ge, u.saturating_mul(v), memory);
                    }
                    op::BOUNDING_BOX => {
                        let count = command.data() & 0xFFFF;
                        let v_size = ge.vertex_layout().size;
                        if count > 0 && v_size > 0 {
                            self.hash_range(b'B', ge.vertex_address, count.saturating_mul(v_size).min(1024 * 1024));
                        }
                    }
                    op::CLUT_LOAD => self.hash_clut(ge, command.data()),
                    0xCB => self.tex_seen_len = 0,
                    op::TRANSFER_START => self.hash_transfer(ge, command.data()),
                    _ => {}
                }
            }
        }

        let mut h = crate::sha256::Sha256::new();
        h.update(b"NR-RENDER-INPUT-V1");
        h.update(&self.display_address.to_le_bytes());
        h.update(&self.step_count.to_le_bytes());
        let sc = (self.step_count as usize).min(MAX_STEPS);
        for step in &self.steps[..sc] {
            h.update(&step.kind.to_le_bytes());
            h.update(&step.pc.to_le_bytes());
            h.update(&step.stall.to_le_bytes());
        }
        let sw = (self.sync_words as usize).min(MAX_SYNC_WORDS);
        h.update(&(sw as u32).to_le_bytes());
        for &w in &self.sync_list[..sw] {
            h.update(&w.to_le_bytes());
        }
        let cw = (self.sync_clut_words as usize).min(MAX_SYNC_CLUT_WORDS);
        h.update(&(cw as u32).to_le_bytes());
        for &w in &self.sync_clut[..cw] {
            h.update(&w.to_le_bytes());
        }
        let mut mem = EvidenceMem { frame: self, version: 0 };
        let mut ge = GeState::new();
        let mut vis = RenderVisitor { frame: self, h, tex_seen: [(0, 0); 16], tex_seen_len: 0, version: 0 };
        let mut active: Option<DisplayList> = None;
        let mut saved = ContextTable::new();
        let mut commands = 0u32;
        if sw > 0 {
            let mut list = DisplayList::new(0, SYNC_LIST_PC, 0);
            let _ = walk(&mut list, &mut ge, &mut mem, &mut vis, MAX_COMMANDS_PER_WALK, &mut commands);
        }
        for (idx, step) in self.steps[..sc].iter().enumerate() {
            if step.kind == STEP_MEMORY {
                (mem.version, vis.version) = (step.pc, step.pc);
                vis.tex_seen_len = 0;
            } else if step.kind == STEP_SAVE {
                saved.save(step.pc, &ge);
            } else if step.kind == STEP_RESTORE {
                saved.restore(step.pc, &mut ge);
            } else if step.kind == STEP_START && step.pc != 0 {
                let mut list = DisplayList::new(idx as i32, step.pc, step.stall);
                let res = walk(&mut list, &mut ge, &mut mem, &mut vis, MAX_COMMANDS_PER_WALK, &mut commands);
                active = if step.stall != 0 && matches!(res, WalkResult::Stalled) { Some(list) } else { None };
            } else if step.kind == STEP_RESUME {
                if let Some(ref mut list) = active {
                    list.set_stall(step.stall);
                    let res = walk(list, &mut ge, &mut mem, &mut vis, MAX_COMMANDS_PER_WALK, &mut commands);
                    if step.stall == 0 || !matches!(res, WalkResult::Stalled) {
                        active = None;
                    }
                }
            }
        }
        vis.h.finalize()
    }
}

/// Source of PSP memory pages during capture harvesting.
pub trait HarvestSource {
    /// Copies the 1 KiB pages from physical `page_addr` on into `out`.
    /// Returns how many it could read before the first it couldn't.
    fn read_pages(&mut self, page_addr: u32, out: &mut [[u8; PAGE_SIZE]]) -> usize;

    /// Copies whole 64-byte lines of a page read before. False if they can't
    /// be read right now: they then stay as they were.
    fn read_lines(&mut self, line_addr: u32, out: &mut [u8]) -> bool;

    /// The number of the ring event being handled, counted as the ring's
    /// `write_count` right after the game wrote it.
    fn event_number(&self) -> u32;

    /// The ring's `write_count` now: what the game wrote before these events
    /// is in memory.
    fn events_written(&self) -> u32;

    /// Notes that `[addr, addr + len)` in physical VRAM was requested (for the PSP VRAM copier).
    fn note_vram_read(&mut self, _addr: u32, _len: u32) {}
}

/// Returns whether `(opcode, data)` is accepted by `ge-gxm`'s `check()`.
/// Mirrors `ge-gxm/src/ge.rs` so the state-sync prefix never triggers a fault.
fn sync_register_ok(opcode: u8, data: u32) -> bool {
    let used = match opcode {
        0x17..=0x28 | 0x38 | 0x50 | 0x51 | 0x5e | 0x9b | 0xe7 | 0xea => data & 1,
        0x36 => data & 0x7f7f,
        0x37 | 0xd2 | 0xd8 => data & 3,
        0x53 | 0xde => data & 7,
        0x58 | 0x5d | 0xe9 => data & 0xff,
        0x5f..=0x62 | 0xc0 | 0xc1 => data & 0x303,
        0x4c | 0x4d | 0xd6 | 0xd7 => data & 0xffff,
        0x15 | 0x16 | 0xd4 | 0xd5 | 0xeb | 0xec | 0xee => data & 0x0f_ffff,
        0xa8..=0xaf => data & 0xff_07ff,
        0xb8..=0xbf => data & 0x0f0f,
        0xc2 => data & 0x07_0101,
        0xc3 | 0xe6 => data & 0x0f,
        0xc6 => data & 0x0107,
        0xc7 => data & 0x0101,
        0xc8 => data & 0xff_0003,
        0xc9 => data & 0x01_0107,
        0xd3 => data & 0x0701,
        0xdb | 0xdc => data & 0xff_ff07,
        0xdd => data & 0x07_0707,
        0xdf => data & 0x07ff,
        _ => data & 0xff_ffff,
    };
    match opcode {
        0x12 => used & !0x9d_dfff == 0 && !matches!((used >> 2) & 7, 1..=3),
        0x15 => used == 0,
        0x16 => (used & 1023) < 1024 && (used >> 10) < 1024,
        0x17..=0x28 | 0x38 | 0x50 | 0x51 | 0x9b | 0xe7 => used <= 1,
        0x36 => used & !0x7f7f == 0,
        0x2c..=0x33 | 0x37 | 0x42..=0x4b | 0x54..=0x57 | 0x5b | 0x5c | 0x5e..=0x9a => true,
        0x4c | 0x4d | 0xd6 | 0xd7 => used <= 0xffff,
        0x53 | 0xde => used <= 7,
        0x58 | 0x5d | 0xe9 => used <= 255,
        0x9c..=0x9f | 0xa0..=0xa7 | 0xb0..=0xb5 | 0xb8..=0xc0 | 0xc3 | 0xc5 | 0xc8 | 0xca => true,
        0xa8..=0xaf => used & !0xff_07ff == 0,
        0xc1 => used & !0x303 == 0,
        0xc2 => used & !0x7_0101 == 0,
        0xc6 => (used & 7) <= 7,
        0xc7 => used & !0x101 == 0,
        0xc9 => used & !0x1_0107 == 0,
        0xcd..=0xcf | 0xd0 | 0xd3..=0xd5 | 0xd9 | 0xda | 0xdd | 0xdf..=0xe5 | 0xe8 => true,
        0xd2 | 0xd8 => used <= 3,
        0xdb | 0xdc => used & 0xf8 == 0,
        0xe6 => used <= 15,
        0xeb | 0xec | 0xee => used <= 0x0f_ffff,
        _ => false,
    }
}

/// Returns whether `opcode` is a persistent register (not control flow, matrix upload, or trigger).
fn is_sync_register(opcode: u8) -> bool {
    !matches!(
        opcode,
        0x00..=0x11
            | 0x13..=0x14
            | 0x2a..=0x2b
            | 0x3a..=0x41
            | 0xc4
            | 0xcb
            | 0xcc
            | 0xea
            | 0xed
            | 0xef..=0xff
    )
}

#[inline]
fn cmd(opcode: u8, data: u32) -> u32 {
    ((opcode as u32) << 24) | (data & 0x00FF_FFFF)
}

/// Synthesizes a valid PSP GE command list restoring `state` and optional CLUT into `out`.
pub fn emit_state_sync_list(
    state: &GeState,
    clut_blocks: u32,
    clut_words: &[u32],
    out_list: &mut [u32; MAX_SYNC_WORDS],
    out_clut: &mut [u32; MAX_SYNC_CLUT_WORDS],
) -> (u32, u32) {
    let mut n = 0usize;
    let mut push = |word: u32| {
        if n < MAX_SYNC_WORDS {
            out_list[n] = word;
            n += 1;
        }
    };

    // Restore plain registers (skip control/matrix/trigger opcodes and unsupported values).
    let regs = state.registers();
    for opcode in 0u8..=0xFF {
        if !is_sync_register(opcode) {
            continue;
        }
        let val = regs[opcode as usize] & 0x00FF_FFFF;
        if sync_register_ok(opcode, val) {
            push(cmd(opcode, val));
        }
    }

    // Matrices as 24-bit floats (`f32::to_bits() >> 8`).
    let m = &state.matrices;
    push(cmd(op::BONE_MATRIX_NUMBER, 0));
    for &f in &m.bones {
        push(cmd(op::BONE_MATRIX_DATA, f.to_bits() >> 8));
    }
    push(cmd(op::WORLD_MATRIX_NUMBER, 0));
    for &f in &m.world {
        push(cmd(op::WORLD_MATRIX_DATA, f.to_bits() >> 8));
    }
    push(cmd(op::VIEW_MATRIX_NUMBER, 0));
    for &f in &m.view {
        push(cmd(op::VIEW_MATRIX_DATA, f.to_bits() >> 8));
    }
    push(cmd(op::PROJECTION_MATRIX_NUMBER, 0));
    for &f in &m.projection {
        push(cmd(op::PROJECTION_MATRIX_DATA, f.to_bits() >> 8));
    }
    push(cmd(op::TEXGEN_MATRIX_NUMBER, 0));
    for &f in &m.texgen {
        push(cmd(op::TEXGEN_MATRIX_DATA, f.to_bits() >> 8));
    }

    // Restore vertex/index addresses with offset=0, then restore actual BASE and OFFSET_ADDRESS.
    let vaddr = physical(state.vertex_address);
    let iaddr = physical(state.index_address);
    push(cmd(op::OFFSET_ADDRESS, 0));
    push(cmd(op::BASE, (vaddr >> 8) & 0x0F_0000));
    push(cmd(op::VERTEX_ADDRESS, vaddr & 0x00FF_FFFF));
    push(cmd(op::BASE, (iaddr >> 8) & 0x0F_0000));
    push(cmd(op::INDEX_ADDRESS, iaddr & 0x00FF_FFFF));

    // Optional CLUT reload from synthetic buffer `SYNC_CLUT_ADDR`.
    let mut clut_word_count = 0u32;
    let blocks = clut_blocks.min(64);
    let wanted_words = (blocks as usize) * 8;
    if blocks > 0 && wanted_words <= clut_words.len() && wanted_words <= MAX_SYNC_CLUT_WORDS {
        out_clut[..wanted_words].copy_from_slice(&clut_words[..wanted_words]);
        clut_word_count = wanted_words as u32;
        push(cmd(op::BASE, 0));
        push(cmd(op::OFFSET_ADDRESS, 0));
        push(cmd(op::CLUT_ADDRESS, SYNC_CLUT_ADDR & 0x00FF_FFF0));
        push(cmd(op::CLUT_ADDRESS_UPPER, (SYNC_CLUT_ADDR >> 8) & 0x0F_0000));
        push(cmd(op::CLUT_LOAD, blocks));
        // Restore CBP / CBPH registers after the reload so future state reflects the game.
        push(cmd(op::CLUT_ADDRESS, regs[op::CLUT_ADDRESS as usize]));
        push(cmd(op::CLUT_ADDRESS_UPPER, regs[op::CLUT_ADDRESS_UPPER as usize]));
    }

    push(cmd(op::BASE, regs[op::BASE as usize]));
    push(cmd(op::OFFSET_ADDRESS, state.offset >> 8));
    push(cmd(op::FINISH, 0));
    push(cmd(op::END, 0));
    (n as u32, clut_word_count)
}

/// Normalizes a physical address for RAM/VRAM page harvesting (wrapping VRAM mirrors).
#[inline]
fn normalize_phys(addr: u32) -> u32 {
    let p = physical(addr);
    if (VRAM_START..0x0480_0000).contains(&p) {
        VRAM_START | (p & 0x001F_FFFF)
    } else {
        p
    }
}

fn is_readable_phys(p: u32) -> bool {
    (VRAM_START..VRAM_END).contains(&p)
        || (RAM_START..RAM_END).contains(&p)
        || (0x0001_0000..0x0001_4000).contains(&p)
}

/// [`PspMemory`] adapter backed by a [`PageSnapshot`] populated on demand from a [`HarvestSource`].
struct HarvestMemory<'a, S: HarvestSource> {
    snapshot: &'a mut PageSnapshot,
    source: &'a mut S,
    called: &'a [CalledPatch],
    called_count: usize,
    read_failed: bool,
    /// The same for vertices, textures and transfer sources: the picture may
    /// be wrong, but what the GE's registers are is known.
    data_failed: bool,
    /// The page read last and where it is: most reads go on in it.
    last_page: (u32, usize),
    checks: &'a mut TextureChecks,
    /// Where the list being walked stops. What was read past it wasn't used.
    stall: u32,
    /// Vertices asked for but not held yet, from and to: a model's draws
    /// mostly read on where the one before ended (`hold_waiting`).
    waiting: (u32, u32),
    /// The pages of the frame before the last: games often change between two
    /// places for what they write every frame.
    before: &'a UsedPages,
    /// Hold nothing for draws (`GeCapture::follow_only`).
    follows_only: bool,
}

impl<'a, S: HarvestSource> HarvestMemory<'a, S> {
    /// Makes the snapshot hold the page of `phys`, and its lines `lines` (a
    /// bit each) as the game left them before the event being handled.
    /// Returns where the page is.
    #[inline]
    fn ensure_lines(&mut self, phys: u32, lines: u16) -> Option<usize> {
        let page_addr = normalize_phys(phys) & !(PAGE_SIZE as u32 - 1);
        let index = if self.last_page.0 == page_addr {
            self.last_page.1
        } else {
            match self.snapshot.index_of(page_addr) {
                Some(index) => index,
                None => {
                    if !self.copy_ahead(page_addr, 1) && self.copy_pages(page_addr, 1) == 0 {
                        return None;
                    }
                    self.snapshot.index_of(page_addr)?
                }
            }
        };
        let index = self.refresh_lines(index, page_addr, lines);
        self.last_page = (page_addr, index);
        Some(index)
    }

    /// Copies the pages from `page_addr` on, of which `wanted` are asked for
    /// and not held yet, together with those around them that the draws to come
    /// will probably use. False: that isn't worth it, nothing was copied.
    #[inline(never)]
    fn copy_ahead(&mut self, page_addr: u32, wanted: usize) -> bool {
        let snapshot = &*self.snapshot;
        let Some((first, count)) = self.before.around(page_addr, |address| snapshot.index_of(address).is_some()) else { return false };
        if count < DMA_PAGES || count <= wanted || count > snapshot.texture_room() {
            return false;
        }
        let failed = self.data_failed;
        self.copy_pages(first, count);
        // Only what a draw asks for has to be there.
        self.data_failed = failed;
        self.snapshot.index_of(page_addr).is_some()
    }

    /// Copies `count` pages that aren't held yet. Returns how many worked:
    /// fewer if one can't be read or no room is left.
    fn copy_pages(&mut self, page_addr: u32, count: usize) -> usize {
        let readable = (0..count).take_while(|&page| is_readable_phys(page_addr + (page * PAGE_SIZE) as u32)).count();
        if readable > 0 && (VRAM_START..VRAM_END).contains(&page_addr) {
            self.source.note_vram_read(page_addr, (readable * PAGE_SIZE) as u32);
        }
        let written = self.source.events_written();
        let room = self.snapshot.room(readable);
        let fit = room.len();
        let copied = if fit == 0 { 0 } else { self.source.read_pages(page_addr, room) };
        self.data_failed |= readable < count || copied < fit;
        if copied > 0 {
            let first = self.snapshot.add_keys(page_addr, copied);
            self.snapshot.written[first..first + copied].fill(written);
            self.snapshot.fresh_lines[first..first + copied].fill(u16::MAX);
            for page in 0..if self.called_count > 0 { copied } else { 0 } {
                keep_called_lists(self.called(), page_addr + (page * PAGE_SIZE) as u32, &mut self.snapshot.pages[first + page]);
            }
        }
        copied
    }

    /// Reads words of a page that couldn't be held. Without room for it the
    /// frame is lost, but not what its commands do to the GE's registers,
    /// which the frames after it need.
    fn read_through(&mut self, phys: u32, out: &mut [u8]) -> Option<()> {
        let phys = normalize_phys(phys);
        if !self.snapshot.overflowed() || !is_readable_phys(phys) || !self.source.read_lines(phys, out) {
            self.read_failed = true;
            return None;
        }
        keep_called_lists(self.called(), phys, out);
        Some(())
    }

    /// Copies lines of a held page again if the game may have written them
    /// since: the event handled now came after the copy. Returns where the
    /// page is now.
    #[inline]
    fn refresh_lines(&mut self, mut index: usize, page_addr: u32, lines: u16) -> usize {
        let current = self.is_current(index);
        let mut lines = lines;
        if !current && !self.snapshot.is_used(index) {
            // Copied ahead, but for an event before this one: all of it anew.
            self.snapshot.first_events[index] = self.snapshot.event;
            lines = u16::MAX;
        }
        let mut stale = if current { lines & !self.snapshot.fresh_lines[index] } else { lines };
        if stale == 0 {
            return index;
        }
        let written = self.source.events_written();
        let mut fresh = if current { self.snapshot.fresh_lines[index] } else { 0 };
        while stale != 0 {
            let first = stale.trailing_zeros() as usize;
            let run = (stale >> first).trailing_ones() as usize;
            let bits = ((1u32 << run) - 1) << first;
            stale &= !(bits as u16);
            let (from, to) = (first * LINE_SIZE, (first + run) * LINE_SIZE);
            let mut copy = [0u8; PAGE_SIZE];
            if self.source.read_lines(page_addr + from as u32, &mut copy[..to - from]) {
                keep_called_lists(self.called(), page_addr + from as u32, &mut copy[..to - from]);
                index = self.snapshot.store(index, from, &copy[..to - from], fresh);
                fresh |= bits as u16;
            }
        }
        if fresh != 0 {
            if !current {
                self.snapshot.written[index] = written;
            }
            self.snapshot.fresh_lines[index] = fresh;
        }
        index
    }

    /// Whether what the page's `fresh_lines` hold is new enough for this event.
    #[inline]
    fn is_current(&self, index: usize) -> bool {
        self.source.event_number().wrapping_sub(self.snapshot.written[index]) as i32 <= 0
    }

    fn fresh_lines(&self, index: usize) -> u16 {
        if self.is_current(index) { self.snapshot.fresh_lines[index] } else { 0 }
    }

    fn called(&self) -> &'a [CalledPatch] {
        &self.called[..self.called_count]
    }

    /// Copies the texture at `start`, held in `slot`, again if it is due
    /// (`TextureChecks`).
    fn recheck_texture(&mut self, slot: usize, start: u32, bytes: u32) {
        let first = start & !(PAGE_SIZE as u32 - 1);
        let pages = ((start - first + bytes) as usize).div_ceil(PAGE_SIZE);
        if !self.checks.is_due(start, pages * PAGE_SIZE) {
            return;
        }
        self.snapshot.held_written[slot] = self.source.events_written();
        let mut changed = false;
        let mut done = 0;
        while done < pages {
            let written = self.source.events_written();
            // The end of the pages is free to copy to. Each of them may need a
            // new version, at the start of what is free.
            let free = MAX_PAGES - self.snapshot.count as usize;
            let here = (free / 2).min(pages - done);
            let (address, staged) = (first + (done * PAGE_SIZE) as u32, MAX_PAGES - here);
            let copied = if here == 0 { 0 } else { self.source.read_pages(address, &mut self.snapshot.pages[staged..]) };
            if copied == 0 {
                break;
            }
            for page in 0..copied {
                let address = address + (page * PAGE_SIZE) as u32;
                let Some(index) = self.snapshot.index_of(address) else { continue };
                keep_called_lists(self.called(), address, &mut self.snapshot.pages[staged + page]);
                // Only the texture's bytes: the page's others may be of a
                // list or vertices, which are copied when they are read.
                let from = start.saturating_sub(address) as usize & !3;
                let fresh = self.fresh_lines(index);
                let to = PAGE_SIZE.min((start + bytes - address) as usize);
                let mut index = index;
                if self.snapshot.pages[index][from..to] != self.snapshot.pages[staged + page][from..to] {
                    let new = self.snapshot.pages[staged + page];
                    index = self.snapshot.store(index, from, &new[from..to], fresh);
                    changed = true;
                }
                if to - from == PAGE_SIZE {
                    self.snapshot.written[index] = written;
                    self.snapshot.fresh_lines[index] = u16::MAX;
                }
            }
            done += copied;
        }
        self.checks.note(start, changed);
        self.last_page = (EMPTY_KEY, 0);
    }

    /// Holds what `hold_fresh` was asked for, as it is now.
    #[inline(never)]
    fn hold_waiting(&mut self) {
        let (start, end) = core::mem::take(&mut self.waiting);
        let mut at = start & !(LINE_SIZE as u32 - 1);
        while at < end {
            let page = at & !(PAGE_SIZE as u32 - 1);
            let (from, to) = ((at - page) as usize / LINE_SIZE, ((end - page) as usize).div_ceil(LINE_SIZE).min(PAGE_SIZE / LINE_SIZE));
            let lines = (((1u32 << to) - 1) & !((1u32 << from) - 1)) as u16;
            // The pages not held yet, side by side: a large copy is faster.
            let pages = ((end - page) as usize).div_ceil(PAGE_SIZE);
            let first = normalize_phys(page);
            if pages > 1 && self.snapshot.index_of(first).is_none() && !self.copy_ahead(first, pages) {
                let is_missing = |index: &usize| {
                    let address = page.saturating_add((index * PAGE_SIZE) as u32);
                    normalize_phys(address) == first + (index * PAGE_SIZE) as u32 && self.snapshot.index_of(normalize_phys(address)).is_none()
                };
                let missing = 1 + (1..pages).take_while(is_missing).count();
                if self.copy_pages(first, missing) < missing {
                    return;
                }
                let held = self.snapshot.count as usize - missing;
                for index in 0..missing {
                    let end = (end - page) as usize - index * PAGE_SIZE;
                    self.snapshot.note_used(held + index, start.saturating_sub(page + (index * PAGE_SIZE) as u32) as usize, end.min(PAGE_SIZE));
                }
                at = page.saturating_add((missing * PAGE_SIZE) as u32);
                continue;
            }
            let Some(index) = self.ensure_lines(page, lines) else { return };
            let from = start.saturating_sub(page) as usize % PAGE_SIZE;
            self.snapshot.note_used(index, from, PAGE_SIZE.min((end - page) as usize));
            at = page.saturating_add(PAGE_SIZE as u32);
        }
    }

    /// The game wrote the called list `patch` where a page is held already.
    fn keep_called_list(&mut self, patch: &CalledPatch) {
        for (i, word) in patch.words.iter().enumerate() {
            let address = patch.address.wrapping_add(4 * i as u32);
            if let Some(index) = self.snapshot.index_of(address) {
                let fresh = self.fresh_lines(index);
                self.snapshot.store(index, address as usize % PAGE_SIZE, &word.to_le_bytes(), fresh);
            }
        }
    }

    /// Pages held already stay as they are: textures are too big to copy
    /// again for every draw. The others are copied side by side, since one
    /// large copy out of PSP memory is several times faster than many small.
    fn hold_pages(&mut self, address: u32, bytes: u32) {
        let start = normalize_phys(address);
        let Some(last) = start.checked_add(bytes.max(1) - 1) else { return };
        let slot = PageSnapshot::held_slot(start);
        if self.snapshot.held[slot] == (start, bytes) {
            return;
        }
        let first = start & !(PAGE_SIZE as u32 - 1);
        let pages = ((last - first) as usize / PAGE_SIZE) + 1;
        // Past the end of VRAM comes its start again.
        let address_of = |page: usize| normalize_phys(first + (page * PAGE_SIZE) as u32);
        let mut whole = true;
        let mut page = 0;
        while page < pages {
            if self.snapshot.index_of(address_of(page)).is_some() {
                page += 1;
                continue;
            }
            let from = address_of(page);
            if self.copy_ahead(from, pages - page) {
                continue;
            }
            let missing = (page..pages)
                .take_while(|&at| address_of(at) == from + ((at - page) * PAGE_SIZE) as u32 && self.snapshot.index_of(address_of(at)).is_none())
                .count();
            // Video memory can't be read later: the GE draws into it.
            let wanted = if from < RAM_START { missing } else { missing.min(self.snapshot.texture_room()) };
            let copied = self.copy_pages(from, wanted);
            if wanted < missing || self.snapshot.overflowed() {
                return;
            }
            whole &= copied == missing;
            // Past the one that couldn't be read.
            page += copied + (copied < missing) as usize;
        }
        if whole {
            self.snapshot.held[slot] = (start, bytes);
        }
    }

    /// Video memory is copied by the PSP side for as long as it is asked for:
    /// a frame that holds nothing asks for the ones after it.
    #[inline(never)]
    fn note_vram(&mut self, address: u32, bytes: u32) {
        let start = normalize_phys(address);
        let slot = PageSnapshot::held_slot(start);
        if bytes == 0 || !(VRAM_START..VRAM_END).contains(&start) || self.snapshot.held[slot] == (start, bytes) {
            return;
        }
        self.snapshot.held[slot] = (start, bytes);
        self.source.note_vram_read(start, bytes.min(VRAM_END - start));
    }

    /// `hold`; `after_flush`: a range held before is looked at again only if
    /// the texture cache was flushed since.
    fn hold_range(&mut self, address: u32, bytes: u32, after_flush: bool) {
        if self.follows_only {
            return self.note_vram(address, bytes);
        }
        // How old the copies of its pages are tells what to look at again.
        self.hold_waiting();
        let start = normalize_phys(address);
        let slot = PageSnapshot::held_slot(start);
        let flushes = self.snapshot.flushes;
        let before = self.snapshot.held[slot] == (start, bytes);
        if !before {
            self.hold_pages(address, bytes);
        }
        // Video memory is what the GE draws and copies into, and ge-gxm does
        // that itself.
        if start < RAM_START || start.checked_add(bytes).is_none_or(|end| end > RAM_END) {
            return;
        }
        if before && (!after_flush || self.snapshot.held_flushes[slot] != flushes) {
            // The game wrote an event since, and maybe these bytes before it.
            if self.source.event_number().wrapping_sub(self.snapshot.held_written[slot]) as i32 > 0 {
                self.recheck_texture(slot, start, bytes);
            }
        }
        self.snapshot.held_flushes[slot] = flushes;
        if before {
            return;
        }
        let first = start & !(PAGE_SIZE as u32 - 1);
        let newest = self.source.events_written();
        let mut age = 0;
        for page in (first..start + bytes).step_by(PAGE_SIZE) {
            let Some(index) = self.snapshot.index_of(page) else { continue };
            // One copied ahead may be older than this event.
            let index = if self.snapshot.is_used(index) { index } else { self.refresh_lines(index, page, u16::MAX) };
            // Pages of it may be older, held for something else.
            age = age.max(newest.wrapping_sub(self.snapshot.written[index]));
            let from = start.saturating_sub(page) as usize;
            self.snapshot.note_used(index, from, PAGE_SIZE.min((start + bytes - page) as usize));
            self.snapshot.textured[index] = true;
        }
        self.snapshot.held_written[slot] = newest.wrapping_sub(age);
    }
}

/// Puts the words the plugin sent for lists on the game's stack over what was
/// just copied from `start` on.
fn keep_called_lists(called: &[CalledPatch], start: u32, bytes: &mut [u8]) {
    for patch in called {
        for (i, word) in patch.words.iter().enumerate() {
            let at = patch.address.wrapping_add(4 * i as u32).wrapping_sub(start) as usize;
            if at < bytes.len() {
                bytes[at..at + 4].copy_from_slice(&word.to_le_bytes());
            }
        }
    }
}

impl<S: HarvestSource> PspMemory for HarvestMemory<'_, S> {
    fn read_u32(&mut self, address: u32) -> Option<u32> {
        let p = normalize_phys(address);
        if p & 3 != 0 {
            return None;
        }
        let off = p as usize % PAGE_SIZE;
        let Some(index) = self.ensure_lines(p, 1 << (off / LINE_SIZE)) else {
            let mut word = [0; 4];
            return self.read_through(p, &mut word).map(|()| u32::from_le_bytes(word));
        };
        self.snapshot.note_used(index, off, off + 4);
        let page = &self.snapshot.pages[index];
        Some(u32::from_le_bytes([page[off], page[off + 1], page[off + 2], page[off + 3]]))
    }

    fn hold(&mut self, address: u32, bytes: u32) {
        self.hold_range(address, bytes, false);
    }

    fn hold_texture(&mut self, address: u32, bytes: u32) {
        self.hold_range(address, bytes, true);
    }

    fn flush_textures(&mut self) {
        self.snapshot.flushes = self.snapshot.flushes.wrapping_add(1);
    }

    #[inline]
    fn hold_fresh(&mut self, address: u32, bytes: u32) {
        if self.follows_only {
            return self.note_vram(address, bytes);
        }
        let start = normalize_phys(address);
        let Some(end) = start.checked_add(bytes) else { return };
        // Within one event it makes no difference when they are copied. A
        // range that runs out of memory stays apart from what can be read.
        // A small gap is held along: a model's strips that are out of sight
        // are left out of the list, and looking again costs more.
        let (from, to) = self.waiting;
        if to != 0 && start >= from && start <= to.saturating_add(MAX_VERTEX_GAP) && is_readable_phys(end.wrapping_sub(1)) {
            self.waiting.1 = to.max(end);
            return;
        }
        self.hold_waiting();
        self.waiting = (start, end);
    }

    fn read_words(&mut self, address: u32, out: &mut [u32]) -> Option<()> {
        let p = normalize_phys(address);
        if p & 3 != 0 {
            return None;
        }
        let mut done = 0;
        while done < out.len() {
            let at = p.wrapping_add(4 * done as u32);
            let off = at as usize % PAGE_SIZE;
            let bytes = (LINE_SIZE - off % LINE_SIZE).min(4 * (out.len() - done));
            let Some(index) = self.ensure_lines(at, 1 << (off / LINE_SIZE)) else {
                let mut line = [0; LINE_SIZE];
                self.read_through(at, &mut line[..bytes])?;
                for (word, from) in out[done..].iter_mut().zip(line[..bytes].chunks_exact(4)) {
                    *word = u32::from_le_bytes([from[0], from[1], from[2], from[3]]);
                }
                done += bytes / 4;
                continue;
            };
            // A list's line is read whole; its words from the stall address
            // on come later.
            let used = if self.stall >= p { bytes.min(self.stall.saturating_sub(at) as usize) } else { bytes };
            self.snapshot.note_used(index, off, off + used);
            for (word, from) in out[done..].iter_mut().zip(self.snapshot.pages[index][off..off + bytes].chunks_exact(4)) {
                *word = u32::from_le_bytes([from[0], from[1], from[2], from[3]]);
            }
            done += bytes / 4;
        }
        Some(())
    }
}

/// How much PSP memory there is from here on. VRAM goes on at its start.
fn memory_after(address: u32) -> u32 {
    if (RAM_START..RAM_END).contains(&address) { RAM_END - address } else { u32::MAX }
}

/// The bytes ge-gxm reads for one level of a texture: as many as its rows
/// span, `texture_stride` and `source_extent` in its `src/ge.rs`. A texture
/// wider than its buffer runs on past the buffer's last row.
fn texture_bytes_for_level(desc: &TextureDescriptor) -> u32 {
    let mut desc = *desc;
    let Some(bits) = texture::bits_per_pixel(desc.format) else { return 0 };
    if texture::is_dxt_format(desc.format) {
        return texture::data_size(&desc).unwrap_or(0);
    }
    // Rows are whole 16-byte chunks, one at least.
    let chunk = 128 / bits;
    desc.buffer_width = (desc.buffer_width & !(chunk - 1)).max(chunk);
    let size = texture::data_size(&desc).unwrap_or(0);
    let (width, height) = (desc.width as u32, desc.height as u32);
    if desc.buffer_width >= width || height == 0 {
        return size;
    }
    if desc.swizzled == 0 {
        return size + ((width - desc.buffer_width) * bits).div_ceil(8);
    }
    // Blocks of 16 bytes by 8 rows: the next 16 bytes of a row are 128 on.
    let last = height - 1;
    let start = last / 8 * (desc.buffer_width * bits / 128) * 128 + last % 8 * 16;
    let row = (width * bits).div_ceil(8);
    size.max(start + (row - 1) / 16 * 128 + (row - 1) % 16 + 1)
}

/// Holds a palette or transfer source.
fn touch_range<M: PspMemory>(memory: &mut M, addr: u32, bytes: u32) {
    if bytes != 0 && is_readable_phys(normalize_phys(addr)) {
        memory.hold(addr, bytes);
    }
}

/// Holds every line of vertices or indices, which the game may have written
/// since an earlier read of their page.
fn touch_lines<M: PspMemory>(memory: &mut M, addr: u32, bytes: u32) {
    if bytes != 0 && is_readable_phys(normalize_phys(addr)) {
        memory.hold_fresh(addr, bytes);
    }
}

/// The largest of `count` indices of `bytes` each. None if one can't be read.
fn largest_index<M: PspMemory>(memory: &mut M, address: u32, count: u32, bytes: u32) -> Option<u32> {
    let mut words = [0u32; 64];
    let (mut most, mut done) = (0, 0);
    while done < count {
        let at = address.wrapping_add(done * bytes);
        let skipped = (at & 3) / bytes;
        let here = (count - done).min(words.len() as u32 * 4 / bytes - skipped);
        let used = ((skipped + here) * bytes).div_ceil(4) as usize;
        let words = &mut words[..used];
        memory.read_words(at & !3, words)?;
        // What isn't asked for reads as 0, the smallest index.
        words[0] &= u32::MAX << (8 * skipped * bytes);
        let after = 8 * ((skipped + here) * bytes % 4);
        if after != 0 {
            words[used - 1] &= !(u32::MAX << after);
        }
        most = match bytes {
            1 => words.iter().fold(most, |most, &word| most.max(word & 0xFF).max(word >> 8 & 0xFF).max(word >> 16 & 0xFF).max(word >> 24)),
            2 => words.iter().fold(most, |most, &word| most.max(word & 0xFFFF).max(word >> 16)),
            _ => words.iter().fold(most, |most, &word| most.max(word)),
        };
        done += here;
    }
    Some(most)
}

/// Whether the `bytes` bytes from `address` are all in one piece of memory:
/// then parts of them one after the other are the same bytes as the whole.
fn is_one_piece(address: u32, bytes: u32) -> bool {
    let start = normalize_phys(address);
    let last = address.wrapping_add(bytes.max(1) - 1);
    bytes <= MAX_DRAW_BYTES && is_readable_phys(start) && start.checked_add(bytes.max(1) - 1) == Some(normalize_phys(last)) && is_readable_phys(normalize_phys(last))
}

/// Holds the vertices, and indices, of the `count` elements that come after
/// the first `before` of the current draw. False: not all could be read.
fn harvest_vertices<M: PspMemory>(ge: &GeState, before: u32, count: u32, memory: &mut M) -> bool {
    if count == 0 {
        return true;
    }
    let v_size = ge.vertex_layout().size;
    let index_format = ge.vertex_format().index_format();
    if let IndexFormat::None = index_format {
        let address = ge.vertex_address.wrapping_add(before.wrapping_mul(v_size));
        touch_lines(memory, address, count.saturating_mul(v_size).min(MAX_DRAW_BYTES));
        return true;
    }
    let size = index_format.size();
    let address = ge.index_address.wrapping_add(before.wrapping_mul(size));
    touch_lines(memory, address, count.saturating_mul(size));
    let vertices = largest_index(memory, address, count, size).and_then(|index| index.checked_add(1)).and_then(|n| n.checked_mul(v_size));
    if let Some(bytes) = vertices {
        touch_lines(memory, ge.vertex_address, bytes.min(MAX_DRAW_BYTES));
    }
    vertices.is_some()
}

/// Holds the levels of the current texture.
fn harvest_textures<M: PspMemory>(ge: &GeState, memory: &mut M) {
    if ge.is_texture_enabled() {
        let base = texture::describe_current_texture(ge);
        let max_level = ((ge.register(op::TEXTURE_MODE) >> 16) & 7).min(7);
        for level in 0..=max_level {
            let addr_lo = ge.register(op::TEXTURE_ADDRESS_0 + level as u8);
            let addr_hi = ge.register(op::TEXTURE_BUFFER_WIDTH_0 + level as u8);
            let size_reg = ge.register(op::TEXTURE_SIZE_0 + level as u8);
            let addr = physical((addr_lo & 0x00FF_FFF0) | ((addr_hi & 0x000F_0000) << 8));
            if addr != 0 {
                let desc = TextureDescriptor {
                    address: addr,
                    buffer_width: addr_hi & 0x07FF,
                    width: 1 << (size_reg & 0xF).min(9),
                    height: 1 << ((size_reg >> 8) & 0xF).min(9),
                    ..base
                };
                let bytes = texture_bytes_for_level(&desc).min(1024 * 1024).min(memory_after(addr));
                if bytes != 0 && is_readable_phys(normalize_phys(addr)) {
                    memory.hold_texture(addr, bytes);
                }
            }
            if level == 0 && max_level == 0 {
                break;
            }
        }
    }
}

struct SyncVisitor<'a> {
    transfers: &'a mut u32,
    targets: &'a mut Targets,
    drawn: &'a mut VramPages,
    draw_count: &'a mut u32,
    first_draw_fb: &'a mut u32,
    clut_blocks: &'a mut u32,
    clut_words: &'a mut [u32; MAX_SYNC_CLUT_WORDS],
    actions: Option<PlainActions>,
    /// The state (`GeState::state_changes`) whose target is noted and whose
    /// texture is held, unless the texture has mip levels or may read
    /// differently since.
    held_state: Option<u32>,
    /// Hold nothing for draws (`GeCapture::follow_only`).
    follows_only: bool,
    calls: &'a mut CallMemo,
    /// Where the walk stops, physical (0: nowhere).
    stall: u32,
}

impl SyncVisitor<'_> {
    /// `draws` draws one after the other, of `count` vertices or indices in all.
    fn harvest_draws<M: PspMemory>(&mut self, ge: &GeState, draws: u32, count: u32, memory: &mut M) {
        if !self.leaves_vertices(ge) {
            harvest_vertices(ge, 0, count, memory);
        }
        self.harvest_state(ge, draws, memory);
    }

    /// No need to look for the draw's vertices: nothing is held, and they
    /// aren't in video memory (`HarvestMemory::note_vram`).
    #[inline]
    fn leaves_vertices(&self, ge: &GeState) -> bool {
        self.follows_only && physical(ge.vertex_address) >= RAM_START && (ge.vertex_format().index_format() == IndexFormat::None || physical(ge.index_address) >= RAM_START)
    }

    /// What `draws` draws need besides their vertices. Most have the state
    /// of the draw before.
    #[inline]
    fn harvest_state<M: PspMemory>(&mut self, ge: &GeState, draws: u32, memory: &mut M) {
        *self.draw_count += draws;
        if self.held_state != Some(ge.state_changes()) {
            self.harvest_new_state(ge, memory);
        }
    }

    #[inline(never)]
    fn harvest_new_state<M: PspMemory>(&mut self, ge: &GeState, memory: &mut M) {
        self.note_target(ge);
        harvest_textures(ge, memory);
        // `state_changes` counts the registers of level 0 only.
        let has_levels = ge.is_texture_enabled() && ge.register(op::TEXTURE_MODE) >> 16 & 7 != 0;
        self.held_state = (!has_levels).then_some(ge.state_changes());
    }

    fn note_target(&mut self, ge: &GeState) {
        self.targets.note(physical(ge.framebuffer_address()));
        if *self.first_draw_fb == 0 {
            let fb = physical(ge.framebuffer_address());
            if fb != 0 {
                *self.first_draw_fb = fb;
            }
        }
        if !self.follows_only {
            self.note_drawn(ge);
        }
    }

    /// The rows the scissor leaves of the buffers it draws into, over their
    /// whole width.
    fn note_drawn(&mut self, ge: &GeState) {
        let (_, _, _, last_row) = ge.scissor();
        let rows = last_row as u32 + 1;
        let pixel = if ge.framebuffer_pixel_format() == 3 { 4 } else { 2 };
        self.drawn.insert_range(ge.framebuffer_address(), ge.framebuffer_stride() * pixel * rows);
        if ge.writes_depth() {
            let (address, stride) = ge.depth_buffer();
            // In memory, 8 KiB of depth are stored in another order.
            let end = (address + stride * 2 * rows).next_multiple_of(8192);
            let start = address & !8191;
            self.drawn.insert_range(start, end - start);
        }
    }

    fn harvest_clut<M: PspMemory>(&mut self, addr: u32, data: u32, memory: &mut M) {
        let blocks = if data & 127 == 64 { 64 } else { data & 63 };
        if blocks == 0 {
            return;
        }
        let words = (blocks * 8) as usize;
        if words <= self.clut_words.len() && memory.read_words(addr, &mut self.clut_words[..words]).is_some() {
            *self.clut_blocks = blocks;
        }
    }

    fn harvest_transfer<M: PspMemory>(&mut self, ge: &GeState, data: u32, memory: &mut M) {
        let bpp = if data & 1 != 0 { 4u32 } else { 2u32 };
        let sw = ge.register(op::TRANSFER_SOURCE_WIDTH);
        let mut sbase = (ge.register(op::TRANSFER_SOURCE) & 0xFF_FFF0) | ((sw & 0xFF_0000) << 8);
        if sbase & 0x0480_0000 == 0x0480_0000 {
            sbase &= !0x0080_0000;
        }
        let sstride = match sw & 0x7F8 {
            s if s > 0x400 => 0,
            s => s,
        };
        let spos = ge.register(op::TRANSFER_SOURCE_POSITION);
        let (sx, sy) = (spos & 0x3FF, (spos >> 10) & 0x3FF);
        let size = ge.register(op::TRANSFER_SIZE);
        let width_bytes = ((size & 0x3FF) + 1) * bpp;
        let height = ((size >> 10) & 0x3FF) + 1;
        let srow_bytes = sstride * bpp;
        let start = sbase.wrapping_add((sy * sstride + sx) * bpp);
        let total = (height - 1).saturating_mul(srow_bytes).saturating_add(width_bytes);
        if total > 0 && total <= SMALL_TRANSFER {
            // Lists and vertices, which the game writes as it goes.
            touch_lines(memory, start, total);
        } else if total > 0 && total <= 1024 * 1024 {
            touch_range(memory, start, total);
        }
        let dw = ge.register(op::TRANSFER_DESTINATION_WIDTH);
        let mut dbase = (ge.register(op::TRANSFER_DESTINATION) & 0xFF_FFF0) | ((dw & 0xFF_0000) << 8);
        if dbase & 0x0480_0000 == 0x0480_0000 {
            dbase &= !0x0080_0000;
        }
        if (VRAM_START..VRAM_END).contains(&dbase) {
            *self.draw_count += 1;
            *self.transfers += 1;
            self.targets.note(dbase);
            if *self.first_draw_fb == 0 {
                *self.first_draw_fb = dbase;
            }
        }
    }
}

impl CommandVisitor for SyncVisitor<'_> {
    /// All others only set registers, which the walk does faster by itself.
    #[inline]
    fn wants(&self, opcode: u8) -> bool {
        matches!(opcode, op::PRIM | op::BEZIER | op::SPLINE | op::BOUNDING_BOX | op::CLUT_LOAD | op::TRANSFER_START | TEXTURE_FLUSH)
    }

    #[inline]
    fn plain_actions(&self) -> Option<PlainActions> {
        self.actions
    }

    #[inline]
    fn batches_prims(&self) -> bool {
        true
    }

    /// A list called again draws from memory that is held since its first call.
    fn enter_list<M: PspMemory>(&mut self, target: u32, ge: &mut GeState, memory: &mut M) -> bool {
        let Some(repeated) = self.calls.enter(target, self.stall, ge, memory) else { return false };
        *self.draw_count += repeated.draws;
        if let Some([address, upper, data]) = repeated.palette {
            self.harvest_clut(clut_address(address, upper), data, memory);
        }
        if repeated.flushes {
            self.held_state = None;
            memory.flush_textures();
        }
        true
    }

    fn list_returned(&mut self, pc: u32, ge: &mut GeState) {
        self.calls.returned(physical(pc), ge);
    }

    /// PRIMs in a row share texture and target, and their vertices or indices
    /// follow each other: held at once, as long as nothing is odd about them.
    fn visit_prims<M: PspMemory>(&mut self, prims: &[Command], ge: &GeState, memory: &mut M) {
        if self.leaves_vertices(ge) {
            return self.harvest_state(ge, prims.len() as u32, memory);
        }
        if let [prim] = prims {
            harvest_vertices(ge, 0, prim.data() & 0xFFFF, memory);
            return self.harvest_state(ge, 1, memory);
        }
        let count = prims.iter().map(|prim| prim.data() & 0xFFFF).sum::<u32>();
        let (address, size) = match ge.vertex_format().index_format() {
            IndexFormat::None => (ge.vertex_address, ge.vertex_layout().size),
            index => (ge.index_address, index.size()),
        };
        if !is_one_piece(address, count.saturating_mul(size)) || !harvest_vertices(ge, 0, count, memory) {
            let mut before = 0;
            for prim in prims {
                harvest_vertices(ge, before, prim.data() & 0xFFFF, memory);
                before += prim.data() & 0xFFFF;
            }
        }
        self.harvest_state(ge, prims.len() as u32, memory);
    }

    fn visit<M: PspMemory>(&mut self, command: Command, ge: &GeState, memory: &mut M) {
        match command.opcode() {
            op::PRIM => self.harvest_draws(ge, 1, command.data() & 0xFFFF, memory),
            op::BEZIER | op::SPLINE => {
                let u = command.data() & 0xFF;
                let v = (command.data() >> 8) & 0xFF;
                self.harvest_draws(ge, 1, u.saturating_mul(v), memory);
            }
            op::BOUNDING_BOX => {
                let count = command.data() & 0xFFFF;
                let v_size = ge.vertex_layout().size;
                if let Some(bytes) = count.checked_mul(v_size) {
                    touch_lines(memory, ge.vertex_address, bytes.min(1024 * 1024));
                }
            }
            op::CLUT_LOAD => self.harvest_clut(ge.clut_address(), command.data(), memory),
            op::TRANSFER_START => {
                self.held_state = None;
                self.calls.clear();
                self.harvest_transfer(ge, command.data(), memory);
            }
            TEXTURE_FLUSH => {
                self.held_state = None;
                memory.flush_textures();
            }
            _ => {}
        }
    }
}

/// The buffers a frame's draws went into.
struct Targets {
    addresses: [u32; MAX_TARGETS],
    count: usize,
}

impl Targets {
    const fn new() -> Self {
        Self { addresses: [0; MAX_TARGETS], count: 0 }
    }

    fn clear(&mut self) {
        self.count = 0;
    }

    fn contains(&self, address: u32) -> bool {
        self.addresses[..self.count].contains(&address)
    }

    /// Past `MAX_TARGETS` buffers the last one gives way.
    fn note(&mut self, address: u32) {
        if !self.contains(address) {
            self.count = (self.count + 1).min(MAX_TARGETS);
            self.addresses[self.count - 1] = address;
        }
    }
}

/// Stateful capture engine driving `ge-gxm` from the PSP event ring.
pub struct GeCapture {
    queue: [DisplayList; QUEUE_CAPACITY],
    queue_len: usize,
    ge: GeState,
    clut_blocks: u32,
    clut_words: [u32; MAX_SYNC_CLUT_WORDS],
    /// Of one `walk_front`: memory may be another at the next.
    calls: CallMemo,
    pre_frame_state: GeState,
    pre_frame_clut_blocks: u32,
    pre_frame_clut_words: [u32; MAX_SYNC_CLUT_WORDS],
    called: [CalledPatch; MAX_CALLED_LISTS],
    called_count: usize,
    /// What the frame's block transfers wrote. God of War uploads its lists
    /// and vertices into one place in VRAM again and again and calls them
    /// there: memory holds another upload by the time the walk gets to them.
    /// The snapshot stays as the frame found it, ge-gxm does the transfers.
    writes: GeWrites,
    checks: TextureChecks,
    /// Of the last two frames, the older one first.
    used_pages: [UsedPages; 2],
    /// See `follow_only`.
    follows_only: bool,
    asks: StateAsks,
    /// The only list in `queue` was not read: the GE's state after it is to
    /// come from the PSP side. And: this frame had such a list.
    is_put_aside: bool,
    has_left_out: bool,
    /// Lists of the frame so far.
    lists: u32,
    /// Video memory to ask for in frames whose list isn't read.
    kept_vram: KeptVram,
    /// Worked out at the first walk.
    actions: Option<PlainActions>,
    frames_completed: u32,
    session_reset_pending: bool,
    needs_state_sync: bool,
    /// The frame after this one starts from a state no list left.
    resync_next: bool,
    /// The GE states saved (`ge_context`), and the frame each was saved in,
    /// counted from 1: the renderer has only those of the same frame.
    contexts: ContextTable,
    context_frames: [u32; CONTEXT_SLOTS],
    /// Our state may not be the GE's any more (`take_state_request`), until
    /// a good answer.
    state_lost: bool,
    lost_for: u32,
    state_requested_at: Option<u32>,
    /// The last request was answered, and requests in a row made right after
    /// an answer.
    state_answered: bool,
    quick_requests: u32,
    /// Contexts saved while it was lost.
    lost_contexts: [bool; CONTEXT_SLOTS],
    /// The state before the front list: what it is put back to when the list
    /// ran into something that is no list.
    before_list: GeState,
    /// Answers taken, and registers that were not what we had, of the last.
    answers: (u32, u32),
    /// `Reason` bits found while the frame was walked.
    rejected: u32,
    sync_timed_out: bool,
    draw_count: u32,
    /// Block transfers into VRAM among `draw_count`.
    transfers: u32,
    first_draw_fb: u32,
    targets: Targets,
    last_targets: Targets,
    last_transfers: u32,
    /// The buffers shown last, the newest first, and frames in a row whose
    /// buffer was drawn in the frame before (`next_shown`).
    shown: [u32; SHOWN_BUFFERS],
    late_flips: u32,
    command_count: u32,
    dropped_events: u32,
    bad_addresses: u32,
    endless_lists: u32,
    step_overflow: bool,
}

impl GeCapture {
    pub const fn new() -> Self {
        Self {
            queue: [DisplayList::EMPTY; QUEUE_CAPACITY],
            queue_len: 0,
            ge: GeState::new(),
            clut_blocks: 0,
            clut_words: [0; MAX_SYNC_CLUT_WORDS],
            calls: CallMemo::new(),
            pre_frame_state: GeState::new(),
            pre_frame_clut_blocks: 0,
            pre_frame_clut_words: [0; MAX_SYNC_CLUT_WORDS],
            called: [CalledPatch::EMPTY; MAX_CALLED_LISTS],
            called_count: 0,
            writes: GeWrites::redirects_only(),
            checks: TextureChecks::new(),
            used_pages: [const { UsedPages::new() }; 2],
            follows_only: false,
            asks: StateAsks::new(),
            is_put_aside: false,
            has_left_out: false,
            lists: 0,
            kept_vram: KeptVram::new(),
            actions: None,
            frames_completed: 0,
            session_reset_pending: true,
            needs_state_sync: false,
            resync_next: false,
            contexts: ContextTable::new(),
            context_frames: [0; CONTEXT_SLOTS],
            state_lost: false,
            lost_for: 0,
            state_requested_at: None,
            state_answered: false,
            quick_requests: 0,
            lost_contexts: [false; CONTEXT_SLOTS],
            before_list: GeState::new(),
            answers: (0, 0),
            rejected: 0,
            sync_timed_out: false,
            draw_count: 0,
            transfers: 0,
            first_draw_fb: 0,
            targets: Targets::new(),
            last_targets: Targets::new(),
            last_transfers: 0,
            shown: [0; SHOWN_BUFFERS],
            late_flips: 0,
            command_count: 0,
            dropped_events: 0,
            bad_addresses: 0,
            endless_lists: 0,
            step_overflow: false,
        }
    }

    pub fn reset_session(&mut self) {
        self.queue_len = 0;
        self.ge = GeState::new();
        self.clut_blocks = 0;
        self.pre_frame_state = GeState::new();
        self.pre_frame_clut_blocks = 0;
        self.called_count = 0;
        self.frames_completed = 0;
        self.session_reset_pending = true;
        self.needs_state_sync = false;
        self.resync_next = false;
        self.contexts.clear();
        self.state_lost = false;
        self.lost_for = 0;
        self.state_requested_at = None;
        self.state_answered = false;
        self.quick_requests = 0;
        self.answers = (0, 0);
        self.checks = TextureChecks::new();
        self.follows_only = false;
        self.asks = StateAsks::new();
        self.is_put_aside = false;
        self.kept_vram.clear();
        self.reset_frame_counters();
        self.last_targets.clear();
        (self.shown, self.late_flips) = ([0; SHOWN_BUFFERS], 0);
    }

    fn reset_frame_counters(&mut self) {
        self.rejected = 0;
        self.sync_timed_out = false;
        self.draw_count = 0;
        self.transfers = 0;
        self.first_draw_fb = 0;
        // Where a list that wasn't read drew is not known.
        if !core::mem::take(&mut self.has_left_out) {
            core::mem::swap(&mut self.targets, &mut self.last_targets);
        }
        self.targets.clear();
        self.lists = 0;
        self.command_count = 0;
        self.dropped_events = 0;
        self.bad_addresses = 0;
        self.endless_lists = 0;
        self.step_overflow = false;
        self.called_count = 0;
        self.writes.clear();
        self.checks.start_frame();
    }

    /// Events were lost, maybe the last part of a list that waits here: it
    /// would hold up all lists after it. This frame isn't shown anyway.
    pub fn note_dropped_events(&mut self, count: u32) {
        self.dropped_events = self.dropped_events.saturating_add(count);
        self.state_lost = true;
        // The answer asked for last may be among them.
        self.state_answered = true;
        self.queue_len = 0;
        self.is_put_aside = false;
    }

    /// The GE is known to have finished the lists of earlier frames. The ones
    /// still here are those whose end was missed and what waited behind them:
    /// run now, they would draw old frames into this one. Returns whether
    /// there were any.
    fn drop_missed_lists<S: HarvestSource>(&mut self, frame: &mut SealedFrame, source: &mut S) -> bool {
        let (number, had) = (self.frames_completed, self.queue_len);
        let front_stays = had != 0 && self.queue[0].frame == number;
        let mut kept = 0;
        for index in 0..had {
            if self.queue[index].frame == number {
                self.queue.copy_within(index..index + 1, kept);
                kept += 1;
            }
        }
        if kept == had {
            return false;
        }
        self.queue_len = kept;
        if frame.step_count != 0 {
            self.rejected |= Reason::ListWaiting.bit();
        }
        if kept != 0 && !front_stays {
            self.start_front(frame);
            self.walk_front(frame, source);
        }
        true
    }

    /// The game went on before its frame was read: what was read last may
    /// have been the next frame's.
    pub fn note_sync_timeout(&mut self) {
        self.state_lost = true;
    }

    /// Whether the GE's registers are uncertain, the answers taken, and how
    /// many registers the last one corrected: for the log.
    pub fn state_answers(&self) -> (bool, u32, u32) {
        (self.state_lost, self.answers.0, self.answers.1)
    }

    /// Between two frames: whether the next one is only followed. Then nobody
    /// may draw it. The capture reads its lists and palettes, to know the GE's
    /// state after it, but not what its draws use. `may_ask`: the game isn't
    /// ahead, so the PSP side may still tell that state (`state_asks`).
    pub fn follow_only(&mut self, follows_only: bool, may_ask: bool) {
        self.follows_only = follows_only;
        // A frame shown late is told by the targets of the one before.
        let is_known = self.queue_len == 0 && !self.state_lost && !self.resync_next && self.late_flips == 0;
        self.asks.start_frame(follows_only && may_ask && is_known);
    }

    /// For the log.
    pub fn take_ask_counts(&mut self) -> AskCounts {
        self.asks.take_counts()
    }

    /// Reads the list that was put aside: no answer came, or something else
    /// needs the state after it.
    fn read_put_aside<S: HarvestSource>(&mut self, frame: &mut SealedFrame, source: &mut S) {
        if core::mem::take(&mut self.is_put_aside) {
            self.asks.came_late();
            self.start_front(frame);
            self.walk_front(frame, source);
        }
    }

    /// Takes the GE's own state from the PSP side's block.
    fn take_answer<S: HarvestSource>(&mut self, block: &[u32; GE_STATE_WORDS], source: &mut S) {
        let had = *self.ge.registers();
        let (_, matrices) = self.ge.take_hardware_state(block);
        let now = *self.ge.registers();
        let differs = |opcode: &u8| (is_sync_register(*opcode) || *opcode == op::BASE) && had[*opcode as usize] != now[*opcode as usize];
        let wrong = (0..=255u8).filter(differs).count();
        self.answers = (self.answers.0.wrapping_add(1), wrong as u32);
        let is_check = self.asks.ask() == Ask::Check && self.queue_len == 0 && !self.state_lost;
        if !is_check && !self.is_put_aside {
            return;
        }
        // The palette is not in the block, only where it came from.
        let load = block[GE_STATE_REGISTERS + op::CLUT_LOAD as usize] & 0xFF_FFFF;
        let blocks = if load & 127 == 64 { 64 } else { load & 63 };
        let mut palette = [0; MAX_SYNC_CLUT_WORDS];
        let words = 8 * blocks as usize;
        let is_read = blocks != 0 && self.read_words_from_source(self.ge.clut_address(), &mut palette[..words], source);
        if self.is_put_aside {
            self.is_put_aside = false;
            self.has_left_out = true;
            self.queue_len = 0;
            self.asks.left_out();
            if is_read {
                self.clut_blocks = blocks;
                self.clut_words[..words].copy_from_slice(&palette[..words]);
            }
            for page in self.kept_vram.ask().iter() {
                source.note_vram_read(VRAM_START + (page * PAGE_SIZE) as u32, PAGE_SIZE as u32);
            }
            return;
        }
        // The GE may leave out bits that mean nothing.
        let lost_bits = |opcode: u8| now[opcode as usize] & !had[opcode as usize] == 0;
        let register = (0..=255u8).find(|opcode| differs(opcode) && !lost_bits(*opcode));
        let differs = if let Some(opcode) = register {
            Some((opcode, had[opcode as usize], now[opcode as usize]))
        } else if matrices != 0 {
            Some((op::WORLD_MATRIX_DATA, matrices, 0))
        } else if is_read && (blocks != self.clut_blocks || palette[..words] != self.clut_words[..words]) {
            Some((op::CLUT_LOAD, self.clut_blocks, blocks))
        } else {
            None
        };
        self.asks.checked(differs);
    }

    pub fn follows_only(&self) -> bool {
        self.follows_only
    }

    pub fn frames_completed(&self) -> u32 {
        self.frames_completed
    }

    /// Handles one ring event (`event_ring::EVENT_*`). Returns `true` when
    /// `EVENT_FRAMEBUFFER_FLIP` seals `frame` and it is ready to publish.
    pub fn handle_ring_event<S: HarvestSource>(
        &mut self,
        event_type: u32,
        args: [u32; 4],
        frame: &mut SealedFrame,
        source: &mut S,
    ) -> bool {
        let before = frame.step_count as usize;
        let stall = before.checked_sub(1).map_or(0, |last| frame.steps[last].stall);
        frame.snapshot.start_event(before + SPARE_STEPS <= MAX_STEPS);
        let is_complete = self.handle_event(event_type, args, frame, source);
        if frame.snapshot.is_new_version && !frame.add_memory_step(before, stall) {
            self.step_overflow = true;
        }
        is_complete
    }

    fn handle_event<S: HarvestSource>(
        &mut self,
        event_type: u32,
        args: [u32; 4],
        frame: &mut SealedFrame,
        source: &mut S,
    ) -> bool {
        match event_type {
            EVENT_LIST_ENQUEUE | EVENT_LIST_ENQUEUE_HEAD => {
                let (list_addr, stall, id, context) = (args[0], args[1], args[2] as i32, args[3]);
                if id < 0 {
                    return false;
                }
                let at_head = event_type == EVENT_LIST_ENQUEUE_HEAD;
                self.read_put_aside(frame, source);
                if self.asks.ask() == Ask::Instead && self.queue_len == 0 && context == 0 && self.lists == 0 {
                    self.enqueue(list_addr, stall, id, context, at_head);
                    (self.is_put_aside, self.lists) = (true, 1);
                    return false;
                }
                self.lists += 1;
                // The GE reuses a queue id once its list is done. If we still
                // hold a list with this id we missed its end: drop it, or the
                // lists after it would wait forever.
                let held = self.queue[..self.queue_len].iter().position(|list| list.id == id);
                let mut starts_next = held == Some(0);
                if let Some(index) = held {
                    self.queue.copy_within(index + 1..self.queue_len, index);
                    self.queue_len -= 1;
                    // Those of earlier frames are as old.
                    if self.drop_missed_lists(frame, source) {
                        // What is left has started.
                        (self.state_lost, starts_next) = (true, false);
                    }
                }
                self.enqueue(list_addr, stall, id, context, at_head);
                if starts_next || self.queue[0].id == id {
                    self.start_front(frame);
                    self.walk_front(frame, source);
                }
                false
            }
            EVENT_STALL_UPDATE => {
                let (id, stall) = (args[0] as i32, args[1]);
                let stall_phys = physical(stall);
                if let Some(idx) = self.queue[..self.queue_len].iter().position(|l| l.id == id) {
                    self.queue[idx].stall = (stall_phys != 0).then_some(stall_phys);
                    if idx == 0 && !self.is_put_aside {
                        if frame.step_count == 0 {
                            // The frame before ended inside this list, and its
                            // start went with that frame.
                            if !self.queue[0].restarts_at_pc() {
                                self.rejected |= Reason::OpenList.bit();
                            }
                            self.start_front(frame);
                        } else if !frame.update_stall_or_resume(stall_phys) {
                            self.step_overflow = true;
                        }
                        self.walk_front(frame, source);
                    }
                }
                false
            }
            EVENT_CALLED_LIST => {
                let patch = CalledPatch { address: physical(args[0]), words: [args[1], args[2], args[3]] };
                if let Some(slot) = self.called[..self.called_count].iter_mut().find(|c| c.address == patch.address) {
                    *slot = patch;
                } else if self.called_count < MAX_CALLED_LISTS {
                    self.called[self.called_count] = patch;
                    self.called_count += 1;
                } else {
                    self.rejected |= Reason::CalledList.bit();
                }
                // In a page held already; otherwise once the walk reads it.
                HarvestMemory {
                    snapshot: &mut frame.snapshot,
                    source,
                    called: &self.called,
                    called_count: self.called_count,
                    read_failed: false,
                    data_failed: false,
                    last_page: (EMPTY_KEY, 0),
                    checks: &mut self.checks,
                    stall: 0,
                    waiting: (0, 0),
                    before: &self.used_pages[0],
                    follows_only: self.follows_only,
                }
                .keep_called_list(&patch);
                false
            }
            EVENT_GE_SAVE_CONTEXT => {
                self.read_put_aside(frame, source);
                if args[1] as i32 >= 0 {
                    // The GE does this only while no list runs (PPSSPP:
                    // sceGeSaveContext, BusyDrawing), and so does the next.
                    self.state_lost |= self.drop_missed_lists(frame, source);
                    self.save_context(args[0], frame);
                }
                false
            }
            EVENT_GE_RESTORE_CONTEXT => {
                self.read_put_aside(frame, source);
                if args[1] as i32 >= 0 {
                    self.state_lost |= self.drop_missed_lists(frame, source);
                    self.restore_context(args[0], Reason::SavedContext, frame);
                }
                false
            }
            EVENT_GE_STATE => {
                let (address, ok) = (args[0], args[2] == 0);
                // Read at a GE sync: the lists before it are done.
                self.state_lost |= self.drop_missed_lists(frame, source);
                if ok && address != 0 {
                    let mut block = [0u32; GE_STATE_WORDS];
                    if self.read_words_from_source(address, &mut block, source) {
                        self.asks.note_answer(args[3]);
                        self.take_answer(&block, source);
                        self.state_answered = true;
                        self.state_lost = false;
                        self.note_state_replaced(frame);
                    }
                }
                false
            }
            EVENT_FRAMEBUFFER_FLIP => {
                self.read_put_aside(frame, source);
                (frame.display_stride, frame.display_format) = (args[1], args[2]);
                self.finish_frame(physical(args[0]), frame);
                true
            }
            _ => false,
        }
    }

    fn read_words_from_source<S: HarvestSource>(&self, address: u32, out: &mut [u32], source: &mut S) -> bool {
        let mut cur = normalize_phys(address);
        let mut buf = [0u8; PAGE_SIZE];
        let mut cached_page = EMPTY_KEY;
        for w in out.iter_mut() {
            let page = cur & !(PAGE_SIZE as u32 - 1);
            let off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
            if page != cached_page {
                if source.read_pages(page, core::slice::from_mut(&mut buf)) == 0 {
                    return false;
                }
                cached_page = page;
            }
            *w = u32::from_le_bytes([buf[off], buf[off + 1], buf[off + 2], buf[off + 3]]);
            cur = cur.wrapping_add(4);
        }
        true
    }

    fn enqueue(&mut self, list_addr: u32, stall: u32, id: i32, context: u32, at_head: bool) {
        if self.queue_len >= QUEUE_CAPACITY {
            // As many as the GE itself can hold: the front one must be over.
            self.note_dropped_events(1);
        }
        let mut item = DisplayList::new(id, physical(list_addr), physical(stall));
        item.context = context;
        item.frame = self.frames_completed;
        if at_head {
            self.queue.copy_within(0..self.queue_len, 1);
            self.queue[0] = item;
        } else {
            self.queue[self.queue_len] = item;
        }
        self.queue_len += 1;
    }

    /// The state changed outside a list. Before the frame's first step it is
    /// what the frame starts from; later only the next one can start from it.
    fn note_state_replaced(&mut self, frame: &SealedFrame) {
        if frame.step_count == 0 {
            self.pre_frame_state.clone_from(&self.ge);
            self.needs_state_sync = true;
        } else {
            self.resync_next = true;
        }
    }

    fn save_context(&mut self, address: u32, frame: &mut SealedFrame) {
        let slot = self.contexts.save(address, &self.ge);
        self.context_frames[slot] = self.frames_completed.wrapping_add(1);
        self.lost_contexts[slot] = self.state_lost;
        if !frame.push_step(GeStep { kind: STEP_SAVE, pc: slot as u32, stall: 0 }) {
            self.step_overflow = true;
        }
    }

    /// The PSP put back the state saved at `address`: a system dialog (a
    /// savegame being loaded) leaves its own registers otherwise, and the
    /// game doesn't send those again that it sets once.
    fn restore_context(&mut self, address: u32, reason: Reason, frame: &mut SealedFrame) {
        let Some(slot) = self.contexts.slot(address) else {
            // Saved before we listened: the GE itself has to say.
            self.rejected |= reason.bit();
            self.state_lost = true;
            return;
        };
        self.contexts.restore(address, &mut self.ge);
        self.state_lost |= self.lost_contexts[slot];
        if self.context_frames[slot] == self.frames_completed.wrapping_add(1) {
            if !frame.push_step(GeStep { kind: STEP_RESTORE, pc: slot as u32, stall: 0 }) {
                self.step_overflow = true;
            }
        } else {
            if frame.step_count != 0 {
                self.rejected |= reason.bit();
            }
            self.note_state_replaced(frame);
        }
    }

    /// Whether to ask the PSP side for the GE's own state now
    /// (`EVENT_GE_STATE`): commands were missed, or a state put back that was
    /// never seen saved. Reading it takes the game's time, so not every frame.
    pub fn take_state_request(&mut self) -> bool {
        let is_due = self.asks.take_due();
        let since = |at: Option<u32>| self.frames_completed.wrapping_sub(at.unwrap_or(0));
        let due = match self.state_lost {
            true if self.state_answered && self.quick_requests < QUICK_STATE_REQUESTS => {
                self.quick_requests += 1;
                true
            }
            true => self.state_requested_at.is_none() || since(self.state_requested_at) >= STATE_REQUEST_FRAMES,
            false => since(self.state_requested_at) >= STATE_CHECK_FRAMES,
        };
        if !due && !is_due {
            return false;
        }
        self.state_requested_at = Some(self.frames_completed);
        self.state_answered = false;
        true
    }

    /// The buffers the frame just finished drew into, and its transfers into
    /// VRAM: for the log.
    pub fn finished_targets(&self) -> (&[u32], u32) {
        (&self.last_targets.addresses[..self.last_targets.count], self.last_transfers)
    }

    /// The frame's step that starts the front list where it is now.
    fn start_front(&mut self, frame: &mut SealedFrame) {
        // A list with a context: the GE saves its state when the list starts
        // and restores it when it finishes.
        let context = self.queue[0].context;
        if context != 0 && !self.queue[0].context_saved {
            self.save_context(context, frame);
            self.queue[0].context_saved = true;
        }
        self.before_list.clone_from(&self.ge);
        let front = &self.queue[0];
        let step = GeStep { kind: STEP_START, pc: front.pc, stall: front.stall.unwrap_or(0) };
        if !frame.push_step(step) {
            self.step_overflow = true;
        }
    }

    /// The front list ran into something that is no list: its commands may
    /// have been anything.
    fn give_up_list(&mut self) {
        self.ge.clone_from(&self.before_list);
        self.state_lost = true;
        self.resync_next = true;
    }

    fn pop_front(&mut self) {
        if self.queue_len > 0 {
            self.queue.copy_within(1..self.queue_len, 0);
            self.queue_len -= 1;
        }
    }

    fn walk_front<S: HarvestSource>(&mut self, frame: &mut SealedFrame, source: &mut S) {
        self.calls.clear();
        while self.queue_len > 0 {
            let context = self.queue[0].context;
            let mut memory = HarvestMemory {
                snapshot: &mut frame.snapshot,
                source,
                called: &self.called,
                called_count: self.called_count,
                read_failed: false,
                data_failed: false,
                last_page: (EMPTY_KEY, 0),
                checks: &mut self.checks,
                stall: self.queue[0].stall.map_or(0, normalize_phys),
                waiting: (0, 0),
                before: &self.used_pages[self.frames_completed as usize % 2],
                follows_only: self.follows_only,
            };
            let mut visitor = SyncVisitor {
                draw_count: &mut self.draw_count,
                transfers: &mut self.transfers,
                targets: &mut self.targets,
                drawn: &mut frame.drawn,
                first_draw_fb: &mut self.first_draw_fb,
                clut_blocks: &mut self.clut_blocks,
                clut_words: &mut self.clut_words,
                actions: self.actions,
                held_state: None,
                follows_only: self.follows_only,
                calls: &mut self.calls,
                stall: self.queue[0].stall.map_or(0, normalize_phys),
            };
            if visitor.actions.is_none() {
                self.actions = Some(PlainActions::for_visitor(&visitor));
                visitor.actions = self.actions;
            }
            let mut executed = 0u32;
            let mut view = Overlaid { writes: &mut self.writes, inner: &mut memory };
            let result = walk(&mut self.queue[0], &mut self.ge, &mut view, &mut visitor, MAX_COMMANDS_PER_WALK, &mut executed);
            memory.hold_waiting();
            let (read_failed, data_failed) = (memory.read_failed, memory.data_failed);
            if data_failed {
                self.rejected |= Reason::ReadFailed.bit();
            }
            self.command_count = self.command_count.wrapping_add(executed);
            match result {
                WalkResult::Stalled => break,
                WalkResult::Finished => {
                    if read_failed {
                        // It may have been commands that were missing.
                        self.rejected |= Reason::ReadFailed.bit();
                        self.state_lost = true;
                    }
                    frame.finish_last_step();
                    if context != 0 {
                        self.restore_context(context, Reason::ListContext, frame);
                    }
                    self.pop_front();
                    if self.queue_len > 0 {
                        self.start_front(frame);
                    }
                }
                WalkResult::Paused => {
                    self.queue[0].resume();
                    // Continue executing the resumed portion.
                }
                WalkResult::TooManyCommands => {
                    self.endless_lists += 1;
                    self.give_up_list();
                    self.pop_front();
                }
                WalkResult::BadAddress(_) => {
                    self.bad_addresses += 1;
                    self.give_up_list();
                    self.pop_front();
                }
                WalkResult::GameWentOn => {
                    self.sync_timed_out = true;
                    break;
                }
            }
        }
    }

    /// `CallMemo::take_counts`.
    pub fn take_called_lists(&mut self) -> [u32; 3] {
        self.calls.take_counts()
    }

    /// The buffer this frame drew whole and the game shows next, for a game
    /// that sends a frame's lists before it shows the one before: the frame
    /// has nothing of the buffer shown now, but all of the next one.
    fn next_shown(&self, display_addr: u32) -> Option<u32> {
        if self.late_flips < 2 || self.queue_len > 0 {
            return None;
        }
        let mut drawn = self.shown.iter().copied().filter(|&at| at != 0 && at != display_addr && self.targets.contains(at));
        let next = drawn.next()?;
        drawn.next().is_none().then_some(next)
    }

    fn finish_frame(&mut self, display_addr: u32, frame: &mut SealedFrame) {
        let frame_number = self.frames_completed;
        let (sync_words, sync_clut_words) = emit_state_sync_list(
            &self.pre_frame_state,
            self.pre_frame_clut_blocks,
            &self.pre_frame_clut_words,
            &mut frame.sync_list,
            &mut frame.sync_clut,
        );
        frame.frame_number = frame_number;
        frame.display_address = display_addr;
        frame.session_reset = self.session_reset_pending;
        frame.needs_state_sync = self.needs_state_sync;
        frame.sync_words = sync_words;
        frame.sync_clut_words = sync_clut_words;
        frame.draw_count = self.draw_count;
        frame.command_count = self.command_count;
        frame.first_draw_fb = self.first_draw_fb;

        let in_vram = (VRAM_START..VRAM_END).contains(&display_addr);
        let drew = self.draw_count > 0;
        // Any draw into the buffer shown: many games draw shadows, reflections
        // or bloom into other buffers first.
        let shown_drawn = self.first_draw_fb == display_addr || self.targets.contains(display_addr);
        let is_late = drew && !shown_drawn && self.last_targets.contains(display_addr);
        self.late_flips = if is_late { self.late_flips.saturating_add(1) } else { 0 };
        let next_shown = if is_late { self.next_shown(display_addr) } else { None };
        if let Some(next) = next_shown {
            frame.display_address = next;
        }
        if self.shown[0] != display_addr {
            let place = self.shown.iter().position(|&at| at == display_addr).unwrap_or(SHOWN_BUFFERS - 1);
            self.shown[..=place].rotate_right(1);
            self.shown[0] = display_addr;
        }
        let mut rejected = self.rejected;
        for (reason, applies) in [
            (Reason::SyncTimeout, self.sync_timed_out),
            (Reason::TooManySteps, self.step_overflow),
            (Reason::SnapshotFull, frame.snapshot.overflowed()),
            (Reason::BadAddress, self.bad_addresses != 0),
            (Reason::EndlessList, self.endless_lists != 0),
            (Reason::EventsLost, self.dropped_events != 0),
            (Reason::ShownOutsideVram, !in_vram),
            (Reason::NoDraws, !drew && self.queue_len == 0 && !self.has_left_out),
            (Reason::ListWaiting, !drew && self.queue_len > 0),
            (Reason::OtherTarget, drew && !shown_drawn && !is_late && !self.has_left_out),
            (Reason::ShownLate, is_late && next_shown.is_none()),
            (Reason::NoSteps, drew && frame.step_count == 0),
            (Reason::StateUnknown, self.state_lost && self.lost_for < STATE_WAIT_FRAMES),
        ] {
            if applies {
                rejected |= reason.bit();
            }
        }
        let renderable = rejected == 0;
        frame.rejected = rejected;
        frame.disposition = if renderable { FrameDisposition::Render } else { FrameDisposition::Fallback };

        // One that is only followed tells the renderer nothing.
        let is_told = renderable && !self.follows_only;
        if self.session_reset_pending && is_told {
            self.session_reset_pending = false;
        }
        if is_told {
            self.needs_state_sync = false;
        }
        self.needs_state_sync |= core::mem::take(&mut self.resync_next);
        // The answer says whether that list is over (`drop_missed_lists`).
        self.state_lost |= self.queue_len > 1 && frame_number.wrapping_sub(self.queue[0].frame) >= STUCK_LIST_FRAMES;
        if self.state_lost {
            self.lost_for = self.lost_for.saturating_add(1);
        } else {
            (self.lost_for, self.quick_requests) = (0, 0);
        }
        if !self.follows_only {
            self.used_pages[self.frames_completed as usize % 2].note_frame(&frame.snapshot);
            self.kept_vram.note_whole(frame.snapshot.vram_pages());
        }
        self.kept_vram.frame_done();
        self.last_transfers = self.transfers;
        self.pre_frame_state = self.ge.clone();
        self.pre_frame_clut_blocks = self.clut_blocks;
        self.pre_frame_clut_words = self.clut_words;
        self.frames_completed = self.frames_completed.wrapping_add(1);
        self.reset_frame_counters();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;

    struct MemSource {
        pages: BTreeMap<u32, [u8; PAGE_SIZE]>,
        vram_notes: Vec<(u32, u32)>,
        /// Writes so far: each stands for one ring event.
        written: u32,
        /// The event handled now, if not the newest.
        event: Option<u32>,
        /// Page copies asked for: address and pages.
        copies: Vec<(u32, usize)>,
        /// A page that can't be read.
        unreadable: Option<u32>,
    }

    impl MemSource {
        fn new() -> Self {
            Self { pages: BTreeMap::new(), vram_notes: Vec::new(), written: 1, event: None, copies: Vec::new(), unreadable: None }
        }

        fn write_words(&mut self, addr: u32, words: &[u32]) {
            self.written += 1;
            let mut cur = physical(addr);
            for &w in words {
                let page_addr = cur & !(PAGE_SIZE as u32 - 1);
                let off = (cur & (PAGE_SIZE as u32 - 1)) as usize;
                let page = self.pages.entry(page_addr).or_insert([0u8; PAGE_SIZE]);
                page[off..off + 4].copy_from_slice(&w.to_le_bytes());
                cur += 4;
            }
        }
    }

    impl HarvestSource for MemSource {
        fn read_pages(&mut self, page_addr: u32, out: &mut [[u8; PAGE_SIZE]]) -> usize {
            self.copies.push((page_addr, out.len()));
            for (index, page) in out.iter_mut().enumerate() {
                let address = page_addr + (index * PAGE_SIZE) as u32;
                if self.unreadable == Some(address) {
                    return index;
                }
                *page = self.pages.get(&address).copied().unwrap_or([0u8; PAGE_SIZE]);
            }
            out.len()
        }

        fn read_lines(&mut self, line_addr: u32, out: &mut [u8]) -> bool {
            let page = self.pages.get(&(line_addr & !(PAGE_SIZE as u32 - 1))).copied().unwrap_or([0u8; PAGE_SIZE]);
            let offset = line_addr as usize % PAGE_SIZE;
            out.copy_from_slice(&page[offset..offset + out.len()]);
            true
        }

        fn event_number(&self) -> u32 {
            self.event.unwrap_or(self.written)
        }

        fn events_written(&self) -> u32 {
            self.written
        }

        fn note_vram_read(&mut self, addr: u32, len: u32) {
            self.vram_notes.push((addr, len));
        }
    }

    fn make_frame_list(fb: u32, verts_addr: u32) -> Vec<u32> {
        vec![
            cmd(op::FRAMEBUFFER_POINTER, fb & 0x00FF_FFF0),
            cmd(op::FRAMEBUFFER_WIDTH, ((fb >> 8) & 0x000F_0000) | 512),
            cmd(op::FRAMEBUFFER_PIXEL_FORMAT, 3),
            cmd(op::SCISSOR_2, (271 << 10) | 479),
            cmd(op::VERTEX_TYPE, 0x0080_0180), // through, float pos + color? use simple 0x0080_0080 (through + float pos)
            cmd(op::BASE, (verts_addr >> 8) & 0x0F_0000),
            cmd(op::VERTEX_ADDRESS, verts_addr & 0x00FF_FFFF),
            cmd(op::PRIM, (3 << 16) | 3),
            cmd(op::FINISH, 0),
            cmd(op::END, 0),
        ]
    }

    #[test]
    fn captures_renderable_frame_and_cpu_fallback() {
        let mut src = MemSource::new();
        let verts = 0x0880_1000u32;
        let list_pc = 0x0880_0000u32;
        let fb = 0x0400_0000u32;
        src.write_words(verts, &[0.0f32.to_bits(), 0.0f32.to_bits(), 0.0f32.to_bits(), 10.0f32.to_bits(), 0.0f32.to_bits(), 0.0f32.to_bits(), 0.0f32.to_bits(), 10.0f32.to_bits(), 0.0f32.to_bits()]);
        src.write_words(list_pc, &make_frame_list(fb, verts));

        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        assert!(!cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list_pc, 0, 1, 0], &mut frame, &mut src));
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.disposition, FrameDisposition::Render);
        assert!(frame.session_reset);
        assert_eq!(frame.draw_count, 1);
        assert_eq!(frame.first_draw_fb, fb);
        assert_eq!(frame.step_count, 1);
        assert!(frame.snapshot.find_page(0x0880_0000).is_some());
        assert!(frame.snapshot.find_page(0x0880_1000).is_some());
        assert!(frame.sync_words >= 2);
        assert_eq!(frame.sync_list[frame.sync_words as usize - 2], cmd(op::FINISH, 0));
        assert_eq!(frame.sync_list[frame.sync_words as usize - 1], cmd(op::END, 0));

        // Next frame with no draws (CPU-drawn video/menu) must fall back.
        frame.clear();
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.disposition, FrameDisposition::Fallback);
        assert_eq!(frame.rejected, Reason::NoDraws.bit());
        assert_eq!(frame.draw_count, 0);
    }

    #[test]
    fn stall_and_resume_steps_are_ordered() {
        let mut src = MemSource::new();
        let list_pc = 0x0880_0000u32;
        let stall_mid = list_pc + 4 * 4;
        let verts = 0x0880_2000u32;
        let fb = 0x0408_8000u32;
        src.write_words(list_pc, &make_frame_list(fb, verts));

        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list_pc, stall_mid, 7, 0], &mut frame, &mut src);
        assert_eq!(frame.step_count, 1);
        assert_eq!(frame.steps[0], GeStep { kind: STEP_START, pc: list_pc, stall: stall_mid });
        assert_eq!(cap.draw_count, 0);

        cap.handle_ring_event(EVENT_STALL_UPDATE, [7, 0, 0, 0], &mut frame, &mut src);
        assert_eq!(frame.step_count, 1);
        assert_eq!(frame.steps[0], GeStep { kind: STEP_START, pc: list_pc, stall: 0 });
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.disposition, FrameDisposition::Render);
        assert_eq!(frame.draw_count, 1);
    }

    #[test]
    fn called_list_patches_snapshot_and_context_forces_fallback() {
        let mut src = MemSource::new();
        let list_pc = 0x0880_0000u32;
        let sub_pc = 0x0900_0100u32;
        let fb = 0x0400_0000u32;
        let verts = 0x0880_1000u32;
        src.write_words(list_pc, &[
            cmd(op::FRAMEBUFFER_POINTER, fb & 0x00FF_FFF0),
            cmd(op::FRAMEBUFFER_WIDTH, ((fb >> 8) & 0x000F_0000) | 512),
            cmd(op::BASE, (sub_pc >> 8) & 0x0F_0000),
            cmd(op::CALL, sub_pc & 0x00FF_FFFF),
            cmd(op::FINISH, 0),
            cmd(op::END, 0),
        ]);
        src.write_words(sub_pc + 0x40, &[0x1234_5678]);
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        let patch = [cmd(op::BASE, (verts >> 8) & 0x0F_0000), cmd(op::VERTEX_ADDRESS, verts & 0x00FF_FFFF), cmd(op::RET, 0)];
        cap.handle_ring_event(EVENT_CALLED_LIST, [sub_pc, patch[0], patch[1], patch[2]], &mut frame, &mut src);

        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list_pc, 0, 2, 0x0880_3000], &mut frame, &mut src);
        let word = |frame: &SealedFrame, address: u32| {
            let mut bytes = [0u8; 4];
            assert!(frame.snapshot.copy_into(address, &mut bytes));
            u32::from_le_bytes(bytes)
        };
        assert_eq!(word(&frame, sub_pc), patch[0], "the words sent, not the stack's");
        assert_eq!(word(&frame, sub_pc + 0x40), 0x1234_5678, "the rest of the stack's page is kept");
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        // Nothing was drawn, and the list's own context is no reason.
        assert_eq!(frame.rejected, Reason::NoDraws.bit());
        assert_eq!(frame.steps[..frame.step_count as usize].iter().map(|step| step.kind).collect::<Vec<_>>(), [STEP_SAVE, STEP_START, STEP_RESTORE]);
    }

    /// What a list leaves for the next one: God of War sets its depth buffer
    /// once, and loading a savegame shows a system dialog whose lists set it
    /// to nothing. Before, every later frame was walked with the dialog's.
    #[test]
    fn a_saved_state_comes_back_after_a_dialog() {
        let (pc, dialog, fb, context) = (0x0880_0000u32, 0x0880_2000u32, 0x0400_0000u32, 0x0900_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        let mut once = vec![cmd(op::DEPTH_BUFFER_POINTER, 0x11_8000)];
        once.extend(drawing(&[fb], 1));
        src.write_words(pc, &once);
        let mut other = vec![cmd(op::DEPTH_BUFFER_POINTER, 0)];
        other.extend(drawing(&[fb], 1));
        src.write_words(dialog, &other);
        let mut flip = |cap: &mut GeCapture, frame: &mut SealedFrame, src: &mut MemSource| {
            assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], frame, src));
            let got = (frame.rejected, frame.needs_state_sync, frame.register_before(op::DEPTH_BUFFER_POINTER).unwrap(),
                frame.steps[..frame.step_count as usize].iter().map(|step| (step.kind, step.pc)).collect::<Vec<_>>());
            frame.clear();
            got
        };
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 1, 0], &mut frame, &mut src);
        flip(&mut cap, &mut frame, &mut src);

        // Saved, drawn over and put back within a frame: the renderer does
        // the same.
        cap.handle_ring_event(EVENT_GE_SAVE_CONTEXT, [context, 0, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [dialog, 0, 2, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context, 0, 0, 0], &mut frame, &mut src);
        assert_eq!(flip(&mut cap, &mut frame, &mut src), (0, false, 0x11_8000, vec![(STEP_SAVE, 0), (STEP_START, dialog), (STEP_RESTORE, 0)]));

        // The same with a flip between: the frame that starts with the state
        // put back gets it whole.
        cap.handle_ring_event(EVENT_GE_SAVE_CONTEXT, [context, 0, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [dialog, 0, 3, 0], &mut frame, &mut src);
        assert_eq!(flip(&mut cap, &mut frame, &mut src).0, 0);
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context, 0, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc + 4, 0, 4, 0], &mut frame, &mut src);
        assert_eq!(flip(&mut cap, &mut frame, &mut src), (0, true, 0x11_8000, vec![(STEP_START, pc + 4)]));
        assert!(!cap.take_state_request());

        // After a list of the frame: this one stays the PSP's, the next is
        // right again.
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [dialog, 0, 5, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context, 0, 0, 0], &mut frame, &mut src);
        assert_eq!(flip(&mut cap, &mut frame, &mut src).0, Reason::SavedContext.bit());
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc + 4, 0, 6, 0], &mut frame, &mut src);
        assert_eq!(flip(&mut cap, &mut frame, &mut src), (0, true, 0x11_8000, vec![(STEP_START, pc + 4)]));

        // A failed call changes nothing; one never seen saved asks the GE.
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context, 0x8000_0021, 0, 0], &mut frame, &mut src);
        assert!(!cap.take_state_request());
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context + 0x1000, 0, 0, 0], &mut frame, &mut src);
        assert!(cap.take_state_request());
        assert_eq!(flip(&mut cap, &mut frame, &mut src).0 & Reason::SavedContext.bit(), Reason::SavedContext.bit());
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context + 0x1000, 0, 0, 0], &mut frame, &mut src);
        assert!(!cap.take_state_request(), "asked a frame ago");
    }

    #[test]
    fn a_screen_copied_from_another_buffer_is_rendered() {
        let (pc, fb, drawn) = (0x0880_0000u32, 0x0400_0000u32, 0x0411_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        let mut words = drawing(&[drawn], 1);
        words.truncate(words.len() - 2);
        words.extend([
            cmd(op::TRANSFER_SOURCE, drawn & 0xFF_FFFF), cmd(op::TRANSFER_SOURCE_WIDTH, 0x04_0200),
            cmd(op::TRANSFER_DESTINATION, fb & 0xFF_FFFF), cmd(op::TRANSFER_DESTINATION_WIDTH, 0x04_0200),
            cmd(op::TRANSFER_SIZE, (271 << 10) | 479), cmd(op::TRANSFER_START, 1), cmd(op::FINISH, 0), cmd(op::END, 0),
        ]);
        src.write_words(pc, &words);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 1, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.rejected, 0);
        assert_eq!(cap.finished_targets(), (&[drawn, fb][..], 1));
    }

    #[test]
    fn a_rejected_frame_says_why() {
        let (list_pc, fb, other) = (0x0880_0000u32, 0x0400_0000u32, 0x0411_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();

        // Drawn into another buffer than the one shown.
        src.write_words(list_pc, &make_frame_list(other, 0x0880_1000));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list_pc, 0, 1, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.rejected, Reason::OtherTarget.bit());

        // The list stops at its stall before any draw, and is still queued.
        frame.clear();
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list_pc, list_pc + 8, 2, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.rejected, Reason::ListWaiting.bit());

        // A frame the caller rejects itself.
        frame.clear();
        assert_eq!(frame.rejected, 0);
        frame.disposition = FrameDisposition::Render;
        frame.reject(Reason::SyncTimeout);
        assert_eq!((frame.disposition, frame.rejected), (FrameDisposition::Fallback, Reason::SyncTimeout.bit()));
    }

    /// A list drawing `draws` triangles into each of `targets` in turn.
    fn drawing(targets: &[u32], draws: usize) -> Vec<u32> {
        let mut words = Vec::new();
        for &fb in targets {
            let list = make_frame_list(fb, 0x0880_4000);
            words.extend(&list[..list.len() - 3]);
            for _ in 0..draws {
                words.push(cmd(op::PRIM, (3 << 16) | 3));
            }
        }
        words.extend([cmd(op::FINISH, 0), cmd(op::END, 0)]);
        words
    }

    /// The list `words` at `pc`, written in two parts with the GE running:
    /// the second one after the first was walked.
    fn send_in_two_parts(cap: &mut GeCapture, frame: &mut SealedFrame, src: &mut MemSource, pc: u32, words: &[u32], cut: usize, id: u32) {
        let at = |count: usize| pc + 4 * count as u32;
        src.write_words(pc, &words[..cut]);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, at(cut), id, 0], frame, src);
        src.write_words(at(cut), &words[cut..]);
        cap.handle_ring_event(EVENT_STALL_UPDATE, [id, at(words.len()), 0, 0], frame, src);
    }

    /// The words after the stall lie in a page captured before they were
    /// written. Missing them lost the frame's draws and the list's END, and
    /// every later frame waited behind that list.
    #[test]
    fn words_written_after_a_stall_are_captured() {
        let (pc, fb) = (0x0880_0000u32, 0x0400_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        for n in 0..200u32 {
            let words = drawing(&[fb], 4 + n as usize % 3);
            send_in_two_parts(&mut cap, &mut frame, &mut src, pc, &words, 9, n % 64);
            assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
            assert_eq!((frame.rejected, frame.draw_count), (0, 4 + n % 3), "frame {n}");
            assert_eq!(cap.queue_len, 0);
            let mut held = vec![0u8; words.len() * 4];
            assert!(frame.snapshot.copy_into(pc, &mut held));
            assert!(held.chunks(4).zip(&words).all(|(bytes, word)| bytes == word.to_le_bytes()), "frame {n}: ge-gxm reads the snapshot");
            frame.clear();
        }
    }

    /// Vertices written into a page captured before (sceGuGetMemory puts them
    /// between the list's commands).
    #[test]
    fn vertices_written_after_their_page_was_captured_are_captured() {
        let (pc, fb, verts) = (0x0880_0000u32, 0x0400_0000u32, 0x0880_0100u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        let words = make_frame_list(fb, verts);
        src.write_words(pc, &words);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, pc + 8, 1, 0], &mut frame, &mut src);
        src.write_words(verts, &[1, 2, 3, 4, 5, 6, 7, 8, 9]);
        cap.handle_ring_event(EVENT_STALL_UPDATE, [1, 0, 0, 0], &mut frame, &mut src);
        let mut held = [0u8; 36];
        assert!(frame.snapshot.copy_into(verts, &mut held));
        assert_eq!(held.chunks(4).map(|b| b[0]).collect::<Vec<_>>(), [1, 2, 3, 4, 5, 6, 7, 8, 9]);
    }

    /// A page copied after the game wrote an event needs no copy for it: the
    /// capture often runs behind the game.
    #[test]
    fn a_page_copied_after_an_event_was_written_is_not_copied_for_it() {
        let (pc, fb) = (0x0880_0000u32, 0x0400_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        src.write_words(pc, &drawing(&[fb], 4));
        (src.written, src.event) = (20, Some(10));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, pc + 8, 1, 0], &mut frame, &mut src);
        let index = frame.snapshot.index_of(pc).unwrap();
        assert_eq!((frame.snapshot.written[index], frame.snapshot.fresh_lines[index]), (20, u16::MAX));
        src.event = Some(20);
        cap.handle_ring_event(EVENT_STALL_UPDATE, [1, pc + 12, 0, 0], &mut frame, &mut src);
        assert_eq!(frame.snapshot.fresh_lines[index], u16::MAX, "still the first copy");
        (src.written, src.event) = (21, Some(21));
        cap.handle_ring_event(EVENT_STALL_UPDATE, [1, pc + 16, 0, 0], &mut frame, &mut src);
        // The walk reads its list 256 bytes at a time.
        assert_eq!((frame.snapshot.written[index], frame.snapshot.fresh_lines[index]), (21, 0b1111), "only the lines read");
    }

    #[test]
    fn a_frame_that_draws_other_buffers_first_is_rendered() {
        let (pc, fb, bloom) = (0x0880_0000u32, 0x0400_0000u32, 0x0411_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        src.write_words(pc, &drawing(&[bloom, fb, bloom], 1));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 1, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!((frame.disposition, frame.rejected), (FrameDisposition::Render, 0));

        // Drawn into the other buffer only: the one shown is a frame old.
        frame.clear();
        src.write_words(pc, &drawing(&[bloom], 1));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 2, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.rejected, Reason::ShownLate.bit());
    }

    #[test]
    fn a_game_that_always_shows_a_buffer_a_frame_late_gets_the_one_it_drew() {
        let buffers = [0x0400_0000u32, 0x0408_8000, 0x0411_0000];
        let pc = 0x0880_0000u32;
        let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        let mut draw_and_show = |number: usize, draws: &[u32], shown: u32| {
            frame.clear();
            src.write_words(pc, &drawing(draws, 1));
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, number as u32, 0], &mut frame, &mut src);
            assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [shown, 512, 3, 1], &mut frame, &mut src));
            (frame.rejected, frame.display_address)
        };
        let results: Vec<_> = (1..8).map(|n| draw_and_show(n, &[buffers[n % 3]], buffers[(n - 1) % 3])).collect();
        // Once it is clear that it does, and which buffers it shows.
        assert_eq!(results[1].0, Reason::ShownLate.bit());
        assert_eq!(results[3..], [4, 5, 6, 7].map(|n| (0, buffers[n % 3])));
        // Not where two of them were drawn into, nor once it stops being late.
        assert_eq!(draw_and_show(8, &[buffers[2], buffers[0]], buffers[1]).0, Reason::ShownLate.bit());
        assert_eq!(draw_and_show(9, &[buffers[2]], buffers[2]), (0, buffers[2]));
        assert_eq!(draw_and_show(10, &[buffers[0]], buffers[2]).0, Reason::ShownLate.bit());
    }

    #[test]
    fn a_reused_id_drops_the_list_it_named_before() {
        let (stuck, pc, fb) = (0x0880_0000u32, 0x0880_2000u32, 0x0400_0000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        src.write_words(pc, &make_frame_list(fb, 0x0880_4000));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [stuck, stuck + 8, 5, 0], &mut frame, &mut src);
        // Waits behind it, then runs once the first one is gone.
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 6, 0], &mut frame, &mut src);
        assert_eq!(cap.draw_count, 0);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 5, 0], &mut frame, &mut src);
        assert_eq!((cap.draw_count, cap.queue_len), (2, 0));
        assert_eq!(frame.steps[1..3], [GeStep { kind: STEP_START, pc, stall: 0 }; 2]);
    }

    /// A loading screen as God of War's: the game's list, then a system
    /// dialog's between a save and a restore of the GE's state. Returns the
    /// frame's `rejected` and its list starts.
    fn dialog_frame(cap: &mut GeCapture, src: &mut MemSource, frame: &mut SealedFrame, id: &mut u32) -> (u32, usize) {
        let (context, fb) = (0x08A0_0000, 0x0400_0000);
        for list in [0x0880_2000, 0x0880_3000] {
            if list == 0x0880_3000 {
                cap.handle_ring_event(EVENT_GE_SAVE_CONTEXT, [context, 0, 0, 0], frame, src);
            }
            *id = (*id + 1) % 64;
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list, 0, *id, 0], frame, src);
        }
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [context, 0, 0, 0], frame, src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], frame, src));
        let starts = frame.steps[..frame.step_count as usize].iter().filter(|step| step.kind == STEP_START).count();
        let got = (frame.rejected, starts);
        frame.clear();
        got
    }

    fn dialog_setup() -> (MemSource, Box<GeCapture>, Box<SealedFrame>) {
        let mut src = MemSource::new();
        src.write_words(0x0880_2000, &make_frame_list(0x0400_0000, 0x0880_4000));
        src.write_words(0x0880_3000, &make_frame_list(0x0400_0000, 0x0880_4000));
        (src, Box::new(GeCapture::new()), Box::new(SealedFrame::new()))
    }

    /// A list whose last part was missed held up 32 frames of lists, and all
    /// ran in one frame once its id came round, with one save and restore.
    #[test]
    fn lists_do_not_pile_up_behind_one_whose_end_was_missed() {
        let (mut src, mut cap, mut frame) = dialog_setup();
        let mut id = 0;
        assert_eq!(dialog_frame(&mut cap, &mut src, &mut frame, &mut id), (0, 2));
        // Its next part never comes.
        id = 3;
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_2000, 0x0880_2008, id, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
        frame.clear();
        for number in 0..70 {
            let (rejected, starts) = dialog_frame(&mut cap, &mut src, &mut frame, &mut id);
            assert!(rejected != 0 || starts == 2, "frame {number}: {starts} lists in a frame that is shown");
            if number > 0 {
                assert!(starts == 2, "frame {number} rejected {rejected:x}, {starts} lists");
            }
            if cap.take_state_request() {
                state_check_block(&mut src, 0x0870_0000);
                cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 1, 0, 0], &mut frame, &mut src);
            }
        }
        assert_eq!(dialog_frame(&mut cap, &mut src, &mut frame, &mut id), (0, 2));
    }

    /// Whatever shows that the GE is past a list drops it, and what waits
    /// behind it from earlier frames, but not the frame's own lists.
    #[test]
    fn a_missed_list_goes_once_the_ge_is_known_to_be_past_it() {
        let (stuck, list, context, fb) = (0x0880_2000u32, 0x0880_3000u32, 0x08A0_0000u32, 0x0400_0000u32);
        for past in [(EVENT_GE_SAVE_CONTEXT, [context, 0, 0, 0]), (EVENT_GE_STATE, [0x0870_0000, 1, 0, 0]), (EVENT_LIST_ENQUEUE, [list, 0, 1, 0])] {
            let (mut src, mut cap, mut frame) = dialog_setup();
            state_check_block(&mut src, 0x0870_0000);
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [stuck, stuck + 8, 1, 0], &mut frame, &mut src);
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list, 0, 2, 0], &mut frame, &mut src);
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src);
            assert_eq!(frame.rejected, Reason::ListWaiting.bit());
            frame.clear();
            // This frame's list waits too, then runs alone.
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list, 0, 3, 0], &mut frame, &mut src);
            assert_eq!((cap.queue_len, cap.draw_count), (3, 0));
            cap.handle_ring_event(past.0, past.1, &mut frame, &mut src);
            let own = 1 + (past.0 == EVENT_LIST_ENQUEUE) as u32;
            assert_eq!((cap.queue_len, cap.draw_count), (0, own), "event {}", past.0);
        }
        // A save that failed says the GE was busy.
        let (mut src, mut cap, mut frame) = dialog_setup();
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [stuck, stuck + 8, 1, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_GE_SAVE_CONTEXT, [context, 0x8000_0021, 0, 0], &mut frame, &mut src);
        assert_eq!(cap.queue_len, 1);
    }

    #[test]
    fn a_list_that_holds_up_others_makes_the_ge_be_asked() {
        let (mut src, mut cap, mut frame) = dialog_setup();
        let mut asked = Vec::new();
        for number in 0..5 {
            let stall = if number == 0 { 0x0880_2008 } else { 0 };
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_2000, stall, 10 + number, 0], &mut frame, &mut src);
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
            frame.clear();
            asked.push(cap.take_state_request());
        }
        assert_eq!(asked, [false, false, false, true, false]);
    }

    /// After a loss: no list of before it, the GE asked at once, and again at
    /// once when the answer came between a save and its restore.
    #[test]
    fn lost_events_cost_few_frames() {
        let (mut src, mut cap, mut frame) = dialog_setup();
        state_check_block(&mut src, 0x0870_0000);
        let mut id = 0;
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_2000, 0x0880_2008, 9, 0], &mut frame, &mut src);
        cap.note_dropped_events(7);
        assert_eq!(cap.queue_len, 0);
        assert!(cap.take_state_request());
        assert_ne!(dialog_frame(&mut cap, &mut src, &mut frame, &mut id).0 & Reason::EventsLost.bit(), 0);
        // The answer to that request, after a save of the uncertain state.
        cap.handle_ring_event(EVENT_GE_SAVE_CONTEXT, [0x08A0_0000, 0, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 1, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [0x08A0_0000, 0, 0, 0], &mut frame, &mut src);
        assert_eq!(dialog_frame(&mut cap, &mut src, &mut frame, &mut id).0, Reason::StateUnknown.bit());
        assert!(cap.take_state_request());
        cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 2, 0, 0], &mut frame, &mut src);
        assert_eq!(dialog_frame(&mut cap, &mut src, &mut frame, &mut id), (0, 2));
        // Without end it is not asked every frame.
        let mut asked = 0;
        for _ in 0..30 {
            cap.note_sync_timeout();
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
            frame.clear();
            if cap.take_state_request() {
                asked += 1;
                cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 2, 0, 0], &mut frame, &mut src);
            }
        }
        assert!((4..=8).contains(&asked), "{asked}");
    }

    /// The rest of a list the frame before ended in is started where it was:
    /// that frame's snapshot is gone, and ge-gxm would skip a bare resume.
    #[test]
    fn a_list_open_at_the_flip_goes_on_in_the_next_frame() {
        let (pc, fb0, fb1) = (0x0880_0000u32, 0x0400_0000u32, 0x0408_8000u32);
        let mut src = MemSource::new();
        let mut cap = GeCapture::new();
        let mut frame = SealedFrame::new();
        src.write_words(pc, &drawing(&[fb0, fb1], 1));
        let half = pc + 4 * (drawing(&[fb0], 1).len() as u32 - 2);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, half, 1, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb0, 512, 3, 1], &mut frame, &mut src));
        assert_eq!((frame.rejected, frame.draw_count), (0, 1));
        frame.clear();
        cap.handle_ring_event(EVENT_STALL_UPDATE, [1, 0, 0, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb1, 512, 3, 1], &mut frame, &mut src));
        assert_eq!((frame.rejected, frame.draw_count), (0, 1));
        assert_eq!(frame.steps[0], GeStep { kind: STEP_START, pc: half, stall: 0 });
    }

    #[test]
    fn state_sync_prefix_emits_only_supported_opcodes() {
        let mut ge = GeState::new();
        ge.set_register(Command(cmd(op::FRAMEBUFFER_PIXEL_FORMAT, 3)));
        ge.set_register(Command(cmd(op::SCISSOR_2, (271 << 10) | 479)));
        ge.set_register(Command(cmd(0x15, 0x1234))); // invalid non-zero region1 must be skipped
        let mut list = [0u32; MAX_SYNC_WORDS];
        let mut clut = [0u32; MAX_SYNC_CLUT_WORDS];
        let (words, clut_words) = emit_state_sync_list(&ge, 0, &[], &mut list, &mut clut);
        assert!(words > 10);
        assert_eq!(clut_words, 0);
        for &w in &list[..words as usize] {
            let op = (w >> 24) as u8;
            let data = w & 0x00FF_FFFF;
            if is_sync_register(op) {
                assert!(sync_register_ok(op, data), "bad sync cmd {:#010x}", w);
            }
        }
        assert_eq!(list[words as usize - 2], cmd(op::FINISH, 0));
        assert_eq!(list[words as usize - 1], cmd(op::END, 0));
    }

    #[test]
    fn read_range_spans_page_boundaries_and_overflow_marks_fallback() {
        let mut snap = PageSnapshot::new();
        let mut p0 = [0u8; PAGE_SIZE];
        let mut p1 = [0u8; PAGE_SIZE];
        p0[PAGE_SIZE - 4..].copy_from_slice(&0x1122_3344u32.to_le_bytes());
        p1[..4].copy_from_slice(&0x5566_7788u32.to_le_bytes());
        // Not side by side: those are read in place.
        assert!(snap.insert_page(0x0880_0400, &p1));
        assert!(snap.insert_page(0x0880_0000, &p0));
        let mut staging = [0u8; 16];
        let (ptr, used) = snap.read_range(0, 0x0880_03FC, 8, &mut staging).unwrap();
        assert!(used);
        let got = unsafe { core::slice::from_raw_parts(ptr, 8) };
        assert_eq!(&got[..4], &0x1122_3344u32.to_le_bytes());
        assert_eq!(&got[4..], &0x5566_7788u32.to_le_bytes());

        // Single-page read is zero-copy.
        let (_, used_single) = snap.read_range(0, 0x0880_0000, 16, &mut staging).unwrap();
        assert!(!used_single);
    }

    #[test]
    fn canonical_evidence_hashes_are_deterministic_and_sensitive() {
        let mut f = SealedFrame::new();
        f.display_address = 0x0400_0000;
        let list_pc = 0x0880_0000u32;
        let mut page = [0u8; PAGE_SIZE];
        let words = [
            cmd(op::DEPTH_BUFFER_POINTER, 0x11_0000),
            cmd(op::DEPTH_BUFFER_WIDTH, 0x04_0200),
            cmd(op::FINISH, 0),
            cmd(op::END, 0),
        ];
        for (i, w) in words.iter().enumerate() {
            page[i * 4..(i + 1) * 4].copy_from_slice(&w.to_le_bytes());
        }
        assert!(f.snapshot.insert_page(list_pc, &page));
        assert!(f.push_step(GeStep { kind: STEP_START, pc: list_pc, stall: 0 }));

        let in1 = f.canonical_input_sha256();
        let (tr1, daddr, dstride) = f.canonical_trace_sha256();
        assert_eq!(daddr, 0x0411_0000);
        assert_eq!(dstride, 512);
        assert_eq!(in1, f.canonical_input_sha256());
        assert_eq!(tr1, f.canonical_trace_sha256().0);

        // Mutating a command word changes both input and trace digests.
        assert!(f.snapshot.patch_words(list_pc, &[cmd(op::DEPTH_BUFFER_POINTER, 0x12_0000)]));
        assert_ne!(in1, f.canonical_input_sha256());
        let (tr2, daddr2, _) = f.canonical_trace_sha256();
        assert_ne!(tr1, tr2);
        assert_eq!(daddr2, 0x0412_0000);
    }

    #[test]
    fn canonical_render_input_ignores_unrelated_page_bytes_and_tracks_assets() {
        let mut f = SealedFrame::new();
        f.display_address = 0x0400_0000;
        let list_pc = 0x0880_0000u32;
        let vaddr = list_pc + 0x100;
        let iaddr = list_pc + 0x140;
        let taddr = list_pc + 0x200;
        let caddr = list_pc + 0x300;
        let xaddr = list_pc + 0x380;
        let mut page = [0u8; PAGE_SIZE];
        let words = [
            // Indexed U8, through-mode, COL_8888 | POS_32F (16B/vertex).
            cmd(op::VERTEX_TYPE, 0x0080_019c | (1 << 11)),
            cmd(op::BASE, 0x0008_0000),
            cmd(op::VERTEX_ADDRESS, vaddr & 0x00FF_FFFF),
            cmd(op::INDEX_ADDRESS, iaddr & 0x00FF_FFFF),
            cmd(op::TEXTURE_MAP_ENABLE, 1),
            cmd(op::TEXTURE_MODE, 0),
            cmd(op::TEXTURE_FORMAT, 3), // RGBA8888
            cmd(op::TEXTURE_ADDRESS_0, taddr & 0x00FF_FFFF),
            cmd(op::TEXTURE_BUFFER_WIDTH_0, ((taddr >> 8) & 0x000F_0000) | 8),
            cmd(op::TEXTURE_SIZE_0, 0x0303), // 8x8
            cmd(op::CLUT_ADDRESS, caddr & 0x00FF_FFFF),
            cmd(op::CLUT_ADDRESS_UPPER, (caddr >> 8) & 0x000F_0000),
            cmd(op::CLUT_LOAD, 1), // 1 block = 32 bytes
            cmd(op::PRIM, (3 << 16) | 3),
            cmd(op::TRANSFER_SOURCE, xaddr & 0x00FF_FFFF),
            cmd(op::TRANSFER_SOURCE_WIDTH, ((xaddr >> 8) & 0x00FF_0000) | 8),
            cmd(op::TRANSFER_SOURCE_POSITION, 0),
            cmd(op::TRANSFER_SIZE, (1 << 10) | 3), // 4x2 pixels
            cmd(op::TRANSFER_START, 1), // 4 bpp
            cmd(op::FINISH, 0),
            cmd(op::END, 0),
        ];
        for (i, w) in words.iter().enumerate() {
            page[i * 4..(i + 1) * 4].copy_from_slice(&w.to_le_bytes());
        }
        // Index buffer [0, 2, 0] references vertex 0 and 2 (leaves vertex 1 unused).
        page[0x140] = 0;
        page[0x141] = 2;
        page[0x142] = 0;
        // Put recognizable non-zero bytes in accessed regions.
        page[0x100] = 0x11; // vertex 0
        page[0x120] = 0x22; // vertex 2
        page[0x200] = 0x33; // texture byte
        page[0x300] = 0x44; // CLUT byte
        page[0x380] = 0x55; // transfer row 0
        page[0x3A0] = 0x66; // transfer row 1 (stride 8 * 4B = 32B)
        assert!(f.snapshot.insert_page(list_pc, &page));
        assert!(f.push_step(GeStep { kind: STEP_START, pc: list_pc, stall: 0 }));

        let base_raw = f.canonical_input_sha256();
        let base_ren = f.canonical_render_input_sha256();
        assert_eq!(base_ren, f.canonical_render_input_sha256());

        // Mutating unrelated .bss byte on the same 1 KiB page changes raw input
        // but leaves canonical_render_input_sha256 invariant.
        page[0x3F0] ^= 0xFF;
        // Also mutating unreferenced vertex 1 leaves render input invariant.
        page[0x110] ^= 0xAA;
        f.snapshot.clear();
        assert!(f.snapshot.insert_page(list_pc, &page));
        assert_ne!(base_raw, f.canonical_input_sha256());
        assert_eq!(base_ren, f.canonical_render_input_sha256());

        // Mutating each rendering-relevant asset changes render input.
        for offset in [0x00usize, 0x100, 0x120, 0x141, 0x200, 0x300, 0x380, 0x3A0] {
            let mut mutated = page;
            mutated[offset] ^= 0x01;
            f.snapshot.clear();
            assert!(f.snapshot.insert_page(list_pc, &mutated));
            assert_ne!(base_ren, f.canonical_render_input_sha256(), "offset {offset:#x} must affect render input");
        }
    }

    fn harvest<'a>(snapshot: &'a mut PageSnapshot, source: &'a mut MemSource) -> HarvestMemory<'a, MemSource> {
        HarvestMemory { snapshot, source, called: &[], called_count: 0, read_failed: false, data_failed: false, last_page: (EMPTY_KEY, 0), checks: Box::leak(Box::new(TextureChecks::new())), stall: 0, waiting: (0, 0), before: Box::leak(Box::new(UsedPages::new())), follows_only: false }
    }

    const FONT: u32 = 0x0890_0000;

    /// A frame that draws from the 128x128 8-bit texture at `FONT` for each of
    /// `glyphs`, written into it (address, word) just before its draw.
    fn draw_glyphs(src: &mut MemSource, cap: &mut GeCapture, frame: &mut SealedFrame, glyphs: &[(u32, u32)], flush: bool) {
        let (pc, fb) = (0x0880_0000u32, 0x0400_0000u32);
        let mut words = make_frame_list(fb, 0x0880_4000);
        words.truncate(words.len() - 3);
        words.extend([
            cmd(op::TEXTURE_MAP_ENABLE, 1),
            cmd(op::TEXTURE_FORMAT, 5),
            cmd(op::TEXTURE_ADDRESS_0, FONT),
            cmd(op::TEXTURE_BUFFER_WIDTH_0, (FONT >> 8) & 0x0F_0000 | 128),
            cmd(op::TEXTURE_SIZE_0, 7 << 8 | 7),
        ]);
        let mut sent = 0;
        for (number, &(address, word)) in glyphs.iter().enumerate() {
            if flush {
                words.push(cmd(TEXTURE_FLUSH, 0));
            }
            words.push(cmd(op::PRIM, (3 << 16) | 3));
            if number + 1 == glyphs.len() {
                words.extend([cmd(op::FINISH, 0), cmd(op::END, 0)]);
            }
            src.write_words(address, &[word]);
            src.write_words(pc + 4 * sent as u32, &words[sent..]);
            let stall = pc + 4 * words.len() as u32;
            let event = if sent == 0 { (EVENT_LIST_ENQUEUE, [pc, stall, 1, 0]) } else { (EVENT_STALL_UPDATE, [1, stall, 0, 0]) };
            cap.handle_ring_event(event.0, event.1, frame, src);
            sent = words.len();
        }
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], frame, src));
        assert_eq!((frame.rejected, frame.draw_count), (0, glyphs.len() as u32));
    }

    fn word_in(frame: &SealedFrame, version: u32, address: u32) -> u32 {
        let page = frame.snapshot.find_page_in(address, version).unwrap();
        let at = address as usize % PAGE_SIZE;
        u32::from_le_bytes([page[at], page[at + 1], page[at + 2], page[at + 3]])
    }

    fn memory_steps(frame: &SealedFrame) -> Vec<GeStep> {
        frame.steps[..frame.step_count as usize].iter().copied().filter(|step| step.kind == STEP_MEMORY).collect()
    }

    fn held_word(frame: &SealedFrame, address: u32) -> u32 {
        let mut bytes = [0u8; 4];
        assert!(frame.snapshot.copy_into(address, &mut bytes));
        u32::from_le_bytes(bytes)
    }

    #[test]
    fn glyphs_added_between_two_draws_are_captured() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), GeCapture::new(), SealedFrame::new());
        let glyphs: Vec<(u32, u32)> = (0..12).map(|glyph| (FONT + glyph * 1088, 0x1111_1111 * (glyph + 1))).collect();
        draw_glyphs(&mut src, &mut cap, &mut frame, &glyphs, true);
        for &(address, word) in &glyphs {
            assert_eq!(held_word(&frame, address), word);
        }
        // The first draw had only the first glyph.
        assert_eq!(word_in(&frame, 0, glyphs[0].0), glyphs[0].1);
        assert_eq!(word_in(&frame, 0, glyphs[1].0), 0);
        assert_eq!(frame.snapshot.versions(), (11, 0));
        assert!(memory_steps(&frame).iter().all(|step| step.stall != 0), "ge-gxm has to look at its textures again");
    }

    #[test]
    fn a_texture_rewritten_for_each_draw_has_a_version_for_each() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), GeCapture::new(), SealedFrame::new());
        draw_glyphs(&mut src, &mut cap, &mut frame, &[(FONT, 1), (FONT, 2), (FONT, 3)], true);
        assert_eq!([0, 1, 2].map(|version| word_in(&frame, version, FONT)), [1, 2, 3]);
        let kinds: Vec<u32> = frame.steps[..frame.step_count as usize].iter().map(|step| step.kind).collect();
        assert_eq!(kinds, [STEP_START, STEP_MEMORY, STEP_RESUME, STEP_MEMORY, STEP_RESUME]);
        assert_eq!(frame.steps[0].stall, frame.steps[0].pc + 4 * 14, "the first draw ends where the game sent it");
    }

    #[test]
    fn noted_pages_give_what_looking_them_up_gives() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), GeCapture::new(), SealedFrame::new());
        draw_glyphs(&mut src, &mut cap, &mut frame, &[(FONT, 1), (FONT, 2), (FONT, 3)], true);
        let mut held: Vec<u32> = frame.snapshot.addresses[..frame.snapshot.page_count()].to_vec();
        // Pages that aren't there, among them one that shares FONT's place.
        held.extend([FONT + (FOUND_PAGES * PAGE_SIZE) as u32, 0x0BFF_D000, SYNC_LIST_PC, SYNC_CLUT_ADDR]);
        let mut found = FoundPages::new();
        let (mut one, mut other) = ([0u8; 64], [0u8; 64]);
        let mut seed = 1u32;
        let mut reads = 0;
        for _ in 0..20_000 {
            seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
            let page = held[(seed >> 8) as usize % held.len()];
            let phys = page + (seed >> 16 & 0xFFC);
            let (version, len) = (seed >> 4 & 3, [4, 16, 64][(seed >> 28) as usize % 3]);
            let expected = frame.read_sync_or_snapshot(version, phys, len, &mut one).map(|at| unsafe { core::slice::from_raw_parts(at, len).to_vec() });
            let noted = frame.read_noting(&mut found, version, phys, len, &mut other).map(|at| unsafe { core::slice::from_raw_parts(at, len).to_vec() });
            assert_eq!(noted, expected, "{phys:08x} version {version}, {len} bytes");
            reads += noted.is_some() as u32;
        }
        assert!(found.looked_up > 0 && found.looked_up < reads, "{} of {reads}", found.looked_up);
    }

    #[test]
    fn a_texture_the_ge_still_has_cached_is_not_copied_again() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), GeCapture::new(), SealedFrame::new());
        draw_glyphs(&mut src, &mut cap, &mut frame, &[(FONT, 1), (FONT + 64, 2)], false);
        assert_eq!(held_word(&frame, FONT + 64), 0);
    }

    #[test]
    fn textures_that_stay_the_same_are_looked_at_less_and_less() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), GeCapture::new(), SealedFrame::new());
        let looks = |src: &MemSource| src.copies.iter().filter(|copy| **copy == (FONT, 16)).count();
        let same = [(0x0890_8000, 1); 40];
        for _ in 0..30 {
            draw_glyphs(&mut src, &mut cap, &mut frame, &same, true);
            frame.clear();
        }
        // 30 first copies, and looks after 1, 2, 4 ... uses out of 1170.
        assert!((30 + 8..30 + 13).contains(&looks(&src)), "{}", looks(&src));
        // One that changes is found in the end, and from then on at once.
        for frame_number in 0..12u32 {
            let glyphs: Vec<(u32, u32)> = (0..40).map(|glyph| (FONT + glyph * 64, frame_number * 100 + glyph + 1)).collect();
            draw_glyphs(&mut src, &mut cap, &mut frame, &glyphs, true);
            if frame_number > 7 {
                assert_eq!(held_word(&frame, FONT + 39 * 64), frame_number * 100 + 40);
            }
            frame.clear();
        }
    }

    #[test]
    fn looking_again_at_textures_has_a_limit_per_frame() {
        let mut checks = TextureChecks::new();
        let looks = (0..100u32).filter(|&texture| checks.is_due(0x0900_0000 + texture * 0x1_0000, 64 * 1024)).count();
        assert_eq!(looks, MAX_RECHECKED_BYTES / (64 * 1024));
        checks.start_frame();
        assert!(checks.is_due(0x0980_0000, 64 * 1024));
    }

    /// One large copy out of PSP memory is several times faster than many
    /// small ones, and most draws use a texture the snapshot holds already.
    #[test]
    fn a_texture_is_as_long_as_the_renderer_reads_it() {
        let bytes = |format, swizzled, buffer_width, width, height| {
            texture_bytes_for_level(&TextureDescriptor {
                address: 0x0880_0000,
                buffer_width,
                width,
                height,
                format,
                swizzled,
                ..texture::describe_current_texture(&GeState::new())
            })
        };
        use texture::format::*;
        assert_eq!(bytes(ABGR8888, 0, 512, 512, 256), 512 * 256 * 4);
        assert_eq!(bytes(CLUT8, 1, 512, 64, 12), 512 * 16);
        // Wider than its buffer: the last row runs on.
        assert_eq!(bytes(ABGR5551, 0, 64, 128, 32), 64 * 32 * 2 + 64 * 2);
        // A swizzled one goes on block by block: 592 bytes of a row in the
        // buffer, 1024 read (seen in God of War).
        assert_eq!(bytes(ABGR8888, 1, 148, 256, 128), 79232);
        // Part of a chunk, and none: a row takes one chunk at least.
        assert_eq!(bytes(CLUT8, 0, 20, 16, 4), 16 * 4);
        assert_eq!(bytes(CLUT4, 0, 0, 32, 4), 16 * 4);
    }

    #[test]
    fn a_texture_is_copied_in_one_piece_and_once() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        source.write_words(0x0890_1400, &[7]);
        source.write_words(0x0890_2C00, &[9]);
        let mut memory = harvest(&mut snapshot, &mut source);
        assert_eq!(memory.read_u32(0x0890_1400), Some(7));
        for _ in 0..3 {
            memory.hold(0x0890_0000, 0x4000);
        }
        assert!(!memory.read_failed);
        assert_eq!(memory.read_u32(0x0890_2C00), Some(9));
        // Around the page held before.
        assert_eq!(source.copies, [(0x0890_1400, 1), (0x0890_0000, 5), (0x0890_1800, 10)]);
        assert_eq!(snapshot.page_count(), 16);
    }

    /// 24 draws of one page each, the first 16 in a mixed order side by side,
    /// the others 8 pages apart.
    fn model_list(vertices: u32) -> Vec<u32> {
        let mut list = vec![cmd(op::BASE, vertices >> 8 & 0x0F_0000), cmd(op::VERTEX_TYPE, 3 << 7)];
        for draw in 0..24 {
            let page = if draw < 16 { draw * 7 % 16 } else { 8 * draw };
            list.extend([cmd(op::VERTEX_ADDRESS, vertices + page * PAGE_SIZE as u32), cmd(op::PRIM, 4 << 16 | 80)]);
        }
        list.extend([cmd(op::FINISH, 0), cmd(op::END, 0)]);
        list
    }

    fn vertex_copies(src: &mut MemSource, vertices: u32) -> Vec<(u32, usize)> {
        src.copies.drain(..).filter(|copy| copy.0 >= vertices).collect()
    }

    #[test]
    fn pages_a_frame_used_side_by_side_are_copied_at_once_later() {
        const VERTICES: u32 = 0x0890_0000;
        let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        src.write_words(0x0880_0000, &model_list(VERTICES));
        let mut copies = Vec::new();
        for number in 0..5u32 {
            frame.clear();
            src.write_words(VERTICES + 5 * PAGE_SIZE as u32, &[number]);
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_0000, 0, 1, 0], &mut frame, &mut src);
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
            assert_eq!(frame.snapshot.page_count(), 25);
            assert_eq!(frame.snapshot.find_page(VERTICES + 5 * PAGE_SIZE as u32).unwrap()[..4], number.to_le_bytes());
            copies.push(vertex_copies(&mut src, VERTICES).len());
        }
        // The third frame knows the first one's pages: games often change
        // between two places.
        assert_eq!(copies, [24, 24, 9, 9, 9]);
    }

    #[test]
    fn pages_side_by_side_are_read_where_they_are() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        let words: Vec<u32> = (0..2048).collect();
        source.write_words(0x0890_0000, &words);
        let mut memory = harvest(&mut snapshot, &mut source);
        // Pages 0 to 2 in one piece, 3 behind another one.
        memory.hold(0x0890_0000, 0xC00);
        memory.hold(0x08A0_0000, 4);
        memory.hold(0x0890_0C00, 0x400);
        let read = |snapshot: &PageSnapshot, version: u32, from: u32, words: u32| {
            let mut staging = [0u8; 0x1000];
            let (bytes, is_copy) = snapshot.read_range(version, 0x0890_0000 + 4 * from, 4 * words as usize, &mut staging).unwrap();
            let bytes = unsafe { core::slice::from_raw_parts(bytes, 4 * words as usize) };
            let read: Vec<u32> = bytes.chunks(4).map(|word| u32::from_le_bytes(word.try_into().unwrap())).collect();
            (read, is_copy)
        };
        assert_eq!(read(&snapshot, 0, 3, 765), ((3..768).collect(), false));
        assert_eq!(read(&snapshot, 0, 3, 766), ((3..769).collect(), true));
        assert_eq!(snapshot.read_range(0, 0x0890_0000, 0x1400, &mut [0u8; 0x1400]), None);
        // A new version of page 1: only the reads before it find it in place.
        snapshot.start_event(true);
        let index = snapshot.index_of(0x0890_0400).unwrap();
        snapshot.store(index, 0, &7u32.to_le_bytes(), 0);
        assert_eq!(read(&snapshot, 0, 0, 768), ((0..768).collect(), false));
        let mut newer: Vec<u32> = (0..768).collect();
        newer[256] = 7;
        assert_eq!(read(&snapshot, 1, 0, 768), (newer, true));
    }

    #[test]
    fn a_frame_only_followed_leaves_the_same_state_and_holds_no_vertices() {
        const VERTICES: u32 = 0x0890_0000;
        const PALETTE: u32 = 0x08A0_0000;
        let mut results = Vec::new();
        for follows_only in [false, true] {
            let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
            let mut list = make_frame_list(0x0400_0000, VERTICES);
            let end = list.split_off(list.len() - 2);
            // A palette, and a texture in video memory.
            list.extend([cmd(op::CLUT_ADDRESS, PALETTE & 0xFF_FFFF), cmd(op::CLUT_ADDRESS_UPPER, 0x08_0000), cmd(op::CLUT_LOAD, 2)]);
            list.extend([cmd(op::TEXTURE_MAP_ENABLE, 1), cmd(op::TEXTURE_FORMAT, 3), cmd(op::TEXTURE_ADDRESS_0, 0x10_0000), cmd(op::TEXTURE_BUFFER_WIDTH_0, 0x04_0040), cmd(op::TEXTURE_SIZE_0, 0x0606), cmd(op::PRIM, 6 << 16 | 2)]);
            list.extend(end);
            src.write_words(0x0880_0000, &list);
            src.write_words(PALETTE, &[0x1234_5678; 16]);
            let mut run = |cap: &mut GeCapture, frame: &mut SealedFrame, src: &mut MemSource| {
                frame.clear();
                cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_0000, 0, 1, 0], frame, src);
                assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], frame, src));
                assert_eq!(frame.rejected, 0);
            };
            cap.follow_only(follows_only, false);
            run(&mut cap, &mut frame, &mut src);
            assert_eq!(frame.snapshot.find_page(VERTICES).is_some(), !follows_only);
            assert_eq!(frame.snapshot.find_page(0x0410_0000).is_some(), !follows_only);
            // Asked for either way, for the frames after it.
            let asked: u32 = src.vram_notes.iter().filter(|note| note.0 >= 0x0410_0000).map(|note| note.1).sum();
            assert_eq!(asked, 64 * 64 * 4);
            // Nobody was told yet that a new session began.
            assert_eq!(cap.session_reset_pending, follows_only);
            cap.follow_only(false, false);
            run(&mut cap, &mut frame, &mut src);
            assert_eq!(frame.session_reset, follows_only);
            assert!(frame.snapshot.find_page(VERTICES).is_some());
            results.push((frame.sync_list[..frame.sync_words as usize].to_vec(), frame.sync_clut[..frame.sync_clut_words as usize].to_vec(), frame.draw_count, frame.first_draw_fb));
        }
        assert!(results[0].1.starts_with(&[0x1234_5678; 16]));
        assert_eq!(results[0], results[1]);
    }

    /// The PSP side's block for a GE in this state.
    fn block_of(ge: &GeState, clut_load: u32) -> Vec<u32> {
        use crate::event_ring::{GE_STATE_BONES, GE_STATE_PROJECTION, GE_STATE_TEXGEN, GE_STATE_VIEW, GE_STATE_WORLD};
        let mut block = vec![0; GE_STATE_WORDS];
        for (opcode, &data) in ge.registers().iter().enumerate() {
            block[opcode] = cmd(opcode as u8, data);
        }
        block[op::CLUT_LOAD as usize] = cmd(op::CLUT_LOAD, clut_load);
        let matrices = &ge.matrices;
        for (at, matrix) in [(GE_STATE_BONES, &matrices.bones[..]), (GE_STATE_WORLD, &matrices.world), (GE_STATE_VIEW, &matrices.view), (GE_STATE_PROJECTION, &matrices.projection), (GE_STATE_TEXGEN, &matrices.texgen)] {
            for (word, value) in block[at..].iter_mut().zip(matrix) {
                *word = value.to_bits() >> 8;
            }
        }
        block
    }

    /// A frame's list: registers, matrices and a palette that are its own.
    fn asked_list(number: u32) -> Vec<u32> {
        let mut list = make_frame_list(0x0400_0000, 0x0890_0000);
        let end = list.split_off(list.len() - 2);
        list.extend([cmd(op::CLUT_ADDRESS, 0xA0_0000 + number % 5 * 64), cmd(op::CLUT_ADDRESS_UPPER, 0x08_0000), cmd(op::CLUT_LOAD, 1 + number % 2)]);
        list.extend([cmd(op::MATERIAL_AMBIENT, number), cmd(op::FOG_COLOR, 3 * number), cmd(op::WORLD_MATRIX_NUMBER, 0)]);
        list.extend((0..12).map(|i| cmd(op::WORLD_MATRIX_DATA, ((number + i) as f32).to_bits() >> 8)));
        list.extend([cmd(op::TEXTURE_MAP_ENABLE, 1), cmd(op::TEXTURE_FORMAT, 3), cmd(op::TEXTURE_ADDRESS_0, 0x10_0000), cmd(op::TEXTURE_BUFFER_WIDTH_0, 0x04_0040), cmd(op::TEXTURE_SIZE_0, 0x0606), cmd(op::PRIM, 6 << 16 | 2)]);
        // Any registers a frame may leave, and parts of matrices.
        let mut random = number.wrapping_mul(0x9E37_79B9) | 1;
        let mut next = || {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            random >> 4
        };
        for _ in 0..next() % 40 {
            let (opcode, data) = (next() as u8, next() & 0xFF_FFFF);
            let is_free = is_sync_register(opcode) && sync_register_ok(opcode, data) && !matches!(opcode, op::VERTEX_TYPE | op::TEXTURE_MAP_ENABLE | 0x9C | 0x9D | 0xA0..=0xC9);
            if is_free {
                list.push(cmd(opcode, data));
            }
            if next() % 8 == 0 {
                let (numbers, count) = [(op::BONE_MATRIX_NUMBER, 96), (op::VIEW_MATRIX_NUMBER, 12), (op::PROJECTION_MATRIX_NUMBER, 16), (op::TEXGEN_MATRIX_NUMBER, 12)][next() as usize % 4];
                list.push(cmd(numbers, next() % count));
                list.push(cmd(numbers + 1, next() & 0xFF_FFFF));
            }
        }
        list.extend(end);
        list
    }

    /// Two captures of one game, of which three in four frames are only
    /// followed; one may ask for the GE's state. Every whole frame must be
    /// the same. `answers`: when the PSP side answers, 0 before the flip, 1
    /// after it, 2 with a wrong register.
    fn play_asking(frames: u32, answers: impl Fn(u32) -> u32) -> AskCounts {
        const BLOCK: u32 = 0x0870_0000;
        let mut src = MemSource::new();
        for i in 0..5 {
            src.write_words(0x08A0_0000 + i * 64, &[0x1111_0000 * i + 7; 16]);
        }
        let mut both = [false, true].map(|_| (Box::new(GeCapture::new()), Box::new(SealedFrame::new())));
        for number in 0..frames {
            let list = 0x0880_0000 + number % 2 * 0x1_0000;
            src.write_words(list, &asked_list(number));
            let follows_only = number % 4 != 0;
            let wants = [0, 1].map(|index| {
                both[index].0.follow_only(follows_only, index == 1);
                both[index].0.take_state_request()
            });
            let flip = [0x0400_0000, 512, 3, 1];
            let mut done = Vec::new();
            for (cap, frame) in &mut both {
                frame.clear();
                cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list, 0, 1, 0], frame, &mut src);
            }
            let mut block = block_of(&both[0].0.ge, 1 + number % 2);
            if answers(number) == 2 {
                block[op::FOG_COLOR as usize] ^= 0x10_0000;
            }
            src.write_words(BLOCK, &block);
            for (index, (cap, frame)) in both.iter_mut().enumerate() {
                if wants[index] && answers(number) != 1 && index == 1 {
                    cap.handle_ring_event(EVENT_GE_STATE, [BLOCK, 1, 0, 300], frame, &mut src);
                }
                assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, flip, frame, &mut src));
                assert_eq!(frame.rejected, 0, "frame {number}");
                // Nobody draws the others.
                if !follows_only {
                    let sync = (frame.sync_list[..frame.sync_words as usize].to_vec(), frame.sync_clut[..frame.sync_clut_words as usize].to_vec());
                    done.push((sync, frame.canonical_render_input_sha256(), frame.draw_count));
                }
            }
            assert!(follows_only || answers(number) == 2 || done[0] == done[1], "frame {number}");
        }
        both[1].0.take_ask_counts()
    }

    #[test]
    fn frames_after_one_whose_list_was_not_read_are_the_same() {
        let counts = play_asking(4000, |_| 0);
        // 3,000 followed: a check, then one after every 32.
        assert_eq!((counts.left_out, counts.late, counts.checked, counts.differed), (2909, 0, 91, 0));
        assert_eq!(counts.psp_us, 300 * counts.answers);
    }

    #[test]
    fn a_late_answer_means_that_the_list_is_read() {
        let counts = play_asking(400, |number| (number > 20) as u32);
        assert!(counts.left_out < 20 && (3..12).contains(&counts.late), "{counts:?}");
        // Now and then.
        let counts = play_asking(400, |number| (number % 50 == 10) as u32);
        assert!(counts.left_out > 200 && counts.late > 3, "{counts:?}");
    }

    #[test]
    fn a_wrong_answer_is_found_before_a_list_is_left_out() {
        let counts = play_asking(200, |_| 2);
        assert_eq!((counts.left_out, counts.checked), (0, counts.differed));
        assert_eq!(counts.register.0, op::FOG_COLOR);
    }

    #[test]
    fn a_second_list_or_a_saved_context_needs_the_first() {
        for second in [(EVENT_LIST_ENQUEUE, [0x0881_0000, 0, 2, 0]), (EVENT_GE_SAVE_CONTEXT, [0x08B0_0000, 0, 0, 0])] {
            let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
            src.write_words(0x0880_0000, &asked_list(1));
            src.write_words(0x0881_0000, &asked_list(2));
            cap.asks.checked(None);
            cap.follow_only(true, true);
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_0000, 0, 1, 0], &mut frame, &mut src);
            assert!(cap.is_put_aside && cap.draw_count == 0);
            cap.handle_ring_event(second.0, second.1, &mut frame, &mut src);
            assert!(!cap.is_put_aside && cap.queue_len == 0 && cap.draw_count > 0);
            assert_eq!(cap.ge.register(op::MATERIAL_AMBIENT), if second.0 == EVENT_LIST_ENQUEUE { 2 } else { 1 });
        }
    }

    #[test]
    fn video_memory_stays_asked_for_while_no_list_is_read() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        src.write_words(0x0880_0000, &asked_list(1));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_0000, 0, 1, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
        frame.clear();
        src.vram_notes.clear();
        cap.asks.checked(None);
        cap.follow_only(true, true);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_0000, 0, 1, 0], &mut frame, &mut src);
        assert!(src.vram_notes.is_empty());
        src.write_words(0x0870_0000, &block_of(&cap.ge, 2));
        cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 1, 0, 0], &mut frame, &mut src);
        let asked: u32 = src.vram_notes.iter().filter(|note| note.0 >= 0x0410_0000).map(|note| note.1).sum();
        assert_eq!(asked, 64 * 64 * 4);
    }

    #[test]
    fn a_page_copied_ahead_is_copied_again_for_a_later_event() {
        const VERTICES: u32 = 0x0890_0000;
        let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        src.write_words(0x0880_0000, &model_list(VERTICES));
        for number in 0..6u32 {
            frame.clear();
            // Now the first draw comes by itself, the game changes what the
            // third one reads after it.
            let stall = if number == 5 { 0x0880_0000 + 4 * 4 } else { 0 };
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_0000, stall, 1, 0], &mut frame, &mut src);
            if stall != 0 {
                assert_eq!(vertex_copies(&mut src, VERTICES), [(VERTICES, 16)]);
                src.write_words(VERTICES + 14 * PAGE_SIZE as u32 + 0x200, &[77]);
                cap.handle_ring_event(EVENT_STALL_UPDATE, [1, 0, 0, 0], &mut frame, &mut src);
            }
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
            vertex_copies(&mut src, VERTICES);
        }
        assert_eq!(frame.snapshot.versions(), (0, 0));
        assert_eq!(frame.snapshot.find_page(VERTICES + 14 * PAGE_SIZE as u32).unwrap()[0x200], 77);
    }

    #[test]
    fn vertices_that_follow_each_other_are_held_as_one() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        let mut memory = harvest(&mut snapshot, &mut source);
        for draw in 0..100 {
            memory.hold_fresh(0x0890_0010 + draw * 60, 60);
        }
        memory.hold_fresh(0x0898_0000, 60);
        memory.hold_waiting();
        assert_eq!(source.copies, [(0x0890_0000, 6), (0x0898_0000, 1)]);
        let index = snapshot.index_of(0x0890_0000).unwrap();
        assert_eq!((snapshot.used[index][0], snapshot.used[index][1]), (0xFFF0, 0xFFFF));
        let index = snapshot.index_of(0x0890_1400).unwrap();
        // 6016 bytes in all: 896 of the last page.
        assert_eq!((snapshot.used[index][13], snapshot.used[index][14]), (0xFFFF, 0));
    }

    #[test]
    fn used_words_are_noted_by_line() {
        let mut snapshot = Box::new(PageSnapshot::new());
        for from in 0..40usize {
            for to in from..72 {
                snapshot.used[0] = [0; 16];
                snapshot.note_used(0, 4 * from, 4 * to);
                for word in 0..256 {
                    assert_eq!(snapshot.used[0][word / 16] >> (word % 16) & 1 != 0, (from..to).contains(&word), "{from} {to} {word}");
                }
            }
        }
        snapshot.used[0] = [0; 16];
        snapshot.note_used(0, 0, PAGE_SIZE);
        assert_eq!(snapshot.used[0], [u16::MAX; 16]);
    }

    #[test]
    fn pages_share_no_cache_line_with_anything_else() {
        assert_eq!(core::mem::offset_of!(PageSnapshot, pages), 0);
        assert_eq!(core::mem::align_of::<PageSnapshot>(), 64);
    }

    #[test]
    fn a_page_that_cannot_be_read_costs_only_itself() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        source.unreadable = Some(0x0890_0800);
        let mut memory = harvest(&mut snapshot, &mut source);
        memory.hold(0x0890_0000, 0x1400);
        // No command was missed.
        assert!(memory.data_failed && !memory.read_failed);
        let held: Vec<bool> = (0..5).map(|page| snapshot.find_page(0x0890_0000 + page * 0x400).is_some()).collect();
        assert_eq!(held, [true, true, false, true, true]);
    }

    #[test]
    fn a_range_past_the_end_of_vram_goes_on_at_its_start() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        let mut memory = harvest(&mut snapshot, &mut source);
        memory.hold(VRAM_END - 0x800, 0x1000);
        assert!(!memory.read_failed);
        assert_eq!(source.copies, [(VRAM_END - 0x800, 2), (VRAM_START, 2)]);
    }

    #[test]
    fn textures_leave_room_for_lists_and_vertices() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        let mut memory = harvest(&mut snapshot, &mut source);
        memory.hold_texture(0x0890_0000, (MAX_PAGES * PAGE_SIZE) as u32);
        assert_eq!(memory.snapshot.page_count(), MAX_PAGES - RESERVED_PAGES);
        memory.hold_texture(0x0A00_0000, 1);
        assert_eq!(memory.snapshot.page_count(), MAX_PAGES - RESERVED_PAGES);
        // Read when it is drawn, so nothing failed.
        assert!(!memory.read_failed && !memory.data_failed && !memory.snapshot.overflowed());
        memory.hold_fresh(0x0A00_0000, (RESERVED_PAGES * PAGE_SIZE) as u32);
        memory.hold_waiting();
        assert_eq!(memory.snapshot.page_count(), MAX_PAGES);
        assert!(!memory.data_failed && !memory.snapshot.overflowed());
        memory.hold_fresh(0x0B00_0000, 1);
        memory.hold_waiting();
        assert!(memory.snapshot.overflowed());
    }

    #[test]
    fn a_frame_too_big_to_hold_leaves_the_state_known() {
        let (mut src, mut cap) = (MemSource::new(), Box::new(GeCapture::new()));
        let mut frame = Box::new(SealedFrame::new());
        let (pc, fb) = (0x0880_0000u32, 0x0400_0000u32);
        // More vertices than fit, then a list that goes on in a page not held.
        let mut words = vec![cmd(op::VERTEX_TYPE, 0x0180_0182)];
        for piece in 0..5u32 {
            let at = 0x0900_0000 + piece * 0x10_0000;
            words.extend([cmd(op::BASE, at >> 8 & 0x0F_0000), cmd(op::VERTEX_ADDRESS, at & 0xFF_FFFF), cmd(op::PRIM, 0x04_0000 | 0xFFFF)]);
        }
        let next = 0x0888_0000u32;
        words.extend([cmd(op::BASE, next >> 8 & 0x0F_0000), cmd(op::JUMP, next & 0xFF_FFFF)]);
        src.write_words(pc, &words);
        src.write_words(next, &[cmd(op::TEXTURE_MAP_ENABLE, 1), cmd(op::FINISH, 0), cmd(op::END, 0)]);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, 1, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 3, 1], &mut frame, &mut src);
        assert_ne!(frame.rejected & Reason::SnapshotFull.bit(), 0);
        assert_eq!(frame.rejected & (Reason::BadAddress.bit() | Reason::ReadFailed.bit()), 0);
        assert!(cap.ge.is_texture_enabled() && !cap.state_lost);
    }

    #[test]
    fn the_largest_index_is_found_at_any_alignment() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        let bytes: Vec<u8> = (0..400u32).map(|i| (i * 37 % 251) as u8).collect();
        let words: Vec<u32> = bytes.chunks_exact(4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]])).collect();
        source.write_words(0x0890_03C0, &words);
        let mut memory = harvest(&mut snapshot, &mut source);
        for start in 0..5usize {
            for count in [1usize, 2, 63, 64, 65, 150] {
                let of_u8 = bytes[start..start + count].iter().map(|&b| b as u32).max();
                assert_eq!(largest_index(&mut memory, 0x0890_03C0 + start as u32, count as u32, 1), of_u8);
                let of_u16 = (0..count).map(|i| u16::from_le_bytes([bytes[2 * (start + i)], bytes[2 * (start + i) + 1]]) as u32).max();
                assert_eq!(largest_index(&mut memory, 0x0890_03C0 + 2 * start as u32, count as u32, 2), of_u16);
            }
        }
    }

    /// As God of War: a list uploads other commands and vertices into one
    /// place in VRAM again and again, and calls them there.
    fn upload(source: u32, destination: u32, bytes: u32) -> Vec<u32> {
        let stride = 512;
        vec![
            cmd(op::TRANSFER_SOURCE, source & 0xFF_FFF0),
            cmd(op::TRANSFER_SOURCE_WIDTH, ((source >> 8) & 0xFF_0000) | stride),
            cmd(op::TRANSFER_DESTINATION, destination & 0xFF_FFF0),
            cmd(op::TRANSFER_DESTINATION_WIDTH, ((destination >> 8) & 0xFF_0000) | stride),
            cmd(op::TRANSFER_SOURCE_POSITION, 0),
            cmd(op::TRANSFER_DESTINATION_POSITION, 0),
            cmd(op::TRANSFER_SIZE, bytes / 4 - 1),
            cmd(op::TRANSFER_START, 1),
        ]
    }

    #[test]
    fn a_called_upload_is_read_where_it_came_from() {
        let mut src = MemSource::new();
        let (list, first, second, area, fb) = (0x0880_0000u32, 0x0890_0000u32, 0x08A0_0000u32, 0x0416_0000u32, 0x0400_0000u32);
        // What VRAM holds by now: vertex data, which reads as registers.
        src.write_words(area, &[0x5000_0001, 0x5300_0003, 0x1000_1234, 0x5B3A_C60D, cmd(op::RET, 0)]);
        // Two uploads, each with its vertices behind its commands.
        for (at, format) in [(first, 1), (second, 2)] {
            src.write_words(at, &[
                cmd(op::FRAMEBUFFER_PIXEL_FORMAT, format),
                cmd(op::VERTEX_TYPE, 0x0080_0180),
                cmd(op::VERTEX_ADDRESS, (area + 0x40) & 0xFF_FFFF),
                cmd(op::PRIM, (3 << 16) | 3),
                cmd(op::RET, 0),
            ]);
            src.write_words(at + 0x40, &[0; 9]);
        }
        let mut words = vec![cmd(op::FRAMEBUFFER_POINTER, 0), cmd(op::FRAMEBUFFER_WIDTH, ((fb >> 8) & 0xF_0000) | 512)];
        for at in [first, second] {
            words.extend(upload(at, area, 128));
            words.extend([cmd(op::BASE, 0x04_0000), cmd(op::CALL, area & 0xFF_FFFF)]);
        }
        words.extend([cmd(op::BASE, 0x08_0000), cmd(op::FINISH, 0), cmd(op::END, 0)]);
        src.write_words(list, &words);

        let (mut cap, mut frame) = (Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list, 0, 1, 0], &mut frame, &mut src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [fb, 512, 0, 1], &mut frame, &mut src));
        assert_eq!(frame.rejected, 0);
        // Two draws and two uploads; no word of what VRAM held was run.
        assert_eq!(frame.draw_count, 4);
        assert_eq!(cap.ge.register(op::FRAMEBUFFER_PIXEL_FORMAT), 2);
        assert_eq!(cap.ge.register(op::BASE), 0x08_0000);
        for untouched in [0x50, 0x53, 0x5B] {
            assert_eq!(cap.ge.register(untouched), GeState::new().register(untouched));
        }
        // The renderer uploads them itself, from RAM, and needs no page of
        // the area, which nothing asked the PSP side to copy either.
        assert!(frame.snapshot.find_page(first).is_some() && frame.snapshot.find_page(second).is_some());
        assert!(frame.snapshot.find_page(area).is_none());
        assert!(src.vram_notes.is_empty());

        // The next frame reads VRAM itself again.
        frame.clear();
        src.write_words(area, &[cmd(op::FRAMEBUFFER_PIXEL_FORMAT, 3), cmd(op::RET, 0)]);
        src.write_words(list, &[cmd(op::BASE, 0x04_0000), cmd(op::CALL, area & 0xFF_FFFF), cmd(op::FINISH, 0), cmd(op::END, 0)]);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [list, 0, 1, 0], &mut frame, &mut src);
        assert_eq!(cap.ge.register(op::FRAMEBUFFER_PIXEL_FORMAT), 3);
    }

    #[test]
    fn vertices_partly_uploaded_are_held_from_both_places() {
        let (mut snapshot, mut source) = (Box::new(PageSnapshot::new()), MemSource::new());
        let mut writes = Box::new(GeWrites::redirects_only());
        let mut inner = harvest(&mut snapshot, &mut source);
        let mut memory = Overlaid { writes: &mut writes, inner: &mut inner };
        assert!(memory.redirect_write(0x0416_0400, 0x0890_0000, 0x800));
        assert!(memory.redirect_write(0x0416_0800, 0x08A0_0000, 0x400));
        assert!(!memory.begin_write(0x0417_0000, 0x400));
        memory.hold_fresh(0x0416_0000, 0x1000);
        // As at the end of a walk.
        inner.hold_waiting();
        for (page, held) in [
            (0x0416_0000, true), (0x0890_0000, true), (0x08A0_0000, true), (0x0416_0C00, true),
            (0x0416_0400, false), (0x0416_0800, false),
        ] {
            assert_eq!(snapshot.find_page(page).is_some(), held, "{page:08x}");
        }
    }

    #[test]
    fn the_state_is_checked_now_and_then() {
        let (mut cap, mut frame, mut src) = (Box::new(GeCapture::new()), Box::new(SealedFrame::new()), MemSource::new());
        let mut asked = Vec::new();
        for number in 1..=2 * STATE_CHECK_FRAMES + 5 {
            frame.clear();
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 0, 1], &mut frame, &mut src);
            if cap.take_state_request() {
                asked.push(number);
            }
        }
        assert_eq!(asked, [STATE_CHECK_FRAMES, 2 * STATE_CHECK_FRAMES]);
    }

    /// The BASE a frame really starts with: the list's last one.
    fn last_base(frame: &SealedFrame) -> u32 {
        frame.sync_list[..frame.sync_words as usize].iter().rev().find(|w| *w >> 24 == op::BASE as u32).unwrap() & 0xFF_FFFF
    }

    fn state_check_setup() -> (MemSource, GeCapture, SealedFrame) {
        let mut src = MemSource::new();
        src.write_words(0x0880_0000, &make_frame_list(0x0400_0000, 0x0880_1000));
        // No BASE of its own, like God of War's main list.
        let own: Vec<u32> = make_frame_list(0x0400_0000, 0x0880_1000).into_iter().filter(|w| w >> 24 != op::BASE as u32).map(|w| if w >> 24 == op::VERTEX_ADDRESS as u32 { cmd(op::VERTEX_ADDRESS, 0x4e_0200) } else { w }).collect();
        src.write_words(0x0880_2000, &own);
        // Not commands any more: BASE and shade mode garbage, then a jump out of memory.
        src.write_words(0x0880_3000, &[cmd(op::BASE, 0x04_2cfc), 0x505e_f487, cmd(op::JUMP, 0)]);
        (src, GeCapture::new(), SealedFrame::new())
    }
    fn state_check_frame(cap: &mut GeCapture, src: &mut MemSource, frame: &mut SealedFrame, pc: u32, id: u32) -> (u32, u32) {
        frame.clear();
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, id, 0], frame, src);
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], frame, src));
        (frame.rejected, last_base(frame))
    }
    fn state_check_block(src: &mut MemSource, at: u32) {
        let mut block = vec![0u32; GE_STATE_WORDS];
        block[op::BASE as usize] = cmd(op::BASE, 0x08_0000);
        src.write_words(at, &block);
    }

    #[test]
    fn failed_list_must_not_spoil_the_next_frame() {
        let (mut src, mut cap, mut frame) = state_check_setup();
        assert_eq!(state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_0000, 1).0, 0);
        let bad = state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_3000, 2);
        assert_ne!(bad.0 & (Reason::BadAddress.bit() | Reason::EndlessList.bit()), 0);
        let next = state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_2000, 3);
        assert!(next.0 != 0 || next.1 == 0x08_0000, "accepted with BASE {:06x}, rejected bits {:x}", next.1, next.0);
    }

    #[test]
    fn a_failed_answer_is_asked_for_again() {
        let (mut src, mut cap, mut frame) = state_check_setup();
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_0000, 1);
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_3000, 2);
        assert!(cap.take_state_request());
        cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 1, 0x8000_0001, 0], &mut frame, &mut src);
        let mut asked = false;
        for id in 3..203 { state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_2000, id); asked |= cap.take_state_request(); }
        assert!(asked, "never asked again in 200 frames, BASE still {:06x}", last_base(&frame));
    }

    #[test]
    fn a_good_answer_repairs_the_state() {
        let (mut src, mut cap, mut frame) = state_check_setup();
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_0000, 1);
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_3000, 2);
        state_check_block(&mut src, 0x0870_0000);
        frame.clear();
        cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 1, 0, 0], &mut frame, &mut src);
        assert_eq!(state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_2000, 3), (0, 0x08_0000));
    }

    #[test]
    fn a_saved_context_must_not_bring_garbage_back() {
        let (mut src, mut cap, mut frame) = state_check_setup();
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_0000, 1);
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_3000, 2);
        frame.clear();
        cap.handle_ring_event(EVENT_GE_SAVE_CONTEXT, [0x0890_0000, 0, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
        assert!(cap.take_state_request());
        state_check_block(&mut src, 0x0870_0000);
        frame.clear();
        cap.handle_ring_event(EVENT_GE_STATE, [0x0870_0000, 1, 0, 0], &mut frame, &mut src);
        assert_eq!(state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_2000, 3), (0, 0x08_0000));
        frame.clear();
        cap.handle_ring_event(EVENT_GE_RESTORE_CONTEXT, [0x0890_0000, 0, 0, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [0x0880_2000, 0, 4, 0], &mut frame, &mut src);
        cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [0x0400_0000, 512, 3, 1], &mut frame, &mut src);
        let base = last_base(&frame);
        assert!(frame.rejected != 0 || base == 0x08_0000, "accepted with BASE {base:06x}, asks again: {}", cap.take_state_request());
    }

    #[test]
    fn a_sync_timeout_asks_for_the_state() {
        let (mut src, mut cap, mut frame) = state_check_setup();
        state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_0000, 1);
        // Read too late: the list's memory holds something else that still ends properly.
        src.write_words(0x0880_3000, &[cmd(op::BASE, 0x04_2cfc), 0x505e_f487, cmd(op::FINISH, 0), cmd(op::END, 0)]);
        cap.note_sync_timeout();
        let late = state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_3000, 2);
        assert_ne!(late.0, 0);
        let asked = cap.take_state_request();
        let next = state_check_frame(&mut cap, &mut src, &mut frame, 0x0880_2000, 3);
        assert!(asked, "not asked; next frame rejected bits {:x}, BASE {:06x}", next.0, next.1);
    }

    /// Memory as the GE would read it now.
    struct Live<'a>(&'a MemSource);

    impl PspMemory for Live<'_> {
        fn read_u32(&mut self, address: u32) -> Option<u32> {
            let address = physical(address);
            let page = self.0.pages.get(&(address & !(PAGE_SIZE as u32 - 1)));
            let at = address as usize % PAGE_SIZE;
            Some(page.map_or(0, |page| u32::from_le_bytes([page[at], page[at + 1], page[at + 2], page[at + 3]])))
        }
    }

    /// Memory as the renderer reads it from a sealed frame.
    struct Sealed<'a>(&'a SealedFrame, u32);

    impl PspMemory for Sealed<'_> {
        fn read_u32(&mut self, address: u32) -> Option<u32> {
            let mut staging = [0u8; 4];
            let from = self.0.read_sync_or_snapshot(self.1, physical(address), 4, &mut staging)?;
            Some(unsafe { from.cast::<u32>().read_unaligned() })
        }
    }

    /// What each draw reads: vertices and indices.
    #[derive(Default)]
    struct Draws(Vec<Vec<u32>>);

    impl CommandVisitor for Draws {
        fn visit<M: PspMemory>(&mut self, command: Command, ge: &GeState, memory: &mut M) {
            if command.opcode() == op::PRIM {
                let count = command.data() & 0xFFFF;
                let indices: Vec<u32> = match ge.vertex_format().index_format() {
                    IndexFormat::None => (0..count).collect(),
                    _ => (0..count).map(|i| memory.read_u16(ge.index_address + 2 * i).unwrap() as u32).collect(),
                };
                let words = ge.vertex_layout().size / 4;
                self.0.push(indices.iter().flat_map(|index| (0..words).map(move |word| index * words + word))
                    .map(|word| memory.read_u32(ge.vertex_address + 4 * word).unwrap_or(0xDEAD_BEEF)).collect());
            }
        }
    }

    /// The rule: each draw of a sealed frame reads what the GE read at that
    /// draw, whatever the game writes where in between.
    #[test]
    fn every_draw_reads_memory_as_the_ge_did() {
        let mut random = 7u32;
        let mut below = move |limit: u32| {
            random = random.wrapping_mul(0x0019_660D).wrapping_add(0x3C6E_F35F);
            (random >> 8) % limit
        };
        let (mut frames, mut versions) = (0, 0);
        let mut src = MemSource::new();
        let mut cap = Box::new(GeCapture::new());
        let mut frame = Box::new(SealedFrame::new());
        let (mut ge, mut sealed_ge) = (GeState::new(), GeState::new());
        for number in 0..300u32 {
            frame.clear();
            let (mut live, mut lists) = (Draws::default(), 1 + below(3));
            while lists > 0 {
                lists -= 1;
                // Lists reuse one place, now and then within a frame.
                let pc = 0x0880_0000 + below(2) * 0x100;
                let mut at = pc;
                let mut running: Option<DisplayList> = None;
                let parts = 1 + below(12);
                for part in 0..parts {
                    let vertices = 0x0880_4000 + below(24) * 12;
                    let indices = 0x0880_3FF0 + below(16) * 2;
                    let mut words = vec![cmd(op::FRAMEBUFFER_POINTER, 0), cmd(op::FRAMEBUFFER_WIDTH, 0x04_0000 | 512), cmd(op::VERTEX_TYPE, 0x0080_0180 | below(2) << 12)];
                    words.extend([cmd(op::BASE, 0x08_0000), cmd(op::INDEX_ADDRESS, indices), cmd(op::VERTEX_ADDRESS, vertices)]);
                    words.extend((0..below(3)).map(|_| cmd(op::PRIM, 3 << 16 | below(8))));
                    if part + 1 == parts {
                        words.extend([cmd(op::FINISH, 0), cmd(op::END, 0)]);
                    }
                    src.write_words(at, &words);
                    for _ in 0..below(4) {
                        src.write_words(0x0880_4000 + below(100) * 4, &[below(3), below(1 << 20)]);
                    }
                    let small: Vec<u32> = (0..2).map(|_| below(6) | below(6) << 16).collect();
                    src.write_words(0x0880_3FF0 + below(12) * 4, &small);
                    at += 4 * words.len() as u32;
                    let stall = if part + 1 == parts { 0 } else { at };
                    if part == 0 {
                        cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, stall, 5, 0], &mut frame, &mut src);
                    } else {
                        cap.handle_ring_event(EVENT_STALL_UPDATE, [5, stall, 0, 0], &mut frame, &mut src);
                    }
                    let list = running.get_or_insert_with(|| DisplayList::new(5, pc, 0));
                    list.set_stall(stall);
                    walk(list, &mut ge, &mut Live(&src), &mut live, 10_000, &mut 0);
                }
            }
            cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [VRAM_START, 512, 3, 1], &mut frame, &mut src);
            assert_eq!(frame.rejected & !Reason::NoDraws.bit(), 0);
            let mut sealed = Draws::default();
            let mut memory = Sealed(&frame, 0);
            let mut running: Option<DisplayList> = None;
            for step in &frame.steps[..frame.step_count as usize] {
                match step.kind {
                    STEP_MEMORY => memory.1 = step.pc,
                    STEP_START => {
                        assert!(running.is_none());
                        running = Some(DisplayList::new(5, step.pc, step.stall));
                    }
                    _ => running.as_mut().unwrap().set_stall(step.stall),
                }
                if step.kind != STEP_MEMORY {
                    let result = walk(running.as_mut().unwrap(), &mut sealed_ge, &mut memory, &mut sealed, 10_000, &mut 0);
                    if result != WalkResult::Stalled {
                        assert_eq!(result, WalkResult::Finished);
                        running = None;
                    }
                }
            }
            assert_eq!(live.0, sealed.0, "frame {number}");
            let (more, overwritten) = frame.snapshot.versions();
            assert_eq!(overwritten, 0);
            frames += (more != 0) as u32;
            versions += more;
        }
        assert!(frames > 100 && versions > 500, "{frames} {versions}");
    }

    #[test]
    fn an_upload_rewritten_within_a_frame_is_held_as_each_transfer_read_it() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        let (pc, source, area) = (0x0880_0000u32, 0x0890_0000u32, 0x0416_0000u32);
        // One buffer in RAM, filled again for each of three uploads; each is
        // drawn from where it went in VRAM.
        let mut at = pc;
        for part in 0..3u32 {
            src.write_words(source, &[100 + part; 32]);
            let mut words = vec![cmd(op::FRAMEBUFFER_POINTER, 0), cmd(op::FRAMEBUFFER_WIDTH, 0x04_0000 | 512), cmd(op::VERTEX_TYPE, 0x0080_0180)];
            words.extend(upload(source, area, 128));
            words.extend([cmd(op::BASE, 0x04_0000), cmd(op::VERTEX_ADDRESS, area & 0xFF_FFFF), cmd(op::PRIM, 3 << 16 | 3)]);
            if part == 2 {
                words.extend([cmd(op::FINISH, 0), cmd(op::END, 0)]);
            }
            src.write_words(at, &words);
            at += 4 * words.len() as u32;
            let stall = if part == 2 { 0 } else { at };
            let event = if part == 0 { (EVENT_LIST_ENQUEUE, [pc, stall, 1, 0]) } else { (EVENT_STALL_UPDATE, [1, stall, 0, 0]) };
            cap.handle_ring_event(event.0, event.1, &mut frame, &mut src);
        }
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [VRAM_START, 512, 3, 1], &mut frame, &mut src));
        assert_eq!((frame.rejected, frame.snapshot.versions()), (0, (2, 0)));
        for version in 0..3 {
            assert_eq!(Sealed(&frame, version).read_u32(source), Some(100 + version));
        }
        // The renderer uploads them itself.
        assert!(frame.snapshot.find_page(area).is_none());

        // A recorded frame keeps the versions.
        let mut addresses = Box::new([0; MAX_PAGES]);
        let count = frame.sorted_page_addrs(&mut addresses);
        let mut loaded = Box::new(PageSnapshot::new());
        for &address in &addresses[..count] {
            assert!(loaded.insert_version(address, frame.snapshot.find_page_in(address, address % PAGE_SIZE as u32).unwrap()));
        }
        assert_eq!(loaded.page_count(), frame.snapshot.page_count());
        for &address in &addresses[..count] {
            for version in 0..3 {
                assert_eq!(loaded.find_page_in(address, version), frame.snapshot.find_page_in(address, version));
            }
        }
    }

    #[test]
    fn without_room_for_versions_the_newest_bytes_are_kept_and_counted() {
        let (mut src, mut cap, mut frame) = (MemSource::new(), GeCapture::new(), SealedFrame::new());
        let (pc, vertices) = (0x0880_0000u32, 0x0881_0000);
        for part in 0..600u32 {
            let words = [make_frame_list(VRAM_START, vertices)[..8].to_vec(), vec![cmd(op::FINISH, 0), cmd(op::END, 0)]].concat();
            src.write_words(vertices, &[part + 1]);
            src.write_words(pc + part * 32, &words[..8 + 2 * (part == 599) as usize]);
            let stall = if part == 599 { 0 } else { pc + (part + 1) * 32 };
            let event = if part == 0 { (EVENT_LIST_ENQUEUE, [pc, stall, 1, 0]) } else { (EVENT_STALL_UPDATE, [1, stall, 0, 0]) };
            cap.handle_ring_event(event.0, event.1, &mut frame, &mut src);
        }
        assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [VRAM_START, 512, 3, 1], &mut frame, &mut src));
        assert_eq!(frame.rejected, 0);
        let (versions, overwritten) = frame.snapshot.versions();
        assert_eq!(versions + overwritten, 599);
        assert!(overwritten > 0 && frame.step_count as usize <= MAX_STEPS);
        assert_eq!(held_word(&frame, vertices), 600);
    }

    /// God of War's "Load" screen: a background drawn once, over the menu's
    /// small copies, in a frame that is left out.
    #[test]
    fn a_background_drawn_in_a_frame_left_out_is_read_from_the_psp() {
        use crate::drawn_pages::DrawnPages;
        let (mut src, mut cap, mut frame) = (MemSource::new(), Box::new(GeCapture::new()), Box::new(SealedFrame::new()));
        let mut pages = DrawnPages::new();
        let (pc, screen, copies) = (0x0880_0000u32, VRAM_START, 0x0411_4000u32);
        // Draws into `target`'s first `rows`, and from `texture` if there is one.
        let draw = |target: u32, rows: u32, texture: u32| {
            let mut words = vec![
                cmd(op::FRAMEBUFFER_POINTER, target & 0xFF_FFFF), cmd(op::FRAMEBUFFER_WIDTH, 0x04_0000 | 512), cmd(op::FRAMEBUFFER_PIXEL_FORMAT, 3),
                cmd(op::SCISSOR_1, 0), cmd(op::SCISSOR_2, (rows - 1) << 10 | 479),
                cmd(op::VERTEX_TYPE, 0x0080_0180), cmd(op::BASE, 0x08_0000), cmd(op::VERTEX_ADDRESS, 0x80_4000),
                cmd(op::TEXTURE_MAP_ENABLE, (texture != 0) as u32),
            ];
            if texture != 0 {
                words.extend([
                    cmd(op::TEXTURE_ADDRESS_0, texture & 0xFF_FFFF), cmd(op::TEXTURE_BUFFER_WIDTH_0, 0x04_0000 | 512),
                    cmd(op::TEXTURE_SIZE_0, 8 << 8 | 9), cmd(op::TEXTURE_FORMAT, 3),
                ]);
            }
            words.push(cmd(op::PRIM, 3 << 16 | 3));
            words
        };
        let menu = [draw(copies, 136, 0), draw(screen, 272, copies)].concat();
        let opening = [draw(copies, 272, 0), draw(screen, 272, copies)].concat();
        let load = draw(screen, 272, copies);
        let mut last_drawn = None;
        let mut given = Vec::new();
        for (number, (list, value, is_drawn)) in [(&menu, 1, true), (&menu, 2, true), (&opening, 3, false), (&load, 3, true), (&load, 3, true)].into_iter().enumerate() {
            src.write_words(copies, &[value; 256 * 512]);
            src.write_words(pc, &[&list[..], &[cmd(op::FINISH, 0), cmd(op::END, 0)]].concat());
            frame.clear();
            cap.follow_only(!is_drawn, false);
            cap.handle_ring_event(EVENT_LIST_ENQUEUE, [pc, 0, number as u32, 0], &mut frame, &mut src);
            assert!(cap.handle_ring_event(EVENT_FRAMEBUFFER_FLIP, [screen, 512, 3, 1], &mut frame, &mut src));
            assert_eq!(frame.rejected, 0);
            if is_drawn {
                let has_gap = last_drawn != Some(frame.frame_number.wrapping_sub(1));
                pages.start_frame(&frame.snapshot, &frame.drawn, has_gap, |address, bytes| given.push((number, address, bytes)));
                last_drawn = Some(frame.frame_number);
            }
        }
        // What the menu drew, once.
        assert_eq!(given, [(3, copies, 136 * 2048)]);
    }
}
