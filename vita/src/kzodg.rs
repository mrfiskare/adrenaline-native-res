//! KZODG in this plugin (feature `kzodg`): the renderer of `kzodg/renderer`
//! in place of ge-gxm's. It draws from the game's own memory: the lists are
//! followed here, on the capture thread, while the game waits in its GE
//! syncs; groups are made on two cores of their own (`kz_live.c`), and the
//! newest finished frame is drawn before Adrenaline's own scene, on its GXM
//! context, by a thread with the stack for it.
//!
//! The PSP's chip still draws everything. What it makes in video memory and
//! a frame reads (effects) comes from the PSP plugin's copy.

use core::ffi::c_void;
use core::fmt::Write;
use core::ptr::{addr_of, addr_of_mut, null, null_mut, read_volatile, write_volatile};
use core::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};

use nativeres_core::event_ring::{self, Next, RawEvent, Ring, RingHeader, RingReader, RingSource, GE_STATE_WORDS};
use nativeres_core::report::TextBuffer;
use nativeres_core::syscalls::{HookReport, REPORT_ADDRESS, REPORT_MAGIC};
use nativeres_core::psp_link::{VramRequestTable, VRAM_COPY_PHYSICAL, VRAM_REQUESTS_ADDRESS};
use nativeres_core::psp_copy::DrawnBlocks;
use nativeres_core::vram_requests::{VramRange, VramRequests, VRAM_START};

use crate::{arenas, basic_programs, display_hooks, frame_loop, gxm, options, platform, sys, targets, user_log, SingleThreaded};

#[repr(C)]
struct LiveMemory {
    ram: *mut u8,
    ram_bytes: u32,
    vram: *mut u8,
    surfaces: *mut u8,
    slots: *mut u8,
    cached: *mut u8,
    notify: *mut u32,
    vram_ready: unsafe extern "C" fn(address: u32) -> i32,
    fast: *mut u8,
}

/// `KzLiveNumbers`.
#[repr(C)]
#[derive(Default)]
struct Numbers {
    frames: u32,
    dropped: u32,
    no_picture: u32,
    overflowed: u32,
    drawn: u32,
    failed: u32,
    last_error: u32,
    bad_lists: u32,
    words: u32,
    groups: u32,
    draws: u32,
    skipped: u32,
    missing: u32,
    indices: u32,
    pool: u32,
    corners: u32,
    uniforms: u32,
    us_walk: u32,
    us_group: u32,
    us_cull: u32,
    us_issue: u32,
    us_age: u32,
    kept: u32,
    sources: u32,
    lost: u32,
    full: u32,
    saves: u32,
    restores: u32,
    unsaved: u32,
    no_vertices: u32,
    no_texture: u32,
    no_corners: u32,
    gathered: u32,
    forgot: u32,
    tex: [u32; 4],
    mains: u32,
    deep: u32,
    us_gpu: u32,
    behind: u32,
    scenes: u32,
    alphas: u32,
    scene_us: [u32; 24],
    scene_is: [u8; 24],
    passes: u32,
    texels: u32,
    alive: u32,
    group_thread: i32,
    cull_thread: i32,
    rewritten: u32,
    us_plan: u32,
    scanned: u32,
    looked: u32,
    known: u32,
    near: u32,
    why: [u32; 10],
    made: u32,
    made_bytes: u32,
    palettes: u32,
    read_bytes: u32,
    most: [u32; 4],
}

extern "C" {
    fn kz_live_bytes(surfaces: *mut u32, slots: *mut u32, cached: *mut u32);
    fn kz_live_open(memory: *const LiveMemory) -> i32;
    fn kz_live_reset();
    fn kz_live_state(words: *const u32);
    fn kz_live_enqueue(address: u32, stall: u32, id: i32, head: i32, context: u32);
    fn kz_live_save(context: u32);
    fn kz_live_restore(context: u32);
    fn kz_live_stall(id: i32, stall: u32);
    fn kz_live_called(address: u32, words: *const u32);
    fn kz_live_flip(address: u32);
    fn kz_live_vram(used: *mut u32);
    fn kz_live_drawn(drawn: *mut u32);
    fn kz_live_ready(ready: *const u32);
    fn kz_live_draw_open(patcher: *mut gxm::ShaderPatcher) -> i32;
    fn kz_live_draw(context: *mut gxm::Context, pixels: *mut *const c_void, number: *mut u32) -> i32;
    fn kz_live_numbers(numbers: *mut Numbers);
    fn kz_live_dump(path: *const u8);
    fn kz_live_phase(n: u32);
    fn kz_live_look();
    fn kz_live_looked(to: *mut [[u32; 10]; 4]);
}

const SCE_O_APPEND: i32 = 0x0100;
/// Two notification words, away from the frame pool's (496) and ge-gxm's (497).
const NOTIFICATION_SLOT: usize = 498;
const CAPTURE_POLL_US: u32 = 1000;
const CAPTURE_IDLE_US: u32 = 200 * 1000;
const CAPTURE_PRIORITY: i32 = 0x70;
const DRAW_PRIORITY: i32 = 0xA0;
/// Errors in a row after which the PSP's picture is shown for a while.
const MOST_ERRORS: u32 = 10;

