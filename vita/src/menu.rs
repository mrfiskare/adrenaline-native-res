//! "NativeRes Options" in Adrenaline's own menu (Settings, right below
//! Graphics Filtering), added from outside as a plugin on stock Adrenaline
//! can: no C of ours in Adrenaline (2026-11-14).
//!
//! - The entry is a callback entry: chosen, it closes Adrenaline's menu
//!   (its own "Exit Adrenaline Menu" function, found in its Main tab) and
//!   opens ours (options_screen.rs), with the game kept paused. Where that
//!   function or the pause hand-over (display_hooks' sceCompatInterrupt
//!   hook) is missing, the entry is the older On/Off switch of the
//!   renderer ("NativeRes Renderer").
//! - Adrenaline's Settings entries (menu.c `settings_entries`, in its
//!   data) get our entry right below Graphics Filtering
//!   (nativeres_core::menu_layout). Their count is a constant of the tab
//!   table (`tab_entries`, which ended up read-only with the code). With a
//!   blank line below the filter (Adrenaline built from master) the switch
//!   goes in place: the entries after it move one down and the blank line
//!   before "Memory Stick Location" goes. Without one (the v8.0.2 release,
//!   issue #1) the entries are copied into `GROWN`, one longer, and
//!   every Settings tab is pointed there (newer builds have two tables). Adrenaline's own code only uses entry 0
//!   by index (and by name, so `sync` mirrors it into the copy), which
//!   stays. The switch is a byte of Adrenaline's saved settings
//!   (`nativeres_renderer_off`, padding; 0 = on), so Adrenaline saves it
//!   with the rest.
//! - Graphics Filtering stays the user's choice: its entry edits
//!   `USER_FILTER` instead. With the renderer on in a PSP game, the filter
//!   Adrenaline's display loop reads is made one that draws with the GPU
//!   (Original and the direct sharp scale draw nothing we could draw into:
//!   Bilinear instead), only in memory; the settings file always gets the
//!   user's choice (`config_write`, from io_hooks.rs' sceIoWrite hook).
//! - Where the entry can't be added, the filter is kept all the same
//!   (`keep_without_entry`), but the user's own is put back whenever
//!   Adrenaline's menu may be open: there it edits the loop's setting
//!   (nativeres_core::filter_keeper).

use core::ffi::c_void;
use core::ptr::{read_volatile, write_volatile};
use core::sync::atomic::{AtomicBool, AtomicU8, AtomicUsize, Ordering::{Acquire, Relaxed, Release}};

use nativeres_core::display_loop::SonyHandBack;
use nativeres_core::filter_keeper::{self, Situation};
use nativeres_core::menu_layout::{self, Layout, Line, Name};
use nativeres_core::span;

use crate::adrenaline::{self, CONFIG_BYTES, GRAPHICS_FILTERING_OFFSET, NO_SMOOTH_GRAPHICS_OFFSET, RENDERER_OFF_OFFSET};
use crate::{display_hooks, options_screen, render_log, sys, SingleThreaded};

/// menu.h `MenuEntry`: the words every build has. Newer ones have two more
/// after them (`Entries::bytes`, menu_layout), 0 in all entries seen.
#[repr(C)]
#[derive(Clone, Copy)]
struct MenuEntry {
    name: *const u8,
    kind: i32,
    color: u32,
    callback: usize,
    value: *mut u8,
    options: *const Text,
    n_options: i32,
}

const _: () = assert!(core::mem::size_of::<MenuEntry>() == 28);

/// `MENU_ENTRY_TYPE_OPTION`: `value` indexes `options`.
const MENU_ENTRY_TYPE_OPTION: i32 = 1;

/// A NUL-terminated string in our module (for the menu's tables).
#[repr(transparent)]
struct Text(*const u8);
// Safe: points at a constant string.
unsafe impl Sync for Text {}

static RENDERER_NAME: Text = Text(b"NativeRes Renderer\0".as_ptr());
/// 0 = On (`nativeres_renderer_off` 0), 1 = Off.
static RENDERER_OPTIONS: [Text; 2] = [Text(b"On\0".as_ptr()), Text(b"Off\0".as_ptr())];
static OPTIONS_NAME: Text = Text(b"NativeRes Options\0".as_ptr());

