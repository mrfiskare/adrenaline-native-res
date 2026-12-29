//! Opt-in secondary renderer backed by the pinned independent `ge-gxm` dependency.
//!
//! Includes a built-in sealed-frame capture producer (`nativeres_core::ge_capture`),
//! synchronous `ge-gxm` submission (`vita/ge-gxm/frame.h`), and double-buffered
//! DMA-staged presentation (`targets::stage_ge_readback`). External `ge-capture`
//! extensions may still override the producer via [`register`].

use core::ffi::c_void;
use core::ptr::{addr_of, addr_of_mut, null, null_mut, read_volatile, write_volatile};
use core::sync::atomic::{AtomicBool, AtomicPtr, AtomicU32, AtomicU64, Ordering};

use nativeres_core::command::op;
use nativeres_core::drawn_pages::DrawnPages;
use nativeres_core::event_ring::{self, Next, RawEvent, Ring, RingHeader, RingReader, RingSource};
use nativeres_core::fallback_reasons::{is_for_sony, FallbackTally, Reason};
use nativeres_core::ge_capture::{
    self, FoundPages, FrameDisposition, GeCapture, HarvestSource, SealedFrame as CapturedFrame, PAGE_SIZE, SYNC_LIST_PC,
};
use nativeres_core::ge_present::{Acquire, Mode as PresentMode, PacingConfig, Presenter};
use nativeres_core::memory::{physical, RAM_START};
use nativeres_core::psp_link::{VramRequestTable, VRAM_REQUESTS_ADDRESS};
use nativeres_core::capture_pacing::{GamePace, RendererPace};
use nativeres_core::triple_buffer::{Consumer, Producer, TripleBuffer, SLOTS};
use nativeres_core::vram_requests::{VramRange, VramRequests, MAX_RANGES, VRAM_SIZE, VRAM_START};

use crate::{basic_programs, frame_loop, gxm, log, options, platform, sys, targets, user_log, SingleThreaded};

pub type Read = unsafe extern "C" fn(*mut c_void, u32, u32) -> *const u8;
pub type Write = unsafe extern "C" fn(*mut c_void, u32, u32) -> *mut u8;

pub struct SealedFrame {
    pub backend: *mut c_void,
    pub ge: *mut c_void,
    pub pcs: &'static [u32],
    pub memory: *mut c_void,
    pub read: Read,
    pub write: Write,
    pub address: u32,
    pub number: u32,
}

type Provider = unsafe fn() -> Option<SealedFrame>;
static PROVIDER: AtomicPtr<()> = AtomicPtr::new(null_mut());

/// Register once, from an extension's `before_hooks` callback. The provider
/// runs on the display thread immediately before Adrenaline begins its scene.
///
/// # Safety
/// The returned values must obey `vita/ge-gxm/frame.h`, describe the current
/// Sony scanout, and stay valid through synchronous rendering. The provider
/// owns the ge-gxm context, patcher, notification slot and private memory. It
/// must not reuse a frame ID for different data or return old game data.
pub unsafe fn register(provider: Provider) {
    PROVIDER.store(provider as *mut (), Ordering::Release);
}

#[repr(C)]
struct GeGxmMemory {
    arena: *mut c_void,
    arena_bytes: u32,
    buffers: *mut c_void,
    buffer_bytes: u32,
    readback: *mut c_void,
    textures: *mut c_void,
    texture_bytes: u32,
    /// The context's ring buffers, 0 for GXM's default sizes.
    fragment_ring: u32,
    vdm_ring: u32,
    /// Where models stay, null for none.
    meshes: *mut c_void,
    mesh_bytes: u32,
}

#[repr(C)]
struct SubmitStep {
    kind: u32,
    pc: u32,
    stall: u32,
}

/// `GeGxmWork` (ge_gxm.h): draws, loads, scenes, copies, readbacks, waits,
/// microseconds waited, bytes of vertices and of textures, draws sent to the
/// GPU, textures decoded to be kept, pixels read back, buffers that made room,
/// readbacks of depth, microseconds in the backend's draws (with their waits),
/// draws whose vertices the GPU moves.
type GeWork = [u32; GE_WORK];
const GE_WORK: usize = 30;

/// `NativeresGeFailure` (vita/ge-gxm/frame.h).
#[repr(C)]
struct GeFailure {
    /// 1 begin, 2 state sync, 3 a step, 4 end, 5 no surface to show.
    at: u32,
    step: u32,
    fault: u32,
    stage: u32,
}

/// `NATIVERES_GE_NOT_SHOWN` (frame.h): drawn, but no screen shows it.
const NOT_SHOWN: i32 = 1;
static NOT_SHOWN_FRAMES: AtomicU32 = AtomicU32::new(0);

/// The GE's REGION2: the last column and row drawn in.
const REGION_2: u8 = 0x16;

const GE_ARENA_BYTES: u32 = 4 * 1024 * 1024;
/// What of it is for the vertices and indices of models that stay from frame
/// to frame, in builds that keep them: those are not copied into the rest.
const GE_MESHES_BYTES: u32 = if cfg!(feature = "ge-caches") { 1536 * 1024 } else { 0 };
/// What ge-gxm does with a list (ge.h, `GE_QUICK` and those after it).
/// Keeping draw states (4) and models (8) is for builds that try it.
const GE_MODE: i32 = 1 | 2 | if cfg!(feature = "ge-caches") { 4 | 8 } else { 0 };
/// How many ended scenes the GPU may still have to draw before the CPU waits.
/// Some games end a frame with a dozen small ones after the one that takes the
/// GPU long, all at once.
const GE_AHEAD: u32 = 15;
/// ge-gxm's buffers: two screens with their depth take 7 of it at twice the
/// PSP's size, and what a game draws besides needs room too: with 16, God of
/// War's level had to bring one back from memory in each frame. The CPU reads
/// pixels back from its first 2. The smaller sizes are for a Vita that has no
/// more to give.
const GE_BUFFERS_BYTES: u32 = 18 * 1024 * 1024;
const GE_BUFFERS_LESS_BYTES: [u32; 2] = [16 * 1024 * 1024, 12 * 1024 * 1024];
/// Where ge-gxm keeps decoded textures from frame to frame, or the smaller
/// size, or nothing: it then decodes one each time a draw changes to it. With
/// a MiB more, God of War's menu had too little left to decode them in.
const GE_TEXTURES_BYTES: u32 = 5 * 1024 * 1024;
const GE_TEXTURES_LEAST_BYTES: u32 = 3 * 1024 * 1024;
const GE_VRAM_BYTES: usize = VRAM_SIZE as usize;
const GE_STAGING_BYTES: usize = 1024 * 1024;
const AHEAD_STAGING_BYTES: usize = 64 * 1024;
const GE_VDM_RING_BYTES: u32 = 256 * 1024;
const GE_VERTEX_RING_BYTES: u32 = 1024 * 1024;
const GE_FRAGMENT_RING_BYTES: u32 = 2 * 1024 * 1024;
const GE_FRAGMENT_USSE_BYTES: u32 = 64 * 1024;
/// Dedicated GXM notification slot for ge-gxm (slot 496 belongs to M0 frame_pool).
const GE_NOTIFICATION_SLOT: usize = 497;

const CAPTURE_POLL_US: u32 = 1000;
const CAPTURE_IDLE_US: u32 = 200 * 1000;
const CAPTURE_PRIORITY: i32 = 0x70;
const CAPTURE_STACK_SIZE: u32 = if cfg!(feature = "ge-oracle") { 0x40000 } else { 0x10000 };
const WORK_PRIORITY: i32 = 0xA0;
/// The thread that makes ge-gxm's draws: cores 0 to 2, which was best for the
/// recorder too (`recorder_thread`), and the room for draws that wait.
const DRAW_CORES: i32 = 0x0001_0000 | 0x0002_0000 | 0x0004_0000;
const DRAW_QUEUE_BYTES: u32 = 256 * 1024;
const WORK_STACK_SIZE: u32 = 256 * 1024;
const VRAM_WAIT_LIMIT_US: u64 = 30_000;

#[no_mangle]
#[used]
#[allow(non_upper_case_globals)]
pub static nativeres_plan_fixed_ge_work_stack: u32 = sys::pages(WORK_STACK_SIZE as usize);

#[no_mangle]
#[used]
#[allow(non_upper_case_globals)]
pub static nativeres_plan_fixed_ge_frames: u32 = sys::pages(core::mem::size_of::<CapturedFrame>() * SLOTS);

#[no_mangle]
#[used]
#[allow(non_upper_case_globals)]
pub static nativeres_plan_phycont_ge_arena: u32 = sys::pages(GE_ARENA_BYTES as usize);

#[no_mangle]
#[used]
#[allow(non_upper_case_globals)]
pub static nativeres_plan_phycont_ge_buffers: u32 = sys::pages(GE_BUFFERS_BYTES as usize);

extern "C" {
    fn ge_create() -> *mut c_void;
    /// 1: whole meshes, sampled at the target's own resolution; 2 as well: their
    /// vertices are the GPU's work (ge.h). Not exact.
    fn ge_quick(ge: *mut c_void, quick: i32);
    #[cfg(feature = "ge-caches")]
    fn ge_stores(ge: *const c_void, out: *mut [u32; 8]);
    #[cfg(feature = "ge-caches")]
    fn ge_store_misses(ge: *const c_void, out: *mut [u32; 6]);
    fn ge_gxm_set_quick(backend: *mut c_void, quick: i32);
    fn ge_gxm_set_ahead(backend: *mut c_void, scenes: u32);
    fn ge_gxm_set_thread(backend: *mut c_void, cores: i32, priority: i32, queue_bytes: u32) -> i32;
    #[cfg(feature = "ge-profile")]
    fn ge_profile_clock(clock: Option<extern "C" fn() -> u32>);
    #[cfg(feature = "ge-profile")]
    fn ge_profile_frame();
    #[cfg(feature = "ge-profile")]
    fn ge_gxm_set_scenes(backend: *mut c_void, ended: Option<unsafe extern "C" fn(*const Scene)>);
    fn ge_gxm_quick_error(backend: *const c_void) -> i32;
    fn ge_gxm_create(
        out: *mut *mut c_void,
        context: *mut gxm::Context,
        patcher: *mut gxm::ShaderPatcher,
        memory: *const GeGxmMemory,
    ) -> i32;
    fn ge_gxm_set_clock(backend: *mut c_void, now: unsafe extern "C" fn() -> u32);
    fn ge_gxm_layout(out: *mut [u32; 2]);
    fn ge_gxm_work(backend: *const c_void, out: *mut GeWork);
    fn ge_gxm_set_notification(backend: *mut c_void, slot: *mut u32);
    fn ge_gxm_fence_done(backend: *const c_void) -> u32;
    fn ge_gxm_wait_fence(backend: *mut c_void, fence: u32) -> i32;
    fn ge_gxm_depth(
        backend: *mut c_void,
        address: u32,
        stride: u32,
        values: *mut *const u32,
        pitch: *mut u32,
        width: *mut u32,
        height: *mut u32,
    ) -> i32;
    fn nativeres_ge_failure() -> *const GeFailure;
    fn nativeres_ge_memory_version() -> u32;
    fn nativeres_ge_read_ahead(read: Read, memory: *mut c_void);
    fn sceGxmUnmapFragmentUsseMemory(base: *mut c_void) -> i32;
    fn ge_gxm_sync(backend: *mut c_void, ge: *mut c_void, address: u32, bytes: u32, writing: i32, read: Read, write: Write, memory: *mut c_void) -> i32;
    fn nativeres_ge_submit_present(
        backend: *mut c_void,
        ge: *mut c_void,
        steps: *const SubmitStep,
        count: u32,
        reset_first: i32,
        sync_pc: u32,
        display_address: u32,
        display_stride: u32,
        display_format: u32,
        read: Read,
        write: Write,
        memory: *mut c_void,
        surface: *mut *const c_void,
        width: *mut u32,
        height: *mut u32,
        stride: *mut u32,
        fence_out: *mut u32,
    ) -> i32;
    fn nativeres_ge_frame(
        backend: *mut c_void,
        ge: *mut c_void,
        pcs: *const u32,
        count: u32,
        read: Read,
        write: Write,
        memory: *mut c_void,
        pixels: *mut *const u32,
        pitch: *mut u32,
    ) -> i32;
}

// ------------------------------------------------------------ triple-buffered frame handoff

static FRAME_BUFFER: TripleBuffer = TripleBuffer::new();
/// How long a frame keeps the display thread, for the capture.
static RENDERER_PACE: RendererPace = RendererPace::new();
/// Passes of the display that waited for a newer frame than the one there.
static LEFT_WAITING: AtomicU32 = AtomicU32::new(0);
static FRAME_SLOTS: AtomicPtr<CapturedFrame> = AtomicPtr::new(null_mut());
static FRAMES_READY: AtomicBool = AtomicBool::new(false);
static PRODUCER: SingleThreaded<Producer> = SingleThreaded::new(TripleBuffer::sides().0);
static CONSUMER: SingleThreaded<Consumer> = SingleThreaded::new(TripleBuffer::sides().1);
static SESSION_GENERATION: AtomicU32 = AtomicU32::new(0);

/// What became of the session's accepted frames, for the capture thread's
/// report: the user log takes no ERROR line once a first frame was drawn.
struct SubmitCounts {
    /// Times the display loop asked for a picture. 0: it draws nothing
    /// (Graphics Filtering Original), so neither can we.
    asked: AtomicU32,
    drawn: AtomicU32,
    failed: AtomicU32,
    not_shown: AtomicU32,
    /// The last failure: `ge_gxm`'s code, the GE fault, the address missed.
    last_rc: AtomicU32,
    last_fault: AtomicU32,
    last_miss: AtomicU32,
    /// `GeFailure::at`.
    last_at: AtomicU32,
}

static SUBMITS: SubmitCounts = SubmitCounts {
    asked: AtomicU32::new(0),
    drawn: AtomicU32::new(0),
    failed: AtomicU32::new(0),
    not_shown: AtomicU32::new(0),
    last_rc: AtomicU32::new(0),
    last_fault: AtomicU32::new(0),
    last_miss: AtomicU32::new(0),
    last_at: AtomicU32::new(0),
};

/// What `read_live` read since the last report, and where last.
struct LiveReads {
    count: AtomicU32,
    bytes: AtomicU32,
    last: AtomicU32,
}

static LIVE_READS: LiveReads = LiveReads { count: AtomicU32::new(0), bytes: AtomicU32::new(0), last: AtomicU32::new(0) };

/// Times of one kind since the last report.
struct Times {
    count: AtomicU32,
    total_us: AtomicU32,
    most_us: AtomicU32,
}

impl Times {
    const fn new() -> Self {
        Times { count: AtomicU32::new(0), total_us: AtomicU32::new(0), most_us: AtomicU32::new(0) }
    }

    fn note(&self, us: u64) {
        self.count.fetch_add(1, Ordering::Relaxed);
        self.total_us.fetch_add(us as u32, Ordering::Relaxed);
        self.most_us.fetch_max(us as u32, Ordering::Relaxed);
    }

    /// (how many, average, longest), and starts anew.
    fn take(&self) -> (u32, u32, u32) {
        let count = self.count.swap(0, Ordering::Relaxed);
        let total = self.total_us.swap(0, Ordering::Relaxed);
        (count, total.checked_div(count).unwrap_or(0), self.most_us.swap(0, Ordering::Relaxed))
    }
}