/// The memory is there and the threads run.
static OPEN: AtomicBool = AtomicBool::new(false);
/// Drawing pauses after `MOST_ERRORS`, for `PAUSE_US`: another scene may do better.
static GAVE_UP: AtomicBool = AtomicBool::new(false);
static PAUSES: AtomicU32 = AtomicU32::new(0);
const PAUSE_US: u64 = 5_000_000;
static SESSION: AtomicU32 = AtomicU32::new(0);
static SHOWN: AtomicU32 = AtomicU32::new(0);

// ------------------------------------------------------------ memory

struct Block {
    id: sys::SceUID,
    base: *mut u8,
    mapped: bool,
}
const NO_BLOCK: Block = Block { id: -1, base: null_mut(), mapped: false };

impl Block {
    unsafe fn free(self) {
        if self.mapped {
            gxm::sceGxmUnmapMemory(self.base.cast());
        }
        if self.id >= 0 {
            sys::free_block(self.id);
        }
    }
}

/// Main memory Adrenaline must still have after ours is taken: savestates,
/// its menu and movies take some later.
const LEAVE_USER_KIB: i32 = 4 * 1024;

/// A block mapped for the GPU, physically contiguous memory first: it is a pool of its own.
unsafe fn gpu_block(name: &'static [u8], bytes: u32) -> Block {
    let rw = gxm::MEMORY_ATTRIB_READ | gxm::MEMORY_ATTRIB_WRITE;
    for (block_type, unit) in [
        (sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, 1024 * 1024),
        (sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4096),
    ] {
        let bytes = bytes.next_multiple_of(unit);
        let block = sys::alloc_block(name.as_ptr(), block_type, bytes, null_mut());
        if block < 0 {
            continue;
        }
        let mut base: *mut c_void = null_mut();
        sys::sceKernelGetMemBlockBase(block, &mut base);
        if !base.is_null() && gxm::sceGxmMapMemory(base, bytes, rw) >= 0 {
            return Block { id: block, base: base.cast(), mapped: true };
        }
        sys::free_block(block);
    }
    NO_BLOCK
}

/// The main picture's depth, `KZ_FAST`.
const FAST_BYTES: u32 = 960 * 544 * 4;
/// Video memory the PSP's movies need when they start.
const LEAVE_CDRAM_KIB: i32 = 2 * 1024;

/// Video memory for the depth, if enough is left after it.
unsafe fn fast_block() -> Block {
    let bytes = FAST_BYTES.next_multiple_of(256 * 1024);
    if free_cdram() < bytes as i32 / 1024 + LEAVE_CDRAM_KIB {
        return NO_BLOCK;
    }
    let block = sys::alloc_block(b"KzodgFast\0".as_ptr(), sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, bytes, null_mut());
    if block < 0 {
        return NO_BLOCK;
    }
    let mut base: *mut c_void = null_mut();
    sys::sceKernelGetMemBlockBase(block, &mut base);
    if !base.is_null() && gxm::sceGxmMapMemory(base, bytes, gxm::MEMORY_ATTRIB_READ | gxm::MEMORY_ATTRIB_WRITE) >= 0 {
        return Block { id: block, base: base.cast(), mapped: true };
    }
    sys::free_block(block);
    NO_BLOCK
}

fn free_cdram() -> i32 {
    // Safe: all zeroes is valid, and the size is set.
    unsafe {
        let mut info: sys::SceKernelFreeMemorySizeInfo = core::mem::zeroed();
        info.size = core::mem::size_of::<sys::SceKernelFreeMemorySizeInfo>() as i32;
        sys::sceKernelGetFreeMemorySize(&mut info);
        info.size_cdram / 1024
    }
}

unsafe fn plain_block(name: &'static [u8], bytes: u32) -> Block {
    let block = sys::alloc_block(name.as_ptr(), sys::SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes.next_multiple_of(4096), null_mut());
    let mut base: *mut c_void = null_mut();
    if block < 0 {
        return NO_BLOCK;
    }
    sys::sceKernelGetMemBlockBase(block, &mut base);
    Block { id: block, base: base.cast(), mapped: false }
}

fn free_memory() -> (i32, i32) {
    // Safe: all zeroes is valid, and the size is set.
    unsafe {
        let mut info: sys::SceKernelFreeMemorySizeInfo = core::mem::zeroed();
        info.size = core::mem::size_of::<sys::SceKernelFreeMemorySizeInfo>() as i32;
        sys::sceKernelGetFreeMemorySize(&mut info);
        (info.size_user / 1024, info.size_phycont / 1024)
    }
}

