// SPDX-License-Identifier: BSD-2-Clause-Patent
//! Adreno 830 (`chip_id == 0x44050001`) C FFI bridge overlay for `rust/backend-xnu-adreno`.
//! Routes PianoA830 submissions and allocations into W2's `nmv2_transport_iokit.c`
//! via `nmv2_transport_a830_ffi.c`, enforcing:
//! - Hard assert rejecting `OwnedCoherent = 2` (`params_flags & 2`)
//! - Bit-2 `params_flags & 4` treated as `GPU_PRIVATE` (NEVER `MEMORY_PRESSURE`)
//! - `HostImport = 1` routing `<= 512 KiB` allocations into the `16 MiB` ring slab sub-allocator
//!   (aligning `slab_offset` within its 4 KiB-backed slab buffer, and returning `NMV2_ERR_OOM` /
//!   `NMV2_ERR_CAPACITY` when full; callers retry after fence retirement) and routing `> 512 KiB`,
//!   IOSurface, or explicit `host_ptr` allocations to direct `HostImport` (aligning `host_va` to
//!   power-of-two `max(4096, align_bytes)` while keeping caller-supplied `host_ptr` size rounding
//!   at 4 KiB; IOKit/kernel `iova` remains 4 KiB-aligned per `nmv2_transport_iokit.c`)
//! - `GpuPrivate = 4` for GPU-only buffers, shaders, and `TILE6_3` render targets
//! - Auto-split at `120` BOs (`< MaxBuffers = 128`) over `0x4147` (`Submit = 3104 B`, `'NTNL'`)
//! - `'FNC1'` fast fence page poll and `0x4148` selector `17` (`DisplayHold`)

use core::ffi::c_void;

pub const A830_CHIP_ID: u32 = 0x4405_0001;
pub const A830_FLAG_HOST_IMPORT: u32 = 1 << 0;
pub const A830_FLAG_OWNED_COHERENT_BANNED: u32 = 1 << 1;
pub const A830_FLAG_GPU_PRIVATE: u32 = 1 << 2;
pub const A830_AUTO_SPLIT_MAX_BOS: usize = 120;
pub const A830_HOST_IMPORT_SLAB_BYTES: usize = 16 * 1024 * 1024;
pub const A830_DISPLAY_HOLD_SELECTOR: u32 = 17;

#[repr(C)]
#[derive(Debug, Default, Clone, Copy)]
pub struct Nmv2A830FfiDeviceCaps {
    pub chip_id: u32,
    pub abi_version: u32,
    pub params_flags: u32,
    pub gmem_bytes: u32,
    pub gmem_base: u64,
    pub va_start: u64,
    pub va_size: u64,
    pub max_bo_bytes: u64,
    pub default_queue: u64,
    pub max_buffers_hw: u32,
    pub auto_split_limit: u32,
    pub host_import_slab_bytes: u32,
    pub display_hold_selector: u32,
    pub fence_page_mapped: u32,
    pub fence_page_magic: u32,
    pub owns_gpu_private: u32,
    pub memory_pressure_active: u32,
}

#[repr(C)]
#[derive(Debug, Default, Clone, Copy)]
pub struct Nmv2A830FfiAllocReq {
    pub size_bytes: u64,
    pub align_bytes: u32,
    pub is_gpu_only: u32,
    pub is_iosurface: u32,
    pub host_ptr: u64,
}

#[repr(C)]
#[derive(Debug, Default, Clone, Copy)]
pub struct Nmv2A830FfiAllocRep {
    pub handle: u64,
    pub iova: u64,
    pub size_bytes: u64,
    pub slab_offset: u64,
    pub host_va: u64,
    pub route: u32,
    pub bo_flags: u32,
    pub coherency_mode: u32,
    pub reserved: u32,
}

#[repr(C)]
#[derive(Debug, Default, Clone, Copy)]
pub struct Nmv2A830FfiIbEntry {
    pub handle: u64,
    pub iova: u64,
    pub dword_count: u32,
    pub reserved: u32,
}

