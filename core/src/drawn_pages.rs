//! Which of ge-gxm's own buffers are older than the PSP's video memory.
//!
//! ge-gxm draws into buffers of its own and takes them for the newest there is
//! until something writes over them. It never sees the frames that are left
//! out: what the game drew or copied into video memory in one of them is only
//! in the PSP's memory. God of War draws the background of its "Load" screen
//! once, over the shrunken copies of its menu, and then only reads it: with
//! that frame left out, the old copies stayed on the screen.
//!
//! So a page that a frame reads, but doesn't draw into itself, goes back to the
//! PSP's memory (which the capture holds for every such page) if a frame was
//! left out since ge-gxm drew it, unless the PSP's bytes are still the ones
//! that were there while no frame was missing. It has the PSP's resolution
//! then, until the game draws it again.
//!
//! Not told by this: what a frame draws over without reading it.

use crate::ge_capture::{PageSnapshot, PAGE_SIZE};
use crate::memory::{VRAM_END, VRAM_START};

pub const VRAM_PAGES: usize = (VRAM_END - VRAM_START) as usize / PAGE_SIZE;

/// A set of pages in video memory.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct VramPages([u32; VRAM_PAGES / 32]);

impl Default for VramPages {
    fn default() -> Self {
        Self::new()
    }
}

impl VramPages {
    pub const fn new() -> Self {
        Self([0; VRAM_PAGES / 32])
    }

    pub fn clear(&mut self) {
        self.0 = [0; VRAM_PAGES / 32];
    }

    pub fn contains(&self, page: usize) -> bool {
        self.0[page / 32] >> (page % 32) & 1 != 0
    }

    pub fn insert(&mut self, page: usize) {
        self.0[page / 32] |= 1 << (page % 32);
    }

    pub fn remove(&mut self, page: usize) {
        self.0[page / 32] &= !(1 << (page % 32));
    }

    pub fn add(&mut self, other: &Self) {
        for (bits, more) in self.0.iter_mut().zip(&other.0) {
            *bits |= more;
        }
    }

    /// The pages of `bytes` bytes from `address` on, up to the end of video
    /// memory.
    pub fn insert_range(&mut self, address: u32, bytes: u32) {
        let from = (address % (VRAM_END - VRAM_START)) as usize;
        let to = (from + bytes as usize).min(VRAM_PAGES * PAGE_SIZE);
        let (mut page, end) = (from / PAGE_SIZE, to.div_ceil(PAGE_SIZE));
        while page < end {
            let (bit, count) = (page % 32, (32 - page % 32).min(end - page));
            self.0[page / 32] |= (u32::MAX >> (32 - count)) << bit;
            page += count;
        }
    }

    pub fn iter(&self) -> impl Iterator<Item = usize> + '_ {
        (0..VRAM_PAGES).filter(|&page| self.contains(page))
    }
}

/// What is known of the pages ge-gxm drew.
pub struct DrawnPages {
    /// ge-gxm drew here, and it was not given back.
    drawn: VramPages,
    /// Of those: a frame was left out since.
    in_doubt: VramPages,
    /// Digests of the PSP's bytes while they were what ge-gxm has; 0: not known.
    seen: [u64; VRAM_PAGES],
}

impl Default for DrawnPages {
    fn default() -> Self {
        Self::new()
    }
}

impl DrawnPages {
    pub const fn new() -> Self {
        Self { drawn: VramPages::new(), in_doubt: VramPages::new(), seen: [0; VRAM_PAGES] }
    }

    /// ge-gxm forgot its buffers.
    pub fn clear(&mut self) {
        self.drawn.clear();
        self.in_doubt.clear();
        self.seen.fill(0);
    }

    /// ge-gxm is about to draw a frame that holds `snapshot` and draws into
    /// `draws`; `has_gap`: not all frames before it were drawn. Calls
    /// `give_back` with the address and bytes of each range where the PSP's
    /// memory counts, not ge-gxm's buffers. Returns how many pages these are.
    pub fn start_frame(&mut self, snapshot: &PageSnapshot, draws: &VramPages, has_gap: bool, mut give_back: impl FnMut(u32, u32)) -> usize {
        if has_gap {
            self.in_doubt = self.drawn;
        }
        let (mut run, mut given) = (0..0, 0);
        let address = |page: usize| VRAM_START + (page * PAGE_SIZE) as u32;
        for page in 0..VRAM_PAGES {
            if draws.contains(page) {
                self.drawn.insert(page);
                self.in_doubt.remove(page);
                self.seen[page] = 0;
                continue;
            }
            if !self.drawn.contains(page) || self.seen[page] != 0 && !self.in_doubt.contains(page) {
                continue;
            }
            let Some(bytes) = snapshot.find_page(address(page)) else { continue };
            let now = digest(bytes);
            if self.in_doubt.contains(page) && self.seen[page] != now {
                self.drawn.remove(page);
                self.in_doubt.remove(page);
                self.seen[page] = 0;
                given += 1;
                if run.end != page {
                    if !run.is_empty() {
                        give_back(address(run.start), (run.len() * PAGE_SIZE) as u32);
                    }
                    run.start = page;
                }
                run.end = page + 1;
            } else {
                self.in_doubt.remove(page);
                self.seen[page] = now;
            }
        }
        if !run.is_empty() {
            give_back(address(run.start), (run.len() * PAGE_SIZE) as u32);
        }
        given
    }
}