/// Once, by the capture thread, when a game runs and GXM is there (Adrenaline
/// has drawn: `display_hooks::context`).
unsafe fn open_memory() -> bool {
    let (mut surfaces, mut slots, mut cached) = (0, 0, 0);
    kz_live_bytes(&mut surfaces, &mut slots, &mut cached);
    let before = free_memory();
    let mapped = arenas::map_psp_ram_for_gpu() != 0;
    let (a, b, c) = if mapped {
        (gpu_block(b"KzodgSurfaces\0", surfaces), gpu_block(b"KzodgSlots\0", slots), plain_block(b"KzodgCached\0", cached))
    } else {
        (NO_BLOCK, NO_BLOCK, NO_BLOCK)
    };
    let cdram = free_cdram();
    let d = if mapped { fast_block() } else { NO_BLOCK };
    let memory = LiveMemory {
        ram: arenas::PSP_RAM_FOR_GPU.load(Ordering::Acquire),
        ram_bytes: arenas::PSP_RAM_FOR_GPU_BYTES.load(Ordering::Acquire),
        vram: sys::psp_to_vita(VRAM_COPY_PHYSICAL) as *mut u8,
        surfaces: a.base,
        slots: b.base,
        cached: c.base,
        notify: gxm::sceGxmGetNotificationRegion().add(NOTIFICATION_SLOT),
        vram_ready,
        fast: d.base,
    };
    let there = mapped && !memory.surfaces.is_null() && !memory.slots.is_null() && !memory.cached.is_null();
    let after = free_memory();
    let rc = match there {
        false => -1,
        true if after.0 < LEAVE_USER_KIB => -2,
        true => kz_live_open(&memory),
    };
    user_log::line(format_args!(
        "{}: KZODG memory: psp ram mapped {} ({} KiB), surfaces {} KiB, slots {} KiB, cached {} KiB, rc {:08x}; free user {} -> {} KiB, phycont {} -> {} KiB, cdram {} -> {} KiB, depth there {}",
        if rc >= 0 { "OK" } else { "ERROR" },
        mapped,
        memory.ram_bytes / 1024,
        if memory.surfaces.is_null() { 0 } else { surfaces / 1024 },
        if memory.slots.is_null() { 0 } else { slots / 1024 },
        if memory.cached.is_null() { 0 } else { cached / 1024 },
        rc,
        before.0,
        after.0,
        before.1,
        after.1,
        cdram,
        free_cdram(),
        !memory.fast.is_null()
    ));
    if rc == -1 || rc == -2 {
        // Nobody has used them yet.
        a.free();
        b.free();
        c.free();
        d.free();
    }
    rc >= 0
}

// ------------------------------------------------------------ the game's side

struct SharedRing(*const Ring);

impl SharedRing {
    fn set_handled(&self, count: u32) {
        // Safe: the ring's page is always mapped.
        unsafe { write_volatile(addr_of!((*self.0).header.vita_handled) as *mut u32, count) };
    }

    fn request_ge_state(&self) {
        // Safe: as above.
        unsafe {
            let answered = read_volatile(addr_of!((*self.0).header.state_answered));
            write_volatile(addr_of!((*self.0).header.vita_state_request) as *mut u32, answered.wrapping_add(1));
        }
    }

    fn set_sync_wanted(&self, wanted: bool) {
        let value = if wanted { event_ring::SYNC_WANTED } else { 0 };
        // Safe: as above.
        unsafe { write_volatile(addr_of!((*self.0).header.vita_sync_wanted) as *mut u32, value) };
    }
}

impl RingSource for SharedRing {
    fn header(&self) -> RingHeader {
        // Safe: as above.
        unsafe { read_volatile(addr_of!((*self.0).header)) }
    }

    fn event(&self, index: u32) -> RawEvent {
        // Safe: as above; the reader keeps `index` below the capacity.
        unsafe { read_volatile((addr_of!((*self.0).events) as *const RawEvent).add(index as usize)) }
    }
}

/// Whether the PSP plugin's copy holds the KiB at `address`; asks for it if
/// not. Called by `kz_live_enqueue` and the like, so on the capture thread,
/// which holds no reference to `VRAM` meanwhile.
unsafe extern "C" fn vram_ready(address: u32) -> i32 {
    VRAM.get().block_ready(address) as i32
}

/// Asks the PSP plugin for the parts of video memory the frames read (as
/// `ge_gxm::publish_vram_requests`).
unsafe fn request_vram(vram: &mut VramRequests) {
    let mut used = [0u32; 64];
    kz_live_vram(used.as_mut_ptr());
    let table = sys::psp_to_vita(VRAM_REQUESTS_ADDRESS) as *mut VramRequestTable;
    for (word, bits) in used.iter().enumerate() {
        let mut bits = *bits;
        while bits != 0 {
            let bit = bits.trailing_zeros();
            bits &= bits - 1;
            let _ = vram.block_ready(VRAM_START + (32 * word as u32 + bit) * 1024);
        }
    }
    let mut none = core::iter::empty::<VramRange>();
    let plan = vram.plan(Some(&mut none), read_volatile(addr_of!((*table).copied_generation)));
    let ranges = addr_of_mut!((*table).ranges) as *mut VramRange;
    let mut changed = read_volatile(addr_of!((*table).range_count)) != plan.count as u32;
    for (i, range) in plan.ranges().iter().enumerate() {
        changed |= read_volatile(ranges.add(i)) != *range;
    }
    if !changed {
        return;
    }
    write_volatile(addr_of_mut!((*table).range_count), 0);
    for (i, range) in plan.ranges().iter().enumerate() {
        write_volatile(ranges.add(i), *range);
    }
    let generation = read_volatile(addr_of!((*table).generation)).wrapping_add(1);
    write_volatile(addr_of_mut!((*table).generation), generation);
    write_volatile(addr_of_mut!((*table).range_count), plan.count as u32);
    crate::adrenaline::writeback(table.cast(), core::mem::size_of::<VramRequestTable>() as u32);
    vram.published(generation);
}

