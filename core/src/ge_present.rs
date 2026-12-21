// SPDX-License-Identifier: GPL-3.0-or-later
//! Nonblocking frame delivery, bounded buffer lifecycle, GPU fencing and
//! VSync pacing policy for NativeRes + `ge-gxm`.
//!
//! Synced from the standalone `ge-present` repository so `nativeres-core` and
//! isolated `ge-build-milestone.py` worktrees have zero external path deps.

use core::sync::atomic::Ordering;

pub const DEFAULT_SLOTS: usize = 3;
pub const PSP_LCD_PERIOD_US: u64 = 16_683;
pub const FRAME_DUE_US: u64 = 12_000;
pub const FRAME_WAIT_US: u32 = 5_000;
pub const MAX_HELD_REFRESHES: u32 = 2;

/// Wrap-around-safe sequence comparison matching `crate::frame_pool::segment_done`.
#[inline]
pub fn fence_done(done: u32, target: u32) -> bool {
    done.wrapping_sub(target) as i32 >= 0
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PresentCounters {
    pub presented_native: u64,
    pub repeated: u64,
    pub dropped: u64,
    pub duplicates: u64,
    pub fallback: u64,
    pub gpu_wait_count: u64,
    pub gpu_wait_us_total: u64,
    pub gpu_wait_us_max: u64,
    pub queue_latency_us_last: u64,
    pub queue_latency_us_max: u64,
    pub last_presented_frame_id: Option<u32>,
    pub in_flight_depth: usize,
    pub in_flight_depth_max: usize,
}

impl PresentCounters {
    pub const fn new() -> Self {
        Self {
            presented_native: 0,
            repeated: 0,
            dropped: 0,
            duplicates: 0,
            fallback: 0,
            gpu_wait_count: 0,
            gpu_wait_us_total: 0,
            gpu_wait_us_max: 0,
            queue_latency_us_last: 0,
            queue_latency_us_max: 0,
            last_presented_frame_id: None,
            in_flight_depth: 0,
            in_flight_depth_max: 0,
        }
    }

    pub fn reset(&mut self) {
        *self = Self::new();
    }

    #[inline]
    pub fn record_native(&mut self, frame_id: u32, latency_us: u64) {
        self.presented_native = self.presented_native.saturating_add(1);
        self.last_presented_frame_id = Some(frame_id);
        self.queue_latency_us_last = latency_us;
        if latency_us > self.queue_latency_us_max {
            self.queue_latency_us_max = latency_us;
        }
    }

    #[inline]
    pub fn record_repeat(&mut self) {
        self.repeated = self.repeated.saturating_add(1);
    }

    #[inline]
    pub fn record_drop(&mut self) {
        self.dropped = self.dropped.saturating_add(1);
    }

    #[inline]
    pub fn record_duplicate(&mut self) {
        self.duplicates = self.duplicates.saturating_add(1);
    }

    #[inline]
    pub fn record_fallback(&mut self) {
        self.fallback = self.fallback.saturating_add(1);
    }

    #[inline]
    pub fn record_gpu_wait(&mut self, wait_us: u64) {
        self.gpu_wait_count = self.gpu_wait_count.saturating_add(1);
        self.gpu_wait_us_total = self.gpu_wait_us_total.saturating_add(wait_us);
        if wait_us > self.gpu_wait_us_max {
            self.gpu_wait_us_max = wait_us;
        }
    }

    #[inline]
    pub fn note_in_flight(&mut self, depth: usize) {
        self.in_flight_depth = depth;
        if depth > self.in_flight_depth_max {
            self.in_flight_depth_max = depth;
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SlotState {
    Free,
    Rendering { frame_id: u32 },
    InFlight { frame_id: u32, fence: u32, captured_us: u64 },
    Ready { frame_id: u32, fence: u32, captured_us: u64 },
    Presented { frame_id: u32, fence: u32 },
    Retired { fence: u32 },
}

impl SlotState {
    #[inline]
    pub fn fence(self) -> Option<u32> {
        match self {
            SlotState::InFlight { fence, .. }
            | SlotState::Ready { fence, .. }
            | SlotState::Presented { fence, .. }
            | SlotState::Retired { fence } => Some(fence),
            SlotState::Free | SlotState::Rendering { .. } => None,
        }
    }

    #[inline]
    pub fn is_in_flight(self, done_fence: u32) -> bool {
        matches!(self.fence(), Some(f) if !fence_done(done_fence, f))
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Acquire {
    Slot(usize),
    WaitFence(u32),
}

pub struct BufferPool<const N: usize = DEFAULT_SLOTS> {
    slots: [SlotState; N],
    max_in_flight: usize,
    presented_slot: Option<usize>,
    last_fence: u32,
    have_fence: bool,
}

impl<const N: usize> BufferPool<N> {
    pub const fn new(max_in_flight: usize) -> Self {
        let clamped = if max_in_flight == 0 {
            1
        } else if max_in_flight > N {
            N
        } else {
            max_in_flight
        };
        Self {
            slots: [SlotState::Free; N],
            max_in_flight: clamped,
            presented_slot: None,
            last_fence: 0,
            have_fence: false,
        }
    }

    #[inline]
    pub fn slot(&self, index: usize) -> SlotState {
        self.slots[index]
    }

    #[inline]
    pub fn presented_slot(&self) -> Option<usize> {
        self.presented_slot
    }

    #[inline]
    pub fn in_flight_count(&self, done_fence: u32) -> usize {
        self.slots.iter().filter(|s| s.is_in_flight(done_fence)).count()
    }

    pub fn poll_fences(&mut self, done_fence: u32) {
        for slot in &mut self.slots {
            match *slot {
                SlotState::InFlight { frame_id, fence, captured_us } if fence_done(done_fence, fence) => {
                    *slot = SlotState::Ready { frame_id, fence, captured_us };
                }
                SlotState::Retired { fence } if fence_done(done_fence, fence) => {
                    *slot = SlotState::Free;
                }
                _ => {}
            }
        }
    }

    pub fn oldest_pending_fence(&self, done_fence: u32) -> Option<u32> {
        let mut oldest: Option<u32> = None;
        for slot in &self.slots {
            if let Some(fence) = slot.fence() {
                if !fence_done(done_fence, fence) {
                    oldest = Some(match oldest {
                        None => fence,
                        Some(cur) if fence.wrapping_sub(cur) as i32 > 0 => cur,
                        Some(_) => fence,
                    });
                }
            }
        }
        oldest
    }

    pub fn fence_for_budget(&self, done_fence: u32) -> Option<u32> {
        if self.in_flight_count(done_fence) < self.max_in_flight {
            return None;
        }
        self.oldest_pending_fence(done_fence)
    }

    pub fn acquire_for_render(&mut self, frame_id: u32, done_fence: u32) -> Acquire {
        self.poll_fences(done_fence);
        if let Some(wait) = self.fence_for_budget(done_fence) {
            return Acquire::WaitFence(wait);
        }
        if let Some(idx) = self.slots.iter().position(|s| matches!(s, SlotState::Free)) {
            self.slots[idx] = SlotState::Rendering { frame_id };
            return Acquire::Slot(idx);
        }
        let mut ready_indices = [0usize; N];
        let mut ready_count = 0usize;
        for (i, s) in self.slots.iter().enumerate() {
            if matches!(s, SlotState::Ready { .. }) {
                ready_indices[ready_count] = i;
                ready_count += 1;
            }
        }
        if ready_count > 1 {
            let mut oldest_idx = ready_indices[0];
            let mut oldest_id = match self.slots[oldest_idx] {
                SlotState::Ready { frame_id, .. } => frame_id,
                _ => unreachable!(),
            };
            for &idx in &ready_indices[1..ready_count] {
                if let SlotState::Ready { frame_id, .. } = self.slots[idx] {
                    if frame_id.wrapping_sub(oldest_id) as i32 > 0 {
                        continue;
                    }
                    oldest_idx = idx;
                    oldest_id = frame_id;
                }
            }
            self.slots[oldest_idx] = SlotState::Rendering { frame_id };
            return Acquire::Slot(oldest_idx);
        }
        if ready_count == 1 {
            let idx = ready_indices[0];
            self.slots[idx] = SlotState::Rendering { frame_id };
            return Acquire::Slot(idx);
        }
        match self.oldest_pending_fence(done_fence) {
            Some(fence) => Acquire::WaitFence(fence),
            None => Acquire::WaitFence(self.last_fence),
        }
    }

    pub fn mark_submitted(&mut self, slot: usize, frame_id: u32, fence: u32, captured_us: u64, done_fence: u32) -> bool {
        if !matches!(self.slots[slot], SlotState::Rendering { frame_id: cur } if cur == frame_id) {
            return false;
        }
        self.last_fence = fence;
        self.have_fence = true;
        if fence_done(done_fence, fence) {
            self.slots[slot] = SlotState::Ready { frame_id, fence, captured_us };
        } else {
            self.slots[slot] = SlotState::InFlight { frame_id, fence, captured_us };
        }
        true
    }

    pub fn cancel_render(&mut self, slot: usize) {
        if matches!(self.slots[slot], SlotState::Rendering { .. }) {
            self.slots[slot] = SlotState::Free;
        }
    }

    pub fn clear_presented(&mut self, done_fence: u32) {
        if let Some(prev) = self.presented_slot.take() {
            if let SlotState::Presented { fence, .. } = self.slots[prev] {
                self.slots[prev] = if fence_done(done_fence, fence) { SlotState::Free } else { SlotState::Retired { fence } };
            }
        }
    }

    pub fn retire_slot(&mut self, slot: usize, done_fence: u32) {
        match self.slots[slot] {
            SlotState::Ready { fence, .. } | SlotState::InFlight { fence, .. } => {
                self.slots[slot] = if fence_done(done_fence, fence) { SlotState::Free } else { SlotState::Retired { fence } };
            }
            SlotState::Rendering { .. } => self.slots[slot] = SlotState::Free,
            _ => {}
        }
    }

    pub fn mark_presented(&mut self, slot: usize, done_fence: u32) -> bool {
        let (frame_id, fence) = match self.slots[slot] {
            SlotState::Ready { frame_id, fence, .. } | SlotState::InFlight { frame_id, fence, .. } => (frame_id, fence),
            SlotState::Presented { .. } => return true,
            _ => return false,
        };
        if let Some(prev) = self.presented_slot {
            if prev != slot {
                if let SlotState::Presented { fence: pf, .. } = self.slots[prev] {
                    self.slots[prev] = if fence_done(done_fence, pf) { SlotState::Free } else { SlotState::Retired { fence: pf } };
                }
            }
        }
        self.slots[slot] = SlotState::Presented { frame_id, fence };
        self.presented_slot = Some(slot);
        true
    }

    pub fn reset_preserving_fences(&mut self, done_fence: u32) {
        self.presented_slot = None;
        for slot in &mut self.slots {
            match *slot {
                SlotState::Free => {}
                SlotState::Rendering { .. } => *slot = SlotState::Free,
                SlotState::InFlight { fence, .. }
                | SlotState::Ready { fence, .. }
                | SlotState::Presented { fence, .. }
                | SlotState::Retired { fence } => {
                    *slot = if fence_done(done_fence, fence) { SlotState::Free } else { SlotState::Retired { fence } };
                }
            }
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PacingConfig {
    pub refresh_period_us: u64,
    pub frame_due_us: u64,
    pub frame_wait_us: u32,
    pub max_held_refreshes: u32,
    pub max_in_flight: usize,
}

impl PacingConfig {
    pub const fn default_vita() -> Self {
        Self {
            refresh_period_us: PSP_LCD_PERIOD_US,
            frame_due_us: FRAME_DUE_US,
            frame_wait_us: FRAME_WAIT_US,
            max_held_refreshes: MAX_HELD_REFRESHES,
            max_in_flight: 2,
        }
    }
}

impl Default for PacingConfig {
    fn default() -> Self {
        Self::default_vita()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    Native,
    Disabled,
    Suspended,
    SystemOverlay,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameInput {
    Native { frame_id: u32, captured_us: u64 },
    Fallback { frame_id: u32 },
    Unavailable,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PresentAction {
    PresentNew { slot: usize, frame_id: u32 },
    Repeat { slot: usize, frame_id: u32 },
    Fallback,
}

pub struct Presenter<const N: usize = DEFAULT_SLOTS> {
    config: PacingConfig,
    pool: BufferPool<N>,
    counters: PresentCounters,
    mode: Mode,
    last_new_frame_us: u64,
    last_native_frame_id: Option<u32>,
    consecutive_holds: u32,
}

impl<const N: usize> Presenter<N> {
    pub const fn new(config: PacingConfig) -> Self {
        Self {
            pool: BufferPool::new(config.max_in_flight),
            config,
            counters: PresentCounters::new(),
            mode: Mode::Native,
            last_new_frame_us: 0,
            last_native_frame_id: None,
            consecutive_holds: 0,
        }
    }

    #[inline]
    pub fn pool(&self) -> &BufferPool<N> {
        &self.pool
    }

    #[inline]
    pub fn counters(&self) -> &PresentCounters {
        &self.counters
    }

    #[inline]
    pub fn wait_budget_us(&self, now_us: u64) -> u32 {
        if self.mode == Mode::Native && now_us.wrapping_sub(self.last_new_frame_us) > self.config.frame_due_us {
            self.config.frame_wait_us
        } else {
            0
        }
    }

    #[inline]
    pub fn fence_to_wait(&mut self, done_fence: u32) -> Option<u32> {
        self.pool.poll_fences(done_fence);
        let depth = self.pool.in_flight_count(done_fence);
        self.counters.note_in_flight(depth);
        self.pool.fence_for_budget(done_fence)
    }

    pub fn set_mode(&mut self, mode: Mode, done_fence: u32) {
        if self.mode != mode {
            self.mode = mode;
            if mode != Mode::Native {
                self.pool.reset_preserving_fences(done_fence);
                self.last_native_frame_id = None;
                self.consecutive_holds = 0;
            }
            self.counters.note_in_flight(self.pool.in_flight_count(done_fence));
        }
    }

    pub fn reset(&mut self, done_fence: u32) {
        self.pool.reset_preserving_fences(done_fence);
        self.last_new_frame_us = 0;
        self.last_native_frame_id = None;
        self.consecutive_holds = 0;
        self.counters.note_in_flight(self.pool.in_flight_count(done_fence));
    }

    #[inline]
    pub fn record_gpu_wait(&mut self, wait_us: u64) {
        self.counters.record_gpu_wait(wait_us);
    }

    #[inline]
    pub fn record_fallback(&mut self, done_fence: u32) {
        self.pool.clear_presented(done_fence);
        self.consecutive_holds = 0;
        self.counters.record_fallback();
    }

    pub fn acquire_for_submit(&mut self, frame_id: u32, done_fence: u32) -> Option<Acquire> {
        if self.mode != Mode::Native {
            return None;
        }
        if let Some(last) = self.last_native_frame_id {
            let delta = frame_id.wrapping_sub(last) as i32;
            if delta == 0 {
                self.counters.record_duplicate();
                return None;
            }
            if delta < 0 {
                self.counters.record_drop();
                return None;
            }
        }
        let acq = self.pool.acquire_for_render(frame_id, done_fence);
        self.counters.note_in_flight(self.pool.in_flight_count(done_fence));
        Some(acq)
    }

    /// Completes an async FIFO submission and immediately selects it for
    /// presentation on the same single-context GXM display queue.
    pub fn commit_presented(&mut self, slot: usize, frame_id: u32, fence: u32, now_us: u64, captured_us: u64, done_fence: u32) -> bool {
        if !self.pool.mark_submitted(slot, frame_id, fence, captured_us, done_fence) {
            return false;
        }
        let ok = self.pool.mark_presented(slot, done_fence);
        if ok {
            self.last_native_frame_id = Some(frame_id);
            self.last_new_frame_us = now_us;
            self.consecutive_holds = 0;
            self.counters.record_native(frame_id, now_us.saturating_sub(captured_us));
        }
        self.counters.note_in_flight(self.pool.in_flight_count(done_fence));
        ok
    }

    pub fn abort_submit(&mut self, slot: usize, done_fence: u32) {
        self.pool.cancel_render(slot);
        self.pool.clear_presented(done_fence);
        self.consecutive_holds = 0;
        self.counters.record_fallback();
        self.counters.note_in_flight(self.pool.in_flight_count(done_fence));
    }

    pub fn repeat_or_fallback(&mut self, done_fence: u32) -> bool {
        self.pool.poll_fences(done_fence);
        self.counters.note_in_flight(self.pool.in_flight_count(done_fence));
        if self.mode == Mode::Native && self.pool.presented_slot().is_some() {
            self.counters.record_repeat();
            true
        } else {
            self.counters.record_fallback();
            false
        }
    }
}

#[allow(dead_code)]
const _: Ordering = Ordering::Relaxed;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn async_fifo_bounds_in_flight_and_tracks_honest_counts() {
        let mut p: Presenter = Presenter::new(PacingConfig::default());
        assert_eq!(p.fence_to_wait(0), None);
        let s0 = match p.acquire_for_submit(1, 0).unwrap() {
            Acquire::Slot(s) => s,
            other => panic!("{other:?}"),
        };
        assert!(p.commit_presented(s0, 1, 1, 16_683, 15_000, 0));
        assert_eq!(p.fence_to_wait(0), None);
        // Repeat for 30 FPS game does not increment presented_native.
        assert!(p.repeat_or_fallback(0));
        assert_eq!(p.counters().presented_native, 1);
        assert_eq!(p.counters().repeated, 1);

        let s1 = match p.acquire_for_submit(2, 0).unwrap() {
            Acquire::Slot(s) => s,
            other => panic!("{other:?}"),
        };
        assert!(p.commit_presented(s1, 2, 2, 33_366, 32_000, 0));
        // Now 2 frames are in flight -> fence_to_wait returns fence 1.
        assert_eq!(p.fence_to_wait(0), Some(1));
        assert_eq!(p.fence_to_wait(1), None);
        // Duplicate ID rejected honestly.
        assert_eq!(p.acquire_for_submit(2, 1), None);
        assert_eq!(p.counters().duplicates, 1);
        // Late ID rejected honestly.
        assert_eq!(p.acquire_for_submit(1, 1), None);
        assert_eq!(p.counters().dropped, 1);
    }

    #[test]
    fn reset_preserves_unfinished_fences() {
        let mut p: Presenter = Presenter::new(PacingConfig::default());
        let s0 = match p.acquire_for_submit(1, 0).unwrap() {
            Acquire::Slot(s) => s,
            other => panic!("{other:?}"),
        };
        assert!(p.commit_presented(s0, 1, 5, 16_683, 15_000, 0));
        p.reset(4);
        assert!(matches!(p.pool().slot(s0), SlotState::Retired { fence: 5 }));
        assert!(!p.repeat_or_fallback(4));
        assert_eq!(p.fence_to_wait(5), None);
        assert!(matches!(p.pool().slot(s0), SlotState::Free));
    }
}