/// `MENU_ENTRY_TYPE_CALLBACK`: Enter calls `callback` (drawn centred, in
/// `color`).
const MENU_ENTRY_TYPE_CALLBACK: i32 = 3;
/// menu.h WHITE.
const WHITE: u32 = 0xFFFF_FFFF;

/// Adrenaline's `ExitAdrenalineMenu` (the callback of Main > "Exit
/// Adrenaline Menu"), 0 until found.
static EXIT_MENU: AtomicUsize = AtomicUsize::new(0);

/// Our entry's callback: Adrenaline's display thread, inside its menu's
/// button handling.
unsafe extern "C" fn options_entry() -> i32 {
    options_screen::open_from_settings();
    0
}

/// Closes Adrenaline's menu as its own "Exit Adrenaline Menu" does (saves
/// its settings if changed, resumes the game, hands the screen back).
/// False if the function wasn't found.
pub fn exit_adrenaline_menu() -> bool {
    let exit = EXIT_MENU.load(Relaxed);
    if exit == 0 {
        return false;
    }
    // Safe: Adrenaline's own menu callback (`int (*)()`), called from its
    // display thread as its menu does.
    unsafe { core::mem::transmute::<usize, unsafe extern "C" fn() -> i32>(exit)() };
    true
}

/// More Settings entries than this: not Adrenaline's table.
const MAX_ENTRIES: usize = 48;
/// `MENU_ENTRY_TYPE_TEXT`: a line of text; with an empty name a blank line
/// the cursor skips.
const MENU_ENTRY_TYPE_TEXT: i32 = 0;

/// Graphics Filtering as the user chose it (the menu's entry edits this
/// byte once ours).
static USER_FILTER: AtomicU8 = AtomicU8::new(0);
/// The filter we last put into Adrenaline's settings (NONE: nothing yet):
/// a different value there means someone else set it (Reset Adrenaline
/// Settings, `set_user_filter`), which becomes the user's choice.
static LAST_SET: AtomicU8 = AtomicU8::new(NONE);
const NONE: u8 = 0xFF;

/// AdrenalineUser's code and data: (start, end) of each.
fn module_ranges() -> Option<[(usize, usize); 2]> {
    let (text, text_bytes) = adrenaline::module_segment(b"AdrenalineUser\0", 0)?;
    let (data, data_bytes) = adrenaline::module_segment(b"AdrenalineUser\0", 1)?;
    Some([(text, text + text_bytes), (data, data + data_bytes)])
}

/// True if `address` points at the NUL-terminated `text` inside the module.
fn is_text(ranges: &[(usize, usize); 2], address: usize, text: &[u8]) -> bool {
    // Words are any numbers: a range check that can't wrap (a word
    // 0xFFFFFFFF crashed us, 2026-11-14).
    if !ranges.iter().any(|&(start, end)| span::inside(address as u32, text.len() as u32, start as u32, end as u32)) {
        return false;
    }
    // Safe: inside one of the module's mapped segments.
    text.iter().enumerate().all(|(index, &byte)| unsafe { read_volatile((address + index) as *const u8) } == byte)
}

/// Menu entries in Adrenaline's data (or our copy of them): `count`
/// entries, `bytes` apart.
#[derive(Clone, Copy)]
struct Entries {
    first: *mut u8,
    count: usize,
    bytes: usize,
}

impl Entries {
    /// The `count` entries at `address` if they lie in `ranges`' data
    /// segment and one is Graphics Filtering.
    fn settings(ranges: &[(usize, usize); 2], address: usize, count: usize) -> Option<Entries> {
        if count == 0 || count > MAX_ENTRIES || address % 4 != 0 {
            return None;
        }
        let bytes = menu_layout::entry_bytes(count, |offset| {
            let Some(name) = data_word(ranges, address.wrapping_add(offset)) else { return Name::Outside };
            if is_text(ranges, name, b"Graphics Filtering\0") {
                Name::Filter
            } else if ranges.iter().any(|&(start, end)| span::inside(name as u32, 1, start as u32, end as u32)) {
                Name::Other
            } else {
                Name::Outside
            }
        })?;
        span::inside(address as u32, (count * bytes) as u32, ranges[1].0 as u32, ranges[1].1 as u32)
            .then_some(Entries { first: address as *mut u8, count, bytes })
    }

    /// Entry `index`; in range up to `count`.
    fn at(&self, index: usize) -> *mut MenuEntry {
        self.first.wrapping_add(index * self.bytes).cast()
    }

