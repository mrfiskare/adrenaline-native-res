// SPDX-License-Identifier: GPL-3.0-or-later
//! Why captured frames were not handed to ge-gxm, counted for the user log.
//!
//! `GeCapture` sets one bit per reason in `SealedFrame::rejected`; a frame is
//! rendered only when none is set. [`FallbackTally`] counts them over a
//! session, so one run of a game shows what keeps it on Sony's picture.

use core::fmt::{self, Write};

/// One reason a frame was rejected; the value is its bit.
#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reason {
    /// A list with a context of its own ended in a later frame than it
    /// started, after other lists.
    ListContext = 0,
    /// sceGeRestoreContext after other lists of the frame, with a state saved
    /// in an earlier frame or never seen saved.
    SavedContext,
    /// A list called from the game's stack could not be stored.
    CalledList,
    /// Memory a finished list used could not be read.
    ReadFailed,
    /// The game went on before its frame was read.
    SyncTimeout,
    /// More list starts and resumes than a frame holds.
    TooManySteps,
    /// More memory touched than the snapshot holds.
    SnapshotFull,
    /// A list ran to an address that could not be read.
    BadAddress,
    /// A list ran past the command limit.
    EndlessList,
    /// Ring events were lost, or the list queue was full.
    EventsLost,
    /// The game showed a buffer outside VRAM.
    ShownOutsideVram,
    /// Nothing was drawn and no list was waiting: a CPU-drawn picture.
    NoDraws,
    /// Nothing was drawn while a list was still waiting for its end.
    ListWaiting,
    /// The GE drew, but not into the buffer shown, nor in the frame before.
    OtherTarget,
    /// The buffer shown was drawn in the frame before (its flip came after
    /// the next frame's first list).
    ShownLate,
    /// A list left open by the frame before goes on inside a CALL or with an
    /// OFFSET, where it can't be started again.
    OpenList,
    /// Draws without a list start in this frame.
    NoSteps,
    /// The GE's registers are not known for certain: commands were missed and
    /// the PSP side has not answered yet.
    StateUnknown,
}

const REASONS: [(Reason, &str); 18] = [
    (Reason::ListContext, "list context"),
    (Reason::SavedContext, "saved context"),
    (Reason::CalledList, "called list"),
    (Reason::ReadFailed, "read failed"),
    (Reason::SyncTimeout, "sync timeout"),
    (Reason::TooManySteps, "too many steps"),
    (Reason::SnapshotFull, "snapshot full"),
    (Reason::BadAddress, "bad address"),
    (Reason::EndlessList, "endless list"),
    (Reason::EventsLost, "events lost"),
    (Reason::ShownOutsideVram, "shown outside VRAM"),
    (Reason::NoDraws, "no draws"),
    (Reason::ListWaiting, "list waiting"),
    (Reason::OtherTarget, "other target"),
    (Reason::ShownLate, "shown a frame late"),
    (Reason::OpenList, "open list"),
    (Reason::NoSteps, "no steps"),
    (Reason::StateUnknown, "state unknown"),
];

/// Reasons a report names at most, the most frequent ones: a log line is
/// short, and more than this many at once says little.
const REPORTED: usize = 6;

impl Reason {
    pub const fn bit(self) -> u32 {
        1 << self as u32
    }
}

/// Whether `SealedFrame::rejected` says that the game's picture isn't ge-gxm's
/// to draw, and not only that this one frame couldn't be read.
pub const fn is_for_sony(rejected: u32) -> bool {
    let picture = Reason::ShownOutsideVram.bit() | Reason::NoDraws.bit() | Reason::ListWaiting.bit() | Reason::OtherTarget.bit() | Reason::ShownLate.bit();
    // A frame read in part may lack its draws only for that.
    rejected != 0 && rejected & !picture == 0
}

/// Completed frames after which a session's counts are reported: soon after
/// the start, then every `REPORT_EVERY` (games reach their levels late, and
/// what stops the renderer there shows only against the report before), up to
/// `REPORT_LAST`, because the user log is small and rewritten for each.
pub const REPORT_FIRST: u32 = 120;
pub const REPORT_EVERY: u32 = 1200;
pub const REPORT_LAST: u32 = 18_000;