/// Frames since the last report that took pages from the PSP's memory instead
/// of ge-gxm's older buffers (`drawn_pages`), and the pages.
static GIVEN_BACK: [AtomicU32; 2] = [const { AtomicU32::new(0) }; 2];

/// What GXM said to a quick program it could not make, 0 for none.
static QUICK_ERROR: AtomicU32 = AtomicU32::new(0);
/// What ge-gxm did for the frames since the last report, summed.
static WORK: [AtomicU32; GE_WORK] = [const { AtomicU32::new(0) }; GE_WORK];

unsafe extern "C" fn clock_us() -> u32 {
    sys::now_us() as u32
}

/// ge-gxm's work for a frame (the display thread waits for it).
static SUBMIT_TIMES: Times = Times::new();
/// How long the thread that does it has run since it started, in microseconds:
/// what is missing to `SUBMIT_TIMES` it spent waiting, or another thread had
/// its core.
static SUBMIT_RUN: AtomicU32 = AtomicU32::new(0);
/// The display thread's waits for the GPU.
static GPU_WAITS: Times = Times::new();
/// The capture thread's work for a frame.
static CAPTURE_TIMES: Times = Times::new();
/// The same for frames whose state was only followed (`capture_pacing`).
static FOLLOWED_TIMES: Times = Times::new();

impl SubmitCounts {
    fn reset(&self) {
        for count in [&self.asked, &self.drawn, &self.failed, &self.not_shown, &self.last_rc, &self.last_fault, &self.last_miss, &self.last_at] {
            count.store(0, Ordering::Relaxed);
        }
    }
}

// ------------------------------------------------------------ display-thread runtime

struct GeRuntime {
    init_attempted: bool,
    ready: bool,
    ge: *mut c_void,
    backend: *mut c_void,
    notify_slot: *mut u32,
    presenter: Presenter,
    vram_shadow: *mut u8,
    vram_dirty: [u8; 256],
    drawn_pages: DrawnPages,
    read_staging: *mut u8,
    /// The same for `read_ahead`, or null.
    ahead_staging: *mut u8,
    last_rendered: u32,
    last_session: u32,
    last_disposition: FrameDisposition,
    /// Why the capture could not read a frame since the picture shown, its
    /// `rejected`: that picture then only stays for `HOLD_US`.
    held_for: u32,
    session_needs_reset: bool,
    last_failed: bool,
    needs_resync: bool,
    diag_frames_seen: u32,
    error_logs: u32,
    error_kind: (i32, u32, u32, u32),
}

static RUNTIME: SingleThreaded<GeRuntime> = SingleThreaded::new(GeRuntime {
    init_attempted: false,
    ready: false,
    ge: null_mut(),
    backend: null_mut(),
    notify_slot: null_mut(),
    presenter: Presenter::new(PacingConfig::default_vita()),
    vram_shadow: null_mut(),
    vram_dirty: [0; 256],
    drawn_pages: DrawnPages::new(),
    read_staging: null_mut(),
    ahead_staging: null_mut(),
    last_rendered: 0,
    last_session: 0,
    last_disposition: FrameDisposition::Fallback,
    held_for: 0,
    session_needs_reset: true,
    last_failed: false,
    needs_resync: true,
    diag_frames_seen: 0,
    error_logs: 0,
    error_kind: (0, 0, 0, 0),
});

struct FrameView {
    frame: *const CapturedFrame,
    vram_shadow: *mut u8,
    vram_dirty: *mut [u8; 256],
    vram_loaded: [u8; 256],
    staging: *mut u8,
    miss_addr: u32,
    miss_bytes: u32,
    miss_write: bool,
    found: FoundPages,
    /// Reads of PSP RAM, and those of them as long as the walk of a list asks for.
    #[cfg(feature = "ge-profile")]
    reads: [u32; 2],
}

#[inline]
fn norm_vram(phys: u32) -> Option<u32> {
    if (VRAM_START..0x0480_0000).contains(&phys) {
        Some(VRAM_START | (phys & 0x001F_FFFF))
    } else {
        None
    }
}

unsafe fn vram_is_dirty(dirty: &[u8; 256], page_idx: usize) -> bool {
    (dirty[page_idx >> 3] & (1 << (page_idx & 7))) != 0
}

unsafe fn vram_set_dirty(dirty: &mut [u8; 256], page_idx: usize) {
    dirty[page_idx >> 3] |= 1 << (page_idx & 7);
}

unsafe extern "C" fn mem_read(user: *mut c_void, addr: u32, bytes: u32) -> *const u8 {
    if user.is_null() || bytes == 0 {
        return null();
    }
    let view = &mut *user.cast::<FrameView>();
    let frame = &*view.frame;
    let phys = physical(addr);
    let len = bytes as usize;
    if let Some(vaddr) = norm_vram(phys) {
        let off = (vaddr - VRAM_START) as usize;
        let Some(end) = off.checked_add(len) else {
            view.miss_addr = addr;
            view.miss_bytes = bytes;
            view.miss_write = false;
            return null();
        };
        if end > GE_VRAM_BYTES {
            view.miss_addr = addr;
            view.miss_bytes = bytes;
            view.miss_write = false;
            return null();
        }
        let first_page = off / PAGE_SIZE;
        let last_page = (end - 1) / PAGE_SIZE;
        let dirty = &*view.vram_dirty;
        let loaded = &mut view.vram_loaded;
        for p in first_page..=last_page {
            if !vram_is_dirty(dirty, p) && !vram_is_dirty(loaded, p) {
                if let Some(src) = frame.snapshot.find_page(VRAM_START + (p * PAGE_SIZE) as u32) {
                    core::ptr::copy_nonoverlapping(src.as_ptr(), view.vram_shadow.add(p * PAGE_SIZE), PAGE_SIZE);
                }
                vram_set_dirty(loaded, p);
            }
        }
        return view.vram_shadow.add(off);
    }
    let staging = core::slice::from_raw_parts_mut(view.staging, GE_STAGING_BYTES);
    let version = nativeres_ge_memory_version();
    #[cfg(feature = "ge-profile")]
    {
        view.reads[0] += 1;
        view.reads[1] += matches!(len, 64 | 256 | 1024) as u32;
    }
    let held = frame.read_noting(&mut view.found, version, phys, len, staging).unwrap_or_else(|| read_live(frame, version, phys, len, staging));
    if held.is_null() {
        view.miss_addr = addr;
        view.miss_bytes = bytes;
        view.miss_write = false;
    } else if view.miss_addr != 0 && !view.miss_write {
        // The one before was tried again with fewer bytes, or done without.
        view.miss_addr = 0;
        view.miss_bytes = 0;
    }
    held
}

/// What `read_ahead` reads: nothing the thread of the lists' walk changes.
struct AheadView {
    frame: *const CapturedFrame,
    staging: *mut u8,
}

/// PSP RAM as the frame began with it, for the thread that makes the draws,
/// beside `mem_read`. Null for all the capture doesn't hold.
unsafe extern "C" fn read_ahead(user: *mut c_void, addr: u32, bytes: u32) -> *const u8 {
    let view = &*user.cast::<AheadView>();
    let phys = physical(addr);
    if bytes == 0 || phys < RAM_START || phys.checked_add(bytes).is_none_or(|end| end > SYNC_LIST_PC) {
        return null();
    }
    let staging = core::slice::from_raw_parts_mut(view.staging, AHEAD_STAGING_BYTES);
    (*view.frame).snapshot.read_range(0, phys, bytes as usize, staging).map_or(null(), |(at, _)| at)
}

/// Reads PSP RAM the capture doesn't hold all of: the pages it holds from
/// there, the rest as the game has them now. That may be newer than the frame,
/// but a frame that fails shows nothing native at all. Null: not PSP RAM, or
/// the capture's own lists, which lie at addresses no game uses.
unsafe fn read_live(frame: &CapturedFrame, version: u32, phys: u32, len: usize, staging: &mut [u8]) -> *const u8 {
    let Some(end) = phys.checked_add(len as u32) else { return null() };
    if phys < RAM_START || end > SYNC_LIST_PC {
        return null();
    }
    let live = platform::psp_memory(phys, len as u32);
    if live.is_null() {
        return null();
    }
    LIVE_READS.count.fetch_add(1, Ordering::Relaxed);
    LIVE_READS.bytes.fetch_add(len as u32, Ordering::Relaxed);
    LIVE_READS.last.store(phys, Ordering::Relaxed);
    if len > staging.len() {
        return live;
    }
    platform::psp_copy(staging.as_mut_ptr(), live, len as u32);
    let mut at = phys;
    while at < end {
        let page = at & !(PAGE_SIZE as u32 - 1);
        let next = (page + PAGE_SIZE as u32).min(end);
        if let Some(held) = frame.snapshot.find_page_in(page, version) {
            staging[(at - phys) as usize..(next - phys) as usize]
                .copy_from_slice(&held[(at - page) as usize..(next - page) as usize]);
        }
        at = next;
    }
    staging.as_ptr()
}

unsafe extern "C" fn mem_write(user: *mut c_void, addr: u32, bytes: u32) -> *mut u8 {
    if user.is_null() || bytes == 0 {
        return null_mut();
    }
    let view = &mut *user.cast::<FrameView>();
    let frame = &*view.frame;
    let Some(vaddr) = norm_vram(physical(addr)) else {
        view.miss_addr = addr;
        view.miss_bytes = bytes;
        view.miss_write = true;
        return null_mut();
    };
    let off = (vaddr - VRAM_START) as usize;
    let len = bytes as usize;
    let Some(end) = off.checked_add(len) else {
        view.miss_addr = addr;
        view.miss_bytes = bytes;
        view.miss_write = true;
        return null_mut();
    };
    if end > GE_VRAM_BYTES {
        view.miss_addr = addr;
        view.miss_bytes = bytes;
        view.miss_write = true;
        return null_mut();
    }
    let first_page = off / PAGE_SIZE;
    let last_page = (end - 1) / PAGE_SIZE;
    let dirty = &mut *view.vram_dirty;
    let loaded = &mut view.vram_loaded;
    for p in first_page..=last_page {
        if !vram_is_dirty(dirty, p) {
            if !vram_is_dirty(loaded, p) {
                if let Some(src) = frame.snapshot.find_page(VRAM_START + (p * PAGE_SIZE) as u32) {
                    core::ptr::copy_nonoverlapping(src.as_ptr(), view.vram_shadow.add(p * PAGE_SIZE), PAGE_SIZE);
                }
                vram_set_dirty(loaded, p);
            }
            vram_set_dirty(dirty, p);
        }
    }
    view.vram_shadow.add(off)
}

#[derive(Clone, Copy)]
struct OwnedBlock {
    id: sys::SceUID,
    base: *mut c_void,
    mapped: bool,
    frag_usse: bool,
}

impl OwnedBlock {
    const EMPTY: Self = Self { id: -1, base: null_mut(), mapped: false, frag_usse: false };

    unsafe fn release(&mut self) {
        if !self.base.is_null() {
            if self.frag_usse {
                let _ = sceGxmUnmapFragmentUsseMemory(self.base);
            } else if self.mapped {
                let _ = gxm::sceGxmUnmapMemory(self.base);
            }
        }
        if self.id >= 0 {
            sys::free_block(self.id);
        }
        *self = Self::EMPTY;
    }
}

unsafe fn alloc_mapped_block(name: &'static [u8], block_type: u32, bytes: u32, attribs: u32) -> OwnedBlock {
    let aligned = sys::pages(bytes as usize);
    let id = sys::alloc_block(name.as_ptr(), block_type, aligned, null_mut());
    if id < 0 {
        return OwnedBlock::EMPTY;
    }
    let mut base: *mut c_void = null_mut();
    if sys::sceKernelGetMemBlockBase(id, &mut base) < 0 || base.is_null() {
        sys::free_block(id);
        return OwnedBlock::EMPTY;
    }
    if gxm::sceGxmMapMemory(base, aligned, attribs) < 0 {
        sys::free_block(id);
        return OwnedBlock::EMPTY;
    }
    OwnedBlock { id, base, mapped: true, frag_usse: false }
}

unsafe fn alloc_plain_block(name: &'static [u8], block_type: u32, bytes: u32) -> OwnedBlock {
    let aligned = sys::pages(bytes as usize);
    let id = sys::alloc_block(name.as_ptr(), block_type, aligned, null_mut());
    if id < 0 {
        return OwnedBlock::EMPTY;
    }
    let mut base: *mut c_void = null_mut();
    if sys::sceKernelGetMemBlockBase(id, &mut base) < 0 || base.is_null() {
        sys::free_block(id);
        return OwnedBlock::EMPTY;
    }
    OwnedBlock { id, base, mapped: false, frag_usse: false }
}

unsafe fn alloc_mapped(name: &'static [u8], block_type: u32, bytes: u32, attribs: u32) -> *mut c_void {
    alloc_mapped_block(name, block_type, bytes, attribs).base
}

unsafe fn alloc_plain(name: &'static [u8], block_type: u32, bytes: u32) -> *mut u8 {
    alloc_plain_block(name, block_type, bytes).base.cast::<u8>()
}

fn free_memory_info() -> (i32, i32) {
    let mut info = sys::SceKernelFreeMemorySizeInfo {
        size: core::mem::size_of::<sys::SceKernelFreeMemorySizeInfo>() as i32,
        size_user: 0,
        size_cdram: 0,
        size_phycont: 0,
    };
    unsafe { sys::sceKernelGetFreeMemorySize(&mut info) };
    (info.size_user, info.size_phycont)
}