#[repr(C)]
#[derive(Debug, Default, Clone, Copy)]
pub struct Nmv2A830FfiSubmitRep {
    pub last_fence: u64,
    pub chunk_count: u32,
    pub max_bos_per_chunk: u32,
}

#[repr(C)]
pub struct Nmv2A830FfiCtx {
    _private: [u8; 0],
}

unsafe extern "C" {
    pub fn nmv2_a830_ffi_open_iokit(out_ctx: *mut *mut Nmv2A830FfiCtx) -> i32;
    pub fn nmv2_a830_ffi_close(ctx: *mut Nmv2A830FfiCtx);
    pub fn nmv2_a830_ffi_close_ex(ctx: *mut Nmv2A830FfiCtx, timeout_ns: u64) -> i32;
    pub fn nmv2_a830_ffi_get_caps(
        ctx: *const Nmv2A830FfiCtx,
        out_caps: *mut Nmv2A830FfiDeviceCaps,
    ) -> i32;
    pub fn nmv2_a830_ffi_alloc(
        ctx: *mut Nmv2A830FfiCtx,
        req: *const Nmv2A830FfiAllocReq,
        out_rep: *mut Nmv2A830FfiAllocRep,
    ) -> i32;
    pub fn nmv2_a830_ffi_free(
        ctx: *mut Nmv2A830FfiCtx,
        rep: *const Nmv2A830FfiAllocRep,
    ) -> i32;
    pub fn nmv2_a830_ffi_submit_ibs(
        ctx: *mut Nmv2A830FfiCtx,
        queue_id: u64,
        ibs: *const Nmv2A830FfiIbEntry,
        ib_count: u32,
        wait_fence: u64,
        wait_timeout_ns: u64,
        out_rep: *mut Nmv2A830FfiSubmitRep,
    ) -> i32;
    pub fn nmv2_a830_ffi_fast_poll_fence(ctx: *const Nmv2A830FfiCtx, fence_val: u64) -> i32;
    pub fn nmv2_a830_ffi_wait_fence(
        ctx: *mut Nmv2A830FfiCtx,
        fence_val: u64,
        timeout_ns: u64,
    ) -> i32;
    pub fn nmv2_a830_ffi_display_hold_acquire(
        ctx: *mut Nmv2A830FfiCtx,
        out_ticket: *mut u64,
    ) -> i32;
    pub fn nmv2_a830_ffi_display_hold_release(
        ctx: *mut Nmv2A830FfiCtx,
        ticket: u64,
    ) -> i32;
}

/// Enforces PianoA830 ABI contract before initializing `backend-xnu-adreno`.
#[inline]
pub fn assert_a830_params_safe(chip_id: u32, params_flags: u32) -> Result<(), &'static str> {
    if chip_id != A830_CHIP_ID {
        return Err("expected PianoA830 chip_id 0x44050001");
    }
    if (params_flags & A830_FLAG_OWNED_COHERENT_BANNED) != 0 {
        return Err("PianoA830 bans OwnedCoherent=2 (NativeAdrenoABI v2)");
    }
    if (params_flags & A830_FLAG_HOST_IMPORT) == 0 {
        return Err("PianoA830 requires HostImport=1");
    }
    Ok(())
}

/// True ONLY if hardware actually has GPU-private BO support (`params.flags & 4`).
/// Never conflate bit 2 (`4`) with A740/A750 `MEMORY_PRESSURE` on PianoA830!
#[inline]
pub const fn a830_has_gpu_private(params_flags: u32) -> bool {
    (params_flags & A830_FLAG_GPU_PRIVATE) != 0
}

pub struct A830TransportBridge {
    ctx: *mut Nmv2A830FfiCtx,
}

unsafe impl Send for A830TransportBridge {}

