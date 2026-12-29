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
//! And once a whole frame waits, one that would be done only after the
//! renderer took that one is of no use, if another whole one will be in time
//! for the drawing after.
//!
//! How much of that is done depends on whether it helps the game: if a frame
//! that is only followed takes it as long as a whole one, both rules want more
//! time to spare.
//!
//! Both only guess ahead. If the renderer is done sooner than expected, the
//! frame that waits is one from when it began: drawing it would show the game
//! hardly further than before, a whole drawing time late. So the renderer
//! leaves it and waits for the next one (`RendererPace::should_wait`).

use core::sync::atomic::{AtomicU32, Ordering::Relaxed};

/// Times looked back at. One that is out of line decides for as many.
const TIMES: usize = 4;
/// Frames in a row that are only followed to catch up with the game, at most:
/// else one that is always ahead would never be drawn.
const MOST_LATE: u32 = 3;
/// Whole frames in a row after which one is followed if the renderer won't miss
/// it: only that tells whether following saves the game time.
const TRY_AFTER: u32 = 128;

/// How long the renderer is busy with a frame. All times are microseconds of
/// one clock, wrapping.
pub struct RendererPace {
    taken_at: AtomicU32,
    busy: [AtomicU32; TIMES],
    next: AtomicU32,
    /// It took a frame and hasn't asked for another since.
    is_busy: AtomicU32,
    /// When it asked first after the last one.
    asked_at: AtomicU32,
    /// From the capture thread: when the last whole frame was done, whether
    /// one was only followed since, and how long the game's frames take.
    copied_at: AtomicU32,
    has_skipped: AtomicU32,
    game_time: AtomicU32,
}

impl Default for RendererPace {
    fn default() -> Self {
        Self::new()
    }
}

impl RendererPace {
    pub const fn new() -> Self {
        const ZERO: AtomicU32 = AtomicU32::new(0);
        Self {
            taken_at: ZERO,
            busy: [ZERO; TIMES],
            next: ZERO,
            is_busy: ZERO,
            asked_at: ZERO,
            copied_at: ZERO,
            has_skipped: ZERO,
            game_time: ZERO,
        }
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
        self.asked_at.store(now, Relaxed);
        self.is_busy.store(0, Relaxed);
    }

    /// Whether the frame that waits is too old to be drawn: newer ones were
    /// left out, and the next whole one is due. It takes two frames of the
    /// game at most, the one that is being followed and the one after it. If
    /// none comes by then, the game may have stopped.
    pub fn should_wait(&self, now: u32) -> bool {
        let frame = self.game_time.load(Relaxed);
        self.has_skipped.load(Relaxed) != 0
            && now.wrapping_sub(self.copied_at.load(Relaxed)) > frame.saturating_mul(2)
            && now.wrapping_sub(self.asked_at.load(Relaxed)) <= frame.saturating_mul(5) / 2
    }

    /// The shortest of the last drawings.
    fn shortest(&self) -> u32 {
        self.busy.iter().map(|time| time.load(Relaxed)).min().unwrap_or(0)
    }

    /// Whether a frame copied whole at `at` waits for the renderer to be done.
    fn is_waiting(&self, at: u32) -> bool {
        self.is_busy.load(Relaxed) != 0 && at.wrapping_sub(self.taken_at.load(Relaxed)) as i32 > 0
    }

    /// How long the renderer surely stays busy from `now` on.
    fn busy_for(&self, now: u32) -> u32 {
        if self.is_busy.load(Relaxed) == 0 {
            return 0;
        }
        self.shortest().saturating_sub(now.wrapping_sub(self.taken_at.load(Relaxed)))
    }
}

/// How long the game's frames take.
pub struct GamePace {
    done_at: u32,
    /// Of whole frames, and of those only followed: these can take far less,
    /// since the game waits for the capture.
    times: [[u32; TIMES]; 2],
    next: [usize; 2],
    late: u32,
    /// Whole frames since the last one that was followed.
    whole_in_row: u32,
    /// The frame that is done next is only followed.
    follows: bool,
}

impl Default for GamePace {
    fn default() -> Self {
        Self::new()
    }
}

impl GamePace {
    pub const fn new() -> Self {
        Self { done_at: 0, times: [[u32::MAX; TIMES], [0; TIMES]], next: [0; 2], late: 0, whole_in_row: 0, follows: false }
    }