/// Asks the PSP plugin for the pictures the PSP draws beside the main one and
/// leaves in video memory, and tells the renderer which of them it has.
unsafe fn request_drawn(drawn: &mut DrawnBlocks) {
    let mut asked = [0u32; 64];
    kz_live_drawn(asked.as_mut_ptr());
    let table = sys::psp_to_vita(VRAM_REQUESTS_ADDRESS) as *mut VramRequestTable;
    if let Some((blocks, generation)) = drawn.flip(&asked, read_volatile(addr_of!((*table).drawn_copied))) {
        let placed = addr_of_mut!((*table).placed) as *mut u32;
        for (i, word) in blocks.iter().enumerate() {
            write_volatile(placed.add(i), *word);
        }
        write_volatile(addr_of_mut!((*table).drawn_generation), generation);
        crate::adrenaline::writeback(table.cast(), core::mem::size_of::<VramRequestTable>() as u32);
    }
    kz_live_ready(drawn.ready().as_ptr());
}

static DRAWN: SingleThreaded<DrawnBlocks> = SingleThreaded::new(DrawnBlocks::new());
static VRAM: SingleThreaded<VramRequests> = SingleThreaded::new(VramRequests::new());
static READER: SingleThreaded<RingReader> = SingleThreaded::new(RingReader::new());

unsafe extern "C" fn capture_thread(_args: u32, _argp: *mut c_void) -> i32 {
    user_log::line(format_args!("OK: KZODG ready, waiting for the PSP side (nativeres.prx) to start with a game"));
    let reader = READER.get();
    let ring = SharedRing(sys::psp_to_vita(event_ring::RING_ADDRESS) as *const Ring);
    let mut session = 0;
    let mut capturing = false;
    let (mut bad_lists, mut unsaved) = (0, 0);
    let mut tried = false;
    loop {
        kz_live_phase(1);
        let header = ring.header();
        if header.magic != event_ring::MAGIC || header.version != event_ring::VERSION {
            capturing = false;
            sys::sceKernelDelayThread(CAPTURE_IDLE_US);
            continue;
        }
        if !OPEN.load(Ordering::Acquire) {
            if !tried && !gxm::context().is_null() && crate::adrenaline::psp_game() {
                tried = true;
                OPEN.store(open_memory(), Ordering::Release);
            }
            if !OPEN.load(Ordering::Acquire) {
                sys::sceKernelDelayThread(10 * CAPTURE_POLL_US);
                continue;
            }
        }
        if !capturing || header.session != session {
            session = header.session;
            let title = crate::adrenaline::title_id();
            let length = title.iter().position(|&b| b == 0).unwrap_or(title.len());
            user_log::line(format_args!("OK: PSP side running, game {}", core::str::from_utf8(&title[..length]).unwrap_or("?")));
            reader.restart();
            kz_live_reset();
            VRAM.get().reset();
            DRAWN.get().reset();
            kz_live_ready([0u32; 64].as_ptr());
            ring.request_ge_state();
            SESSION.fetch_add(1, Ordering::Release);
            capturing = true;
        }
        let wanted = options::renderer_enabled() != 0 && !GAVE_UP.load(Ordering::Relaxed);
        ring.set_sync_wanted(wanted);
        let gone = reader.catch_up(header.write_count);
        LOST.fetch_add(gone, Ordering::Relaxed);
        let mut lost = gone > 0;
        loop {
            let event = match reader.next(&ring) {
                Next::Empty => break,
                Next::Lost(n) => {
                    LOST.fetch_add(n, Ordering::Relaxed);
                    lost = true;
                    continue;
                }
                Next::Event(event) => event,
            };
            let args = event.args;
            EVENTS[(event.event_type & 15) as usize].fetch_add(1, Ordering::Relaxed);
            match event.event_type {
                event_ring::EVENT_LIST_ENQUEUE => kz_live_enqueue(args[0], args[1], args[2] as i32, 0, args[3]),
                event_ring::EVENT_LIST_ENQUEUE_HEAD => kz_live_enqueue(args[0], args[1], args[2] as i32, 1, args[3]),
                event_ring::EVENT_GE_SAVE_CONTEXT if args[1] as i32 >= 0 => kz_live_save(args[0]),
                event_ring::EVENT_GE_RESTORE_CONTEXT if args[1] as i32 >= 0 => kz_live_restore(args[0]),
                event_ring::EVENT_STALL_UPDATE => kz_live_stall(args[0] as i32, args[1]),
                event_ring::EVENT_CALLED_LIST => kz_live_called(args[0], args[1..].as_ptr()),
                event_ring::EVENT_GE_STATE if args[2] == 0 && args[0] != 0 => {
                    let bytes = 4 * GE_STATE_WORDS as u32;
                    let source = platform::psp_memory(args[0], bytes);
                    if !source.is_null() {
                        let mut block = [0u32; GE_STATE_WORDS];
                        platform::psp_copy(block.as_mut_ptr().cast(), source, bytes);
                        kz_live_state(block.as_ptr());
                    }
                }
                event_ring::EVENT_FRAMEBUFFER_FLIP => {
                    kz_live_flip(args[0]);
                    request_vram(VRAM.get());
                    request_drawn(DRAWN.get());
                }
                _ => {}
            }
            ring.set_handled(reader.consumed());
            CONSUMED.store(reader.consumed(), Ordering::Relaxed);
        }
        kz_live_phase(1);
        let mut numbers = Numbers::default();
        kz_live_numbers(&mut numbers);
        if lost || numbers.bad_lists != bad_lists || numbers.unsaved != unsaved {
            // What the GE did meanwhile is unknown: its state is asked for again.
            (bad_lists, unsaved) = (numbers.bad_lists, numbers.unsaved);
            if lost {
                kz_live_reset();
            }
            ring.request_ge_state();
        }
        kz_live_phase(0);
        sys::sceKernelDelayThread(CAPTURE_POLL_US);
    }
}

