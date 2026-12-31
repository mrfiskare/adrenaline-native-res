//! Standalone host test of the actual Vita hook reference code:
//! `rustc --edition=2021 --test scripts/host-hook-reference.rs -o target/host-hook-reference`
//! `target/host-hook-reference`
#![allow(dead_code)]

mod sys {
    use std::cell::Cell;

    pub type SceUID = i32;
    thread_local! { static NOW: Cell<u64> = const { Cell::new(0) }; }

    pub fn now_us() -> u64 {
        NOW.get()
    }

    #[allow(non_snake_case)]
    pub unsafe fn sceKernelDelayThread(us: u32) {
        NOW.set(now_us() + u64::from(us));
        assert!(now_us() <= 25_000, "caller never fell back to the stock flip");
    }
}

#[path = "../vita/src/taihen.rs"]
mod taihen;

use core::ffi::c_void;
use taihen::Hook;

unsafe extern "C" fn stock_flip() -> i32 {
    42
}

unsafe extern "C" fn chained_flip() -> i32 {
    17
}

#[repr(C)]
struct Link {
    next: usize,
    function: *const c_void,
    original: *const c_void,
}

// Kernel stub: install a live chain for the successful-publication case.
#[no_mangle]
unsafe extern "C" fn taiHookFunctionImportForUser(reference: *mut usize, _: *mut c_void) -> i32 {
    let tail = Box::into_raw(Box::new(Link { next: 0, function: chained_flip as *const c_void, original: stock_flip as *const c_void }));
    *reference = Box::into_raw(Box::new(Link { next: tail as usize, function: core::ptr::null(), original: stock_flip as *const c_void })) as usize;
    1
}

#[test]
fn missing_flip_reference_still_calls_stock() {
    let hook = Hook::new();
    let next = unsafe { hook.next_or(20_000, stock_flip as *const c_void) };
    assert_eq!(next, stock_flip as *const c_void);
    let flip: unsafe extern "C" fn() -> i32 = unsafe { core::mem::transmute(next) };
    assert_eq!(unsafe { flip() }, 42);
    assert_eq!(sys::now_us(), 20_000);
}

#[test]
fn published_reference_uses_chain() {
    let hook = Hook::new();
    unsafe { hook.hook_import(b"AdrenalineUser\0", 0, 0, stock_flip as *const c_void) };
    assert_eq!(unsafe { hook.next_or(20_000, stock_flip as *const c_void) }, chained_flip as *const c_void);
    assert_eq!(sys::now_us(), 0);
}
