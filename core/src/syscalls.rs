//! Hooking a PSP system call that Adrenaline has hooked before us.
//!
//! systemctrl's `sctrlHENPatchSyscall` finds a system call by the address
//! of its kernel function. Since Adrenaline's commit b5b0252 (ge_bridge.c)
//! the entries of sceGe_user and of sceDisplaySetFrameBuf hold functions of
//! its own, so that search finds nothing. The place in the table is known
//! all the same: the kernel gives a user library's functions consecutive
//! entries, in the order of the library's export table. The functions
//! nobody has hooked show where the library starts.

/// Entries of the kernel's system call table that are looked at (as many as
/// systemctrl's).
pub const TABLE_ENTRIES: u32 = 0x1000;
/// So many of the library's functions must stand at their places.
pub const LEAST_MATCHES: u32 = 2;

/// Cached and uncached addresses of the same function are the same.
const ADDRESS: u32 = 0x0FFF_FFFF;

/// The entry of a library's first function: the only start at which the
/// most of its `count` functions (`function(i)`: addresses in the export
/// table's order) are where they belong. None if fewer than
/// `LEAST_MATCHES` are, or if two starts are as good.
pub fn library_start(table: impl Fn(u32) -> u32, function: impl Fn(u32) -> u32, count: u32) -> Option<u32> {
    if count == 0 || count > TABLE_ENTRIES {
        return None;
    }
    let (mut best, mut most, mut again) = (0, 0, false);
    for start in 0..=TABLE_ENTRIES - count {
        let mut matches = 0;
        for i in 0..count {
            let address = function(i) & ADDRESS;
            matches += (address != 0 && table(start + i) & ADDRESS == address) as u32;
        }
        if matches > most {
            (best, most, again) = (start, matches, false);
        } else if matches == most {
            again = true;
        }
    }
    (most >= LEAST_MATCHES && !again).then_some(best)
}

/// Whether an entry holds what a hook may call next: code in the PSP's
/// kernel memory or the extra memory above it.
pub fn is_kernel_code(entry: u32) -> bool {
    entry & 3 == 0 && (0x8800_0000..0x8C00_0000).contains(&entry)
}

/// What the PSP plugin says about its hooks, for the Vita side's log: eight
/// words behind the request table (`psp_link`), in the same page.
pub const REPORT_ADDRESS: u32 = 0xABCD_FFE0;
pub const REPORT_MAGIC: u32 = u32::from_le_bytes(*b"HOOK");

/// Bit n is hook n, in the order of the plugin's `module_start`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct HookReport {
    pub magic: u32,
    /// The kernel's function was found.
    pub found: u32,
    /// Its entry was still the kernel's own.
    pub direct: u32,
    /// Someone else's hook was there; ours calls it.
    pub chained: u32,
    /// The entry of the last chained one, and what was in it.
    pub last_entry: u32,
    pub last_before: u32,
    /// Bit 0: sceGeGetCmd found, bit 1: sceGeGetMtx found.
    pub readers: u32,
    pub reserved: u32,
}

const _: () = assert!(core::mem::size_of::<HookReport>() == 32);
const _: () = assert!(
    crate::psp_link::VRAM_REQUESTS_ADDRESS as usize + core::mem::size_of::<crate::psp_link::VramRequestTable>() <= REPORT_ADDRESS as usize
);

#[cfg(test)]
mod tests {
    use super::*;

    fn functions(i: u32) -> u32 {
        0x8804_0000 + 0x40 * i
    }

    #[test]
    fn a_library_is_found_by_what_nobody_hooked() {
        // 18 functions from entry 700 on, 15 of them hooked.
        let table = |entry: u32| match entry {
            700..=717 if [3, 9, 16].contains(&(entry - 700)) => functions(entry - 700),
            700..=717 => 0x8812_0000 + 4 * entry,
            _ => 0x8801_0000 + 8 * entry,
        };
        assert_eq!(library_start(table, functions, 18), Some(700));
        // Uncached addresses are the same functions.
        assert_eq!(library_start(table, |i| functions(i) | 0x2000_0000, 18), Some(700));
    }

    #[test]
    fn one_match_or_two_places_are_not_enough() {
        let one = |entry: u32| if entry == 703 { functions(3) } else { 0 };
        assert_eq!(library_start(one, functions, 18), None);
        let twice = |entry: u32| match entry {
            100..=117 => functions(entry - 100),
            900..=917 => functions(entry - 900),
            _ => 0,
        };
        assert_eq!(library_start(twice, functions, 18), None);
        assert_eq!(library_start(|_| 0, functions, 18), None);
        assert_eq!(library_start(|_| 0, functions, 0), None);
    }

    #[test]
    fn the_last_entries_count_too() {
        let table = |entry: u32| if entry >= TABLE_ENTRIES - 18 { functions(entry - (TABLE_ENTRIES - 18)) } else { 0 };
        assert_eq!(library_start(table, functions, 18), Some(TABLE_ENTRIES - 18));
    }

    #[test]
    fn only_kernel_code_is_called() {
        assert!(is_kernel_code(0x8812_3450));
        assert!(!is_kernel_code(0x8812_3452));
        assert!(!is_kernel_code(0));
        assert!(!is_kernel_code(0x0880_4000));
    }
}
