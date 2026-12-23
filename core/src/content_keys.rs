//! Keys for what a captured frame's memory holds, so that the renderer can
//! tell without looking at the bytes whether it has prepared them before.
//!
//! Nothing says which PSP RAM a game wrote since the last frame. But the
//! renderer needs no more than whether bytes are *equal* to earlier ones: a
//! key made from the bytes says that across frames and addresses (games that
//! alternate between two vertex buffers too), and nothing ever has to be
//! invalidated. PSP memory is looked at in the capture only, which never
//! changes once it is handed over.
//!
//! A page is hashed when it is first asked about; many draws then share it.
//! So a change elsewhere in a page counts as one for all of it.
//!
//! Different bytes with one key would show a wrong model without a sign of
//! it. So a key has 128 bits: with a million things kept and a million looked
//! up every second, one wrong hit is to be expected in some 10^19 years, if
//! the hash spreads as it should. It is XXH3's loop over long input
//! (github.com/Cyan4973/xxHash, doc/xxhash_spec.md) with constants of our own,
//! and not proof against bytes chosen to collide. Whoever reuses something by
//! its key should still compare the bytes themselves now and then, and say so
//! in the log if they ever differ.
//!
//! A key names bytes, not a place: it holds no pointer into the frame and
//! stays true when the frame is gone, and after a reset of the renderer.

use crate::ge_capture::{PageSnapshot, MAX_PAGES, PAGE_SIZE};

const STRIPE: usize = 64;
const LANES: usize = 8;
/// Stripes before the sums would need XXH3's scrambling.
const MAX_STRIPES: usize = 16;

