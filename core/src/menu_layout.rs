//! Where "NativeRes Options" goes in Adrenaline's Settings entries
//! (renderer/vita/src/menu.rs reads the entries, this decides).
//!
//! The entry count is a constant of Adrenaline's tab table, so the switch
//! either takes the place of a blank line below Graphics Filtering (the
//! entries between move one down, the count stays: Adrenaline built from
//! master has blank lines there), or, without a blank line (the v8.0.2
//! release, issue #1), the entries are copied into a table one entry longer
//! and the Settings tab is pointed at the copy.
//!
//! An entry's first seven words are the same in every Adrenaline seen; a
//! newer build (module NID 76bfb476, 2026-12-22) has two more words after
//! them. `entry_bytes` tells which it is from the entries' names.

/// One Settings entry as far as the layout cares.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Line {
    /// "Graphics Filtering".
    Filter,
    /// A text line with an empty name (the cursor skips it).
    Blank,
    /// Anything else.
    Other,
}

/// Where the switch goes; it is always right below Graphics Filtering.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Layout {
    /// In Adrenaline's own entries: `filter + 1 ..= blank` move one down
    /// over the blank line at `blank`, the switch goes to `filter + 1`.
    InPlace { filter: usize, blank: usize },
    /// In a copy one entry longer: entries `..= filter` as they are, the
    /// switch at `filter + 1`, the rest one down.
    Grown { filter: usize },
}

/// The layout for `lines`, None without Graphics Filtering.
pub fn plan(lines: &[Line]) -> Option<Layout> {
    let filter = lines.iter().position(|&line| line == Line::Filter)?;
    Some(match lines[filter + 1..].iter().position(|&line| line == Line::Blank) {
        Some(offset) => Layout::InPlace { filter, blank: filter + 1 + offset },
        None => Layout::Grown { filter },
    })
}

/// The sizes of a menu entry (`MenuEntry`) in the Adrenaline builds seen.
pub const ENTRY_BYTES: [usize; 2] = [28, 36];

/// What an entry's first word points at.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Name {
    /// "Graphics Filtering".
    Filter,
    /// Something else inside Adrenaline's module.
    Other,
    /// Nothing in the module: not an entry's name.
    Outside,
}

/// The size of the `count` entries whose names `name_at` reads (byte offset
/// from the first entry): the one with which every entry has a name and one
/// is Graphics Filtering. None if these aren't Adrenaline's Settings.
pub fn entry_bytes(count: usize, name_at: impl Fn(usize) -> Name) -> Option<usize> {
    ENTRY_BYTES.into_iter().find(|bytes| {
        let names = || (0..count).map(|index| name_at(index * bytes));
        names().all(|name| name != Name::Outside) && names().any(|name| name == Name::Filter)
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use Line::{Blank as B, Filter as F, Other as O};

    /// Adrenaline v8.0.2 (release): no blank lines in Settings (issue #1:
    /// the switch was missing, Graphics Filtering skipped Original).
    #[test]
    fn release_8_0_2_grows_the_table() {
        let lines = [O, F, O, O, O, O, O, O, O, O, O, O, O];
        assert_eq!(plan(&lines), Some(Layout::Grown { filter: 1 }));
    }

    /// Adrenaline built from master: blank lines after the CFW line and
    /// before Memory Stick Location.
    #[test]
    fn master_takes_the_blank_line() {
        let lines = [O, B, F, O, O, O, O, O, O, B, O, O, O, O, O];
        assert_eq!(plan(&lines), Some(Layout::InPlace { filter: 2, blank: 9 }));
    }

    #[test]
    fn no_filter_no_layout() {
        assert_eq!(plan(&[O, B, O]), None);
    }

    /// Names in a table of `count` entries of `bytes`, Graphics Filtering
    /// at `filter`. An entry's value (word 4) and options (word 5) point
    /// into the module too, its kind, colour and count don't.
    fn name_in(bytes: usize, count: usize, filter: usize) -> impl Fn(usize) -> Name {
        move |offset| match (offset / bytes, offset % bytes) {
            (index, _) if index >= count => Name::Outside,
            (index, 0) if index == filter => Name::Filter,
            (_, 0 | 16 | 20) => Name::Other,
            _ => Name::Outside,
        }
    }

    #[test]
    fn the_names_tell_the_entry_size() {
        for bytes in ENTRY_BYTES {
            assert_eq!(entry_bytes(13, name_in(bytes, 13, 1)), Some(bytes));
        }
    }

    #[test]
    fn other_tables_are_not_the_settings() {
        assert_eq!(entry_bytes(13, name_in(32, 13, 1)), None, "an entry size never seen");
        assert_eq!(entry_bytes(5, name_in(28, 5, 9)), None, "no Graphics Filtering");
        assert_eq!(entry_bytes(0, |_| Name::Filter), None);
    }
}