const NUMBERS_FILE: &[u8] = b"ux0:data/nativeres/kzodg.txt\0";

/// Appends a line to the numbers' file. Report thread only.
unsafe fn append(text: core::fmt::Arguments) {
    let mut bytes = [0u8; 896];
    let mut line = TextBuffer::new(&mut bytes);
    let _ = line.write_fmt(text);
    let _ = line.write_str("\n");
    let length = line.len();
    let fd = sys::sceIoOpen(NUMBERS_FILE.as_ptr(), sys::SCE_O_WRONLY | sys::SCE_O_CREAT | SCE_O_APPEND, 0o777);
    if fd >= 0 {
        sys::sceIoWrite(fd, bytes.as_ptr().cast(), length as u32);
        sys::sceIoClose(fd);
    }
}

/// Events by type (the ring's numbers), lost ones, and where the reader is.
static EVENTS: [AtomicU32; 16] = [const { AtomicU32::new(0) }; 16];
static LOST: AtomicU32 = AtomicU32::new(0);
static CONSUMED: AtomicU32 = AtomicU32::new(0);

/// How the PSP plugin and we are connected: the ring's header as it is now,
/// the PSP plugin's hooks, and what has come.
unsafe fn append_link() {
    let h = SharedRing(sys::psp_to_vita(event_ring::RING_ADDRESS) as *const Ring).header();
    let hooks = read_volatile(sys::psp_to_vita(REPORT_ADDRESS) as *const HookReport);
    let e = |i: usize| EVENTS[i].load(Ordering::Relaxed);
    append(format_args!(
        "  link magic={:08x} v={} session={:08x} written={} handled={} read={} lost={} waits={} wait_us={} timeouts={} wanted={:x} asked={} answered={} | hooks={} found={:02x} direct={:02x} chained={:02x} entry={:x} before={:08x} readers={} | events {} {} {} {} {} {} {} {} {} {}",
        h.magic, h.version, h.session, h.write_count, h.vita_handled, CONSUMED.load(Ordering::Relaxed), LOST.load(Ordering::Relaxed),
        h.sync_waits, h.sync_wait_us, h.sync_timeouts, h.vita_sync_wanted, h.vita_state_request, h.state_answered,
        (hooks.magic == REPORT_MAGIC) as u32, hooks.found, hooks.direct, hooks.chained, hooks.last_entry, hooks.last_before, hooks.readers,
        e(0), e(1), e(2), e(3), e(4), e(5), e(6), e(7), e(8), e(9)
    ));
}

static CAPTURE_THREAD: AtomicI32 = AtomicI32::new(-1);
static REPORT_THREAD: AtomicI32 = AtomicI32::new(-1);
static DRAW_THREAD: AtomicI32 = AtomicI32::new(-1);

/// What our threads have run, then what each of the four cores has idled,
/// in microseconds since the start: wall times include waiting for a core.
/// capture, group, cull, draw, display, report | cores 0 to 3
fn clocks(n: &Numbers) -> [u64; 10] {
    let run = |thread: i32| if thread > 0 { crate::threads::run_us_of(thread) } else { 0 };
    let mut c = [
        run(CAPTURE_THREAD.load(Ordering::Relaxed)),
        run(n.group_thread),
        run(n.cull_thread),
        run(DRAW_THREAD.load(Ordering::Relaxed)),
        run(display_hooks::display_thread()),
        run(REPORT_THREAD.load(Ordering::Relaxed)),
        0, 0, 0, 0,
    ];
    // Safe: all zeroes is a valid SceKernelSystemInfo, and it is sized.
    let mut info: sys::SceKernelSystemInfo = unsafe { core::mem::zeroed() };
    info.size = core::mem::size_of::<sys::SceKernelSystemInfo>() as u32;
    if unsafe { sys::sceKernelGetSystemInfo(&mut info) } >= 0 {
        for (to, cpu) in c[6..].iter_mut().zip(&info.cpu_info) {
            *to = cpu.idle_clock;
        }
    }
    c
}

