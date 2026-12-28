//! When the live capture asks the PSP for the GE's state instead of reading
//! lists to know it.
//!
//! Of a frame nobody will draw (`capture_pacing`) only the state it leaves
//! matters. Reading all of its lists for that takes 21 ms in God of War's
//! level, for six of ten frames, and the game waits meanwhile (Vita,
//! 2026-12-28). The PSP side can read the GE's registers and matrices itself
//! while the GE is idle, at the game's next GE sync (`EVENT_GE_STATE`). So the
//! frame's list is put aside; if the answer comes before the frame is shown,
//! it is never read, else it is read late, as if the capture were slow.
//!
//! That needs a game that sends one list a frame, or one at a time, and waits
//! for it before it shows the frame. Whether the answers are right is checked
//! before the first list is left out and now and then after it: a frame's list
//! is read, and its state compared with the answer.

/// Frames whose list was left out between two that are checked.
const CHECK_EVERY: u32 = 32;
/// Frames without a try after one that failed, doubled each time.
const FIRST_PAUSE: u32 = 4;
const LONGEST_PAUSE: u32 = 512;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Ask {
    /// Not in this frame.
    #[default]
    No,
    /// The lists are read too, and compared.
    Check,
    /// Instead of reading its list.
    Instead,
}

/// For the log, since the last time.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct AskCounts {
    /// Frames whose list was not read.
    pub left_out: u32,
    /// Lists read late: no answer came in time.
    pub late: u32,
    pub checked: u32,
    pub differed: u32,
    /// What reading the state took the game, in microseconds, of all answers.
    pub psp_us: u32,
    pub answers: u32,
    /// The last register that differed: its number, ours, the GE's.
    pub register: (u8, u32, u32),
}

#[derive(Clone, Copy, Debug, Default)]
pub struct StateAsks {
    ask: Ask,
    is_due: bool,
    /// The last check found no difference.
    is_trusted: bool,
    since_check: u32,
    pause: u32,
    next_pause: u32,
    counts: AskCounts,
}

impl StateAsks {
    pub const fn new() -> Self {
        let counts = AskCounts { left_out: 0, late: 0, checked: 0, differed: 0, psp_us: 0, answers: 0, register: (0, 0, 0) };
        Self { ask: Ask::No, is_due: false, is_trusted: false, since_check: 0, pause: 0, next_pause: FIRST_PAUSE, counts }
    }

    /// A frame begins; `is_possible`: only its state matters, and that is
    /// known up to here.
    pub fn start_frame(&mut self, is_possible: bool) {
        if self.ask == Ask::Check {
            // No answer, or none that could be compared.
            self.fail();
        }
        self.ask = match is_possible {
            false => Ask::No,
            true if self.pause != 0 => {
                self.pause -= 1;
                Ask::No
            }
            true if self.is_trusted && self.since_check < CHECK_EVERY => Ask::Instead,
            true => Ask::Check,
        };
        self.is_due = self.ask != Ask::No;
    }

    pub fn ask(&self) -> Ask {
        self.ask
    }

    /// Whether to ask now: once a frame.
    pub fn take_due(&mut self) -> bool {
        core::mem::take(&mut self.is_due)
    }

    pub fn note_answer(&mut self, psp_us: u32) {
        self.counts.answers += 1;
        self.counts.psp_us = self.counts.psp_us.wrapping_add(psp_us);
    }

    /// The answer came in time.
    pub fn left_out(&mut self) {
        self.counts.left_out += 1;
        self.since_check += 1;
        self.next_pause = FIRST_PAUSE;
        self.ask = Ask::No;
    }

    /// The list had to be read after all.
    pub fn came_late(&mut self) {
        self.counts.late += 1;
        self.fail();
    }

    /// The answer to a check. `differs`: a register's number, ours, the GE's.
    pub fn checked(&mut self, differs: Option<(u8, u32, u32)>) {
        self.counts.checked += 1;
        self.since_check = 0;
        self.is_trusted = differs.is_none();
        self.ask = Ask::No;
        if let Some(register) = differs {
            self.counts.differed += 1;
            self.counts.register = register;
            self.fail();
        }
    }

    fn fail(&mut self) {
        self.pause = self.next_pause;
        self.next_pause = (2 * self.next_pause).min(LONGEST_PAUSE);
        self.ask = Ask::No;
    }

    pub fn take_counts(&mut self) -> AskCounts {
        core::mem::take(&mut self.counts)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nothing_is_left_out_before_a_check_or_without_one_for_long() {
        let mut asks = StateAsks::new();
        asks.start_frame(true);
        assert_eq!(asks.ask(), Ask::Check);
        assert!(asks.take_due() && !asks.take_due());
        asks.checked(None);
        for _ in 0..3 {
            for _ in 0..CHECK_EVERY {
                asks.start_frame(true);
                assert_eq!(asks.ask(), Ask::Instead);
                asks.left_out();
                asks.start_frame(false);
                assert!(asks.ask() == Ask::No && !asks.take_due());
            }
            asks.start_frame(true);
            assert_eq!(asks.ask(), Ask::Check);
            asks.checked(None);
        }
    }

    #[test]
    fn a_game_it_does_not_work_for_is_tried_less_and_less() {
        for differs in [false, true] {
            let mut asks = StateAsks::new();
            asks.checked(None);
            let mut tried = 0;
            for _ in 0..5000 {
                asks.start_frame(true);
                match asks.ask() {
                    Ask::No => continue,
                    _ if differs => asks.checked(Some((1, 2, 3))),
                    _ => asks.came_late(),
                }
                tried += 1;
            }
            assert!((8..20).contains(&tried), "{tried}");
        }
    }
}