    /// Copies entry `from` whole over `into`'s entry `to` (same size).
    ///
    /// # Safety
    /// Both must be in range, and nobody may read `to` meanwhile.
    unsafe fn copy(&self, from: usize, into: &Entries, to: usize) {
        for word in 0..self.bytes / 4 {
            write_volatile(into.at(to).cast::<u32>().add(word), read_volatile(self.at(from).cast::<u32>().add(word)));
        }
    }

    /// Writes our entry at `index`, the newer builds' extra words 0.
    ///
    /// # Safety
    /// As `copy`.
    unsafe fn put(&self, index: usize, entry: MenuEntry) {
        write_volatile(self.at(index), entry);
        for word in core::mem::size_of::<MenuEntry>() / 4..self.bytes / 4 {
            write_volatile(self.at(index).cast::<u32>().add(word), 0);
        }
    }
}

/// The word at `address`, if inside the data segment.
fn data_word(ranges: &[(usize, usize); 2], address: usize) -> Option<usize> {
    let (data, data_end) = ranges[1];
    // Safe: inside AdrenalineUser's mapped data.
    span::inside(address as u32, 4, data as u32, data_end as u32).then(|| unsafe { read_volatile(address as *const u32) } as usize)
}

/// Tab tables showing the Settings: one, or two in newer builds (the second
/// has a "Booter" tab too). More than these: not patched.
const MAX_TABS: usize = 4;

/// Adrenaline's Settings tab: its entries (in its data, writable), and where
/// each tab table's `entries` word for them is (`n_entries` follows it):
/// segment index and offset in it. `exit_menu`: the callback of Main > "Exit
/// Adrenaline Menu" (0 if not found).
struct SettingsTab {
    entries: Entries,
    tabs: [(usize, u32); MAX_TABS],
    tab_count: usize,
    exit_menu: usize,
}

/// The callback of "Exit Adrenaline Menu" among the Main tab's entries
/// (`address`, `count` words from the tab table; `bytes` apart, as the
/// Settings'), 0 if not there.
fn find_exit_menu(ranges: &[(usize, usize); 2], address: usize, count: usize, bytes: usize) -> usize {
    let (data, data_end) = ranges[1];
    let (text, text_end) = ranges[0];
    if count == 0 || count > MAX_ENTRIES || !span::inside(address as u32, (count * bytes) as u32, data as u32, data_end as u32) {
        return 0;
    }
    let entries = Entries { first: address as *mut u8, count, bytes };
    for index in 0..count {
        // Safe: inside the data segment (checked above).
        let entry = unsafe { read_volatile(entries.at(index)) };
        let callback = entry.callback & !1;
        if entry.kind == MENU_ENTRY_TYPE_CALLBACK
            && is_text(ranges, entry.name as usize, b"Exit Adrenaline Menu\0")
            && span::inside(callback as u32, 4, text as u32, text_end as u32)
        {
            return entry.callback;
        }
    }
    0
}

/// Adrenaline's Settings tab, from every `TabEntry` (name, entries,
/// n_entries, moveable) named "Settings", in either segment (a compiler may
/// put the tab tables, never written, with the constants in the code
/// segment). None unless its entries hold "Graphics Filtering".
fn find_settings_entries(ranges: &[(usize, usize); 2]) -> Option<SettingsTab> {
    let mut found: Option<SettingsTab> = None;
    for (segment, &(start, end)) in ranges.iter().enumerate() {
        let words = (end - start) / 4;
        // Safe: words inside the segment.
        let word = |index: usize| unsafe { read_volatile((start as *const u32).add(index)) } as usize;
        for index in 0..words.saturating_sub(4) {
            if !is_text(ranges, word(index), b"Settings\0") {
                continue;
            }
            let Some(entries) = Entries::settings(ranges, word(index + 1), word(index + 2)) else { continue };
            let tab = found.get_or_insert(SettingsTab { entries, tabs: [(0, 0); MAX_TABS], tab_count: 0, exit_menu: 0 });
            if tab.entries.first != entries.first || tab.entries.count != entries.count || tab.tab_count == MAX_TABS {
                continue;
            }
            tab.tabs[tab.tab_count] = (segment, ((index + 1) * 4) as u32);
            tab.tab_count += 1;
            // The Main tab is the table's first, a few before Settings.
            for main in (1..=4).filter_map(|tabs| index.checked_sub(tabs * 4)) {
                if tab.exit_menu == 0 && is_text(ranges, word(main), b"Main\0") {
                    tab.exit_menu = find_exit_menu(ranges, word(main + 1), word(main + 2), entries.bytes);
                }
            }
        }
    }
    found
}