#[allow(dead_code)]
#[inline(never)]
unsafe fn create_dedicated_context() -> *mut gxm::Context {
    let rw = gxm::MEMORY_ATTRIB_READ | gxm::MEMORY_ATTRIB_WRITE;
    let mut host = alloc_plain_block(b"NativeResGeHost\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, gxm::MINIMUM_CONTEXT_HOST_MEM_SIZE);
    let mut vdm = alloc_mapped_block(b"NativeResGeVdm\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, GE_VDM_RING_BYTES, rw);
    let mut vtx = alloc_mapped_block(b"NativeResGeVtx\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, GE_VERTEX_RING_BYTES, rw);
    let mut frag = alloc_mapped_block(b"NativeResGeFrag\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, GE_FRAGMENT_RING_BYTES, rw);
    if frag.base.is_null() {
        frag = alloc_mapped_block(b"NativeResGeFrag\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, GE_FRAGMENT_RING_BYTES, rw);
    }
    let mut usse = alloc_plain_block(b"NativeResGeFUsse\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, GE_FRAGMENT_USSE_BYTES);
    if host.base.is_null() || vdm.base.is_null() || vtx.base.is_null() || frag.base.is_null() || usse.base.is_null() {
        host.release();
        vdm.release();
        vtx.release();
        frag.release();
        usse.release();
        user_log::line(format_args!("note: ge-gxm dedicated context alloc failed, falling back to display context"));
        return null_mut();
    }
    let mut usse_offset = 0u32;
    if gxm::sceGxmMapFragmentUsseMemory(usse.base, GE_FRAGMENT_USSE_BYTES, &mut usse_offset) < 0 {
        host.release();
        vdm.release();
        vtx.release();
        frag.release();
        usse.release();
        user_log::line(format_args!("note: ge-gxm dedicated context USSE map failed, falling back to display context"));
        return null_mut();
    }
    usse.frag_usse = true;
    let params = gxm::ContextParams {
        host_mem: host.base,
        host_mem_size: gxm::MINIMUM_CONTEXT_HOST_MEM_SIZE,
        vdm_ring_buffer_mem: vdm.base,
        vdm_ring_buffer_mem_size: GE_VDM_RING_BYTES,
        vertex_ring_buffer_mem: vtx.base,
        vertex_ring_buffer_mem_size: GE_VERTEX_RING_BYTES,
        fragment_ring_buffer_mem: frag.base,
        fragment_ring_buffer_mem_size: GE_FRAGMENT_RING_BYTES,
        fragment_usse_ring_buffer_mem: usse.base,
        fragment_usse_ring_buffer_mem_size: GE_FRAGMENT_USSE_BYTES,
        fragment_usse_ring_buffer_offset: usse_offset,
    };
    let mut ctx: *mut gxm::Context = null_mut();
    let rc = gxm::sceGxmCreateContext(&params, &mut ctx);
    if rc < 0 || ctx.is_null() {
        host.release();
        vdm.release();
        vtx.release();
        frag.release();
        usse.release();
        user_log::line(format_args!("note: ge-gxm dedicated context failed ({:08x}), falling back to display context", rc));
        return null_mut();
    }
    ctx
}

#[inline(never)]
unsafe fn ensure_runtime(rt: &mut GeRuntime, patcher: *mut gxm::ShaderPatcher, shared_ctx: *mut gxm::Context) -> bool {
    if rt.init_attempted {
        return rt.ready;
    }
    rt.init_attempted = true;
    if patcher.is_null() {
        user_log::line(format_args!("ERROR: ge-gxm init failed: shader patcher unavailable"));
        user_log::save();
        return false;
    }
    // Share Adrenaline's display GXM context so render scenes and display
    // presentation execute strictly FIFO without needing a readback drain,
    // and to reclaim ~3.3 MiB of dedicated ring memory.
    let (ctx, ctx_kind) = if !shared_ctx.is_null() {
        (shared_ctx, "shared")
    } else {
        (create_dedicated_context(), "dedicated")
    };
    if ctx.is_null() {
        user_log::line(format_args!("ERROR: ge-gxm init failed: no GXM context"));
        user_log::save();
        return false;
    }
    let rw = gxm::MEMORY_ATTRIB_READ | gxm::MEMORY_ATTRIB_WRITE;
    let arena = alloc_mapped(b"NativeResGeArena\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, GE_ARENA_BYTES, rw);
    let mut buffer_bytes = GE_BUFFERS_BYTES;
    let mut buffers = alloc_mapped(b"NativeResGeBufs\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, buffer_bytes, rw);
    for bytes in GE_BUFFERS_LESS_BYTES {
        if !buffers.is_null() {
            break;
        }
        buffer_bytes = bytes;
        buffers = alloc_mapped(b"NativeResGeBufs\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, buffer_bytes, rw);
    }
    let vram_shadow = alloc_plain(b"NativeResGeVram\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, GE_VRAM_BYTES as u32);
    let read_staging = alloc_plain(b"NativeResGeStag\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, GE_STAGING_BYTES as u32);
    if arena.is_null() || buffers.is_null() || vram_shadow.is_null() || read_staging.is_null() {
        let (free_user, free_phycont) = free_memory_info();
        user_log::line(format_args!(
            "ERROR: ge-gxm init failed: memory allocation (free_user={}K free_phycont={}K free_cdram={}K)",
            free_user.max(0) / 1024,
            free_phycont.max(0) / 1024,
            crate::blocks::free_cdram() / 1024
        ));
        user_log::save();
        return false;
    }
    let notify = gxm::sceGxmGetNotificationRegion().add(GE_NOTIFICATION_SLOT);
    if !notify.is_null() {
        write_volatile(notify, 0);
    }
    let ge = ge_create();
    if ge.is_null() {
        user_log::line(format_args!("ERROR: ge-gxm init failed: ge_create returned null"));
        user_log::save();
        return false;
    }
    let mut texture_bytes = GE_TEXTURES_BYTES;
    let mut textures = alloc_mapped(b"NativeResGeTex\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, texture_bytes, gxm::MEMORY_ATTRIB_READ);
    if textures.is_null() {
        texture_bytes = GE_TEXTURES_LEAST_BYTES;
        textures = alloc_mapped(b"NativeResGeTex\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, texture_bytes, gxm::MEMORY_ATTRIB_READ);
    }
    if textures.is_null() {
        texture_bytes = 0;
    }
    // Adrenaline's own context is taken to have GXM's default rings.
    let (fragment_ring, vdm_ring) = if shared_ctx.is_null() { (GE_FRAGMENT_RING_BYTES, GE_VDM_RING_BYTES) } else { (0, 0) };
    let mem = GeGxmMemory {
        arena,
        arena_bytes: GE_ARENA_BYTES - GE_MESHES_BYTES,
        buffers,
        buffer_bytes,
        // The CPU reads them where the GPU has put them, in `buffers`.
        readback: null_mut(),
        textures,
        texture_bytes,
        fragment_ring,
        vdm_ring,
        meshes: if GE_MESHES_BYTES != 0 { arena.cast::<u8>().add((GE_ARENA_BYTES - GE_MESHES_BYTES) as usize).cast() } else { null_mut() },
        mesh_bytes: GE_MESHES_BYTES,
    };
    // Built from other headers, ge-gxm would read and write past these.
    let mut sizes = [0; 2];
    ge_gxm_layout(&mut sizes);
    let own = [core::mem::size_of::<GeGxmMemory>() as u32, core::mem::size_of::<GeWork>() as u32];
    if sizes != own {
        user_log::line(format_args!("ERROR: ge-gxm init failed: its interface is another version's ({:?}, not {:?})", sizes, own));
        user_log::save();
        return false;
    }
    let mut backend: *mut c_void = null_mut();
    let rc = ge_gxm_create(&mut backend, ctx, patcher, &mem);
    if rc != 0 || backend.is_null() {
        user_log::line(format_args!("ERROR: ge-gxm init failed: ge_gxm_create rc={}", rc));
        user_log::save();
        return false;
    }
    if !notify.is_null() {
        ge_gxm_set_notification(backend, notify);
    }
    ge_gxm_set_clock(backend, clock_us);
    // The exact programs take about 100 ms for one full screen at 960x544 and
    // repeat each PSP pixel twice inside a surface.
    ge_quick(ge, GE_MODE);
    ge_gxm_set_quick(backend, 1);
    // The CPU prepares later scenes while the GPU still draws up to this many.
    // With 3 it waited 46 ms a frame in God of War's level, which has 13.
    ge_gxm_set_ahead(backend, GE_AHEAD);
    // Draws are made beside the walk of the lists, on whichever core is free.
    let rc = ge_gxm_set_thread(backend, DRAW_CORES, WORK_PRIORITY, DRAW_QUEUE_BYTES);
    if rc != 0 {
        user_log::line(format_args!("WARNING: ge-gxm makes its draws without a thread of their own ({:08x})", rc));
    }
    #[cfg(feature = "ge-profile")]
    ge_profile_clock(Some(profile_clock));
    rt.ge = ge;
    rt.backend = backend;
    rt.notify_slot = notify;
    rt.vram_shadow = vram_shadow;
    rt.read_staging = read_staging;
    rt.ahead_staging = alloc_plain(b"NativeResGeAhead\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, AHEAD_STAGING_BYTES as u32);
    rt.ready = true;
    let (free_user, free_phycont) = free_memory_info();
    user_log::line(format_args!(
        "OK: ge-gxm backend ready (context={}, arena={}M, buffers={}M, textures={}M, models={}K, mode={}, free_user={}K, free_phycont={}K)",
        ctx_kind,
        GE_ARENA_BYTES / (1024 * 1024),
        buffer_bytes / (1024 * 1024),
        texture_bytes / (1024 * 1024),
        GE_MESHES_BYTES / 1024,
        GE_MODE,
        free_user.max(0) / 1024,
        free_phycont.max(0) / 1024
    ));
    user_log::save();
    true
}

pub(crate) fn leave_game() {
    targets::clear_ge_shown();
    // Safe: called from the display thread in `begin_scene_hooked` while worker is idle.
    let rt = unsafe { RUNTIME.get() };
    let done = if !rt.backend.is_null() { unsafe { ge_gxm_fence_done(rt.backend) } } else { 0 };
    rt.presenter.reset(done);
    rt.last_disposition = FrameDisposition::Fallback;
    rt.session_needs_reset = true;
    rt.needs_resync = true;
    rt.diag_frames_seen = 0;
    rt.held_for = 0;
}

#[cfg(feature = "ge-oracle")]
unsafe fn export_oracle_input(frame: &CapturedFrame, depth_addr: u32, depth_stride: u32, ordinal: u32) -> i32 {
    const FILES: [&[u8]; 3] = [
        b"ux0:data/nativeres/ge-oracle-1.bin\0",
        b"ux0:data/nativeres/ge-oracle-2.bin\0",
        b"ux0:data/nativeres/ge-oracle-3.bin\0",
    ];
    export_frame(frame, depth_addr, depth_stride, FILES[ordinal as usize - 1])
}

#[cfg(feature = "ge-oracle")]
unsafe fn export_frame(frame: &CapturedFrame, depth_addr: u32, depth_stride: u32, path: &[u8]) -> i32 {
    sys::sceIoMkdir(b"ux0:data/nativeres\0".as_ptr(), 0o777);
    let fd = sys::sceIoOpen(path.as_ptr(),
        sys::SCE_O_WRONLY | sys::SCE_O_CREAT | sys::SCE_O_TRUNC, 0o777);
    if fd < 0 { return fd; }
    let send = |mut bytes: &[u8]| {
        while !bytes.is_empty() {
            let n = sys::sceIoWrite(fd, bytes.as_ptr().cast(), bytes.len() as u32);
            if n <= 0 || n as usize > bytes.len() { return Err(if n < 0 { n } else { -1 }); }
            bytes = &bytes[n as usize..];
        }
        Ok(())
    };
    // A file call costs milliseconds, and most pieces are single words.
    const BUFFER: usize = 256 * 1024;
    let mut block = alloc_plain_block(b"NativeResGeRecord\0", sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, BUFFER as u32);
    let buffer: &mut [u8] =
        if block.base.is_null() { &mut [] } else { core::slice::from_raw_parts_mut(block.base.cast::<u8>(), BUFFER) };
    let mut used = 0;
    let mut write = |bytes: &[u8]| {
        if used + bytes.len() > buffer.len() {
            send(&buffer[..used])?;
            used = 0;
        }
        if bytes.len() > buffer.len() {
            return send(bytes);
        }
        buffer[used..used + bytes.len()].copy_from_slice(bytes);
        used += bytes.len();
        Ok(())
    };
    let result = write(b"F1OR")
        .and_then(|_| frame.write_canonical_input(&mut write))
        .and_then(|_| write(&depth_addr.to_le_bytes()))
        .and_then(|_| write(&depth_stride.to_le_bytes()))
        .and_then(|_| send(&buffer[..used]));
    block.release();
    let closed = sys::sceIoClose(fd);
    result.err().unwrap_or(closed.min(0))
}

/// A number of tenths, as "1.5".
struct Tenths(u32);
impl core::fmt::Display for Tenths {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(f, "{}.{}", self.0 / 10, self.0 % 10)
    }
}

/// Every `RECORD_EVERY` frames, rendered or not, the whole capture of one goes
/// to `ux0:data/nativeres/ge-frame-NN.bin` in the same format, for a replay on
/// a PC. The capture misses what the game does while the file is written.
#[cfg(feature = "ge-oracle")]
unsafe fn record_frame(frame: &CapturedFrame) {
    const RECORD_EVERY: u32 = 400;
    const RECORDS: u32 = 40;
    static RECORDED: AtomicU32 = AtomicU32::new(0);
    if frame.frame_number % RECORD_EVERY != RECORD_EVERY / 2 {
        return;
    }
    let number = RECORDED.fetch_add(1, Ordering::Relaxed);
    if number >= RECORDS {
        return;
    }
    record_as(frame, number);
}

/// A frame ge-gxm failed on, as number 90 and up. Called where it failed: the
/// display waits until it is written.
#[cfg(feature = "ge-oracle")]
unsafe fn record_failed_frame(frame: &CapturedFrame) {
    const FAILURES: u32 = 8;
    static RECORDED: AtomicU32 = AtomicU32::new(0);
    let number = RECORDED.fetch_add(1, Ordering::Relaxed);
    if number < FAILURES {
        record_as(frame, 90 + number);
    }
}

#[cfg(feature = "ge-oracle")]
unsafe fn record_as(frame: &CapturedFrame, number: u32) {
    let mut path = *b"ux0:data/nativeres/ge-frame-00.bin\0";
    path[28] += (number / 10) as u8;
    path[29] += (number % 10) as u8;
    let (_, depth_addr, depth_stride) = frame.canonical_trace_sha256();
    let rc = export_frame(frame, depth_addr, depth_stride, &path);
    user_log::report(format_args!(
        "ge oracle recorded {} frame={} rejected={:x} shown={:08x} rc=0x{:08x}",
        number, frame.frame_number, frame.rejected, frame.display_address, rc
    ));
    user_log::save();
}

#[inline(never)]
unsafe fn log_diagnostic_frame(
    backend: *mut c_void,
    frame: &CapturedFrame,
    pixels: *const u32,
    pitch: usize,
    ordinal: u32,
) {
    let mut nonblack = 0u32;
    let mut hash = 0xcbf2_9ce4_8422_2325u64;
    let mut color_sha = nativeres_core::sha256::Sha256::new();
    let mut row_rgb = [0u8; 960 * 3];
    for y in 0..544usize {
        let row = pixels.add(y * pitch);
        for x in 0..960usize {
            let px = *row.add(x);
            let rgb = px & 0x00FF_FFFF;
            if rgb != 0 {
                nonblack += 1;
            }
            let b = rgb.to_le_bytes();
            row_rgb[x * 3] = b[0];
            row_rgb[x * 3 + 1] = b[1];
            row_rgb[x * 3 + 2] = b[2];
            for byte in &b {
                hash ^= *byte as u64;
                hash = hash.wrapping_mul(0x0000_0100_0000_01b3);
            }
        }
        color_sha.update(&row_rgb);
    }
    user_log::line(format_args!(
        "OK: ge-gxm diagnostic frame #{} rendered 960x544 nonblack={} hash=0x{:016x}",
        frame.frame_number, nonblack, hash
    ));

    let input_digest = frame.canonical_input_sha256();
    let render_input_digest = frame.canonical_render_input_sha256();
    let (trace_digest, depth_addr, depth_stride) = frame.canonical_trace_sha256();
    #[cfg(feature = "ge-oracle")]
    {
        let rc = export_oracle_input(frame, depth_addr, depth_stride, ordinal);
        user_log::line(format_args!("ge oracle capture ordinal={} frame={} saved={} rc=0x{:08x}", ordinal, frame.frame_number, rc == 0, rc as u32));
    }
    let color_digest = color_sha.finalize();

    let mut dvals: *const u32 = null();
    let (mut dpitch, mut dw, mut dh) = (0u32, 0u32, 0u32);
    let drc = if depth_stride > 0 {
        ge_gxm_depth(backend, depth_addr, depth_stride, &mut dvals, &mut dpitch, &mut dw, &mut dh)
    } else {
        1
    };
    let mut depth_hex_buf = [0u8; 64];
    let depth_ok = drc == 0 && !dvals.is_null() && dw >= 480 && dh >= 272;
    if depth_ok {
        let mut depth_sha = nativeres_core::sha256::Sha256::new();
        let mut drow = [0u8; 480 * 2];
        for y in 0..272usize {
            let src = dvals.add(y * dpitch as usize);
            for x in 0..480usize {
                let z = (*src.add(x) & 0xFFFF) as u16;
                let b = z.to_le_bytes();
                drow[x * 2] = b[0];
                drow[x * 2 + 1] = b[1];
            }
            depth_sha.update(&drow);
        }
        nativeres_core::sha256::format_hex(&depth_sha.finalize(), &mut depth_hex_buf);
    }

    let (mut in_hex, mut rin_hex, mut tr_hex, mut col_hex) = ([0u8; 64], [0u8; 64], [0u8; 64], [0u8; 64]);
    nativeres_core::sha256::format_hex(&input_digest, &mut in_hex);
    nativeres_core::sha256::format_hex(&render_input_digest, &mut rin_hex);
    nativeres_core::sha256::format_hex(&trace_digest, &mut tr_hex);
    nativeres_core::sha256::format_hex(&color_digest, &mut col_hex);
    user_log::line(format_args!(
        "OK: ge-gxm frame #{} evidence-in input={} trace={}",
        frame.frame_number,
        core::str::from_utf8(&in_hex).unwrap_or("?"),
        core::str::from_utf8(&tr_hex).unwrap_or("?")
    ));
    user_log::line(format_args!(
        "OK: ge-gxm frame #{} render_input={}",
        frame.frame_number,
        core::str::from_utf8(&rin_hex).unwrap_or("?")
    ));
    if depth_ok {
        user_log::line(format_args!(
            "OK: ge-gxm frame #{} evidence-out color={} depth={} depth_buf=0x{:08x}/{}",
            frame.frame_number,
            core::str::from_utf8(&col_hex).unwrap_or("?"),
            core::str::from_utf8(&depth_hex_buf).unwrap_or("?"),
            depth_addr,
            depth_stride
        ));
    } else {
        user_log::line(format_args!(
            "ERROR: ge-gxm frame #{} depth readback unavailable rc={} addr=0x{:08x} stride={} size={}x{}",
            frame.frame_number, drc, depth_addr, depth_stride, dw, dh
        ));
    }
    user_log::save();
    if !cfg!(feature = "ge-oracle") && ordinal == 1 {
        user_log::finish();
    }
}

// ------------------------------------------------------------ dedicated worker thread (256 KiB stack)
//
// `ge-gxm`'s `ge_create`, `ge_reset`, and `ge_run_buffers` allocate large stack
// frames (~94 KiB, ~84 KiB, and ~75 KiB nested), exceeding AdrenalineDraw's
// 64 KiB stack. Run all ge-gxm initialization and frame submission synchronously
// on this dedicated thread while AdrenalineDraw blocks outside its scene.

enum WorkKind {
    None,
    Init {
        patcher: *mut gxm::ShaderPatcher,
        shared_ctx: *mut gxm::Context,
    },
    WaitFence {
        fence: u32,
    },
    Submit {
        frame: *const CapturedFrame,
        reset_first: bool,
        sync_pc: u32,
        display_address: u32,
    },
    External {
        backend: *mut c_void,
        ge: *mut c_void,
        pcs: *const u32,
        count: u32,
        read: Read,
        write: Write,
        memory: *mut c_void,
    },
}

#[derive(Clone, Copy)]
struct WorkResponse {
    ready: bool,
    rc: i32,
    surface: *const c_void,
    width: u32,
    height: u32,
    pitch: u32,
    fence: u32,
}

struct WorkState {
    req: WorkKind,
    resp: WorkResponse,
}

static WORK_STATE: SingleThreaded<WorkState> = SingleThreaded::new(WorkState {
    req: WorkKind::None,
    resp: WorkResponse { ready: false, rc: -1, surface: null(), width: 0, height: 0, pitch: 0, fence: 0 },
});
static WORK_STARTED: AtomicBool = AtomicBool::new(false);
static WORK_LOCK: AtomicBool = AtomicBool::new(false);
static WORK_REQ: core::sync::atomic::AtomicI32 = core::sync::atomic::AtomicI32::new(-1);
static WORK_DONE: core::sync::atomic::AtomicI32 = core::sync::atomic::AtomicI32::new(-1);

/// How ge-gxm's stores of states and of models do (ge.h, `GeStoreTally`).
#[cfg(feature = "ge-caches")]
static STORE_TALLY: [AtomicU32; 8] = [const { AtomicU32::new(0) }; 8];
/// Why models were not found or not kept (ge.h, `GeStoreMisses`).
#[cfg(feature = "ge-caches")]
static STORE_MISSES: [AtomicU32; 6] = [const { AtomicU32::new(0) }; 6];

/// What ge-gxm's profile sums up (ge.h, `ge_profile_take`).
#[cfg(feature = "ge-profile")]
const PROFILE: usize = 42;

#[cfg(feature = "ge-profile")]
extern "C" {
    fn ge_profile_take(out: *mut [u32; PROFILE]);
    fn ge_profile_kinds(out: *mut [[u32; 5]; KINDS]);
    fn ge_profile_fallbacks(out: *mut [[u32; 3]; FALLBACKS.len()]);
}

/// Kinds of draws with their vertices on the CPU (ge.h, `ge_profile_kinds`).
#[cfg(feature = "ge-profile")]
const KINDS: usize = 16;
/// Why textured triangles stayed there (ge.h, `ge_profile_fallbacks`).
#[cfg(feature = "ge-profile")]
const FALLBACKS: [&str; 22] = [
    "unclassified", "meshes off", "too few vertices", "clear", "format", "morph", "flat", "row spill", "feedback", "fog", "transform",
    "packing unavailable", "unpacked part", "numeric bounds", "clip w", "near plane", "far plane", "side plane", "screen", "tall", "depth", "mixed",
];

/// The kinds and how many frames they are of: the drawing thread puts them
/// here when none are left, the capture thread logs them.
#[cfg(feature = "ge-profile")]
static KIND_SUMS: [[AtomicU32; 5]; KINDS] = [const { [const { AtomicU32::new(0) }; 5] }; KINDS];
#[cfg(feature = "ge-profile")]
static FALLBACK_SUMS: [[AtomicU32; 3]; FALLBACKS.len()] = [const { [const { AtomicU32::new(0) }; 3] }; FALLBACKS.len()];
#[cfg(feature = "ge-profile")]
static KIND_FRAMES: AtomicU32 = AtomicU32::new(0);
#[cfg(feature = "ge-profile")]
static KINDS_SINCE: AtomicU32 = AtomicU32::new(0);

/// By the thread that draws, after each frame.
#[cfg(feature = "ge-profile")]
unsafe fn note_kinds() {
    let frames = KINDS_SINCE.fetch_add(1, Ordering::Relaxed) + 1;
    if frames < 64 || KIND_FRAMES.load(Ordering::Acquire) != 0 {
        return;
    }
    let mut kinds = [[0; 5]; KINDS];
    ge_profile_kinds(&mut kinds);
    for (sum, value) in KIND_SUMS.iter().flatten().zip(kinds.iter().flatten()) {
        sum.store(*value, Ordering::Relaxed);
    }
    let mut fallbacks = [[0; 3]; FALLBACKS.len()];
    ge_profile_fallbacks(&mut fallbacks);
    for (sum, value) in FALLBACK_SUMS.iter().flatten().zip(fallbacks.iter().flatten()) {
        sum.store(*value, Ordering::Relaxed);
    }
    KINDS_SINCE.store(0, Ordering::Relaxed);
    KIND_FRAMES.store(frames, Ordering::Release);
}

#[cfg(feature = "ge-profile")]
fn report_kinds() {
    let frames = KIND_FRAMES.load(Ordering::Acquire);
    if frames == 0 {
        return;
    }
    for sums in &KIND_SUMS {
        let [key, draws, vertices, calls, us] = sums.each_ref().map(|sum| sum.load(Ordering::Relaxed));
        if key != 0 {
            user_log::report(format_args!(
                "OK: ge-gxm profile, kind {:#x} on the CPU, in {} frames: {} draws, {} vertices, {} given away, {} us",
                key - 1, frames, draws, vertices, calls, us
            ));
        }
    }
    for (why, sums) in FALLBACKS.iter().zip(&FALLBACK_SUMS) {
        let [draws, vertices, us] = sums.each_ref().map(|sum| sum.load(Ordering::Relaxed));
        if draws != 0 {
            user_log::report(format_args!(
                "OK: ge-gxm profile, on the CPU for \"{}\", in {} frames: {} draws, {} vertices, {} us",
                why, frames, draws, vertices, us
            ));
        }
    }
    KIND_FRAMES.store(0, Ordering::Release);
}

/// One scene as the GPU drew it (ge_gxm.h, `GeGxmScene`).
#[cfg(feature = "ge-profile")]
#[repr(C)]
#[derive(Clone, Copy)]
struct Scene {
    width: u32, height: u32, address: u32, format: u32, draws: u32, submits: u32, meshes: u32, vertex_bytes: u32,
    end_us: u32, vertex_us: u32, pixel_us: u32,
    depth: u32, depth_loaded: u32, depth_tests: u32, depth_writes: u32,
}
/// The scenes of one frame in `SCENES_EVERY`: ge-gxm then waits for each by
/// itself, so that frame takes longer than the others.
#[cfg(feature = "ge-profile")]
const SCENES_EVERY: u32 = 200;
#[cfg(feature = "ge-profile")]
const SCENES: usize = 64;
#[cfg(feature = "ge-profile")]
static mut SCENE_LOG: [Scene; SCENES] = [Scene { width: 0, height: 0, address: 0, format: 0, draws: 0, submits: 0, meshes: 0,
    vertex_bytes: 0, end_us: 0, vertex_us: 0, pixel_us: 0, depth: 0, depth_loaded: 0, depth_tests: 0, depth_writes: 0 }; SCENES];
#[cfg(feature = "ge-profile")]
static SCENES_SEEN: AtomicU32 = AtomicU32::new(0);
#[cfg(feature = "ge-profile")]
static SCENE_FRAMES: AtomicU32 = AtomicU32::new(0);

/// By whichever thread ends the scenes, one after the other.
#[cfg(feature = "ge-profile")]
unsafe extern "C" fn note_scene(scene: *const Scene) {
    let at = SCENES_SEEN.fetch_add(1, Ordering::AcqRel) as usize;
    if at < SCENES {
        (&raw mut SCENE_LOG).cast::<Scene>().add(at).write(*scene);
    }
}

/// Once the frame that was looked into has ended.
#[cfg(feature = "ge-profile")]
unsafe fn log_scenes(frame: u32) {
    let seen = SCENES_SEEN.load(Ordering::Acquire) as usize;
    for at in 0..seen.min(SCENES) {
        let s = (&raw const SCENE_LOG).cast::<Scene>().add(at).read();
        user_log::report(format_args!(
            "OK: ge-gxm scene {}/{} of frame {}: {:08x} {}x{} format {}, {} draws in {}, {} meshes, {} bytes, us: end {}, vertices {}, pixels {}; depth {:08x} loaded {}, tested by {}, written by {}",
            at + 1, seen, frame, s.address, s.width, s.height, s.format, s.draws, s.submits, s.meshes, s.vertex_bytes, s.end_us, s.vertex_us, s.pixel_us,
            s.depth, s.depth_loaded, s.depth_tests, s.depth_writes
        ));
    }
}

/// What reading memory costs this thread, in ns for one read: of the frame's
/// pages in no order (cold: too many for any cache), 64 KB of them (the second
/// cache), 8 KB (the first), every cache line of 256 KB in order; one lookup of
/// a page; and PSP RAM itself word by word, which is uncached. Each read waits
/// for the one before, as the walk of a list does. After a frame, so that it
/// takes nothing out of the caches that the frame's own times would show.
#[cfg(feature = "ge-profile")]
unsafe fn log_memory(frame: &CapturedFrame) {
    const READS: u32 = 4096;
    const LINE: u32 = 32;
    let none = core::hint::black_box(0u32);
    let chase = |base: *const u8, lines: u32, reads: u32, in_order: bool| {
        let (mut at, mut seed) = (0u32, 1u32);
        let started = sys::now_us();
        for i in 0..reads {
            // The value read is part of the next address, though always as 0.
            let value = base.add((at * LINE) as usize).cast::<u32>().read_volatile() & none;
            seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
            at = if in_order { (i + 1) % lines } else { ((seed as u64 * lines as u64) >> 32) as u32 } + value;
        }
        (sys::now_us().wrapping_sub(started) as u32).saturating_mul(1000) / reads
    };
    let pages = frame.snapshot.page_count() as u32;
    if pages < 128 {
        return;
    }
    // The pages are the first of the snapshot.
    let base = (&raw const frame.snapshot).cast::<u8>();
    let per_page = PAGE_SIZE as u32 / LINE;
    let in_order = chase(base.add((pages as usize - 64) * PAGE_SIZE), 64 * per_page, 64 * per_page, true);
    let cold = chase(base, pages * per_page, READS, false);
    chase(base, 16 * per_page, 16 * per_page, true);
    let second = chase(base, 16 * per_page, READS, false);
    chase(base, 2 * per_page, 2 * per_page, true);
    let first = chase(base, 2 * per_page, READS, false);

    let mut held = [0u32; 256];
    let mut count = 0;
    let mut page = RAM_START;
    while page < SYNC_LIST_PC && count < held.len() {
        if frame.snapshot.find_page_in(page, 0).is_some() {
            held[count] = page;
            count += 1;
        }
        page += PAGE_SIZE as u32;
    }
    if count == 0 {
        return;
    }
    let mut staging = [0u8; 64];
    let mut look = |count: usize| {
        let started = sys::now_us();
        for i in 0..READS as usize {
            core::hint::black_box(frame.snapshot.read_range(0, held[i % count] + 64, 4, &mut staging));
        }
        (sys::now_us().wrapping_sub(started) as u32).saturating_mul(1000) / READS
    };
    let (many, one) = (look(count), look(1));
    let live = platform::psp_memory(held[0], PAGE_SIZE as u32);
    let mut uncached = 0;
    if !live.is_null() {
        let started = sys::now_us();
        for i in 0..PAGE_SIZE / 4 {
            core::hint::black_box(live.cast::<u32>().add(i).read_volatile());
        }
        uncached = (sys::now_us().wrapping_sub(started) as u32).saturating_mul(1000) / (PAGE_SIZE as u32 / 4);
    }
    user_log::report(format_args!(
        "OK: ge-gxm memory, ns per read: captured pages cold {}, second cache {}, first cache {}, each line in order {}; page lookup {} among {} pages, {} for the same; PSP RAM itself {} per word; {}K of CDRAM free",
        cold, second, first, in_order, many, count, one, uncached, crate::blocks::free_cdram() / 1024
    ));
}

#[cfg(feature = "ge-profile")]
extern "C" fn profile_clock() -> u32 {
    sys::now_us() as u32
}

/// The profile's sums, taken by the thread that makes them: after
/// each frame, for the capture thread to log.
#[cfg(feature = "ge-profile")]
static PROFILE_SUMS: [AtomicU32; PROFILE] = [const { AtomicU32::new(0) }; PROFILE];

#[cfg(feature = "ge-profile")]
fn report_profile(frames: u32) {
    let sums = PROFILE_SUMS.each_ref().map(|sum| sum.swap(0, Ordering::Relaxed));
    let n = frames.max(1);
    let t = |i: usize| sums[i] / n;
    let started = sys::now_us();
    for _ in 0..1000 {
        core::hint::black_box(profile_clock());
    }
    let clock_ns = sys::now_us().wrapping_sub(started);
    user_log::report(format_args!(
        "OK: ge-gxm profile, us per frame: list {}, joining {}, indices {}, vertices {}, judging {}, triangles {}, state {}, meshes {}, textures {}, video memory {}, vertices on the CPU {}, giving draws away {}, this counting {}, room for copies {}; {} changes of part, {} ns for each clock",
        t(1), t(2), t(3), t(4), t(5), t(6), t(7), t(8), t(9), t(10), t(11), t(12), t(13), t(14), t(15), clock_ns
    ));
    user_log::report(format_args!(
        "OK: ge-gxm profile, per frame: {} list words, {} PRIMs, {} meshes of {} triangles from {} PRIMs, {} other draws of {} vertices, {} draws given away",
        t(16), t(17), t(18), t(19), t(20), t(21), t(22), t(23)
    ));
    let share = |i: usize, of: usize| (sums[i] as u64 * 100 / (sums[of] as u64).max(1)) as u32;
    for (name, i) in [("vertices", 24), ("indices", 28), ("list", 32)] {
        user_log::report(format_args!(
            "OK: ge-gxm profile, {}: {} bytes per frame, {}% as before at the same address, {}% read before anywhere, {}% of them in this frame already",
            name, t(i), share(i + 1, i), share(i + 2, i), share(i + 3, i)
        ));
    }
    user_log::report(format_args!(
        "OK: ge-gxm profile, states of meshes: {} per frame, {}% as before, {}% of them in this frame already; {} drawn with a stored one; {} KB of {} textures looked through for changes",
        t(36), share(37, 36), share(38, 36), t(39), t(41) / 1024, t(40)
    ));
    report_kinds();
}

#[inline(never)]
unsafe fn worker_submit(
    rt: &mut GeRuntime,
    frame_ptr: *const CapturedFrame,
    reset_first: bool,
    sync_pc: u32,
    display_address: u32,
) -> WorkResponse {
    let frame = &*frame_ptr;
    if reset_first {
        core::ptr::write_bytes(rt.vram_shadow, 0, GE_VRAM_BYTES);
        rt.vram_dirty.fill(0);
        rt.drawn_pages.clear();
    }
    // What ge-gxm wrote back in an earlier frame may be old by now: the game
    // may have put something else there since. The pages the capture read are
    // the newer ones; what this frame draws first is written over them again.
    for page in 0..GE_VRAM_BYTES / PAGE_SIZE {
        if vram_is_dirty(&rt.vram_dirty, page) && frame.snapshot.find_page(VRAM_START + (page * PAGE_SIZE) as u32).is_some() {
            rt.vram_dirty[page >> 3] &= !(1 << (page & 7));
        }
    }
    let mut view = FrameView {
        frame,
        vram_shadow: rt.vram_shadow,
        vram_dirty: &mut rt.vram_dirty,
        vram_loaded: [0; 256],
        staging: rt.read_staging,
        miss_addr: 0,
        miss_bytes: 0,
        miss_write: false,
        found: FoundPages::new(),
        #[cfg(feature = "ge-profile")]
        reads: [0; 2],
    };
    // What the game drew in frames left out since the last one is only in the
    // PSP's memory: ge-gxm's older buffers must not hide it.
    let has_gap = frame.frame_number != rt.last_rendered.wrapping_add(1);
    let user = (&mut view as *mut FrameView).cast();
    let (backend, ge) = (rt.backend, rt.ge);
    let given = rt.drawn_pages.start_frame(&frame.snapshot, &frame.drawn, has_gap, |address, bytes| {
        // Only whole pages, so nothing is read back.
        ge_gxm_sync(backend, ge, address, bytes, 1, mem_read, mem_write, user);
    });
    if given != 0 {
        GIVEN_BACK[0].fetch_add(1, Ordering::Relaxed);
        GIVEN_BACK[1].fetch_add(given as u32, Ordering::Relaxed);
    }
    let (mut surface, mut width, mut height, mut stride, mut fence) = (null(), 0u32, 0u32, 0u32, 0u32);
    // It moves on only when the thread stops, which it does after each frame.
    SUBMIT_RUN.store(crate::threads::run_us() as u32, Ordering::Relaxed);
    #[cfg(feature = "ge-profile")]
    let look = SCENE_FRAMES.fetch_add(1, Ordering::Relaxed) % SCENES_EVERY == SCENES_EVERY - 1;
    #[cfg(feature = "ge-profile")]
    {
        SCENES_SEEN.store(0, Ordering::Release);
        ge_gxm_set_scenes(rt.backend, if look { Some(note_scene) } else { None });
    }
    let mut ahead = AheadView { frame, staging: rt.ahead_staging };
    if !ahead.staging.is_null() {
        nativeres_ge_read_ahead(read_ahead, (&raw mut ahead).cast());
    }
    let started = sys::now_us();
    let rc = nativeres_ge_submit_present(
        rt.backend,
        rt.ge,
        frame.steps.as_ptr().cast::<SubmitStep>(),
        frame.step_count,
        reset_first as i32,
        sync_pc,
        display_address,
        frame.display_stride,
        frame.display_format,
        mem_read,
        mem_write,
        (&mut view as *mut FrameView).cast(),
        &mut surface,
        &mut width,
        &mut height,
        &mut stride,
        &mut fence,
    );
    SUBMIT_TIMES.note(sys::now_us().wrapping_sub(started));
    #[cfg(feature = "ge-profile")]
    if look {
        ge_gxm_set_scenes(rt.backend, None);
        log_scenes(frame.frame_number);
    }
    #[cfg(feature = "ge-profile")]
    {
        ge_profile_frame();
        let mut sums = [0; PROFILE];
        ge_profile_take(&mut sums);
        note_kinds();
        for (sum, value) in PROFILE_SUMS.iter().zip(sums) {
            sum.fetch_add(value, Ordering::Relaxed);
        }
        if look {
            user_log::report(format_args!(
                "OK: ge-gxm memory, frame {}: {} reads of PSP RAM, {} as long as a list's, {} looked their page up",
                frame.frame_number, view.reads[0], view.reads[1], view.found.looked_up
            ));
            log_memory(&*frame);
        }
    }
    #[cfg(feature = "ge-caches")]
    {
        let mut tally = [0; 8];
        ge_stores(rt.ge, &mut tally);
        for (to, value) in STORE_TALLY.iter().zip(tally) {
            to.store(value, Ordering::Relaxed);
        }
        let mut misses = [0; 6];
        ge_store_misses(rt.ge, &mut misses);
        for (to, value) in STORE_MISSES.iter().zip(misses) {
            to.store(value, Ordering::Relaxed);
        }
    }
    let mut work: GeWork = [0; GE_WORK];
    ge_gxm_work(rt.backend, &mut work);
    QUICK_ERROR.store(ge_gxm_quick_error(rt.backend) as u32, Ordering::Relaxed);
    for (sum, value) in WORK.iter().zip(work) {
        sum.fetch_add(value, Ordering::Relaxed);
    }
    if rc == NOT_SHOWN {
        // Once in a while a game shows nothing: worth a line, no more.
        if NOT_SHOWN_FRAMES.fetch_add(1, Ordering::Relaxed) < 5 {
            user_log::line(format_args!(
                "note: ge-gxm frame #{} is for no screen: {:08x}, {} pixels a row, format {}",
                frame.frame_number, display_address, frame.display_stride, frame.display_format
            ));
        }
        return WorkResponse { ready: true, rc, surface: null(), width: 0, height: 0, pitch: 0, fence };
    }
    if rc != 0 {
        let failure = &*nativeres_ge_failure();
        SUBMITS.last_rc.store(rc as u32, Ordering::Relaxed);
        SUBMITS.last_at.store(failure.at, Ordering::Relaxed);
        SUBMITS.last_fault.store(failure.fault, Ordering::Relaxed);
        SUBMITS.last_miss.store(view.miss_addr, Ordering::Relaxed);
        // The first few, then each that differs from the last one logged:
        // a later part of the game can fail for another reason.
        let kind = (rc, failure.at, failure.stage, failure.fault >> 24);
        if rt.error_logs < 5 || (rt.error_logs < 12 && rt.error_kind != kind) {
            rt.error_logs += 1;
            rt.error_kind = kind;
            user_log::report(format_args!(
                "ERROR: ge-gxm frame #{} rc={} at={} step={} fault=0x{:08x} stage={} miss=0x{:08x}+{}B(w={}) steps={} sync={}",
                frame.frame_number,
                rc,
                failure.at,
                failure.step,
                failure.fault,
                failure.stage,
                view.miss_addr,
                view.miss_bytes,
                view.miss_write as u32,
                frame.step_count,
                sync_pc != 0
            ));
            // The buffers the frame started with, as the GE's registers:
            // colour, width, format, depth, width, region, scissor.
            let register = |opcode| frame.register_before(opcode).unwrap_or(u32::MAX);
            user_log::report(format_args!(
                "ERROR: ge-gxm frame #{} shown={:08x} first_drawn={:08x} draws={} fbp={:x} fbw={:x} psm={:x} zbp={:x} zbw={:x} region={:x} scissor={:x}-{:x}",
                frame.frame_number,
                display_address,
                frame.first_draw_fb,
                frame.draw_count,
                register(op::FRAMEBUFFER_POINTER),
                register(op::FRAMEBUFFER_WIDTH),
                register(op::FRAMEBUFFER_PIXEL_FORMAT),
                register(op::DEPTH_BUFFER_POINTER),
                register(op::DEPTH_BUFFER_WIDTH),
                register(REGION_2),
                register(op::SCISSOR_1),
                register(op::SCISSOR_2)
            ));
            user_log::save();
            #[cfg(feature = "ge-oracle")]
            record_failed_frame(frame);
        }
        return WorkResponse { ready: true, rc, surface: null(), width: 0, height: 0, pitch: 0, fence: 0 };
    }
    rt.diag_frames_seen = rt.diag_frames_seen.saturating_add(1);
    if rt.diag_frames_seen <= if cfg!(feature = "ge-oracle") { 3 } else { 1 } {
        // These are submission ordinals, not proof of consecutive PSP frames.
        // Never hash a partial or unfinished surface as valid oracle evidence.
        if width == 960 && height == 544 && stride >= width && ge_gxm_wait_fence(rt.backend, fence) == 0 {
            log_diagnostic_frame(
                rt.backend,
                frame,
                surface.cast::<u32>(),
                stride as usize,
                rt.diag_frames_seen,
            );
        }
    }
    WorkResponse { ready: true, rc: 0, surface, width, height, pitch: stride, fence }
}

#[inline(never)]
unsafe fn worker_external(
    backend: *mut c_void,
    ge: *mut c_void,
    pcs: *const u32,
    count: u32,
    read: Read,
    write: Write,
    memory: *mut c_void,
) -> WorkResponse {
    let (mut pixels, mut pitch) = (null(), 0u32);
    let rc = nativeres_ge_frame(backend, ge, pcs, count, read, write, memory, &mut pixels, &mut pitch);
    WorkResponse { ready: true, rc, surface: pixels.cast(), width: 960, height: 544, pitch, fence: 0 }
}

#[inline(never)]
unsafe extern "C" fn ge_work_thread(_args: u32, _argp: *mut c_void) -> i32 {
    let req_sema = WORK_REQ.load(Ordering::Acquire);
    let done_sema = WORK_DONE.load(Ordering::Acquire);
    loop {
        if sys::sceKernelWaitSema(req_sema, 1, null_mut()) < 0 {
            continue;
        }
        core::sync::atomic::fence(Ordering::Acquire);
        let state = WORK_STATE.get();
        let req = core::mem::replace(&mut state.req, WorkKind::None);
        let rt = RUNTIME.get();
        state.resp = match req {
            WorkKind::None => WorkResponse { ready: rt.ready, rc: -1, surface: null(), width: 0, height: 0, pitch: 0, fence: 0 },
            WorkKind::Init { patcher, shared_ctx } => {
                let ready = ensure_runtime(rt, patcher, shared_ctx);
                WorkResponse { ready, rc: if ready { 0 } else { -1 }, surface: null(), width: 0, height: 0, pitch: 0, fence: 0 }
            }
            WorkKind::WaitFence { fence } => {
                let rc = if !rt.backend.is_null() { ge_gxm_wait_fence(rt.backend, fence) } else { 0 };
                WorkResponse { ready: rt.ready, rc, surface: null(), width: 0, height: 0, pitch: 0, fence }
            }
            WorkKind::Submit { frame, reset_first, sync_pc, display_address } => {
                worker_submit(rt, frame, reset_first, sync_pc, display_address)
            }
            WorkKind::External { backend, ge, pcs, count, read, write, memory } => {
                worker_external(backend, ge, pcs, count, read, write, memory)
            }
        };
        core::sync::atomic::fence(Ordering::Release);
        sys::sceKernelSignalSema(done_sema, 1);
    }
}

#[inline(never)]
fn ensure_worker() -> bool {
    if WORK_STARTED.load(Ordering::Acquire) {
        return true;
    }
    while WORK_LOCK.compare_exchange_weak(false, true, Ordering::Acquire, Ordering::Relaxed).is_err() {
        unsafe { sys::sceKernelDelayThread(100) };
    }
    let ok = if WORK_STARTED.load(Ordering::Acquire) {
        true
    } else {
        unsafe {
            let req = sys::sceKernelCreateSema(b"NativeResGeReq\0".as_ptr(), 0, 0, 1, null_mut());
            let done = sys::sceKernelCreateSema(b"NativeResGeDone\0".as_ptr(), 0, 0, 1, null_mut());
            if req < 0 || done < 0 {
                if req >= 0 {
                    sys::sceKernelDeleteSema(req);
                }
                if done >= 0 {
                    sys::sceKernelDeleteSema(done);
                }
                user_log::line(format_args!("ERROR: ge-gxm worker semaphore creation failed ({:08x}/{:08x})", req, done));
                user_log::save();
                false
            } else {
                WORK_REQ.store(req, Ordering::Release);
                WORK_DONE.store(done, Ordering::Release);
                let thread = sys::sceKernelCreateThread(
                    b"NativeResGeWork\0".as_ptr(),
                    ge_work_thread,
                    WORK_PRIORITY,
                    WORK_STACK_SIZE,
                    0,
                    0,
                    null_mut(),
                );
                sys::note_thread(thread);
                if thread < 0 || sys::sceKernelStartThread(thread, 0, null_mut()) < 0 {
                    if thread >= 0 {
                        sys::sceKernelDeleteThread(thread);
                    }
                    sys::sceKernelDeleteSema(req);
                    sys::sceKernelDeleteSema(done);
                    WORK_REQ.store(-1, Ordering::Release);
                    WORK_DONE.store(-1, Ordering::Release);
                    user_log::line(format_args!("ERROR: ge-gxm worker thread creation failed ({:08x})", thread));
                    user_log::save();
                    false
                } else {
                    WORK_STARTED.store(true, Ordering::Release);
                    true
                }
            }
        }
    };
    WORK_LOCK.store(false, Ordering::Release);
    ok
}

#[inline(never)]
unsafe fn call_worker(req: WorkKind) -> Option<WorkResponse> {
    if !ensure_worker() {
        return None;
    }
    let state = WORK_STATE.get();
    state.req = req;
    state.resp = WorkResponse { ready: false, rc: -1, surface: null(), width: 0, height: 0, pitch: 0, fence: 0 };
    core::sync::atomic::fence(Ordering::Release);
    let req_sema = WORK_REQ.load(Ordering::Acquire);
    let done_sema = WORK_DONE.load(Ordering::Acquire);
    if sys::sceKernelSignalSema(req_sema, 1) < 0 {
        return None;
    }
    if sys::sceKernelWaitSema(done_sema, 1, null_mut()) < 0 {
        return None;
    }
    core::sync::atomic::fence(Ordering::Acquire);
    Some(state.resp)
}

fn wait_for_new_frame(limit_us: u32) {
    if limit_us == 0 || FRAME_BUFFER.has_new() {
        return;
    }
    let start = sys::now_us();
    while !FRAME_BUFFER.has_new() && sys::now_us().wrapping_sub(start) < limit_us as u64 {
        unsafe { sys::sceKernelDelayThread(200) };
    }
}

/// When the last new native picture was shown, and how many came more than
/// 200 ms after the one before since the last report.
static LAST_SHOWN_US: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);
static GAPS: AtomicU32 = AtomicU32::new(0);

/// Notes a gap without a new native picture; one that a player takes for a
/// hang is logged by itself.
fn note_gap(now: u64) {
    let before = LAST_SHOWN_US.swap(now, Ordering::Relaxed);
    let gap = now.saturating_sub(before);
    if before == 0 || gap < 200_000 {
        return;
    }
    GAPS.fetch_add(1, Ordering::Relaxed);
    if gap >= 500_000 {
        user_log::report(format_args!("OK: ge-gxm no new native picture for {} ms, until {} ms", gap / 1000, now / 1000));
    }
}

/// How long a native picture stays when a frame after it cannot be drawn. One
/// such frame between two that can be would else show in the PSP's resolution
/// until the next native picture, which takes 200 ms in some games. A game
/// that goes on without drawing, to a movie say, is this much late once.
const HOLD_US: u64 = 400_000;
static HELD: AtomicU32 = AtomicU32::new(0);
static GIVEN_UP: AtomicU32 = AtomicU32::new(0);

fn may_hold() -> bool {
    sys::now_us().saturating_sub(LAST_SHOWN_US.load(Ordering::Relaxed)) < HOLD_US
}
/// The PSP's own picture follows a native one.
fn note_given_up(rejected: u32) {
    if GIVEN_UP.fetch_add(1, Ordering::Relaxed) < 16 {
        user_log::report(format_args!(
            "OK: ge-gxm shows the PSP's own picture, {} ms after the last native one, reasons {:#x}, at {} ms",
            sys::now_us().saturating_sub(LAST_SHOWN_US.load(Ordering::Relaxed)) / 1000, rejected, sys::now_us() / 1000
        ));
    }
}

#[inline(never)]
pub(crate) fn render() -> bool {
    SUBMITS.asked.fetch_add(1, Ordering::Relaxed);
    RENDERER_PACE.ask(sys::now_us() as u32);
    let rt = unsafe { RUNTIME.get() };
    let done_fence = if !rt.backend.is_null() { unsafe { ge_gxm_fence_done(rt.backend) } } else { 0 };
    if options::renderer_enabled() == 0 {
        targets::clear_ge_shown();
        rt.presenter.set_mode(PresentMode::Disabled, done_fence);
        rt.needs_resync = true;
        return false;
    }
    rt.presenter.set_mode(PresentMode::Native, done_fence);

    // External ge-capture extension hook takes precedence when registered.
    let provider = PROVIDER.load(Ordering::Acquire);
    if !provider.is_null() {
        let render: Provider = unsafe { core::mem::transmute(provider) };
        let Some(frame) = (unsafe { render() }) else { return false };
        if !(0x0400_0000..0x0420_0000).contains(&frame.address) || frame.pcs.len() > 64 {
            return false;
        }
        let Some(resp) = (unsafe {
            call_worker(WorkKind::External {
                backend: frame.backend,
                ge: frame.ge,
                pcs: frame.pcs.as_ptr(),
                count: frame.pcs.len() as u32,
                read: frame.read,
                write: frame.write,
                memory: frame.memory,
            })
        }) else {
            return false;
        };
        if resp.rc != 0 {
            return false;
        }
        let shown = unsafe { targets::targets().stage_ge_readback(frame.address, frame.number, resp.surface.cast(), resp.pitch as usize) };
        if shown {
            frame_loop::RENDER_END_US.store(sys::now_us() as u32, Ordering::Relaxed);
        }
        return shown;
    }

    if !FRAMES_READY.load(Ordering::Acquire) {
        return false;
    }
    // Safe: display thread only, worker is idle outside `call_worker`.
    let consumer = unsafe { CONSUMER.get() };
    let session = SESSION_GENERATION.load(Ordering::Acquire);
    if session != rt.last_session {
        rt.last_session = session;
        rt.session_needs_reset = true;
        rt.needs_resync = true;
        rt.last_disposition = FrameDisposition::Fallback;
        rt.held_for = 0;
        rt.diag_frames_seen = 0;
        rt.presenter.reset(done_fence);
        targets::clear_ge_shown();
    }

    // Bounded wait for a due frame (matching NativeRes M0 pacing).
    let now_before = sys::now_us();
    let wait_us = rt.presenter.wait_budget_us(now_before);
    if wait_us > 0 {
        wait_for_new_frame(wait_us);
    }

    // Enforce bounded in-flight GPU depth (2 frames) BEFORE acquiring the newest
    // captured frame so we never accumulate latency or overwrite live surfaces.
    let mut done_fence = if !rt.backend.is_null() { unsafe { ge_gxm_fence_done(rt.backend) } } else { 0 };
    if let Some(wait_fence) = rt.presenter.fence_to_wait(done_fence) {
        let t0 = sys::now_us();
        let _ = unsafe { call_worker(WorkKind::WaitFence { fence: wait_fence }) };
        let waited = sys::now_us().wrapping_sub(t0);
        GPU_WAITS.note(waited);
        rt.presenter.record_gpu_wait(waited);
        done_fence = unsafe { ge_gxm_fence_done(rt.backend) };
    }

    // The one drawn last again, if the one that waits is too old by now.
    if FRAME_BUFFER.has_new() && RENDERER_PACE.should_wait(sys::now_us() as u32) {
        let is_shown = rt.last_disposition == FrameDisposition::Render && rt.presenter.repeat_or_fallback(done_fence);
        if is_shown && targets::hold_ge_shown() {
            LEFT_WAITING.fetch_add(1, Ordering::Relaxed);
            return true;
        }
    }
    let Some((slot, is_new)) = FRAME_BUFFER.take(consumer) else {
        return false;
    };
    if !is_new {
        if rt.held_for != 0 && !may_hold() {
            note_given_up(core::mem::take(&mut rt.held_for));
            rt.presenter.record_fallback(done_fence);
            rt.last_disposition = FrameDisposition::Fallback;
            targets::clear_ge_shown();
            return false;
        }
        return if rt.last_disposition == FrameDisposition::Render && rt.presenter.repeat_or_fallback(done_fence) {
            targets::hold_ge_shown()
        } else {
            false
        };
    }

    // Safe: `FRAME_BUFFER` guarantees slot ownership until next `take`.
    let frame = unsafe { &*FRAME_SLOTS.load(Ordering::Acquire).add(slot) };
    if frame.disposition != FrameDisposition::Render {
        rt.needs_resync = true;
        if rt.last_disposition == FrameDisposition::Render {
            if may_hold() && rt.presenter.repeat_or_fallback(done_fence) && targets::hold_ge_shown() {
                HELD.fetch_add(1, Ordering::Relaxed);
                rt.held_for |= frame.rejected.max(1);
                return true;
            }
            note_given_up(rt.held_for | frame.rejected);
        }
        rt.held_for = 0;
        rt.presenter.record_fallback(done_fence);
        rt.last_disposition = FrameDisposition::Fallback;
        targets::clear_ge_shown();
        return false;
    }
    if !rt.init_attempted {
        let patcher = basic_programs::patcher();
        let shared_ctx = unsafe { gxm::context() };
        let ready = unsafe { call_worker(WorkKind::Init { patcher, shared_ctx }) }.is_some_and(|r| r.ready);
        if !ready {
            rt.presenter.record_fallback(done_fence);
            rt.last_disposition = FrameDisposition::Fallback;
            targets::clear_ge_shown();
            return false;
        }
        done_fence = unsafe { ge_gxm_fence_done(rt.backend) };
    } else if !rt.ready {
        rt.presenter.record_fallback(done_fence);
        rt.last_disposition = FrameDisposition::Fallback;
        targets::clear_ge_shown();
        return false;
    }

    RENDERER_PACE.take(sys::now_us() as u32);
    let present_slot = match rt.presenter.acquire_for_submit(frame.frame_number, done_fence) {
        Some(Acquire::Slot(s)) => s,
        Some(Acquire::WaitFence(fence)) => {
            let t0 = sys::now_us();
            let _ = unsafe { call_worker(WorkKind::WaitFence { fence }) };
            let waited = sys::now_us().wrapping_sub(t0);
            GPU_WAITS.note(waited);
            rt.presenter.record_gpu_wait(waited);
            done_fence = unsafe { ge_gxm_fence_done(rt.backend) };
            match rt.presenter.acquire_for_submit(frame.frame_number, done_fence) {
                Some(Acquire::Slot(s)) => s,
                _ => {
                    return if rt.last_disposition == FrameDisposition::Render && rt.presenter.repeat_or_fallback(done_fence) {
                        targets::hold_ge_shown()
                    } else {
                        targets::clear_ge_shown();
                        false
                    };
                }
            }
        }
        None => {
            return if rt.last_disposition == FrameDisposition::Render && rt.presenter.repeat_or_fallback(done_fence) {
                targets::hold_ge_shown()
            } else {
                targets::clear_ge_shown();
                false
            };
        }
    };

    let reset_first = frame.session_reset || rt.session_needs_reset || rt.last_failed;
    let skipped = !reset_first && frame.frame_number != rt.last_rendered.wrapping_add(1);
    let sync_pc = if (reset_first || rt.needs_resync || frame.needs_state_sync || skipped) && frame.sync_words > 0 {
        SYNC_LIST_PC
    } else {
        0
    };

    let Some(resp) = (unsafe {
        call_worker(WorkKind::Submit {
            frame: frame as *const CapturedFrame,
            reset_first,
            sync_pc,
            display_address: frame.display_address,
        })
    }) else {
        rt.presenter.abort_submit(present_slot, done_fence);
        rt.last_failed = true;
        rt.needs_resync = true;
        rt.last_disposition = FrameDisposition::Fallback;
        targets::clear_ge_shown();
        return false;
    };
    if resp.rc == NOT_SHOWN {
        // Its lists ran, so the next frame goes on from here.
        SUBMITS.not_shown.fetch_add(1, Ordering::Relaxed);
        rt.presenter.abort_submit(present_slot, done_fence);
        rt.last_rendered = frame.frame_number;
        rt.session_needs_reset = false;
        rt.last_failed = false;
        rt.needs_resync = false;
        rt.last_disposition = FrameDisposition::Fallback;
        targets::clear_ge_shown();
        return false;
    }
    if resp.rc != 0 {
        SUBMITS.failed.fetch_add(1, Ordering::Relaxed);
        rt.presenter.abort_submit(present_slot, done_fence);
        rt.last_failed = true;
        rt.needs_resync = true;
        rt.last_disposition = FrameDisposition::Fallback;
        targets::clear_ge_shown();
        return false;
    }
    // No copy and no wait: the worker has submitted this whole frame on the
    // display's own GXM context, which finishes scenes in order. The display
    // scene that samples the surface comes after it, and any redraw of the
    // surface after that. This holds only for the shared context.
    let shown = unsafe {
        targets::targets().present_ge_surface(frame.display_address, frame.frame_number, resp.surface, resp.width, resp.height, resp.pitch)
    };
    let now_done = sys::now_us();
    done_fence = unsafe { ge_gxm_fence_done(rt.backend) };
    if shown {
        SUBMITS.drawn.fetch_add(1, Ordering::Relaxed);
        note_gap(now_done);
        let cap_age = (now_done as u32).wrapping_sub(FRAME_BUFFER.published_us(slot)) as u64;
        let cap_us = now_done.saturating_sub(cap_age);
        rt.presenter.commit_presented(present_slot, frame.frame_number, resp.fence, now_done, cap_us, done_fence);
        rt.last_rendered = frame.frame_number;
        rt.session_needs_reset = false;
        rt.last_failed = false;
        rt.needs_resync = false;
        rt.last_disposition = FrameDisposition::Render;
        rt.held_for = 0;
        frame_loop::RENDER_END_US.store(now_done as u32, Ordering::Relaxed);
    } else {
        SUBMITS.not_shown.fetch_add(1, Ordering::Relaxed);
        rt.presenter.abort_submit(present_slot, done_fence);
        rt.last_disposition = FrameDisposition::Fallback;
        rt.needs_resync = true;
        targets::clear_ge_shown();
    }
    shown
}

// ------------------------------------------------------------ built-in live capture thread

static CAPTURE: SingleThreaded<GeCapture> = SingleThreaded::new(GeCapture::new());
static CAPTURE_VRAM: SingleThreaded<VramRequests> = SingleThreaded::new(VramRequests::new());
static CAPTURE_RING_READER: SingleThreaded<RingReader> = SingleThreaded::new(RingReader::new());

struct SharedRing(*const Ring);

impl SharedRing {
    fn sync_timeouts(&self) -> u32 {
        unsafe { read_volatile(addr_of!((*self.0).header.sync_timeouts)) }
    }

    fn write_count(&self) -> u32 {
        unsafe { read_volatile(addr_of!((*self.0).header.write_count)) }
    }

    fn set_handled(&self, count: u32) {
        unsafe { write_volatile(addr_of!((*self.0).header.vita_handled) as *mut u32, count) };
    }

    fn request_ge_state(&self) {
        unsafe {
            let answered = read_volatile(addr_of!((*self.0).header.state_answered));
            write_volatile(addr_of!((*self.0).header.vita_state_request) as *mut u32, answered.wrapping_add(1));
        }
    }

    fn set_sync_wanted(&self, wanted: bool) {
        let value = if wanted { event_ring::SYNC_WANTED } else { 0 };
        unsafe { write_volatile(addr_of!((*self.0).header.vita_sync_wanted) as *mut u32, value) };
    }
}

impl RingSource for SharedRing {
    fn header(&self) -> RingHeader {
        unsafe { read_volatile(addr_of!((*self.0).header)) }
    }

    fn event(&self, index: u32) -> RawEvent {
        unsafe { read_volatile((addr_of!((*self.0).events) as *const RawEvent).add(index as usize)) }
    }
}

fn vram_table() -> *mut VramRequestTable {
    sys::psp_to_vita(VRAM_REQUESTS_ADDRESS) as *mut VramRequestTable
}

unsafe fn publish_vram_requests(vram: &mut VramRequests, mid_frame: bool) -> bool {
    let table = vram_table();
    let copied = read_volatile(addr_of!((*table).copied_generation));
    let plan = if mid_frame {
        vram.plan_mid_frame(copied)
    } else {
        let mut empty = core::iter::empty::<VramRange>();
        vram.plan(Some(&mut empty), copied)
    };
    let ranges = addr_of_mut!((*table).ranges) as *mut VramRange;
    let mut changed = read_volatile(addr_of!((*table).range_count)) != plan.count as u32;
    for (i, r) in plan.ranges().iter().enumerate() {
        changed |= read_volatile(ranges.add(i)) != *r;
    }
    if !changed {
        return false;
    }
    write_volatile(addr_of_mut!((*table).range_count), 0);
    for (i, r) in plan.ranges().iter().enumerate() {
        write_volatile(ranges.add(i), *r);
    }
    let gen = read_volatile(addr_of!((*table).generation)).wrapping_add(1);
    write_volatile(addr_of_mut!((*table).generation), gen);
    write_volatile(addr_of_mut!((*table).range_count), plan.count as u32);
    crate::adrenaline::writeback(table.cast(), core::mem::size_of::<VramRequestTable>() as u32);
    vram.published(gen);
    true
}

/// What the capture copied and waited for since the last report, for the log:
/// copies of pages by the CPU and by DMA, copies of lines, and the KB of each
/// kind; then the time waited for video memory.
static CAPTURE_COPIES: [AtomicU32; 3] = [const { AtomicU32::new(0) }; 3];
static CAPTURE_COPIED: [AtomicU32; 3] = [const { AtomicU32::new(0) }; 3];
static CAPTURE_VRAM_WAIT: AtomicU32 = AtomicU32::new(0);
/// Of one frame in `TIMED_FRAMES` (asking the clock twice per copy costs time
/// itself): how long the copies of each kind took.
static CAPTURE_COPY_US: [AtomicU32; 3] = [const { AtomicU32::new(0) }; 3];
const TIMED_FRAMES: u32 = 8;

/// `psp_copy` for the capture, counted as `kind` and timed if `is_timed`.
///
/// # Safety
/// As `psp_copy`.
unsafe fn capture_copy(kind: usize, target: *mut u8, source: *const u8, bytes: u32, is_timed: bool) {
    let started = if is_timed { sys::now_us() } else { 0 };
    platform::psp_copy(target, source, bytes);
    if is_timed {
        CAPTURE_COPY_US[kind].fetch_add(sys::now_us().wrapping_sub(started) as u32, Ordering::Relaxed);
    }
    note_capture_copy(kind, bytes);
}

fn note_capture_copy(kind: usize, bytes: u32) {
    // Only the capture thread writes them, so no read-modify-write is needed.
    for (sum, more) in [(&CAPTURE_COPIES[kind], 1), (&CAPTURE_COPIED[kind], bytes)] {
        sum.store(sum.load(Ordering::Relaxed).wrapping_add(more), Ordering::Relaxed);
    }
}

struct LiveSource<'a> {
    vram: &'a mut VramRequests,
    ring: &'a SharedRing,
    /// The event being handled (`RingReader::consumed`).
    event: u32,
    timeouts: u32,
    sync_wanted: bool,
    first_wait_us: u64,
    /// Whether this frame's copies are timed.
    is_timed: bool,
}

impl LiveSource<'_> {
    /// Whether the PSP side's copy of this VRAM page is there, waiting for it
    /// while the game's frame may wait.
    fn wait_for_vram(&mut self, page_addr: u32) -> bool {
        if !self.vram.block_ready(page_addr) && self.sync_wanted {
            let start = sys::now_us();
            if self.first_wait_us == 0 {
                self.first_wait_us = start;
            }
            let table = vram_table();
            unsafe { publish_vram_requests(self.vram, true) };
            while !self.vram.block_ready(page_addr) {
                if self.ring.sync_timeouts() != self.timeouts
                    || sys::now_us().wrapping_sub(self.first_wait_us) >= VRAM_WAIT_LIMIT_US
                {
                    break;
                }
                let copied = unsafe { read_volatile(addr_of!((*table).copied_generation)) };
                if self.vram.note_copied(copied) {
                    break;
                }
                unsafe { sys::sceKernelDelayThread(50) };
            }
            CAPTURE_VRAM_WAIT.fetch_add(sys::now_us().wrapping_sub(start) as u32, Ordering::Relaxed);
        }
        self.vram.block_ready(page_addr)
    }
}

impl HarvestSource for LiveSource<'_> {
    fn read_pages(&mut self, page_addr: u32, out: &mut [[u8; PAGE_SIZE]]) -> usize {
        let in_vram = (VRAM_START..VRAM_START + VRAM_SIZE).contains(&page_addr);
        let ready = if in_vram {
            (0..out.len()).take_while(|&page| self.wait_for_vram(page_addr + (page * PAGE_SIZE) as u32)).count()
        } else {
            out.len()
        };
        let bytes = (ready * PAGE_SIZE) as u32;
        let src = if ready == 0 { null() } else { platform::psp_memory(page_addr, bytes) };
        if src.is_null() {
            return 0;
        }
        unsafe { capture_copy((bytes >= platform::DMA_BYTES) as usize, out.as_mut_ptr().cast(), src, bytes, self.is_timed) };
        ready
    }

    fn read_lines(&mut self, line_addr: u32, out: &mut [u8]) -> bool {
        // No wait for VRAM here: the page was read before.
        let in_vram = (VRAM_START..VRAM_START + VRAM_SIZE).contains(&line_addr);
        if in_vram && !self.vram.block_ready(line_addr) {
            return false;
        }
        let src = platform::psp_memory(line_addr, out.len() as u32);
        if src.is_null() {
            return false;
        }
        unsafe { capture_copy(2, out.as_mut_ptr(), src, out.len() as u32, self.is_timed) };
        true
    }

    fn event_number(&self) -> u32 {
        self.event
    }

    fn events_written(&self) -> u32 {
        self.ring.write_count()
    }

    fn note_vram_read(&mut self, addr: u32, len: u32) {
        let start = addr & !(PAGE_SIZE as u32 - 1);
        let end = addr.saturating_add(len);
        let mut p = start;
        while p < end {
            let _ = self.vram.block_ready(p);
            p = p.wrapping_add(PAGE_SIZE as u32);
        }
    }
}

fn allocate_capture_frames() -> bool {
    let bytes = sys::pages(core::mem::size_of::<CapturedFrame>() * SLOTS);
    unsafe {
        let id = sys::alloc_block(b"NativeResGeFrames\0".as_ptr(), sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes, null_mut());
        if id < 0 {
            return false;
        }
        let mut base: *mut c_void = null_mut();
        if sys::sceKernelGetMemBlockBase(id, &mut base) < 0 || base.is_null() {
            sys::free_block(id);
            return false;
        }
        let slots = base.cast::<CapturedFrame>();
        for i in 0..SLOTS {
            (*slots.add(i)).clear();
        }
        FRAME_SLOTS.store(slots, Ordering::Release);
    }
    FRAMES_READY.store(true, Ordering::Release);
    true
}

unsafe extern "C" fn capture_thread(_args: u32, _argp: *mut c_void) -> i32 {
    let have_frames = allocate_capture_frames();
    if !have_frames {
        user_log::line(format_args!("ERROR: not enough memory for ge-gxm capture frames"));
        user_log::save();
        return 0;
    }
    user_log::line(format_args!("OK: renderer ready, waiting for the PSP side (nativeres.prx) to start with a game"));
    user_log::save();

    let (capture, vram, reader, producer) = (CAPTURE.get(), CAPTURE_VRAM.get(), CAPTURE_RING_READER.get(), PRODUCER.get());
    capture.reset_session();
    let ring = SharedRing(sys::psp_to_vita(event_ring::RING_ADDRESS) as *const Ring);
    let mut session = 0u32;
    let mut capturing = false;
    let mut timeouts_at_start = 0u32;
    let mut dropped_this_frame = 0u32;
    let mut tally = FallbackTally::new();
    let mut frame_cpu_us = 0u64;
    let mut game_pace = GamePace::new();
    // Since the last report: sync waits that gave up with whole frames behind,
    // and their events left out; the longest event, its type, its place.
    let mut catch_ups = [0u32; 2];
    let mut longest_event = (0u64, 0u32, 0u32);
    let mut most_pages = 0usize;
    let mut run_before = 0;
    // The cores' idle times at the last report, and when that was.
    let mut idle_before = ([0u64; 4], 0u64);
    // Since the last report: frames whose copies were timed, their events and
    // time in all; and the time this thread had run by then.
    let (mut timed_frames, mut timed_events, mut timed_us) = (0u32, 0u32, 0u64);
    let mut run_at_report = crate::threads::run_us();
    let mut memory_changes = [0u32; 3];
    let (mut target_logs, mut target_wait) = (0u32, 0u32);
    let mut last_run_us = crate::threads::run_us();

    loop {
        let header = ring.header();
        if header.magic != event_ring::MAGIC || header.version != event_ring::VERSION {
            if capturing {
                log::flush();
                capturing = false;
            }
            sys::sceKernelDelayThread(CAPTURE_IDLE_US);
            continue;
        }
        if !capturing || header.session != session {
            session = header.session;
            let title = crate::adrenaline::title_id();
            let length = title.iter().position(|&b| b == 0).unwrap_or(title.len());
            log::open(&title[..length], session);
            if length == 0 {
                user_log::line(format_args!("OK: PSP side running, a game started"));
            } else {
                user_log::line(format_args!(
                    "OK: PSP side running, game {}",
                    core::str::from_utf8(&title[..length]).unwrap_or("?")
                ));
            }
            user_log::save();
            reader.restart();
            capture.reset_session();
            tally = FallbackTally::new();
            memory_changes = [0; 3];
            (target_logs, target_wait) = (0, 0);
            SUBMITS.reset();
            vram.reset();
            ring.request_ge_state();
            SESSION_GENERATION.fetch_add(1, Ordering::Release);
            (*FRAME_SLOTS.load(Ordering::Acquire).add(producer.building())).clear();
            timeouts_at_start = header.sync_timeouts;
            dropped_this_frame = 0;
            frame_cpu_us = 0;
            last_run_us = crate::threads::run_us();
            capturing = true;
        }

        let sync_wanted = options::renderer_enabled() != 0;
        ring.set_sync_wanted(sync_wanted);

        let lost = reader.catch_up(header.write_count);
        if lost > 0 {
            capture.note_dropped_events(lost);
            dropped_this_frame = dropped_this_frame.saturating_add(lost);
            // The answer comes after all that waits in the ring: ask now, not
            // at the next flip read.
            if capture.take_state_request() {
                ring.request_ge_state();
            }
        }

        loop {
            let event = match reader.next(&ring) {
                Next::Empty => break,
                Next::Lost(n) => {
                    capture.note_dropped_events(n);
                    dropped_this_frame = dropped_this_frame.saturating_add(n);
                    continue;
                }
                Next::Event(ev) => ev,
            };
            let t0 = sys::now_us();
            let slot_ptr = FRAME_SLOTS.load(Ordering::Acquire).add(producer.building());
            let frame = &mut *slot_ptr;
            let is_timed = capture.frames_completed() % TIMED_FRAMES == 0 && !capture.follows_only();
            let mut source = LiveSource {
                vram,
                ring: &ring,
                event: reader.consumed(),
                timeouts: timeouts_at_start,
                sync_wanted,
                first_wait_us: 0,
                is_timed,
            };
            timed_events += is_timed as u32;
            let completed = capture.handle_ring_event(event.event_type, event.args, frame, &mut source);
            ring.set_handled(reader.consumed());
            let took = sys::now_us().wrapping_sub(t0);
            frame_cpu_us = frame_cpu_us.saturating_add(took);
            if took > longest_event.0 {
                longest_event = (took, event.event_type, frame.frame_number);
            }
            if !completed {
                continue;
            }
            if ring.sync_timeouts() != timeouts_at_start {
                frame.reject(Reason::SyncTimeout);
                capture.note_sync_timeout();
                // The game went on: catch up, so that it waits again.
                let skipped = reader.skip_finished_frames(&ring);
                if skipped != 0 {
                    capture.note_dropped_events(skipped);
                    ring.set_handled(reader.consumed());
                    catch_ups[0] += 1;
                    catch_ups[1] += skipped;
                }
            }
            let followed = capture.follows_only();
            let is_over = reader.newer_frame_waiting(&ring);
            capture.follow_only(game_pace.frame_done(sys::now_us() as u32, &RENDERER_PACE, is_over), !is_over);
            if followed {
                FOLLOWED_TIMES.note(frame_cpu_us);
            } else {
                CAPTURE_TIMES.note(frame_cpu_us);
            }
            if is_timed {
                timed_frames += 1;
                timed_us += frame_cpu_us;
            }
            most_pages = most_pages.max(frame.snapshot.page_count());
            let (versions, overwritten) = frame.snapshot.versions();
            if versions | overwritten != 0 {
                for (sum, more) in memory_changes.iter_mut().zip([1, versions, overwritten]) {
                    *sum = sum.saturating_add(more);
                }
            }
            crate::capture::COMPLETED_FRAME_COUNT.fetch_add(1, Ordering::Relaxed);
            if tally.note(frame.rejected) {
                user_log::report(format_args!("OK: ge-gxm capture {}", tally));
                user_log::report(format_args!(
                    "OK: ge-gxm renderer asked={} drawn={} failed={} not_shown={} last_failure: rc={} at={} fault=0x{:08x} miss=0x{:08x} filter={}",
                    SUBMITS.asked.load(Ordering::Relaxed),
                    SUBMITS.drawn.load(Ordering::Relaxed),
                    SUBMITS.failed.load(Ordering::Relaxed),
                    SUBMITS.not_shown.load(Ordering::Relaxed),
                    SUBMITS.last_rc.load(Ordering::Relaxed) as i32,
                    SUBMITS.last_at.load(Ordering::Relaxed),
                    SUBMITS.last_fault.load(Ordering::Relaxed),
                    SUBMITS.last_miss.load(Ordering::Relaxed),
                    crate::adrenaline::graphics_filtering().map_or(-1, i32::from)
                ));
                let (submits, submit_us, submit_most) = SUBMIT_TIMES.take();
                let (waits, wait_us, wait_most) = GPU_WAITS.take();
                let (captures, capture_us, capture_most) = CAPTURE_TIMES.take();
                user_log::report(format_args!(
                    "OK: ge-gxm times since the last report, average/longest us: submit {}/{} ({}), GPU wait {}/{} ({}), capture {}/{}, most pages {}",
                    submit_us, submit_most, submits, wait_us, wait_most, waits, capture_us, capture_most, most_pages
                ));
                let frames = captures.max(1);
                let [cpu, dma, lines] = CAPTURE_COPIES.each_ref().map(|sum| sum.swap(0, Ordering::Relaxed) / frames);
                let [cpu_kb, dma_kb, lines_kb] = CAPTURE_COPIED.each_ref().map(|sum| sum.swap(0, Ordering::Relaxed) / 1024 / frames);
                user_log::report(format_args!(
                    "OK: ge-gxm capture per frame: {} copies of pages by the CPU ({} KB), {} by DMA ({} KB), {} of lines ({} KB), {} us waiting for video memory",
                    cpu, cpu_kb, dma, dma_kb, lines, lines_kb, CAPTURE_VRAM_WAIT.swap(0, Ordering::Relaxed) / frames
                ));
                let [called, repeated, words] = capture.take_called_lists().map(|sum| sum / frames);
                user_log::report(format_args!(
                    "OK: ge-gxm lists called per frame: {}, of them {} as before in the frame ({} words not read again)",
                    called, repeated, words
                ));
                // What isn't copying, nor another thread's turn, is the walk.
                let timed = timed_frames.max(1);
                let [cpu_us, dma_us, lines_us] = CAPTURE_COPY_US.each_ref().map(|sum| sum.swap(0, Ordering::Relaxed) / timed);
                let (followed, followed_us, followed_most) = FOLLOWED_TIMES.take();
                if followed != 0 {
                    user_log::report(format_args!(
                        "OK: ge-gxm {} of {} frames were not copied, the renderer was still busy or the game ahead: {} us each, {} the longest; {} display passes waited for a newer frame",
                        followed, followed + captures, followed_us, followed_most, LEFT_WAITING.swap(0, Ordering::Relaxed)
                    ));
                }
                let asks = capture.take_ask_counts();
                if asks.answers != 0 {
                    let (register, ours, theirs) = asks.register;
                    user_log::report(format_args!(
                        "OK: ge-gxm GE state asked for instead of reading the list in {} frames, {} answers too late; {} checked, {} differed (register {:02x}: {:06x}, the GE's {:06x}); {} us each on the PSP",
                        asks.left_out, asks.late, asks.checked, asks.differed, register, ours, theirs, asks.psp_us / asks.answers
                    ));
                }
                let run = crate::threads::run_us();
                user_log::report(format_args!(
                    "OK: ge-gxm capture of one frame in {}: {} us for {} events; {} us copying by the CPU, {} us by DMA, {} us lines; its thread ran {} us per frame of the game",
                    TIMED_FRAMES, timed_us / timed as u64, timed_events / timed, cpu_us, dma_us, lines_us,
                    run.wrapping_sub(core::mem::replace(&mut run_at_report, run)) / (captures + followed).max(1) as u64
                ));
                (timed_frames, timed_events, timed_us) = (0, 0, 0);
                user_log::report(format_args!(
                    "OK: ge-gxm capture caught up {} times, {} events left out; its longest event took {} us (type {}, frame #{})",
                    catch_ups[0], catch_ups[1], longest_event.0, longest_event.1, longest_event.2
                ));
                (catch_ups, longest_event) = ([0; 2], (0, 0, 0));
                let [given_frames, given_pages] = GIVEN_BACK.each_ref().map(|sum| sum.swap(0, Ordering::Relaxed));
                if given_frames != 0 {
                    user_log::report(format_args!(
                        "OK: ge-gxm {} KB of video memory in {} frames taken from the PSP, as the game drew it in frames ge-gxm did not draw",
                        given_pages, given_frames
                    ));
                }
                let live = LIVE_READS.count.swap(0, Ordering::Relaxed);
                if live != 0 {
                    user_log::report(format_args!(
                        "OK: ge-gxm read what the capture lacked {} times, {} KB in all, last at {:08x}",
                        live,
                        LIVE_READS.bytes.swap(0, Ordering::Relaxed) / 1024,
                        LIVE_READS.last.load(Ordering::Relaxed)
                    ));
                }
                let run = SUBMIT_RUN.load(Ordering::Relaxed);
                let ran = run.wrapping_sub(core::mem::replace(&mut run_before, run));
                let sums = WORK.each_ref().map(|sum| sum.swap(0, Ordering::Relaxed));
                let work = sums.map(|sum| sum / submits.max(1));
                // What happens in some frames only needs its tenths.
                let few = |i: usize| Tenths((sums[i] as u64 * 10 / submits.max(1) as u64) as u32);
                user_log::report(format_args!(
                    "OK: ge-gxm work per frame: {} draws ({} loads, {} moved by the GPU) in {} submissions, {} scenes, {} copies, {} readbacks ({} of depth) of {} pixels, {} waits of {} us in all, {} KB vertices, {} KB textures ({} decoded), {} buffers made room",
                    work[0], few(1), work[15], work[9], few(2), few(3), few(4), few(13), work[11], few(5), work[6], work[7] / 1024, work[8] / 1024, few(10), few(12)
                ));
                // The rest of a submit is the front end's: mostly vertices.
                user_log::report(format_args!(
                    "OK: ge-gxm submit per frame: {} us in the backend's draws, waits included, beside the lists' walk, which waited {} us for them; the walk's thread ran {} us",
                    work[14], work[16], ran / submits.max(1)
                ));
                user_log::report(format_args!(
                    "OK: ge-gxm waits for the GPU per frame: {} us for scenes (at most {} behind), {} us for GXM's rings, {} us for the arena; {} us of all waits held up the walk itself; beginning scenes took {} us",
                    work[19], GE_AHEAD, work[20], work[21], work[24], work[25]
                ));
                user_log::report(format_args!(
                    "OK: ge-gxm held the last native picture over {} frames it could not draw, gave it up for the PSP's own {} times",
                    HELD.swap(0, Ordering::Relaxed), GIVEN_UP.load(Ordering::Relaxed)
                ));
                user_log::report(format_args!(
                    "OK: ge-gxm depth per frame: {} scenes had it, {} of them loaded what it held, {} kept what they left; {} scenes begun late for it",
                    work[22], work[23], work[26], few(27)
                ));
                user_log::report(format_args!(
                    "OK: ge-gxm looked through {} ranges of memory per frame ahead of the walk, which did {} itself",
                    work[28], work[29]
                ));
                let mhz = unsafe { [sys::scePowerGetArmClockFrequency(), sys::scePowerGetGpuClockFrequency(), sys::scePowerGetBusClockFrequency(), sys::scePowerGetGpuXbarClockFrequency()] };
                user_log::report(format_args!(
                    "OK: ge-gxm clocks now: {} MHz CPU, {} GPU, {} bus, {} between the GPU and memory",
                    mhz[0], mhz[1], mhz[2], mhz[3]
                ));
                user_log::report(format_args!(
                    "OK: ge-gxm models per frame: {} of the {} the GPU moved were in its memory already, {} KB put there",
                    work[17], work[15], work[18] / 1024
                ));
                #[cfg(feature = "ge-caches")]
                for (name, tally) in [("states", &STORE_TALLY[..4]), ("models", &STORE_TALLY[4..])] {
                    let n = |i: usize| tally[i].load(Ordering::Relaxed);
                    user_log::report(format_args!(
                        "{}: ge-gxm store of {} since its start: {} looked for, {} found, {} of those compared, {} wrong{}",
                        if n(3) == 0 { "OK" } else { "ERROR" }, name, n(0), n(1), n(2), n(3), if n(3) == 0 { "" } else { ", so it is off" }
                    ));
                }
                #[cfg(feature = "ge-caches")]
                {
                    let [new, waiting, unreadable, changed, nowhere, gone] = STORE_MISSES.each_ref().map(|n| n.load(Ordering::Relaxed));
                    user_log::report(format_args!(
                        "OK: ge-gxm models not found since its start: {} new, {} seen once, {} unreadable, {} changed; {} could not be kept, {} found but not in the GPU's memory",
                        new, waiting, unreadable, changed, nowhere, gone
                    ));
                }
                #[cfg(feature = "ge-profile")]
                report_profile(submits);
                user_log::report(format_args!(
                    "OK: ge-gxm {} new native pictures came more than 200 ms after the one before",
                    GAPS.swap(0, Ordering::Relaxed)
                ));
                // Where there is time for another thread. The game's own and
                // the system's threads are in it.
                let mut cores: sys::SceKernelSystemInfo = unsafe { core::mem::zeroed() };
                cores.size = core::mem::size_of::<sys::SceKernelSystemInfo>() as u32;
                let now = sys::now_us();
                if unsafe { sys::sceKernelGetSystemInfo(&mut cores) } >= 0 {
                    let idle = cores.cpu_info.each_ref().map(|core| core.idle_clock);
                    let (before, since) = core::mem::replace(&mut idle_before, (idle, now));
                    let past = now.wrapping_sub(since).max(1);
                    let [a, b, c, d]: [u64; 4] = core::array::from_fn(|i| idle[i].wrapping_sub(before[i]) * 100 / past);
                    // (Before the first one, they count from the console's start.)
                    if since != 0 {
                        user_log::report(format_args!(
                            "OK: ge-gxm cores idle since the last report: {}%, {}%, {}% and {}% (core 3 is the system's); {}K user memory free",
                            a, b, c, d, free_memory_info().0.max(0) / 1024
                        ));
                    }
                }
                let quick_error = QUICK_ERROR.load(Ordering::Relaxed);
                if quick_error != 0 {
                    user_log::report(format_args!(
                        "WARNING: ge-gxm a quick program could not be made ({:08x}): its draws take the slow one", quick_error
                    ));
                }
                let (lost, answers, wrong) = capture.state_answers();
                user_log::report(format_args!(
                    "OK: ge-gxm GE state: {} answers from the PSP, the last corrected {} registers{}",
                    answers, wrong, if lost { ", asking again" } else { "" }
                ));
                if memory_changes[0] != 0 {
                    user_log::report(format_args!(
                        "OK: ge-gxm memory rewritten between draws in {} frames: {} times, {} changes left out",
                        memory_changes[0], memory_changes[1], memory_changes[2]
                    ));
                }
                memory_changes = [0; 3];
                most_pages = 0;
                if SUBMITS.asked.load(Ordering::Relaxed) == 0 {
                    user_log::report(format_args!(
                        "WARNING: Adrenaline's display loop never asked for a picture: nothing of NativeRes can be shown"
                    ));
                }
            }
            // The first frames shown from a buffer nobody drew into, and one
            // of the others now and then: which.
            let unusual = frame.rejected & (Reason::OtherTarget.bit() | Reason::ShownLate.bit()) != 0 && target_logs < 4 && target_wait == 0;
            if unusual || frame.rejected == 0 && frame.frame_number % 800 == 0 {
                if unusual {
                    target_logs += 1;
                    target_wait = 600;
                }
                let (targets, transfers) = capture.finished_targets();
                let named = &targets[..targets.len().min(8)];
                user_log::report(format_args!(
                    "OK: ge-gxm frame #{} shows {:08x} ({} pixels a row, format {}), drawn into {:08x?} ({} buffers, {} draws, {} transfers)",
                    frame.frame_number, frame.display_address, frame.display_stride, frame.display_format,
                    named, targets.len(), frame.draw_count, transfers
                ));
            }
            target_wait = u32::saturating_sub(target_wait, 1);
            if capture.take_state_request() {
                ring.request_ge_state();
            }
            let now = sys::now_us();
            let run_now = crate::threads::run_us();
            let _ = (now, run_now, last_run_us, frame_cpu_us, dropped_this_frame);
            #[cfg(feature = "bench-measure")]
            {
                crate::bench_measure::game(now, event.psp_time_us, frame.frame_number);
                if dropped_this_frame != 0 {
                    crate::bench_measure::failed();
                }
                crate::bench_measure::capture(
                    now,
                    frame.frame_number,
                    [
                        frame_cpu_us,
                        run_now.wrapping_sub(last_run_us),
                        0,
                        0,
                        0,
                        (frame.snapshot.page_count() * PAGE_SIZE) as u64,
                    ],
                );
            }
            // One left to Sony's picture has to be told, copied or not. That
            // one only followed couldn't be read is nothing to the renderer:
            // the next whole frame counts.
            let is_drawable = !followed || is_for_sony(frame.rejected);
            #[cfg(feature = "ge-oracle")]
            if is_drawable {
                record_frame(frame);
            }
            publish_vram_requests(vram, false);
            let completed_frame_num = frame.frame_number;
            let next_slot = if is_drawable { FRAME_BUFFER.publish(producer, now as u32) } else { producer.building() };
            (*FRAME_SLOTS.load(Ordering::Acquire).add(next_slot)).clear();
            if completed_frame_num % 30 == 0 {
                log::flush();
            }
            timeouts_at_start = ring.sync_timeouts();
            dropped_this_frame = 0;
            frame_cpu_us = 0;
            last_run_us = run_now;
        }
        sys::sceKernelDelayThread(CAPTURE_POLL_US);
    }
}

pub(crate) fn start_capture() {
    let _ = ensure_worker();
    // Safe: plain system calls with valid arguments.
    unsafe {
        let thread = sys::sceKernelCreateThread(
            b"NativeResGeCap\0".as_ptr(),
            capture_thread,
            CAPTURE_PRIORITY,
            CAPTURE_STACK_SIZE,
            0,
            0,
            null_mut(),
        );
        sys::note_thread(thread);
        if thread >= 0 {
            sys::sceKernelStartThread(thread, 0, null_mut());
        }
    }
}

// ------------------------------------------------------------ C allocator shims for ge-gxm

// The plugin has no newlib heap. Only the isolated dependency references
// these names; use NativeRes' memory accounting and preserve C alignment.
/// Freed blocks for the next request: ge-gxm asks for one each time it brings
/// a part of a buffer in from memory, and a kernel block takes long to make.
static HEAP_FREE: [AtomicPtr<i32>; 3] = [const { AtomicPtr::new(null_mut()) }; 3];
/// Whether the log has said that there was no memory: once is enough.
static HEAP_FULL: AtomicBool = AtomicBool::new(false);

#[no_mangle]
extern "C" fn nativeres_ge_malloc(size: usize) -> *mut c_void {
    let Some(bytes) = size.max(1).checked_add(16).and_then(|n| n.checked_next_multiple_of(4096)) else {
        return null_mut();
    };
    // Each needs its own size and block id in front.
    for slot in &HEAP_FREE {
        let base = slot.swap(null_mut(), Ordering::Acquire);
        if base.is_null() {
            continue;
        }
        if unsafe { base.add(1).read() } as usize >= bytes {
            return unsafe { base.cast::<u8>().add(16).cast() };
        }
        // Too small: it stays for a smaller one, unless the slot is taken.
        if slot.compare_exchange(null_mut(), base, Ordering::Release, Ordering::Relaxed).is_err() {
            unsafe { sys::free_block(base.read()) };
        }
    }
    unsafe {
        let make = || sys::alloc_block(b"NativeResGeHeap\0".as_ptr(), sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes as u32, null_mut());
        let mut id = make();
        if id < 0 {
            // The blocks kept for later are room for this one.
            for slot in &HEAP_FREE {
                let base = slot.swap(null_mut(), Ordering::Acquire);
                if !base.is_null() {
                    sys::free_block(base.read());
                }
            }
            id = make();
        }
        if id < 0 {
            if !HEAP_FULL.swap(true, Ordering::Relaxed) {
                user_log::report(format_args!(
                    "WARNING: ge-gxm got no memory: asked={}K free_user={}K ({:08x})",
                    bytes / 1024,
                    free_memory_info().0.max(0) / 1024,
                    id
                ));
            }
            return null_mut();
        }
        let mut base: *mut c_void = null_mut();
        if sys::sceKernelGetMemBlockBase(id, &mut base) < 0 || base.is_null() {
            sys::free_block(id);
            return null_mut();
        }
        let base = base.cast::<i32>();
        base.write(id);
        base.add(1).write(bytes as i32);
        base.cast::<u8>().add(16).cast()
    }
}

#[no_mangle]
extern "C" fn nativeres_ge_calloc(count: usize, size: usize) -> *mut c_void {
    let Some(bytes) = count.checked_mul(size) else { return null_mut() };
    let p = nativeres_ge_malloc(bytes);
    if !p.is_null() {
        unsafe { p.cast::<u8>().write_bytes(0, bytes) };
    }
    p
}

#[no_mangle]
unsafe extern "C" fn nativeres_ge_free(p: *mut c_void) {
    if !p.is_null() {
        let base = p.cast::<u8>().sub(16).cast::<i32>();
        for slot in &HEAP_FREE {
            if slot.compare_exchange(null_mut(), base, Ordering::Release, Ordering::Relaxed).is_ok() {
                return;
            }
        }
        sys::free_block(base.read());
    }
}

#[no_mangle]
extern "C" fn nativeres_ge_abort() -> ! {
    panic!("ge-gxm aborted")
}

// Keep unused imports silent if feature combinations vary.
#[allow(dead_code)]
const _: usize = MAX_RANGES;
#[allow(dead_code)]
const _: u32 = ge_capture::STEP_START;
#[allow(dead_code)]
const _: usize = core::mem::size_of::<AtomicU64>();
