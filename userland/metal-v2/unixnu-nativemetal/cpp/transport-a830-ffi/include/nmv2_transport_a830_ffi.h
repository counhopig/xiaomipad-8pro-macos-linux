/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* C FFI bridge adapting UniXNU-NativeMetal rust/backend-xnu-adreno to W2's
 * PianoA830 nmv2_transport_iokit.c (0x44050001 / Gen8).
 */
#ifndef NATIVE_METAL_TRANSPORT_A830_FFI_H
#define NATIVE_METAL_TRANSPORT_A830_FFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nmv2_contract.h"
#include "nmv2_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NMV2_A830_CHIP_ID
#define NMV2_A830_CHIP_ID                 UINT32_C(0x44050001)
#endif
#define NMV2_A830_ABI_VERSION             UINT32_C(2)
#define NMV2_A830_PLUGIN_OPEN_TYPE        UINT32_C(0x4147) /* 'AG' */
#define NMV2_A830_HANDOFF_OPEN_TYPE       UINT32_C(0x4148) /* 'AH' */
#define NMV2_A830_DISPLAY_HOLD_SELECTOR   UINT32_C(17)
#define NMV2_A830_TUNNEL_MAGIC_NTNL       UINT32_C(0x4E544E4C) /* 'NTNL' */
#define NMV2_A830_FENCE_MAGIC_FNC1        UINT32_C(0x464E4331) /* 'FNC1' */
#define NMV2_A830_SUBMIT_STRUCT_BYTES     UINT32_C(3104)
#define NMV2_A830_MAX_BUFFERS_HW          UINT32_C(128)
#define NMV2_A830_AUTO_SPLIT_BO_LIMIT     UINT32_C(120)
#define NMV2_A830_HOST_IMPORT_SLAB_BYTES  UINT32_C(16777216) /* 16 MiB */
#define NMV2_A830_RING_SLAB_MAX_SLOTS     UINT32_C(512)

/* PianoA830 NativeAdrenoABI.v2.h params.flags */
#define NMV2_A830_FLAG_HOST_IMPORT        ((uint32_t)(1u << 0)) /* 1 */
#define NMV2_A830_FLAG_OWNED_COHERENT     ((uint32_t)(1u << 1)) /* 2 (BANNED on A830) */
#define NMV2_A830_FLAG_GPU_PRIVATE        ((uint32_t)(1u << 2)) /* 4 (NOT MEMORY_PRESSURE!) */

/* Allocation route selected by the A830 FFI bridge */
typedef enum nmv2_a830_alloc_route {
    NMV2_A830_ROUTE_HOST_IMPORT_SLAB   = 1, /* Shared/Managed/small host memory via 16 MiB ring slab */
    NMV2_A830_ROUTE_HOST_IMPORT_DIRECT = 2, /* Large Shared/Managed/IOSurface via HostImport=1 */
    NMV2_A830_ROUTE_GPU_PRIVATE        = 3, /* GPU-only buffer/shader/TILE6_3 RT via GpuPrivate=4 */
} nmv2_a830_alloc_route_t;

typedef struct nmv2_a830_ffi_device_caps {
    uint32_t chip_id;
    uint32_t abi_version;
    uint32_t params_flags;
    uint32_t gmem_bytes;
    uint64_t gmem_base;
    uint64_t va_start;
    uint64_t va_size;
    uint64_t max_bo_bytes;
    uint64_t default_queue;
    uint32_t max_buffers_hw;
    uint32_t auto_split_limit;
    uint32_t host_import_slab_bytes;
    uint32_t display_hold_selector;
    uint32_t fence_page_mapped;
    uint32_t fence_page_magic;
    uint32_t owns_gpu_private;
    uint32_t memory_pressure_active; /* Always 0 on A830: bit 2 is GPU_PRIVATE! */
} nmv2_a830_ffi_device_caps_t;

