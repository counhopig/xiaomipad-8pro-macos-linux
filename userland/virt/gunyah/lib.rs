// SPDX-License-Identifier: BSD-2-Clause-Patent
//! Low-level type 1 binding adapted from yzddmr6/onepluspad-2pro-macos 95acd47e
//! userland/virt/gunyah/src/lib.rs. One connection per VM, owned by the opening task.
//! Safety for all calls after open requires a live type 1 handle. Close it once after all operations return.
#![no_std]

use core::ffi::{c_char, c_void};
use core::ptr::{null, null_mut};

#[cfg_attr(target_os = "macos", link(name = "IOKit", kind = "framework"))]
extern "C" {
    static mach_task_self_: u32;
    fn IOServiceMatching(name: *const c_char) -> *mut c_void;
    fn IOServiceGetMatchingService(port: u32, dict: *mut c_void) -> u32;
    fn IOServiceOpen(service: u32, task: u32, kind: u32, client: *mut u32) -> i32;
    fn IOObjectRelease(service: u32) -> i32;
    fn IOServiceClose(client: u32) -> i32;
    fn IOConnectCallScalarMethod(client: u32, selector: u32, input: *const u64, n: u32,
                                 output: *mut u64, count: *mut u32) -> i32;
    fn IOConnectCallMethod(client: u32, selector: u32, input: *const u64, n: u32,
                           image: *const u8, bytes: usize, output: *mut u64, count: *mut u32,
                           data: *mut c_void, size: *mut usize) -> i32;
    fn IOConnectTrap2(client: u32, index: u32, a: usize, b: usize) -> i32;
}

#[repr(C)]
#[derive(Default)]
pub struct Event {
    pub event: u64,
    pub address: u64,
    pub width: u64,
    pub value: u64,
}
const _: () = assert!(size_of::<Event>() == 32 && core::mem::offset_of!(Event, value) == 24);

#[no_mangle]
pub extern "C" fn gh_open(client: &mut u32) -> i32 {
    // Matching consumes the dictionary. Never fall back to the administrator ABI.
    unsafe {
        let service = IOServiceGetMatchingService(0, IOServiceMatching(c"Sm8750Gunyah".as_ptr()));
        if service == 0 { return -1; }
        let rc = IOServiceOpen(service, mach_task_self_, 1, client);
        IOObjectRelease(service);
        rc
    }
}

/// # Safety
/// Supply a free 2 MiB aligned range. Stop and drain all users before unmapping it.
#[no_mangle]
pub unsafe extern "C" fn gh_create(client: u32, bytes: u64, address: u64) -> i32 {
    IOConnectCallScalarMethod(client, 0, [bytes, address].as_ptr(), 2, null_mut(), null_mut())
}

/// # Safety
/// image must span the given length ending in 2 MiB of RM tree space.
/// Once started, the guest can modify all of its mapped RAM concurrently.
#[no_mangle]
pub unsafe extern "C" fn gh_start(client: u32, image: *const u8, bytes: usize, cpus: &mut u64) -> i32 {
    const ROOM: usize = 2 << 20;
    if bytes <= ROOM || bytes > 64 << 20 { return -1; }
    let args = [(bytes - ROOM) as u64, ROOM as u64];
    let mut count = 1;
    IOConnectCallMethod(client, 1, args.as_ptr(), 2, image, bytes, cpus, &mut count, null_mut(), null_mut())
}

/// Preserve the returned value on EventNone. Only reads take a new answer.
/// # Safety
/// Use a live type 1 connection with one thread per vCPU.
#[no_mangle]
pub unsafe extern "C" fn gh_run(client: u32, cpu: u32, event: &mut Event) -> i32 {
    IOConnectTrap2(client, 0, cpu as usize, event as *mut Event as usize)
}

/// # Safety
/// Use a live type 1 connection.
#[no_mangle]
pub unsafe extern "C" fn gh_ring(client: u32, label: u32) -> i32 {
    IOConnectTrap2(client, 1, label as usize, 0)
}

/// # Safety
/// Use a live type 1 connection. Stop may race Run.
#[no_mangle]
pub unsafe extern "C" fn gh_stop(client: u32) -> i32 {
    IOConnectCallScalarMethod(client, 2, null(), 0, null_mut(), null_mut())
}

/// # Safety
/// Close an owned type 1 connection once, after all calls return.
#[no_mangle]
pub unsafe extern "C" fn gh_close(client: u32) -> i32 {
    IOServiceClose(client)
}