/// Seconds since the start, up to four and in order, at which a whole frame is
/// written to a file, for a fault only the Vita shows. No such file: never.
const DUMP_FILE: &[u8] = b"ux0:data/kzodg_dump/when.txt\0";
const DUMPS: [&[u8]; 4] = [
    b"ux0:data/kzodg_dump/frame0.bin\0", b"ux0:data/kzodg_dump/frame1.bin\0",
    b"ux0:data/kzodg_dump/frame2.bin\0", b"ux0:data/kzodg_dump/frame3.bin\0",
];

unsafe fn dump_times() -> [u32; 4] {
    let mut times = [0u32; 4];
    let fd = sys::sceIoOpen(DUMP_FILE.as_ptr(), sys::SCE_O_RDONLY, 0);
    if fd < 0 {
        return times;
    }
    let mut bytes = [0u8; 64];
    let read = sys::sceIoRead(fd, bytes.as_mut_ptr().cast(), 64).max(0) as usize;
    sys::sceIoClose(fd);
    let mut k = 0;
    for part in bytes[..read.min(64)].split(|b| !b.is_ascii_digit()).filter(|part| !part.is_empty()) {
        if k < 4 {
            times[k] = part.iter().fold(0u32, |sum, b| sum.wrapping_mul(10).wrapping_add((b - b'0') as u32));
            k += 1;
        }
    }
    times
}

/// Adrenaline asks for 166 MHz at its start; a game's start may take it back.
unsafe fn keep_xbar(mhz: i32) {
    if mhz < 166 {
        sys::scePowerSetGpuXbarClockFrequency(166);
    }
}