/// Words of the largest entry.
const MAX_ENTRY_WORDS: usize = menu_layout::ENTRY_BYTES[1] / 4;
/// Our copy of the Settings entries, one longer, when Adrenaline's have no
/// blank line to give up (`Layout::Grown`): the Settings tabs point here.
static mut GROWN: [u32; (MAX_ENTRIES + 1) * MAX_ENTRY_WORDS] = [0; (MAX_ENTRIES + 1) * MAX_ENTRY_WORDS];
/// Adrenaline's own Settings entries while a tab points at `GROWN` (0:
/// in place), how many and how large: Adrenaline still writes them by name
/// (the CFW entry's `n_options` at every menu open), `sync` mirrors that.
static ORIGINAL: AtomicUsize = AtomicUsize::new(0);
static ORIGINAL_COUNT: AtomicUsize = AtomicUsize::new(0);
static ORIGINAL_BYTES: AtomicUsize = AtomicUsize::new(0);
/// Where the switch is in `GROWN` (entries after it are one down).
static GROWN_SWITCH: AtomicUsize = AtomicUsize::new(0);

/// `GROWN`, for `count` of Adrenaline's entries, `bytes` each.
fn grown(count: usize, bytes: usize) -> Entries {
    Entries { first: core::ptr::addr_of_mut!(GROWN).cast(), count: count + 1, bytes }
}

/// Points the Settings tab at (`segment`, `offset`) to `entries`.
fn point_tab(ranges: &[(usize, usize); 2], (segment, offset): (usize, u32), entries: &Entries) -> bool {
    let words = [entries.first as u32, entries.count as u32];
    // Safe: the tab's two words, found by `find_settings_entries`; the menu
    // is closed at Adrenaline's start.
    unsafe {
        if segment == 1 {
            let tab = (ranges[1].0 + offset as usize) as *mut u32;
            write_volatile(tab, words[0]);
            write_volatile(tab.add(1), words[1]);
            return true;
        }
        // The code segment is read-only: taiHEN patches it.
        let Some(module) = adrenaline::module_id(b"AdrenalineUser\0") else { return false };
        let result = tai_inject_data(module, segment as i32, offset, words.as_ptr().cast(), 8);
        if result < 0 {
            render_log::line(format_args!("menu: Settings tab not patched ({:08x})\n", result));
        }
        result >= 0
    }
}

/// tai_offset_args_t (taihen.h).
#[repr(C)]
struct TaiOffsetArgs {
    size: u32,
    modid: sys::SceUID,
    segidx: i32,
    offset: u32,
    thumb: i32,
    source: *const c_void,
    source_size: u32,
}

extern "C" {
    fn taiInjectDataForUser(args: *const TaiOffsetArgs) -> sys::SceUID;
}

/// taihen.h's `taiInjectData` (a header function over this export).
unsafe fn tai_inject_data(modid: sys::SceUID, segment: i32, offset: u32, data: *const c_void, size: u32) -> sys::SceUID {
    let args = TaiOffsetArgs {
        size: core::mem::size_of::<TaiOffsetArgs>() as u32,
        modid,
        segidx: segment,
        offset,
        thumb: 0,
        source: data,
        source_size: size,
    };
    taiInjectDataForUser(&args)
}

/// What `install` looked for in vain.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum NotFound {
    /// AdrenalineUser's code and data.
    Module,
    /// Adrenaline's settings in its data (the filter can't be kept either).
    Settings,
    /// The Settings tab and its Graphics Filtering entry.
    Entries,
}

impl NotFound {
    /// For the user log.
    pub fn what(self) -> &'static str {
        match self {
            NotFound::Module => "Adrenaline's code and data",
            NotFound::Settings => "Adrenaline's settings",
            NotFound::Entries => "the Graphics Filtering entry",
        }
    }
}