typedef struct nmv2_a830_ffi_alloc_req {
    uint64_t size_bytes;
    uint32_t align_bytes;
    uint32_t is_gpu_only;    /* 1 for Private storage (buffers/shaders/TILE6_3 RTs) */
    uint32_t is_iosurface;   /* 1 for ExternalIoSurface (always HostImport=1) */
    uint64_t host_ptr;       /* Caller host VA when importing external Shared/IOSurface */
} nmv2_a830_ffi_alloc_req_t;

typedef struct nmv2_a830_ffi_alloc_rep {
    uint64_t handle;
    uint64_t iova;
    uint64_t size_bytes;
    uint64_t slab_offset;
    uint64_t host_va;
    uint32_t route;          /* nmv2_a830_alloc_route_t */
    uint32_t bo_flags;       /* NMV2_BO_FLAG_* */
    uint32_t coherency_mode; /* NmCoherencyMode compatible (HostImport=3, GpuPrivate=4) */
    uint32_t reserved;
} nmv2_a830_ffi_alloc_rep_t;

typedef struct nmv2_a830_ffi_ib_entry {
    uint64_t handle;
    uint64_t iova;
    uint32_t dword_count;
    uint32_t reserved;
} nmv2_a830_ffi_ib_entry_t;

typedef struct nmv2_a830_ffi_submit_rep {
    uint64_t last_fence;
    uint32_t chunk_count;
    uint32_t max_bos_per_chunk;
} nmv2_a830_ffi_submit_rep_t;

typedef struct nmv2_a830_ffi_ctx nmv2_a830_ffi_ctx_t;

nmv2_status_t nmv2_a830_ffi_open_iokit(nmv2_a830_ffi_ctx_t **out_ctx);
nmv2_status_t nmv2_a830_ffi_open_with_transport(nmv2_transport_t *transport,
                                                bool take_ownership,
                                                nmv2_a830_ffi_ctx_t **out_ctx);
/* Retryable close. On non-OK, ctx and any host backing remain live so the caller can retry after waiting for the outstanding fence.
 * On OK, ctx is destroyed and must not be used again. */
nmv2_status_t nmv2_a830_ffi_close_ex(nmv2_a830_ffi_ctx_t *ctx, uint64_t timeout_ns);
/* Best-effort compatibility wrapper. It never frees the context/backing after a failed close. */
void nmv2_a830_ffi_close(nmv2_a830_ffi_ctx_t *ctx);

nmv2_status_t nmv2_a830_ffi_get_caps(const nmv2_a830_ffi_ctx_t *ctx,
                                     nmv2_a830_ffi_device_caps_t *out_caps);

nmv2_status_t nmv2_a830_ffi_alloc(nmv2_a830_ffi_ctx_t *ctx,
                                  const nmv2_a830_ffi_alloc_req_t *req,
                                  nmv2_a830_ffi_alloc_rep_t *out_rep);
/* OK releases the allocation; NOT_READY/other errors retain caller ownership and host_va for a safe retry. */
nmv2_status_t nmv2_a830_ffi_free(nmv2_a830_ffi_ctx_t *ctx,
                                 const nmv2_a830_ffi_alloc_rep_t *rep);

nmv2_status_t nmv2_a830_ffi_submit_ibs(nmv2_a830_ffi_ctx_t *ctx,
                                       uint64_t queue_id,
                                       const nmv2_a830_ffi_ib_entry_t *ibs,
                                       uint32_t ib_count,
                                       uint64_t wait_fence,
                                       uint64_t wait_timeout_ns,
                                       nmv2_a830_ffi_submit_rep_t *out_rep);

int nmv2_a830_ffi_fast_poll_fence(const nmv2_a830_ffi_ctx_t *ctx, uint64_t fence_val);
nmv2_status_t nmv2_a830_ffi_wait_fence(nmv2_a830_ffi_ctx_t *ctx,
                                       uint64_t fence_val,
                                       uint64_t timeout_ns);

nmv2_status_t nmv2_a830_ffi_display_hold_acquire(nmv2_a830_ffi_ctx_t *ctx, uint64_t *out_ticket);
nmv2_status_t nmv2_a830_ffi_display_hold_release(nmv2_a830_ffi_ctx_t *ctx, uint64_t ticket);

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_METAL_TRANSPORT_A830_FFI_H */
