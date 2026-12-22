// SPDX-License-Identifier: GPL-3.0-or-later
//! Inspect the input and command evidence in a private F1OR capture.

use nativeres_core::ge_capture::{
    GeStep, SealedFrame, MAX_PAGES, MAX_STEPS, MAX_SYNC_CLUT_WORDS, MAX_SYNC_WORDS, PAGE_SIZE,
    STEP_MEMORY, STEP_RESTORE, STEP_RESUME, STEP_SAVE, STEP_START,
};
use std::io::{self, Read};

const MAX_FILE: usize =
    32 + MAX_STEPS * 12 + (MAX_SYNC_WORDS + MAX_SYNC_CLUT_WORDS) * 4 + MAX_PAGES * (4 + PAGE_SIZE);

fn invalid(message: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

fn word(input: &mut &[u8]) -> io::Result<u32> {
    let mut bytes = [0; 4];
    input.read_exact(&mut bytes)?;
    Ok(u32::from_le_bytes(bytes))
}

fn list(input: &mut &[u8], out: &mut [u32]) -> io::Result<u32> {
    let count = word(input)?;
    let dst = out
        .get_mut(..count as usize)
        .ok_or_else(|| invalid("oversized sync list"))?;
    for w in dst {
        *w = word(input)?;
    }
    Ok(count)
}

fn decode(mut input: &[u8], frame: &mut SealedFrame) -> io::Result<(u32, u32)> {
    input = input
        .strip_prefix(b"F1OR")
        .ok_or_else(|| invalid("bad F1OR magic"))?;
    frame.clear();
    frame.display_address = word(&mut input)?;
    let steps = word(&mut input)? as usize;
    if steps > MAX_STEPS {
        return Err(invalid("too many steps"));
    }
    for _ in 0..steps {
        let step = GeStep {
            kind: word(&mut input)?,
            pc: word(&mut input)?,
            stall: word(&mut input)?,
        };
        if !matches!(step.kind, STEP_START | STEP_RESUME | STEP_SAVE | STEP_RESTORE | STEP_MEMORY) || !frame.push_step(step) {
            return Err(invalid("unknown step kind"));
        }
    }
    frame.sync_words = list(&mut input, &mut frame.sync_list)?;
    frame.sync_clut_words = list(&mut input, &mut frame.sync_clut)?;
    let count = word(&mut input)? as usize;
    if count > MAX_PAGES || input.len() != count * (PAGE_SIZE + 4) + 8 {
        return Err(invalid("invalid page count or file length"));
    }
    let mut last = None;
    for _ in 0..count {
        let address = word(&mut input)?;
        let mut bytes = [0; PAGE_SIZE];
        input.read_exact(&mut bytes)?;
        // The low bits say from which version of memory on the page holds.
        if last.is_some_and(|prev| prev >= address) || !frame.snapshot.insert_version(address, &bytes) {
            return Err(invalid("invalid or unordered page address"));
        }
        last = Some(address);
    }
    Ok((word(&mut input)?, word(&mut input)?))
}

fn hex(digest: [u8; 32]) -> String {
    let mut out = [0; 64];
    nativeres_core::sha256::format_hex(&digest, &mut out);
    String::from_utf8(out.to_vec()).expect("hex is ASCII")
}

fn main() -> io::Result<()> {
    let path = std::env::args_os()
        .nth(1)
        .ok_or_else(|| invalid("usage: ge-oracle-input FRAME.bin"))?;
    // The sealed snapshot is over 2 MiB. Keep it off the main thread's stack.
    std::thread::Builder::new()
        .stack_size(12 << 20)
        .spawn(move || {
            let mut bytes = Vec::new();
            std::fs::File::open(path)?
                .take((MAX_FILE + 1) as u64)
                .read_to_end(&mut bytes)?;
            if bytes.len() > MAX_FILE {
                return Err(invalid("oversized capture"));
            }
            let mut frame = SealedFrame::new();
            let depth = decode(&bytes, &mut frame)?;
            let (trace, address, stride) = frame.canonical_trace_sha256();
            if depth != (address, stride) {
                return Err(invalid("depth trailer disagrees with command trace"));
            }
            println!(
                "input={} render_input={} trace={}",
                hex(frame.canonical_input_sha256()),
                hex(frame.canonical_render_input_sha256()),
                hex(trace)
            );
            Ok(())
        })?
        .join()
        .map_err(|_| invalid("oracle input worker panicked"))?
}