/// Puts our switch into Adrenaline's Settings, right below Graphics
/// Filtering (`menu_layout::plan`): in place over a blank line, or in
/// `GROWN` with the Settings tab pointed there. An error if the entries
/// weren't found (tried again later); Ok(false) if they can't take it
/// (logged).
fn install() -> Result<bool, NotFound> {
    let ranges = module_ranges().ok_or(NotFound::Module)?;
    let config = adrenaline::config_address().ok_or(NotFound::Settings)?;
    let tab = find_settings_entries(&ranges).ok_or(NotFound::Entries)?;
    let entries = tab.entries;
    let count = entries.count;
    let mut lines = [Line::Other; MAX_ENTRIES];
    // Safe: Adrenaline's entries (found above), `count` long. The menu is
    // closed at Adrenaline's start, so nobody reads them meanwhile.
    unsafe {
        for (index, line) in lines[..count].iter_mut().enumerate() {
            let entry = read_volatile(entries.at(index));
            if is_text(&ranges, entry.name as usize, b"Graphics Filtering\0") {
                *line = Line::Filter;
            } else if entry.kind == MENU_ENTRY_TYPE_TEXT && is_text(&ranges, entry.name as usize, b"\0") {
                *line = Line::Blank;
            }
        }
        // Our own menu needs Adrenaline's menu exit and the pause hand-over;
        // without them, the renderer's On/Off switch as before.
        let options = tab.exit_menu != 0 && crate::display_hooks::pause_hand_over();
        EXIT_MENU.store(if options { tab.exit_menu } else { 0 }, Relaxed);
        let switch = if options {
            MenuEntry {
                name: OPTIONS_NAME.0,
                kind: MENU_ENTRY_TYPE_CALLBACK,
                color: WHITE,
                callback: options_entry as *const () as usize,
                value: core::ptr::null_mut(),
                options: core::ptr::null(),
                n_options: 0,
            }
        } else {
            MenuEntry {
                name: RENDERER_NAME.0,
                kind: MENU_ENTRY_TYPE_OPTION,
                color: 0,
                callback: 0,
                value: config.add(RENDERER_OFF_OFFSET),
                options: RENDERER_OPTIONS.as_ptr(),
                n_options: RENDERER_OPTIONS.len() as i32,
            }
        };
        let entry_name = if options { "NativeRes Options" } else { "NativeRes Renderer" };
        render_log::line(format_args!(
            "menu: exit function {:08x}, pause hand-over {}: \"{}\"\n",
            tab.exit_menu,
            crate::display_hooks::pause_hand_over() as i32,
            entry_name
        ));
        USER_FILTER.store(read_volatile(config.add(GRAPHICS_FILTERING_OFFSET)), Relaxed);
        match menu_layout::plan(&lines[..count]) {
            None => {
                render_log::line(format_args!("menu: no Graphics Filtering for \"{}\" ({} entries)\n", entry_name, count));
                return Ok(false);
            }
            Some(Layout::InPlace { filter, blank }) => {
                for index in (filter + 1..blank).rev() {
                    entries.copy(index, &entries, index + 1);
                }
                write_volatile(core::ptr::addr_of_mut!((*entries.at(filter)).value), USER_FILTER.as_ptr());
                entries.put(filter + 1, switch);
                render_log::line(format_args!(
                    "menu: \"{}\" at entry {} of {} (entries {:08x}, blank line {} gone), filter {}\n",
                    entry_name,
                    filter + 1,
                    count,
                    entries.first as usize,
                    blank,
                    USER_FILTER.load(Relaxed)
                ));
            }
            Some(Layout::Grown { filter }) => {
                let grown = grown(count, entries.bytes);
                for index in 0..count {
                    entries.copy(index, &grown, if index > filter { index + 1 } else { index });
                }
                write_volatile(core::ptr::addr_of_mut!((*grown.at(filter)).value), USER_FILTER.as_ptr());
                grown.put(filter + 1, switch);
                ORIGINAL_COUNT.store(count, Relaxed);
                ORIGINAL_BYTES.store(entries.bytes, Relaxed);
                GROWN_SWITCH.store(filter + 1, Relaxed);
                let tabs = &tab.tabs[..tab.tab_count];
                let patched = tabs.iter().filter(|&&place| point_tab(&ranges, place, &grown)).count();
                if patched > 0 {
                    ORIGINAL.store(entries.first as usize, Relaxed);
                }
                if patched < tabs.len() {
                    // A menu without our entry can come up: as if it had
                    // none (`keep_without_entry`).
                    return Ok(false);
                }
                render_log::line(format_args!(
                    "menu: \"{}\" at entry {} of {} (copy {:08x} of {:08x}, {} bytes each, {} tabs, first in segment {} +{:x}), filter {}\n",
                    entry_name,
                    filter + 1,
                    count + 1,
                    grown.first as usize,
                    entries.first as usize,
                    entries.bytes,
                    tabs.len(),
                    tabs[0].0,
                    tabs[0].1,
                    USER_FILTER.load(Relaxed)
                ));
            }
        }
    }
    Ok(true)
}

