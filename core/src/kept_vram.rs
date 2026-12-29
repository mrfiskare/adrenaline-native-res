//! Which video memory the PSP side goes on copying while lists are left out.
//!
//! The PSP side copies the pages the capture asked for lately
//! (`vram_requests`). One not asked for in 16 frames counts as stale: the next
//! frame that reads it waits for a new copy, up to 30 ms, and is lost if none
//! comes. A frame whose list isn't read (`state_asks`) can't tell what it
//! uses, so the pages of the last whole frame are asked for in its place. But
//! games change between two screens, and a frame that reads the one before
//! (God of War's glow) needs another one each time: if the whole frames all
//! fall on one of them for a while, the other one gets stale. So the pages of
//! earlier whole frames are asked for too, only now and then, as the PSP side
//! copies all of them while the game waits.

use crate::drawn_pages::VramPages;

/// Frames between two askings for the earlier pages. Below half of
/// `vram_requests::STALE_FRAMES`, as whole frames may come between.
const ASK_EVERY: u32 = 7;
/// Pages stay known for one to two times as many frames.
const KEEP: u32 = 64;

pub struct KeptVram {
    last: VramPages,
    /// Those of the whole frames before it: of this time and the one before.
    earlier: [VramPages; 2],
    since_turn: u32,
    since_asked: u32,
}

impl Default for KeptVram {
    fn default() -> Self {
        Self::new()
    }
}

impl KeptVram {
    pub const fn new() -> Self {
        Self { last: VramPages::new(), earlier: [VramPages::new(); 2], since_turn: 0, since_asked: 0 }
    }

    pub fn clear(&mut self) {
        self.last.clear();
        self.earlier.iter_mut().for_each(VramPages::clear);
    }

    /// Every frame, after it.
    pub fn frame_done(&mut self) {
        self.since_asked = self.since_asked.saturating_add(1);
        self.since_turn += 1;
        if self.since_turn == KEEP {
            self.since_turn = 0;
            self.earlier[1] = self.earlier[0];
            self.earlier[0].clear();
        }
    }

    /// The pages a whole frame read.
    pub fn note_whole(&mut self, pages: impl Iterator<Item = usize>) {
        self.last.clear();
        for page in pages {
            self.last.insert(page);
        }
        self.earlier[0].add(&self.last);
    }

    /// The pages to ask for in a frame whose list isn't read.
    pub fn ask(&mut self) -> VramPages {
        let mut pages = self.last;
        if self.since_asked >= ASK_EVERY {
            self.since_asked = 0;
            self.earlier.iter().for_each(|earlier| pages.add(earlier));
        }
        pages
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::vram_requests::{VramRequests, BLOCK_SIZE, STALE_FRAMES, VRAM_START};

    /// Frames read one of two screens in turn; only those `is_whole` says are
    /// read. Returns how many reads of a whole frame had to wait, after the
    /// first ones.
    fn waits(frames: u32, is_whole: impl Fn(u32) -> bool) -> u32 {
        let (mut requests, mut kept) = (Box::new(VramRequests::new()), KeptVram::new());
        let (mut generation, mut waits) = (0, 0);
        let address = |page: usize| VRAM_START + page as u32 * BLOCK_SIZE;
        for frame in 0..frames {
            let screen = [0..40, 1000..1040][frame as usize % 2].clone();
            if is_whole(frame) {
                let missing = screen.clone().filter(|&page| !requests.block_ready(address(page))).count();
                waits += (missing != 0 && frame > 2 * STALE_FRAMES) as u32;
                kept.note_whole(screen);
            } else {
                for page in kept.ask().iter() {
                    requests.block_ready(address(page));
                }
            }
            kept.frame_done();
            requests.plan(Some(&mut core::iter::empty()), generation);
            // The copy is done before the next frame.
            generation += 1;
            requests.published(generation);
        }
        waits
    }

    #[test]
    fn a_screen_no_whole_frame_read_for_a_while_is_still_there() {
        // Every third frame, and stretches in which all fall on one screen.
        for stretch in [20, 30, 50] {
            let is_whole = |frame: u32| if frame / stretch % 2 == 0 { frame % 3 == 0 } else { frame % 4 == frame / stretch / 2 % 2 };
            assert_eq!(waits(2000, is_whole), 0, "{stretch}");
        }
    }

    #[test]
    fn earlier_pages_are_asked_for_now_and_then_and_forgotten() {
        let mut kept = KeptVram::new();
        kept.note_whole(5..9);
        kept.frame_done();
        kept.note_whole(20..22);
        let mut asked = Vec::new();
        for frame in 0..3 * KEEP {
            kept.frame_done();
            let pages = kept.ask();
            assert!(pages.contains(20) && pages.contains(21));
            if pages.contains(5) {
                asked.push(frame);
            }
        }
        assert!(asked.windows(2).all(|pair| pair[1] - pair[0] == ASK_EVERY));
        assert!((KEEP - ASK_EVERY..2 * KEEP).contains(asked.last().unwrap()), "{asked:?}");
    }
}