const fn random_words<const N: usize>() -> [u64; N] {
    // SplitMix64.
    let mut words = [0; N];
    let mut state = 0x4765_4361_7074_7572u64;
    let mut at = 0;
    while at < N {
        state = state.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut word = state;
        word = (word ^ (word >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        word = (word ^ (word >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        words[at] = word ^ (word >> 31);
        at += 1;
    }
    words
}

/// What stripe `n`'s lanes are combined with starts at word `n`.
static SECRET: [u64; MAX_STRIPES + LANES] = random_words();
static MERGE: [u64; 3 * LANES] = random_words();

/// A name for some bytes: equal keys, equal bytes.
pub type Key = [u64; 2];
/// A page that isn't hashed yet. No key is this one.
const NO_KEY: Key = [0; 2];

#[repr(C, align(16))]
struct Sums([u64; LANES]);

#[cfg(not(target_arch = "arm"))]
fn add_stripes(sums: &mut Sums, bytes: &[u8]) {
    add_stripes_plainly(sums, bytes);
}

#[cfg_attr(target_arch = "arm", allow(dead_code))]
fn add_stripes_plainly(sums: &mut Sums, bytes: &[u8]) {
    for (stripe, bytes) in bytes.chunks_exact(STRIPE).enumerate() {
        for lane in 0..LANES {
            let word = u64::from_le_bytes(core::array::from_fn(|i| bytes[8 * lane + i]));
            let mixed = word ^ SECRET[stripe + lane];
            sums.0[lane ^ 1] = sums.0[lane ^ 1].wrapping_add(word);
            sums.0[lane] = sums.0[lane].wrapping_add((mixed & 0xFFFF_FFFF).wrapping_mul(mixed >> 32));
        }
    }
}

/// In assembly because LLVM turns `vmlal_u32` into eight products in the
/// integer registers here, four times the instructions.
#[cfg(target_arch = "arm")]
fn add_stripes(sums: &mut Sums, bytes: &[u8]) {
    let stripes = bytes.len() / STRIPE;
    assert!(stripes <= MAX_STRIPES);
    if stripes == 0 {
        return;
    }
    // Safe: loads are inside `bytes` and `SECRET` (a stripe's lanes from its
    // number on), stores inside `sums`; a prefetch may point anywhere.
    unsafe {
        core::arch::asm!(
            "vldmia {sums}, {{d16-d23}}",
            "2:",
            "pld [{from}, #192]",
            "pld [{from}, #224]",
            "vld1.8 {{d0-d3}}, [{from}]!",
            "vld1.8 {{d4-d7}}, [{from}]!",
            "vldmia {secret}, {{d24-d31}}",
            "add {secret}, {secret}, #8",
            "veor q12, q12, q0",
            "veor q13, q13, q1",
            "veor q14, q14, q2",
            "veor q15, q15, q3",
            // Each word is added to the other lane of its pair.
            "vswp d0, d1",
            "vswp d2, d3",
            "vswp d4, d5",
            "vswp d6, d7",
            "vadd.i64 q8, q8, q0",
            "vadd.i64 q9, q9, q1",
            "vadd.i64 q10, q10, q2",
            "vadd.i64 q11, q11, q3",
            // Low halves into the first register of a pair, high ones into
            // the second: their product.
            "vtrn.32 d24, d25",
            "vtrn.32 d26, d27",
            "vtrn.32 d28, d29",
            "vtrn.32 d30, d31",
            "vmlal.u32 q8, d24, d25",
            "vmlal.u32 q9, d26, d27",
            "vmlal.u32 q10, d28, d29",
            "vmlal.u32 q11, d30, d31",
            "subs {left}, {left}, #1",
            "bne 2b",
            "vstmia {sums}, {{d16-d23}}",
            sums = in(reg) sums.0.as_mut_ptr(),
            from = inout(reg) bytes.as_ptr() => _,
            secret = inout(reg) SECRET.as_ptr() => _,
            left = inout(reg) stripes => _,
            out("q0") _, out("q1") _, out("q2") _, out("q3") _,
            out("q8") _, out("q9") _, out("q10") _, out("q11") _,
            out("q12") _, out("q13") _, out("q14") _, out("q15") _,
            options(nostack),
        );
    }
}

/// The halves of the 128-bit product, combined.
fn folded_product(a: u64, b: u64) -> u64 {
    let (a_low, a_high, b_low, b_high) = (a & 0xFFFF_FFFF, a >> 32, b & 0xFFFF_FFFF, b >> 32);
    let low = a_low * b_low;
    let cross = (low >> 32) + (a_high * b_low & 0xFFFF_FFFF) + a_low * b_high;
    let high = (a_high * b_low >> 32) + (cross >> 32) + a_high * b_high;
    high ^ (cross << 32 | low & 0xFFFF_FFFF)
}

fn finished(word: u64, factor: u64) -> u64 {
    let word = (word ^ word >> 37).wrapping_mul(factor);
    word ^ word >> 32
}

const FACTORS: [u64; 2] = [0x1656_6791_9E37_79F9, 0x9FB2_1C65_1E98_DF25];

/// A key for `bytes`: whole stripes, at most a page.
pub fn hash(bytes: &[u8]) -> Key {
    assert!(bytes.len() % STRIPE == 0 && bytes.len() <= MAX_STRIPES * STRIPE);
    let mut sums = Sums(core::array::from_fn(|lane| MERGE[lane]));
    add_stripes(&mut sums, bytes);
    let key = core::array::from_fn(|half| {
        let secret = &MERGE[(1 + half) * LANES..];
        let mut whole = (bytes.len() as u64).wrapping_mul(FACTORS[1 - half]);
        for pair in 0..LANES / 2 {
            let [a, b] = [2 * pair, 2 * pair + 1].map(|lane| sums.0[lane] ^ secret[lane]);
            whole = whole.wrapping_add(folded_product(a, b));
        }
        finished(whole, FACTORS[half])
    });
    if key == NO_KEY { [1, 1] } else { key }
}

/// The keys of one frame's pages, as far as they were asked for. The
/// renderer's own: one of these serves all frames in turn.
pub struct ContentKeys {
    /// By the page's place in the snapshot; `NO_KEY`: not hashed yet.
    pages: [Key; MAX_PAGES],
    /// Places below this may be set.
    end: usize,
    hashed: u32,
}

impl Default for ContentKeys {
    fn default() -> Self {
        Self::new()
    }
}

impl ContentKeys {
    pub const fn new() -> Self {
        Self { pages: [NO_KEY; MAX_PAGES], end: 0, hashed: 0 }
    }

    /// Before the first question about another frame. Returns how many pages
    /// were hashed for the last one.
    pub fn start_frame(&mut self) -> u32 {
        self.pages[..self.end].fill(NO_KEY);
        self.end = 0;
        core::mem::take(&mut self.hashed)
    }

    pub fn of_page(&mut self, snapshot: &PageSnapshot, index: usize) -> Key {
        if self.pages[index] == NO_KEY {
            self.pages[index] = hash(snapshot.page(index));
            self.end = self.end.max(index + 1);
            self.hashed += 1;
        }
        self.pages[index]
    }

    /// A key for the `len` bytes at `phys` as they were in `version`: equal
    /// keys, equal bytes, and as many from the same place in a page on. None
    /// if the snapshot doesn't hold them all.
    pub fn of_range(&mut self, snapshot: &PageSnapshot, version: u32, phys: u32, len: u32) -> Option<Key> {
        let end = phys.checked_add(len).filter(|_| len != 0)?;
        let offset = phys % PAGE_SIZE as u32;
        let mut key = [(offset as u64) << 32 | len as u64; 2];
        for page in (phys - offset..end).step_by(PAGE_SIZE) {
            let of_page = self.of_page(snapshot, snapshot.index_in_version(page, version)?);
            key = core::array::from_fn(|half| finished(key[half] ^ of_page[half], FACTORS[half]));
        }
        Some(key)
    }
}

/// How much of a frame's memory is as in the frame before: a measurement for
/// the log, which hashes all that both used.
pub struct Repeats {
    pages: [u16; 8192],
    /// The same by `BLOCK` bytes, without textures.
    blocks: [u16; 16384],
}

const BLOCK: usize = 256;

/// KB used, and of these as in the frame before.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Repeated {
    pub textures: [u32; 2],
    pub others: [u32; 2],
}

impl Default for Repeats {
    fn default() -> Self {
        Self::new()
    }
}

impl Repeats {
    pub const fn new() -> Self {
        Self { pages: [0; 8192], blocks: [0; 16384] }
    }

    /// Notes what the frame holds.
    pub fn note(&mut self, snapshot: &PageSnapshot) {
        self.pages.fill(0);
        self.blocks.fill(0);
        for (index, is_texture) in snapshot.used_pages() {
            let page = snapshot.page(index);
            note(&mut self.pages, hash(page)[0]);
            if !is_texture {
                page.chunks_exact(BLOCK).for_each(|block| note(&mut self.blocks, hash(block)[0]));
            }
        }
    }

    /// Compares the frame with the one noted, by pages. What this takes is
    /// also what the keys of all these pages cost.
    pub fn compare(&self, snapshot: &PageSnapshot) -> Repeated {
        let mut repeated = Repeated::default();
        for (index, is_texture) in snapshot.used_pages() {
            let kind = if is_texture { &mut repeated.textures } else { &mut repeated.others };
            kind[0] += 1;
            kind[1] += is_noted(&self.pages, hash(snapshot.page(index))[0]) as u32;
        }
        repeated
    }

    /// KB of what isn't textures that are as in the frame noted, by blocks of
    /// 256 bytes.
    pub fn compare_blocks(&self, snapshot: &PageSnapshot) -> u32 {
        let others = snapshot.used_pages().filter(|&(_, is_texture)| !is_texture);
        let blocks = others.flat_map(|(index, _)| snapshot.page(index).chunks_exact(BLOCK));
        blocks.filter(|block| is_noted(&self.blocks, hash(block)[0])).count() as u32 * BLOCK as u32 / PAGE_SIZE as u32
    }
}

/// Two places a key may be at, and what it leaves there.
fn places(key: u64, len: usize) -> ([usize; 2], u16) {
    let first = key as usize & (len - 1);
    ([first, first ^ 1], (key >> 48) as u16 | 1)
}

fn note(table: &mut [u16], key: u64) {
    let (places, mark) = places(key, table.len());
    let place = places.into_iter().find(|&place| table[place] == 0 || table[place] == mark).unwrap_or(places[0]);
    table[place] = mark;
}

fn is_noted(table: &[u16], key: u64) -> bool {
    let (places, mark) = places(key, table.len());
    places.into_iter().any(|place| table[place] == mark)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;

    const AT: u32 = 0x0880_0000;

    fn page(seed: u32) -> [u8; PAGE_SIZE] {
        let mut state = seed.wrapping_mul(0x9E37_79B9) | 1;
        core::array::from_fn(|_| {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            state as u8
        })
    }

    fn snapshot() -> std::boxed::Box<PageSnapshot> {
        std::boxed::Box::new(PageSnapshot::new())
    }

    #[test]
    fn every_bit_of_a_page_counts() {
        for base in [[0; PAGE_SIZE], [0xFF; PAGE_SIZE], page(1)] {
            let mut keys = HashSet::from([hash(&base)]);
            for bit in 0..8 * PAGE_SIZE {
                let mut other = base;
                other[bit / 8] ^= 1 << (bit % 8);
                assert!(keys.insert(hash(&other)), "{bit}");
            }
        }
    }

    #[test]
    fn swapped_and_moved_bytes_count() {
        let base = page(7);
        let mut keys = HashSet::from([hash(&base)]);
        for step in [4, 8, 16, 64, 256] {
            for at in (0..PAGE_SIZE - step).step_by(step) {
                let mut other = base;
                other[at..at + 2 * step].rotate_left(step);
                assert!(keys.insert(hash(&other)), "{step} {at}");
            }
        }
        // One float in an otherwise empty page, anywhere.
        for at in (0..PAGE_SIZE).step_by(4) {
            for value in [1.0f32, -1.0, 0.5, 100.0] {
                let mut other = [0; PAGE_SIZE];
                other[at..at + 4].copy_from_slice(&value.to_le_bytes());
                assert!(keys.insert(hash(&other)), "{at} {value}");
            }
        }
    }

    #[test]
    fn the_hash_is_the_same_on_every_machine() {
        assert_eq!([hash(&[]), hash(&page(3)), hash(&page(3)[..256])], EXPECTED);
        let (mut one, mut other) = (Sums([5; LANES]), Sums([5; LANES]));
        add_stripes(&mut one, &page(9));
        add_stripes_plainly(&mut other, &page(9));
        assert_eq!(one.0, other.0);
    }
    // As the plain loop on a PC gives them; the other machine is the Vita.
    const EXPECTED: [Key; 3] = [
        [8240566093617125370, 7107852166388015623],
        [10328614972221063855, 6650084469658409444],
        [16348339801429586782, 13290555369169015224],
    ];

    #[test]
    fn products_are_folded_as_128_bits() {
        for (a, b) in [(u64::MAX, u64::MAX), (0, 9), (0x1234_5678_9ABC_DEF0, 0xFEDC_BA98_7654_3210), (1 << 63, 3)] {
            let whole = a as u128 * b as u128;
            assert_eq!(folded_product(a, b), whole as u64 ^ (whole >> 64) as u64);
        }
    }

    #[test]
    fn a_range_has_the_key_of_its_bytes_wherever_and_whenever() {
        let (mut one, mut other, mut keys) = (snapshot(), snapshot(), ContentKeys::new());
        for (at, seed) in [(0, 1), (0x400, 2), (0x800, 3)] {
            one.insert_page(AT + at, &page(seed));
            // Elsewhere, in another order.
            other.insert_page(AT + 0x1_0000 - at, &page(9));
            other.insert_page(AT + 0x8_0000 + at, &page(seed));
        }
        let first = keys.of_range(&one, 0, AT + 0x3F0, 0x500);
        assert!(first.is_some());
        assert_eq!(keys.of_range(&one, 0, AT + 0x3F0, 0x500), first);
        assert_ne!(keys.of_range(&one, 0, AT + 0x3F0, 0x504), first);
        assert_ne!(keys.of_range(&one, 0, AT + 0x3F4, 0x500), first);
        assert_eq!(keys.of_range(&one, 0, AT, 0), None);
        assert_eq!(keys.of_range(&one, 0, AT + 0x800, 0x401), None);
        assert_eq!(keys.of_range(&one, 0, u32::MAX, 2), None);
        assert_eq!(keys.start_frame(), 3);
        assert_eq!(keys.of_range(&other, 0, AT + 0x8_03F0, 0x500), first);
    }

    #[test]
    fn a_page_rewritten_within_the_frame_has_a_key_per_version() {
        let (mut frame, mut keys) = (snapshot(), ContentKeys::new());
        frame.insert_page(AT, &page(1));
        frame.insert_version(AT + 1, &page(2));
        frame.insert_version(AT + 2, &page(1));
        let [a, b, c] = [0, 1, 2].map(|version| keys.of_range(&frame, version, AT, 64));
        assert!(a.is_some() && b.is_some() && a != b && a == c);
    }

    #[test]
    fn repeats_are_counted_by_kind() {
        let (mut frame, mut repeats) = (snapshot(), std::boxed::Box::new(Repeats::new()));
        for seed in 0..100 {
            frame.insert_used_page(AT + seed * 0x400, &page(seed), seed < 40);
        }
        repeats.note(&frame);
        assert_eq!(repeats.compare(&frame), Repeated { textures: [40, 40], others: [60, 60] });
        assert_eq!(repeats.compare_blocks(&frame), 60);
        let mut next = snapshot();
        for seed in 0..100u32 {
            let mut page = page(seed);
            if seed % 2 == 1 {
                page[300] ^= 1;
            }
            // Where a page lies doesn't matter.
            next.insert_used_page(AT + 0x10_0000 + seed * 0x400, &page, seed < 40);
        }
        assert_eq!(repeats.compare(&next), Repeated { textures: [40, 20], others: [60, 30] });
        assert_eq!(repeats.compare_blocks(&next), 30 + 30 * 3 / 4);
    }

    /// Pages alike but for a few small numbers, as games have them: all four
    /// words of the keys must repeat no more often than random ones do.
    #[test]
    fn keys_of_similar_pages_are_spread_evenly() {
        const PAGES: u32 = 100_000;
        let mut words = [(); 4].map(|_| std::vec::Vec::new());
        for number in 0..PAGES {
            let mut page = [0; PAGE_SIZE];
            // Two small numbers in neighbouring words of 8 bytes, at places
            // that share a lane or a pair of them.
            let at = number as usize % 16 * 64 % (PAGE_SIZE - 16);
            page[at..at + 4].copy_from_slice(&(number / 256).to_le_bytes());
            page[at + 8..at + 12].copy_from_slice(&((number % 256) as f32).to_le_bytes());
            let [a, b] = hash(&page);
            for (words, word) in words.iter_mut().zip([a as u32, (a >> 32) as u32, b as u32, (b >> 32) as u32]) {
                words.push(word);
            }
        }
        for words in &mut words {
            words.sort_unstable();
            let repeated = words.windows(2).filter(|pair| pair[0] == pair[1]).count();
            // Random: 1.2 on average.
            assert!(repeated <= 8, "{repeated}");
        }
    }
}