fn report_due(frames: u32) -> bool {
    frames == REPORT_FIRST || (frames % REPORT_EVERY == 0 && frames <= REPORT_LAST)
}

/// A session's frames, and how often each reason rejected one. A frame with
/// several reasons counts for each of them.
#[derive(Clone, Copy, Debug)]
pub struct FallbackTally {
    frames: u32,
    accepted: u32,
    counts: [u32; REASONS.len()],
}

impl FallbackTally {
    pub const fn new() -> Self {
        Self { frames: 0, accepted: 0, counts: [0; REASONS.len()] }
    }

    /// Counts a completed frame by its `SealedFrame::rejected`. True when the
    /// counts are due for a report.
    pub fn note(&mut self, rejected: u32) -> bool {
        self.frames = self.frames.saturating_add(1);
        self.accepted += (rejected == 0) as u32;
        for ((reason, _), count) in REASONS.iter().zip(&mut self.counts) {
            *count += (rejected & reason.bit() != 0) as u32;
        }
        report_due(self.frames)
    }

    /// Writes e.g. `frames=120 accepted=1 rejected=119: list waiting 118, no draws 1`.
    pub fn write(&self, out: &mut impl Write) -> fmt::Result {
        write!(out, "frames={} accepted={} rejected={}", self.frames, self.accepted, self.frames - self.accepted)?;
        let mut left = self.counts;
        for n in 0..REPORTED {
            let mut most = 0;
            for i in 1..left.len() {
                if left[i] > left[most] {
                    most = i;
                }
            }
            if left[most] == 0 {
                break;
            }
            write!(out, "{} {} {}", if n == 0 { ":" } else { "," }, REASONS[most].1, left[most])?;
            left[most] = 0;
        }
        Ok(())
    }
}

impl Default for FallbackTally {
    fn default() -> Self {
        Self::new()
    }
}

impl fmt::Display for FallbackTally {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        self.write(f)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn counts_every_reason_and_names_the_most_frequent_first() {
        let mut tally = FallbackTally::new();
        tally.note(0);
        tally.note(Reason::NoDraws.bit());
        for _ in 0..3 {
            tally.note(Reason::OtherTarget.bit() | Reason::ReadFailed.bit());
        }
        tally.note(Reason::OtherTarget.bit());
        assert_eq!(tally.to_string(), "frames=6 accepted=1 rejected=5: other target 4, read failed 3, no draws 1");
    }

    #[test]
    fn a_session_without_rejections_names_none() {
        let mut tally = FallbackTally::new();
        tally.note(0);
        assert_eq!(tally.to_string(), "frames=1 accepted=1 rejected=0");
    }

    #[test]
    fn reports_a_few_times_a_session() {
        let mut tally = FallbackTally::new();
        let due: Vec<u32> = (1..=20_000).filter(|_| tally.note(0)).collect();
        assert_eq!(due[..3], [120, 1200, 2400]);
        assert_eq!((due.len(), due.last()), (16, Some(&REPORT_LAST)));
    }

    #[test]
    fn each_reason_has_its_own_name_and_bit() {
        for (i, (reason, _)) in REASONS.iter().enumerate() {
            assert_eq!(reason.bit(), 1 << i);
        }
    }

    #[test]
    fn the_longest_report_fits_a_log_line() {
        let mut tally = FallbackTally::new();
        let last = REPORT_LAST;
        tally.frames = last;
        tally.counts = [last; REASONS.len()];
        // 255 bytes, less the time stamp and "OK: ge-gxm capture ".
        assert!(tally.to_string().len() <= 255 - 24 - 19, "{}", tally.to_string().len());
    }

    #[test]
    fn a_frame_read_badly_says_nothing_about_the_picture() {
        let bits = |reasons: &[Reason]| reasons.iter().fold(0, |bits, reason| bits | reason.bit());
        assert!(!is_for_sony(0));
        assert!(is_for_sony(bits(&[Reason::NoDraws])) && is_for_sony(bits(&[Reason::OtherTarget])));
        assert!(!is_for_sony(bits(&[Reason::EventsLost])) && !is_for_sony(bits(&[Reason::EventsLost, Reason::NoDraws])));
        assert!(!is_for_sony(bits(&[Reason::StateUnknown])));
    }
}
