//! Which of a game's frames the live capture copies whole.
//!
//! Drawing a frame can take longer than the game needs for one. Of the frames
//! made meanwhile only the newest is drawn, and copying the others costs a
//! core most of its time and keeps the game waiting (`RingHeader::vita_handled`).
//! So the capture only follows the GE's state in a frame if two more will
//! surely be done before the renderer asks again: one of these is copied, as
//! new as if all had been. The same for a frame the game has already gone on
//! from: following it is how the capture catches up.
//!
//! The renderer writes, the capture thread reads. Both only guess ahead: a
//! wrong guess shows the picture before for a frame longer.

use core::sync::atomic::{AtomicU32, Ordering::Relaxed};

/// Times looked back at. One that is out of line decides for as many.
const TIMES: usize = 4;
/// Frames in a row that are only followed to catch up with the game, at most:
/// else one that is always ahead would never be drawn.
const MOST_LATE: u32 = 3;

/// How long the renderer is busy with a frame. All times are microseconds of
/// one clock, wrapping.
pub struct RendererPace {
    taken_at: AtomicU32,
    busy: [AtomicU32; TIMES],
    next: AtomicU32,
    /// It took a frame and hasn't asked for another since.
    is_busy: AtomicU32,
}

impl Default for RendererPace {
    fn default() -> Self {
        Self::new()
    }
}

impl RendererPace {
    pub const fn new() -> Self {
        Self { taken_at: AtomicU32::new(0), busy: [const { AtomicU32::new(0) }; TIMES], next: AtomicU32::new(0), is_busy: AtomicU32::new(0) }
    }

    /// The renderer took a frame it is about to draw.
    pub fn take(&self, now: u32) {
        self.taken_at.store(now, Relaxed);
        self.is_busy.store(1, Relaxed);
    }

    /// The renderer is ready for another frame, or draws none now.
    pub fn ask(&self, now: u32) {
        if self.is_busy.load(Relaxed) == 0 {
            return;
        }
        let next = self.next.load(Relaxed);
        self.busy[next as usize % TIMES].store(now.wrapping_sub(self.taken_at.load(Relaxed)), Relaxed);
        self.next.store(next.wrapping_add(1), Relaxed);
        self.is_busy.store(0, Relaxed);
    }

    /// How long the renderer surely stays busy from `now` on.
    fn busy_for(&self, now: u32) -> u32 {
        if self.is_busy.load(Relaxed) == 0 {
            return 0;
        }
        let shortest = self.busy.iter().map(|time| time.load(Relaxed)).min().unwrap_or(0);
        shortest.saturating_sub(now.wrapping_sub(self.taken_at.load(Relaxed)))
    }
}

/// How long the game's frames take.
pub struct GamePace {
    done_at: u32,
    times: [u32; TIMES],
    next: usize,
    late: u32,
}

impl Default for GamePace {
    fn default() -> Self {
        Self::new()
    }
}

impl GamePace {
    pub const fn new() -> Self {
        Self { done_at: 0, times: [u32::MAX; TIMES], next: 0, late: 0 }
    }