impl A830TransportBridge {
    pub fn open_iokit() -> Result<Self, i32> {
        let mut ctx: *mut Nmv2A830FfiCtx = core::ptr::null_mut();
        let rc = unsafe { nmv2_a830_ffi_open_iokit(&mut ctx) };
        if rc != 0 || ctx.is_null() {
            return Err(if rc != 0 { rc } else { -1 });
        }
        Ok(Self { ctx })
    }

    /// Retryable close. On failure the C context and host backing stay live; call again after the fence completes.
    pub fn close(&mut self, timeout_ns: u64) -> Result<(), i32> {
        if self.ctx.is_null() {
            return Ok(());
        }
        let rc = unsafe { nmv2_a830_ffi_close_ex(self.ctx, timeout_ns) };
        if rc != 0 {
            return Err(rc);
        }
        self.ctx = core::ptr::null_mut();
        Ok(())
    }

    pub fn caps(&self) -> Result<Nmv2A830FfiDeviceCaps, i32> {
        let mut c = Nmv2A830FfiDeviceCaps::default();
        let rc = unsafe { nmv2_a830_ffi_get_caps(self.ctx, &mut c) };
        if rc != 0 { Err(rc) } else { Ok(c) }
    }

    pub fn alloc_bo(&mut self, req: &Nmv2A830FfiAllocReq) -> Result<Nmv2A830FfiAllocRep, i32> {
        let mut rep = Nmv2A830FfiAllocRep::default();
        let rc = unsafe { nmv2_a830_ffi_alloc(self.ctx, req, &mut rep) };
        if rc != 0 { Err(rc) } else { Ok(rep) }
    }

    pub fn free_bo(&mut self, rep: &Nmv2A830FfiAllocRep) -> Result<(), i32> {
        let rc = unsafe { nmv2_a830_ffi_free(self.ctx, rep) };
        if rc != 0 { Err(rc) } else { Ok(()) }
    }

    pub fn submit_ibs_split(
        &mut self,
        queue_id: u64,
        ibs: &[Nmv2A830FfiIbEntry],
        wait_fence: u64,
        wait_timeout_ns: u64,
    ) -> Result<Nmv2A830FfiSubmitRep, i32> {
        let mut rep = Nmv2A830FfiSubmitRep::default();
        let rc = unsafe {
            nmv2_a830_ffi_submit_ibs(
                self.ctx,
                queue_id,
                ibs.as_ptr(),
                ibs.len() as u32,
                wait_fence,
                wait_timeout_ns,
                &mut rep,
            )
        };
        if rc != 0 { Err(rc) } else { Ok(rep) }
    }

    pub fn acquire_display_hold(&mut self) -> Result<DisplayHoldGuard<'_>, i32> {
        let mut ticket = 0u64;
        let rc = unsafe { nmv2_a830_ffi_display_hold_acquire(self.ctx, &mut ticket) };
        if rc != 0 {
            return Err(rc);
        }
        Ok(DisplayHoldGuard {
            ctx: self.ctx,
            ticket,
            _marker: core::marker::PhantomData,
        })
    }

    pub fn as_raw(&self) -> *mut c_void {
        self.ctx as *mut c_void
    }
}

impl Drop for A830TransportBridge {
    fn drop(&mut self) {
        if !self.ctx.is_null() {
            // Bounded retryable close; on timeout/failure the C side keeps ctx and backing live
            // (pointer intentionally leaked rather than freed while GPU work may still be active).
            let _ = self.close(2_000_000_000);
        }
    }
}

pub struct DisplayHoldGuard<'a> {
    ctx: *mut Nmv2A830FfiCtx,
    pub ticket: u64,
    _marker: core::marker::PhantomData<&'a mut A830TransportBridge>,
}

impl Drop for DisplayHoldGuard<'_> {
    fn drop(&mut self) {
        if !self.ctx.is_null() && self.ticket != 0 {
            let _ = unsafe { nmv2_a830_ffi_display_hold_release(self.ctx, self.ticket) };
        }
    }
}