/// Every few seconds a line of numbers, written to the card by this thread
/// alone: nobody who draws or follows lists waits for the card. The first
/// lines come every 5 seconds, later ones every 30.
///
/// The fast build (feature `kzodg-fast`) writes no numbers and no frames, and
/// looks at nobody: only log.txt's new lines and the crossbar's clock are left.
unsafe extern "C" fn report_thread(_args: u32, _argp: *mut c_void) -> i32 {
    while cfg!(feature = "kzodg-fast") {
        sys::sceKernelDelayThread(5_000_000);
        if OPEN.load(Ordering::Acquire) {
            keep_xbar(sys::scePowerGetGpuXbarClockFrequency());
        }
        user_log::save();
    }
    let mut before = Numbers::default();
    let mut shown = 0;
    let mut lines = 0u32;
    let mut last_us = 0u64;
    let mut clocks_before = [0u64; 10];
    let times = dump_times();
    let mut dumped = 0;
    loop {
        let wait = if lines < 40 || (dumped < 4 && times[dumped] != 0) { 5_000_000 } else { 30_000_000 };
        let begun = sys::now_us();
        while sys::now_us().wrapping_sub(begun) < wait {
            // What the others are doing, about a thousand times a second.
            sys::sceKernelDelayThread(1000);
            kz_live_look();
        }
        if dumped < 4 && times[dumped] != 0 && OPEN.load(Ordering::Acquire) && sys::now_us() as u64 / 1_000_000 >= times[dumped] as u64 {
            append(format_args!("t={} dump {}", sys::now_us() / 1000, dumped));
            kz_live_dump(DUMPS[dumped].as_ptr());
            dumped += 1;
        }
        if OPEN.load(Ordering::Acquire) {
            let mut n = Numbers::default();
            kz_live_numbers(&mut n);
            let now = sys::now_us() as u64;
            let shown_now = SHOWN.load(Ordering::Relaxed);
            if last_us == 0 {
                append(format_args!("KZODG {} starts", user_log::VERSION));
            }
            {
                append(format_args!(
                    "t={} ms={} frames={} drawn={} shown={} dropped={} none={} full={} failed={} err={:08x} badlists={} words={} groups={} draws={} skipped={} missing={:04x} idx={} pool={} corn={} unif={} us_walk={} us_group={} us_cull={} us_issue={} us_age={} at={} pauses={}",
                    now / 1000,
                    if last_us == 0 { 0 } else { (now - last_us) / 1000 },
                    n.frames.wrapping_sub(before.frames),
                    n.drawn.wrapping_sub(before.drawn),
                    shown_now.wrapping_sub(shown),
                    n.dropped.wrapping_sub(before.dropped),
                    n.no_picture.wrapping_sub(before.no_picture),
                    n.overflowed, n.failed, n.last_error, n.bad_lists,
                    n.words, n.groups, n.draws, n.skipped, n.missing, n.indices, n.pool, n.corners, n.uniforms,
                    n.us_walk, n.us_group, n.us_cull, n.us_issue, n.us_age, n.alive,
                    PAUSES.load(Ordering::Relaxed)
                ));
                append(format_args!(
                    "  why no_vertices={} no_texture={} no_corners={} | kept={} sources={} lost={} full={} | saves={} restores={} unsaved={} | gathered={} forgot={} tex={:08x} size={:04x} format={:06x} bytes={} | passes={} texels={} mains={} deep={} us_gpu={} behind={} | plan={} scanned={} looked={} known={} near={} rewritten={} why={:?} | made={} bytes={} palettes={} read={} most={:08x} {:04x} {:08x} {}",
                    n.no_vertices, n.no_texture, n.no_corners, n.kept, n.sources, n.lost, n.full, n.saves, n.restores, n.unsaved,
                    n.gathered, n.forgot, n.tex[0], n.tex[1], n.tex[2], n.tex[3], n.passes, n.texels, n.mains, n.deep, n.us_gpu, n.behind,
                    n.us_plan, n.scanned, n.looked, n.known, n.near, n.rewritten, n.why,
                    n.made, n.made_bytes, n.palettes, n.read_bytes, n.most[0], n.most[1], n.most[2], n.most[3]
                ));
                let table = sys::psp_to_vita(VRAM_REQUESTS_ADDRESS) as *const VramRequestTable;
                append(format_args!(
                    "  psp's own effect pictures: kib={} asked={} copied={} us={}",
                    (0..64).map(|i| read_volatile((addr_of!((*table).placed) as *const u32).add(i)).count_ones()).sum::<u32>(),
                    read_volatile(addr_of!((*table).drawn_generation)),
                    read_volatile(addr_of!((*table).drawn_copied)),
                    read_volatile(addr_of!((*table).last_drawn_us))
                ));
                let c = clocks(&n);
                let ms = |i: usize| c[i].saturating_sub(clocks_before[i]) / 1000;
                append(format_args!(
                    "  cpu ms capture={} group={} cull={} draw={} display={} report={} | idle {} {} {} {}",
                    ms(0), ms(1), ms(2), ms(3), ms(4), ms(5), ms(6), ms(7), ms(8), ms(9)
                ));
                clocks_before = c;
                let mut seen = [[0u32; 10]; 4];
                kz_live_looked(&mut seen);
                append(format_args!("  phases capture {:?} group {:?} cull {:?} draw {:?}", seen[0], seen[1], seen[2], seen[3]));
                let mut bytes = [0u8; 400];
                let mut line = TextBuffer::new(&mut bytes);
                for k in 0..(n.scenes as usize).min(24) {
                    let _ = line.write_fmt(format_args!(" {}:{}", n.scene_is[k], n.scene_us[k]));
                }
                let length = line.len();
                let xbar = sys::scePowerGetGpuXbarClockFrequency();
                append(format_args!(
                    "  gpu scenes (pass:us){} | alphas={} | mhz cpu={} gpu={} bus={} xbar={}",
                    core::str::from_utf8(&bytes[..length]).unwrap_or(""), n.alphas,
                    sys::scePowerGetArmClockFrequency(), sys::scePowerGetGpuClockFrequency(), sys::scePowerGetBusClockFrequency(), xbar
                ));
                keep_xbar(xbar);
                lines += 1;
            }
            before = n;
            shown = shown_now;
            last_us = now;
        } else {
            append(format_args!("t={} not open yet", sys::now_us() / 1000));
        }
        append_link();
        user_log::save();
    }
}

fn start_thread(name: &'static [u8], entry: sys::ThreadEntry, priority: i32, stack: u32, id: &AtomicI32) -> bool {
    // Safe: plain system calls with valid arguments.
    unsafe {
        let thread = sys::sceKernelCreateThread(name.as_ptr(), entry, priority, stack, 0, 0, null_mut());
        sys::note_thread(thread);
        id.store(thread, Ordering::Relaxed);
        thread >= 0 && sys::sceKernelStartThread(thread, 0, null_mut()) >= 0
    }
}

pub(crate) fn start_capture() {
    start_thread(b"KzodgCapture\0", capture_thread, CAPTURE_PRIORITY, 0x10000, &CAPTURE_THREAD);
    start_thread(b"KzodgReport\0", report_thread, 0xB0, 0x4000, &REPORT_THREAD);
}

// ------------------------------------------------------------ the display's side

struct Drawing {
    patcher: *mut gxm::ShaderPatcher,
    context: *mut gxm::Context,
    rc: i32,
    pixels: *const c_void,
    number: u32,
}

static DRAWING: SingleThreaded<Drawing> =
    SingleThreaded::new(Drawing { patcher: null_mut(), context: null_mut(), rc: 0, pixels: null(), number: 0 });
static ASK: AtomicI32 = AtomicI32::new(-1);
static DONE: AtomicI32 = AtomicI32::new(-1);