    /// A frame of the game is done at `now`. Whether the capture need only
    /// follow the one that begins, which `is_over` if the game has started a
    /// newer one.
    pub fn frame_done(&mut self, now: u32, renderer: &RendererPace, is_over: bool) -> bool {
        self.times[self.next] = now.wrapping_sub(self.done_at);
        self.done_at = now;
        self.next = (self.next + 1) % TIMES;
        let longest = self.times.iter().copied().max().unwrap_or(u32::MAX);
        self.late = if is_over && self.late < MOST_LATE { self.late + 1 } else { 0 };
        // Half a frame to spare.
        self.late != 0 || longest.saturating_mul(2).saturating_add(longest / 2) <= renderer.busy_for(now)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A game that needs `frame` ms, a renderer that needs `render` ms: which
    /// frames are copied, and how old each drawn one is, in ms.
    fn play(frame: u32, render: impl Fn(u32) -> u32, frames: u32) -> (Vec<bool>, Vec<u32>) {
        let (renderer, mut game) = (RendererPace::new(), GamePace::new());
        let (mut copied, mut ages) = (Vec::new(), Vec::new());
        let (mut newest, mut only_follow, mut ready_at, mut taken) = (None, false, 0, 0);
        for now in 1..=frame * frames {
            if now % frame == 0 {
                copied.push(!only_follow);
                if !only_follow {
                    newest = Some(now);
                }
                only_follow = game.frame_done(now * 1000, &renderer, false);
            }
            if now >= ready_at {
                renderer.ask(now * 1000);
                if let Some(at) = newest.take() {
                    ages.push(now - at);
                    renderer.take(now * 1000);
                    ready_at = now + render(taken);
                    taken += 1;
                }
            }
        }
        (copied, ages)
    }

    #[test]
    fn a_renderer_that_keeps_up_gets_every_frame() {
        for render in [5, 30, 33, 60, 80] {
            let (copied, _) = play(33, |_| render, 100);
            assert!(copied.iter().all(|&copied| copied), "{render}");
        }
    }

    #[test]
    fn a_slow_renderer_gets_frames_as_new_as_before_and_few_are_copied() {
        for (frame, render) in [(33, 210), (33, 140), (50, 460), (17, 100), (33, 1000)] {
            let (copied, ages) = play(frame, |_| render, 400);
            assert!(ages[6..].iter().all(|&age| age <= frame), "{frame} {render}: {ages:?}");
            // The first times are learnt from whole frames.
            let done = copied.iter().skip(200).filter(|&&copied| copied).count() as u32;
            // Out of each `render` ms at most three or four frames.
            assert!(done <= 4 * (200 * frame / render + 2), "{frame} {render}: {done}");
        }
    }

    #[test]
    fn a_renderer_that_gets_faster_waits_for_two_frames_at_most() {
        let (_, ages) = play(33, |frame| if frame < 20 { 300 } else { 40 }, 400);
        assert!(ages.iter().all(|&age| age <= 2 * 33), "{ages:?}");
        // 20 slow ones, then about every other frame.
        assert!(ages.len() > 20 + (400 - 20 * 10) / 2 - 5, "{}", ages.len());
    }

    #[test]
    fn nothing_is_left_out_before_enough_is_known_or_while_nobody_draws() {
        let (renderer, mut game) = (RendererPace::new(), GamePace::new());
        assert!((1..100).all(|frame| !game.frame_done(frame * 33_000, &renderer, false)));
        renderer.take(3_300_000);
        assert!(!game.frame_done(3_300_000, &renderer, false));
    }

    #[test]
    fn the_clock_may_wrap() {
        let (renderer, mut game) = (RendererPace::new(), GamePace::new());
        let mut now = u32::MAX - 700_000;
        for _ in 0..4 {
            renderer.take(now);
            renderer.ask(now.wrapping_add(200_000));
            for _ in 0..6 {
                now = now.wrapping_add(33_000);
                game.frame_done(now, &renderer, false);
            }
        }
        renderer.take(now);
        assert!(game.frame_done(now.wrapping_add(33_000), &renderer, false));
        assert!(!game.frame_done(now.wrapping_add(150_000), &renderer, false));
    }

    #[test]
    fn frames_that_are_over_are_followed_but_not_all() {
        let (renderer, mut game, mut now) = (RendererPace::new(), GamePace::new(), 0);
        let mut followed = |is_over: bool| {
            now += 33_000;
            game.frame_done(now, &renderer, is_over)
        };
        assert_eq!([true, true, false, true].map(&mut followed), [true, true, false, true]);
        assert_eq!([false; 2].map(&mut followed), [false; 2]);
        assert_eq!([true; 9].map(&mut followed), [true, true, true, false, true, true, true, false, true]);
    }
}