/// Never 0.
fn digest(bytes: &[u8; PAGE_SIZE]) -> u64 {
    // Two halves, since the Vita has no 64-bit multiplication that is as fast.
    let (mut a, mut b) = (0x9E37_79B9u32, 0x85EB_CA6Bu32);
    for pair in bytes.chunks_exact(8) {
        let word = |at: usize| u32::from_le_bytes([pair[at], pair[at + 1], pair[at + 2], pair[at + 3]]);
        a = (a ^ word(0)).wrapping_mul(0x0100_0193).rotate_left(13) ^ b;
        b = (b ^ word(4)).wrapping_mul(0xCC9E_2D51).rotate_left(15).wrapping_add(a);
    }
    ((a as u64) << 32 | b as u64).max(1)
}

#[cfg(test)]
mod tests {
    use super::*;

    const BUFFER: u32 = 0x0418_A000;

    struct Player {
        pages: DrawnPages,
        snapshot: Box<PageSnapshot>,
    }

    impl Player {
        fn new() -> Self {
            Self { pages: DrawnPages::new(), snapshot: Box::new(PageSnapshot::new()) }
        }

        /// A frame that reads `read` pages from `BUFFER` on, all bytes `value`,
        /// and draws into `drawn` bytes there.
        fn frame(&mut self, read: usize, value: u8, drawn: u32, has_gap: bool) -> Vec<(u32, u32)> {
            self.snapshot.clear();
            for page in 0..read {
                assert!(self.snapshot.insert_page(BUFFER + (page * PAGE_SIZE) as u32, &[value; PAGE_SIZE]));
            }
            let mut draws = VramPages::new();
            draws.insert_range(BUFFER, drawn);
            let mut given = Vec::new();
            self.pages.start_frame(&self.snapshot, &draws, has_gap, |address, bytes| given.push((address, bytes)));
            given
        }
    }

    #[test]
    fn a_background_drawn_in_a_frame_left_out_comes_from_the_psp() {
        let mut player = Player::new();
        // The menu draws its small copies there and reads them.
        assert_eq!(player.frame(4, 1, 4096, false), []);
        assert_eq!(player.frame(4, 2, 4096, true), []);
        // Left out: the game draws its background there. From then on it only
        // reads it.
        assert_eq!(player.frame(8, 9, 0, true), [(BUFFER, 4096)]);
        assert_eq!(player.frame(8, 9, 0, false), []);
        assert_eq!(player.frame(8, 9, 0, true), []);
    }

    #[test]
    fn it_is_told_however_late_the_page_is_read_first() {
        let mut player = Player::new();
        player.frame(0, 0, 4096, false);
        player.frame(0, 0, 0, true);
        assert_eq!(player.frame(0, 0, 0, false), []);
        assert_eq!(player.frame(2, 9, 0, false), [(BUFFER, 2048)]);
    }

    #[test]
    fn a_picture_that_stayed_the_same_keeps_its_resolution() {
        let mut player = Player::new();
        player.frame(0, 0, 4096, false);
        assert_eq!(player.frame(4, 7, 0, false), []);
        for _ in 0..3 {
            assert_eq!(player.frame(4, 7, 0, true), []);
        }
        assert_eq!(player.frame(4, 8, 0, true), [(BUFFER, 4096)]);
    }

    #[test]
    fn what_the_frame_draws_itself_stays() {
        let mut player = Player::new();
        for value in 0..5 {
            assert_eq!(player.frame(4, value, 4096, true), []);
        }
    }

    #[test]
    fn nothing_is_given_back_while_no_frame_is_left_out() {
        let mut player = Player::new();
        player.frame(0, 0, 4096, false);
        for value in 1..5 {
            assert_eq!(player.frame(4, value, 0, false), []);
        }
    }

    #[test]
    fn a_reset_forgets_all() {
        let mut player = Player::new();
        player.frame(0, 0, 4096, false);
        player.pages.clear();
        assert_eq!(player.frame(4, 9, 0, true), []);
    }

    #[test]
    fn pages_end_with_video_memory() {
        let mut pages = VramPages::new();
        pages.insert_range(VRAM_END - 1500, 10_000);
        assert_eq!(pages.iter().collect::<Vec<_>>(), [VRAM_PAGES - 2, VRAM_PAGES - 1]);
        pages.insert_range(VRAM_START + 1023, 2);
        assert!(pages.contains(0) && pages.contains(1) && !pages.contains(2));
        for (from, count) in [(0, 0), (0, 32), (5, 27), (31, 2), (7, 200), (64, 1)] {
            let mut pages = VramPages::new();
            pages.insert_range(VRAM_START + (from * PAGE_SIZE) as u32, (count * PAGE_SIZE) as u32);
            assert!(pages.iter().eq(from..from + count), "{from} {count}");
        }
    }

    #[test]
    fn a_digest_tells_any_changed_bit() {
        let page = [0x5A; PAGE_SIZE];
        for bit in 0..PAGE_SIZE * 8 {
            let mut other = page;
            other[bit / 8] ^= 1 << (bit % 8);
            assert_ne!(digest(&page), digest(&other));
        }
    }
}