/// Adrenaline's writes to its own Settings entries (the CFW entry's
/// `n_options`, at every menu open; the words after it in newer builds)
/// carried into `GROWN`.
fn mirror_original() {
    let first = ORIGINAL.load(Relaxed) as *mut u8;
    if first.is_null() {
        return;
    }
    let original = Entries { first, count: ORIGINAL_COUNT.load(Relaxed), bytes: ORIGINAL_BYTES.load(Relaxed) };
    let grown = grown(original.count, original.bytes);
    let switch = GROWN_SWITCH.load(Relaxed);
    for index in 0..original.count {
        let to = if index >= switch { index + 1 } else { index };
        for word in core::mem::offset_of!(MenuEntry, n_options) / 4..original.bytes / 4 {
            // Safe: Adrenaline's entries and our copy, both in range
            // (install).
            unsafe {
                write_volatile(grown.at(to).cast::<u32>().add(word), read_volatile(original.at(index).cast::<u32>().add(word)));
            }
        }
    }
}

/// What decides the filter now (nativeres_core::filter_keeper).
fn situation(config: *const u8) -> Situation {
    // Safe: Adrenaline's settings and its shared words (menu.c reads both
    // the same way, through CONVERT_ADDRESS).
    unsafe {
        Situation {
            renderer_on: read_volatile(config.add(RENDERER_OFF_OFFSET)) == 0,
            options_open: options_screen::is_open(),
            no_smooth: read_volatile(config.add(NO_SMOOTH_GRAPHICS_OFFSET)) != 0,
            not_psp_picture: adrenaline::pops_mode() || adrenaline::draw_native(),
            has_entry: INSTALLED.load(Relaxed),
            menu_paused: options_screen::adrenaline_menu_paused(),
            xmb_seen: adrenaline::xmb() && display_hooks::saw_xmb(),
        }
    }
}

/// Held by `sync` (the settings thread, the display thread and whoever
/// saves): two at once could take the filter we draw with for the user's.
static SYNCING: AtomicBool = AtomicBool::new(false);

/// Brings Adrenaline's Graphics Filtering in line with the user's choice
/// and our renderer (every 50 ms, when Adrenaline's menu opens or closes,
/// and before Adrenaline saves).
pub fn sync() {
    if !KEEPING.load(Relaxed) {
        return;
    }
    let Some(config) = adrenaline::config_address() else { return };
    while SYNCING.compare_exchange_weak(false, true, Acquire, Relaxed).is_err() {
        // Safe: just sleeps (the holder may have a lower priority).
        unsafe { sys::sceKernelDelayThread(10) };
    }
    mirror_original();
    // Safe: Adrenaline's settings, bytes; races with the menu thread only
    // delay a change to the next sync.
    unsafe {
        let current = read_volatile(config.add(GRAPHICS_FILTERING_OFFSET));
        let last_set = Some(LAST_SET.load(Relaxed)).filter(|&filter| filter != NONE);
        let user = filter_keeper::user_choice(USER_FILTER.load(Relaxed), current, last_set);
        if last_set != Some(current) {
            USER_FILTER.store(user, Relaxed);
        }
        let wanted = filter_keeper::drawn_filter(user, situation(config));
        if wanted != current {
            write_volatile(config.add(GRAPHICS_FILTERING_OFFSET), wanted);
        }
        LAST_SET.store(wanted, Relaxed);
    }
    SYNCING.store(false, Release);
}

/// Our settings thread's `SonyHandBack` (display_loop.rs).
static HAND_BACK: SingleThreaded<SonyHandBack> = SingleThreaded::new(SonyHandBack::new());