    /// A frame of the game is done at `now`. Whether the capture need only
    /// follow the one that begins, which `is_over` if the game has started a
    /// newer one.
    pub fn frame_done(&mut self, now: u32, renderer: &RendererPace, is_over: bool) -> bool {
        let kind = self.follows as usize;
        self.times[kind][self.next[kind]] = now.wrapping_sub(self.done_at);
        self.done_at = now;
        self.next[kind] = (self.next[kind] + 1) % TIMES;
        let longest = self.times[0].into_iter().max().unwrap_or(u32::MAX);
        // Without the longest: one hitch would have more frames copied for as
        // long as it is remembered.
        let second_longest = |mut times: [u32; TIMES], known: usize| {
            times.sort_unstable_by(|a, b| b.cmp(a));
            times[known.min(2) - 1]
        };
        let whole = second_longest(self.times[0], TIMES);
        // Never more than a whole one: a followed frame in which the game loaded
        // for a second would keep all later ones from being followed, and only
        // these could tell that it is over. The same if none is known yet.
        let followed = match self.times[1].iter().filter(|&&time| time != 0).count() {
            0 => whole,
            known => second_longest(self.times[1], known).min(whole),
        };
        self.late = if is_over && self.late < MOST_LATE { self.late + 1 } else { 0 };
        renderer.game_time.store(longest, Relaxed);
        if !self.follows {
            renderer.copied_at.store(now, Relaxed);
        }
        renderer.has_skipped.store(self.follows as u32, Relaxed);
        // Following a frame can hide behind the GE's own work: then it saves the
        // game nothing, and leaving out as many as possible isn't worth it.
        let saves_time = followed <= whole - whole / 8;
        // The one that begins, a whole one after it, and some time to spare.
        let two = followed.saturating_add(whole);
        let busy = renderer.busy_for(now);
        let is_early = two.saturating_add(if saves_time { whole / 4 } else { whole / 2 }) <= busy;
        // One waits, and the one that begins comes too late to take its place,
        // while one after it is in time for the drawing after.
        let is_waiting = renderer.is_waiting(renderer.copied_at.load(Relaxed));
        self.whole_in_row = if self.follows { 0 } else { self.whole_in_row.saturating_add(1) };
        let next = if saves_time || self.whole_in_row >= TRY_AFTER { two } else { two.saturating_add(whole).saturating_add(whole / 2) };
        let is_useless = is_waiting && busy != 0 && busy < whole && next <= busy.saturating_add(renderer.shortest());
        self.follows = self.late != 0 || is_early || is_useless;
        self.follows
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
                if newest.is_some() && renderer.should_wait(now * 1000) {
                    continue;
                }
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

    /// But one is tried now and then, as following may have begun to save time.
    #[test]
    fn a_renderer_that_keeps_up_misses_one_frame_in_128_at_most() {
        for render in [5, 30, 33, 60, 80] {
            let (copied, _) = play(33, |_| render, 2000);
            let followed = copied.iter().filter(|&&copied| !copied).count();
            assert!(followed <= 2000 / TRY_AFTER as usize, "{render}: {followed}");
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

    /// Whole frames of 60 ms, those followed of 30: the renderer still gets one
    /// as new as before, and more of the game's frames are only followed.
    #[test]
    fn quick_frames_that_are_followed_leave_room_for_more_of_them() {
        let (renderer, mut game) = (RendererPace::new(), GamePace::new());
        let (mut now, mut done_at, mut waiting, mut follows) = (0u32, 0u32, None, false);
        let (mut counts, mut ages) = ([0u32; 2], Vec::new());
        for _ in 0..2000 {
            now += if follows { 30_000 } else { 60_000 };
            counts[follows as usize] += 1;
            if done_at <= now {
                renderer.ask(done_at);
                // It takes what waits when it is done, or the next one.
                let start = if waiting.is_some() { done_at } else { now };
                if let Some(at) = waiting.take() {
                    ages.push(start - at);
                    renderer.take(start);
                    done_at = start + 200_000;
                }
            }
            if !follows {
                waiting = Some(now);
            }
            follows = game.frame_done(now, &renderer, false);
        }
        assert!(counts[1] * 10 >= counts[0] * 8, "{counts:?}");
        assert!(ages[8..].iter().all(|&age| age <= 90_000), "{ages:?}");
    }

    /// God of War's level: a whole frame takes the game 50 ms, one followed 33,
    /// a drawing 200, or 131 with ge-gxm's caches, all give or take some. Two of
    /// three frames were copied.
    #[test]
    fn little_more_than_one_frame_is_copied_for_each_drawing() {
        for (whole, followed, render, hitch) in [(50_000, 33_000, 200_000, 0), (50_000, 28_000, 200_000, 0), (45_000, 30_000, 170_000, 0), (50_000, 33_000, 200_000, 40), (52_000, 36_000, 131_000, 0), (50_000, 28_000, 115_000, 0)] {
            let (renderer, mut game) = (RendererPace::new(), GamePace::new());
            let (mut now, mut done_at, mut waiting, mut follows) = (0u32, 0u32, None, false);
            let (mut copied, mut ages) = (0, Vec::new());
            let mut noise = 1u32;
            let mut vary = |time: u32| {
                noise = noise.wrapping_mul(1_103_515_245).wrapping_add(12345);
                time - time / 10 + (noise >> 16) % (time / 5)
            };
            for frame in 1..=3000 {
                copied += !follows as u32;
                now += vary(if follows { followed } else { whole }) * if hitch != 0 && frame % hitch == 0 { 2 } else { 1 };
                if done_at <= now {
                    renderer.ask(done_at);
                    let start = if waiting.is_some() { done_at } else { now };
                    let last = waiting.take().or((!follows).then_some(now));
                    if let Some(at) = last {
                        ages.push(start - at);
                        renderer.take(start);
                        done_at = start + vary(render);
                        if at != now && !follows {
                            waiting = Some(now);
                        }
                    }
                } else if !follows {
                    waiting = Some(now);
                }
                follows = game.frame_done(now, &renderer, false);
            }
            let drawn = ages.len() as u32;
            assert!(copied * 10 <= drawn * 19, "{copied} copied for {drawn}");
            // The renderer hardly ever waits for one, and the frames are new.
            assert!(now / drawn <= render + render / 20, "{}", now / drawn);
            ages.sort_unstable();
            assert!(ages[ages.len() * 95 / 100] <= 2 * whole, "{ages:?}");
        }
    }

    #[test]
    fn a_long_wait_in_a_followed_frame_is_forgotten() {
        let (renderer, mut game, mut now) = (RendererPace::new(), GamePace::new(), 0);
        let mut follows = false;
        let mut play = |frames: u32, wait: u32| {
            let mut followed = 0;
            for frame in 0..frames {
                now += if follows { 30_000 + wait } else { 50_000 };
                if frame % 5 == 0 {
                    renderer.ask(now - 1000);
                    renderer.take(now);
                }
                follows = game.frame_done(now, &renderer, false);
                followed += follows as u32;
            }
            followed
        };
        assert!(play(100, 0) > 30);
        play(10, 2_000_000);
        play(40, 0);
        assert!(play(100, 0) > 30);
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

    #[test]
    fn a_renderer_done_early_waits_for_a_new_frame_instead_of_an_old_one() {
        // Every ninth drawing takes far less than the others.
        for (frame, usual, early) in [(40, 230, 100), (33, 210, 70), (33, 300, 150), (17, 110, 40)] {
            let (_, ages) = play(frame, |taken| if taken % 9 == 8 { early } else { usual }, 600);
            assert!(ages[4..].iter().all(|&age| age <= 2 * frame), "{frame} {usual} {early}: {ages:?}");
        }
    }

    #[test]
    fn a_game_that_stops_gets_its_last_whole_frame_drawn() {
        let (renderer, mut game) = (RendererPace::new(), GamePace::new());
        let mut now = 0;
        for _ in 0..TIMES {
            renderer.take(now);
            for _ in 0..8 {
                now += 33_000;
                game.frame_done(now, &renderer, false);
            }
            renderer.ask(now);
        }
        renderer.take(now);
        now += 33_000;
        assert!(game.frame_done(now, &renderer, false));
        now += 33_000;
        game.frame_done(now, &renderer, false);
        // The game stops here. The renderer waits 2 1/2 frames, no longer.
        renderer.ask(now + 100_000);
        assert!(renderer.should_wait(now + 100_000) && renderer.should_wait(now + 180_000));
        assert!(!renderer.should_wait(now + 190_000));
    }
}