/// Draws while the display thread waits for it (`call`): the GXM context has
/// one user at a time.
unsafe extern "C" fn draw_thread(_args: u32, _argp: *mut c_void) -> i32 {
    loop {
        if sys::sceKernelWaitSema(ASK.load(Ordering::Acquire), 1, null_mut()) < 0 {
            return 0;
        }
        let drawing = DRAWING.get();
        drawing.rc = if !drawing.patcher.is_null() {
            kz_live_draw_open(drawing.patcher)
        } else {
            kz_live_draw(drawing.context, &mut drawing.pixels, &mut drawing.number)
        };
        core::sync::atomic::fence(Ordering::Release);
        sys::sceKernelSignalSema(DONE.load(Ordering::Acquire), 1);
    }
}

struct Display {
    /// 0: not tried, 1: it draws, 2: no.
    state: u32,
    session: u32,
    errors: u32,
    paused_at: u64,
}
static DISPLAY: SingleThreaded<Display> = SingleThreaded::new(Display { state: 0, session: 0, errors: 0, paused_at: 0 });

unsafe fn call(patcher: *mut gxm::ShaderPatcher) -> i32 {
    let drawing = DRAWING.get();
    drawing.patcher = patcher;
    drawing.context = gxm::context();
    core::sync::atomic::fence(Ordering::Release);
    if sys::sceKernelSignalSema(ASK.load(Ordering::Acquire), 1) < 0 || sys::sceKernelWaitSema(DONE.load(Ordering::Acquire), 1, null_mut()) < 0 {
        return -100;
    }
    core::sync::atomic::fence(Ordering::Acquire);
    drawing.rc
}

unsafe fn open_drawing() -> bool {
    let patcher = basic_programs::patcher();
    if patcher.is_null() {
        user_log::line(format_args!("ERROR: KZODG: no shader patcher"));
        return false;
    }
    ASK.store(sys::sceKernelCreateSema(b"KzodgAsk\0".as_ptr(), 0, 0, 1, null_mut()), Ordering::Release);
    DONE.store(sys::sceKernelCreateSema(b"KzodgDone\0".as_ptr(), 0, 0, 1, null_mut()), Ordering::Release);
    if ASK.load(Ordering::Relaxed) < 0 || DONE.load(Ordering::Relaxed) < 0 || !start_thread(b"KzodgDraw\0", draw_thread, DRAW_PRIORITY, 0x20000, &DRAW_THREAD) {
        user_log::line(format_args!("ERROR: KZODG: no drawing thread"));
        return false;
    }
    let rc = call(patcher);
    user_log::line(format_args!("{}: KZODG draws, rc {:08x}", if rc == 0 { "OK" } else { "ERROR" }, rc));
    rc == 0
}

/// The game was quit. Display thread only.
pub(crate) fn leave_game() {
    targets::clear_ge_shown();
}

/// Display thread, before Adrenaline's scene: true if our picture is shown.
#[inline(never)]
pub(crate) fn render() -> bool {
    // Safe: display thread only.
    let display = unsafe { DISPLAY.get() };
    let session = SESSION.load(Ordering::Acquire);
    if session != display.session {
        display.session = session;
        targets::clear_ge_shown();
    }
    if GAVE_UP.load(Ordering::Relaxed) && sys::now_us() - display.paused_at > PAUSE_US {
        display.errors = 0;
        GAVE_UP.store(false, Ordering::Relaxed);
    }
    if options::renderer_enabled() == 0 || !OPEN.load(Ordering::Acquire) || GAVE_UP.load(Ordering::Relaxed) {
        targets::clear_ge_shown();
        return false;
    }
    if display.state == 0 {
        display.state = if unsafe { open_drawing() } { 1 } else { 2 };
    }
    if display.state != 1 {
        return false;
    }
    match unsafe { call(null_mut()) } {
        1 => {
            display.errors = 0;
            // Safe: the draw thread waits for the next call.
            let (pixels, number) = unsafe { (DRAWING.get().pixels, DRAWING.get().number) };
            let shown = unsafe { targets::targets().present_ge_surface(0, number, pixels, 960, 544, 960) };
            if shown {
                SHOWN.fetch_add(1, Ordering::Relaxed);
                frame_loop::RENDER_END_US.store(sys::now_us() as u32, Ordering::Relaxed);
            }
            shown
        }
        0 => targets::hold_ge_shown(),
        2 => {
            targets::clear_ge_shown();
            false
        }
        rc => {
            display.errors += 1;
            if display.errors == MOST_ERRORS {
                GAVE_UP.store(true, Ordering::Relaxed);
                display.paused_at = sys::now_us();
                if PAUSES.fetch_add(1, Ordering::Relaxed) == 0 {
                    user_log::line(format_args!("ERROR: KZODG pauses for 5 s after {} errors in a row, rc {:08x} (kzodg.txt counts the next ones)", MOST_ERRORS, rc));
                }
                targets::clear_ge_shown();
                return false;
            }
            targets::hold_ge_shown()
        }
    }
}