/// With Original, puts Sony's picture back on the display once vita2d's
/// last buffer has gone there (nativeres_core::display_loop::SonyHandBack:
/// after SELECT the screen kept our last picture, 2026-11-23). Our settings
/// thread only, after each `sync`.
pub fn hand_back_display() {
    if !KEEPING.load(Relaxed) {
        return;
    }
    let Some(config) = adrenaline::config_address() else { return };
    // Safe: Adrenaline's settings and shared words, read as in `drawn_filter`.
    let (drawn, pops, native) = unsafe {
        (
            read_volatile(config.add(GRAPHICS_FILTERING_OFFSET)),
            read_volatile(sys::psp_to_vita(adrenaline::POPS_MODE_ADDRESS) as *const i32) != 0,
            read_volatile(sys::psp_to_vita(adrenaline::DRAW_NATIVE_ADDRESS) as *const u32) != 0,
        )
    };
    let original = drawn == 0 && !pops && !native;
    // Safe: only the settings thread uses HAND_BACK.
    if unsafe { HAND_BACK.get() }.poll(display_hooks::loop_flips(), original) {
        let result = display_hooks::show_sony_picture();
        render_log::line(format_args!("menu: Original: Sony's picture on the display again ({:x})\n", result));
    }
}

/// Graphics Filtering as the user chose it.
pub fn user_filter() -> u8 {
    USER_FILTER.load(Relaxed)
}

/// Sets the user's Graphics Filtering (not saved).
pub fn set_user_filter(filter: u8) {
    if let Some(config) = adrenaline::config_address() {
        // Safe: a byte of Adrenaline's settings; `sync` takes it as the
        // user's choice.
        unsafe { write_volatile(config.add(GRAPHICS_FILTERING_OFFSET), filter) };
        LAST_SET.store(NONE, Relaxed);
        sync();
    }
}

/// Set once the menu is ours (`try_install`): its Graphics Filtering edits
/// `USER_FILTER`.
static INSTALLED: AtomicBool = AtomicBool::new(false);
/// We keep the filter (`sync`), with our entry or without: `USER_FILTER`
/// holds the user's choice.
static KEEPING: AtomicBool = AtomicBool::new(false);

/// AdrenalineUser's sceIoWrite (io_hooks.rs): when it writes its settings
/// (`config` itself, 36 bytes), the copy to write instead, with the user's
/// Graphics Filtering rather than the one we draw with.
pub fn config_write(data: *const c_void, size: u32) -> Option<[u8; CONFIG_BYTES]> {
    if size as usize != CONFIG_BYTES || !KEEPING.load(Relaxed) {
        return None;
    }
    let config = adrenaline::config_address()?;
    if data != config as *const c_void {
        return None;
    }
    settings_for_file()
}

/// Adrenaline's settings as its file should hold them: with the Graphics
/// Filtering chosen in its menu, not the one we draw with.
pub fn settings_for_file() -> Option<[u8; CONFIG_BYTES]> {
    let config = adrenaline::config_address()?;
    sync();
    let mut copy = [0u8; CONFIG_BYTES];
    // Safe: Adrenaline's settings, CONFIG_BYTES long.
    unsafe { core::ptr::copy_nonoverlapping(config, copy.as_mut_ptr(), CONFIG_BYTES) };
    if KEEPING.load(Relaxed) {
        copy[GRAPHICS_FILTERING_OFFSET] = USER_FILTER.load(Relaxed);
    }
    Some(copy)
}

/// Whether the switch is in Adrenaline's Settings.
pub fn installed() -> bool {
    INSTALLED.load(Relaxed)
}

/// Whether Sony's picture is drawn by a filter the user didn't choose, over
/// Original: it must look like Original then.
pub fn stands_in_for_original() -> bool {
    KEEPING.load(Relaxed) && user_filter() == filter_keeper::ORIGINAL
}

/// Keeps the filter without our entry: `install` found no place for it.
/// Not without the pause hand-over, which is how we know that Adrenaline's
/// menu is open. False then.
pub fn keep_without_entry() -> bool {
    if !display_hooks::pause_hand_over() {
        return false;
    }
    KEEPING.store(true, Relaxed);
    sync();
    true
}

/// Our settings thread: adds the switch to the menu and keeps the filter
/// in line (`sync`). Whether the entry is in; an error: not found (yet).
pub fn try_install() -> Result<bool, NotFound> {
    let installed = install()?;
    if installed {
        INSTALLED.store(true, Relaxed);
        KEEPING.store(true, Relaxed);
        sync();
    }
    Ok(installed)
}
