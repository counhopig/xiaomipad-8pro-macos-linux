/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* C FFI bridge to W2's PianoA830 IOKit transport (chip_id == 0x44050001).
 * Enforces:
 *   - Hard assert rejecting OwnedCoherent=2
 *   - params.flags bit 2 (4) decoded as GPU_PRIVATE (never MEMORY_PRESSURE!)
 *   - Shared/Managed (<= 512 KiB) via 16 MiB HostImport=1 ring slab;
 *     > 512 KiB, IOSurface, or explicit host_ptr via direct HostImport=1
 *   - GPU-only buffers/shaders/TILE6_3 RTs routed via GpuPrivate=4
 *   - Submit auto-split at 120 BOs (< MaxBuffers=128) via 0x4147 / 3104B / 'NTNL'
 *   - 'FNC1' fast fence page poll + 0x4148 selector 17 DisplayHold
 */

#include "nmv2_transport_a830_ffi.h"

#include <stdint.h>
#include <stdlib.h>

#include <string.h>

_Static_assert(sizeof(NativeAdrenoAbiSubmit) == NMV2_A830_SUBMIT_STRUCT_BYTES,
               "NativeAdrenoAbiSubmit wire size must be 3104 bytes");
_Static_assert(NMV2_A830_AUTO_SPLIT_BO_LIMIT < NMV2_A830_MAX_BUFFERS_HW,
               "Auto-split limit must remain strictly below HW limit 128");

typedef struct nmv2_slab_alloc {
    bool active;
    uint32_t offset;
    uint32_t size;
    uint64_t retire_fence;
} nmv2_slab_alloc_t;

struct nmv2_a830_ffi_ctx {
    nmv2_transport_t *transport;
    bool owns_transport;
    NativeAdrenoAbiParams params;
    NativeAdrenoAbiDeviceInfo dev_info;
    uint64_t queue_id;

    /* 16 MiB HostImport=1 ring slab backing Shared/Managed host sub-allocations */
    void *slab_backing;
    nmv2_bo_t slab_bo;
    bool slab_initialized;
    uint32_t slab_head;
    uint32_t slab_used;
    nmv2_slab_alloc_t slab_slots[NMV2_A830_RING_SLAB_MAX_SLOTS];
    uint64_t last_submitted_fence;
    bool closing; /* FFI-level closing (non-owned transports): new alloc/free/submit rejected */
};

static bool ffi_closing_load(const nmv2_a830_ffi_ctx_t *ctx) {
    return __atomic_load_n(&ctx->closing, __ATOMIC_ACQUIRE);
}
static void ffi_closing_store(nmv2_a830_ffi_ctx_t *ctx, bool v) {
    __atomic_store_n(&ctx->closing, v, __ATOMIC_RELEASE);
}

static uint64_t ffi_fence_load(const nmv2_a830_ffi_ctx_t *ctx) {
    return __atomic_load_n(&ctx->last_submitted_fence, __ATOMIC_ACQUIRE);
}
static void ffi_fence_store_max(nmv2_a830_ffi_ctx_t *ctx, uint64_t fence) {
    if (fence == 0u || fence > 0xFFFFFFFFULL) return;
    uint64_t cur = __atomic_load_n(&ctx->last_submitted_fence, __ATOMIC_RELAXED);
    while (cur == 0u || (int32_t)((uint32_t)fence - (uint32_t)cur) > 0) {
        if (__atomic_compare_exchange_n(&ctx->last_submitted_fence, &cur, fence, false,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return;
    }
}

static inline uint64_t align_up_u64(uint64_t v, uint64_t align) {
    return (v + align - 1ULL) & ~(align - 1ULL);
}

static bool align_up_checked_u64(uint64_t v, uint64_t align, uint64_t *out) {
    if (!out || align == 0u || (align & (align - 1ULL)) != 0ULL) return false;
    const uint64_t mask = align - 1ULL;
    if (v > UINT64_MAX - mask) return false;
    *out = (v + mask) & ~mask;
    return true;
}

static bool slab_align_up_u32(uint32_t v, uint32_t align, uint32_t *out) {
    if (!out || align == 0u || (align & (align - 1u)) != 0u) return false;
    const uint64_t mask = (uint64_t)align - 1ULL;
    const uint64_t aligned = ((uint64_t)v + mask) & ~mask;
    if (aligned > 0xFFFFFFFFULL) return false;
    *out = (uint32_t)aligned;
    return true;
}

/* Scans [align_up(start, align), slab_bytes] for the lowest aligned range
 * [off, off + need) that does not overlap any active (including un-reclaimed
 * retired) slab slot. Each collision strictly advances cand past at least one
 * active slot's end, bounding the outer loop to at most slot_count + 1 steps. */
static bool slab_scan_from(const nmv2_slab_alloc_t *slots,
                           uint32_t slot_count,
                           uint32_t slab_bytes,
                           uint64_t start,
                           uint32_t need,
                           uint32_t align,
                           uint32_t *out_off) {
    if (!slots || !out_off || need == 0u || need > slab_bytes ||
        align == 0u || (align & (align - 1u)) != 0u) {
        return false;
    }
    uint64_t cand = align_up_u64(start, (uint64_t)align);
    for (uint32_t iter = 0u; iter <= slot_count; ++iter) {
        if (cand + (uint64_t)need > (uint64_t)slab_bytes) {
            return false;
        }
        const uint64_t cand_end = cand + (uint64_t)need;
        uint64_t max_end = 0u;
        bool collided = false;
        for (uint32_t i = 0u; i < slot_count; ++i) {
            const nmv2_slab_alloc_t *sl = &slots[i];
            if (!sl->active || sl->size == 0u) continue;
            const uint64_t s_start = (uint64_t)sl->offset;
            const uint64_t s_end = s_start + (uint64_t)sl->size;
            if (cand < s_end && s_start < cand_end) {
                collided = true;
                if (s_end > max_end) max_end = s_end;
            }
        }
        if (!collided) {
            *out_off = (uint32_t)cand;
            return true;
        }
        const uint64_t next = align_up_u64(max_end, (uint64_t)align);
        if (next <= cand) {
            return false;
        }
        cand = next;
    }
    return false;
}

static uint32_t read_retired_fence_fast(const nmv2_a830_ffi_ctx_t *ctx) {
    if (!ctx || !ctx->transport || !ctx->transport->fence_page ||
        !ctx->transport->fence_page_mapped) return 0u;
    const volatile NativeAdrenoAbiFencePage *fp = ctx->transport->fence_page;
    if (__atomic_load_n(&fp->magic, __ATOMIC_ACQUIRE) != NMV2_A830_FENCE_MAGIC_FNC1 ||
        __atomic_load_n(&fp->version, __ATOMIC_ACQUIRE) != 2u) return 0u;
    /* Turnip 0050 seqlock: flags/epoch must be stable, zero, and match the synced epoch. */
    for (uint32_t attempt = 0u; attempt < 4u; attempt++) {
        uint32_t flags1 = __atomic_load_n(&fp->flags, __ATOMIC_ACQUIRE);
        uint32_t epoch1 = __atomic_load_n(&fp->epoch, __ATOMIC_ACQUIRE);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t retired = __atomic_load_n(&fp->retired, __ATOMIC_ACQUIRE);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t flags2 = __atomic_load_n(&fp->flags, __ATOMIC_ACQUIRE);
        uint32_t epoch2 = __atomic_load_n(&fp->epoch, __ATOMIC_ACQUIRE);
        if (flags1 == flags2 && epoch1 == epoch2) {
            if (flags1 != 0u || epoch1 != ctx->transport->last_fence_epoch) return 0u;
            return retired;
        }
    }
    return 0u;
}

static void reclaim_retired_slab_slots(nmv2_a830_ffi_ctx_t *ctx) {
    if (!ctx || !ctx->slab_initialized) return;
    const uint32_t retired32 = read_retired_fence_fast(ctx);
    for (uint32_t i = 0u; i < NMV2_A830_RING_SLAB_MAX_SLOTS; ++i) {
        nmv2_slab_alloc_t *sl = &ctx->slab_slots[i];
        if (!sl->active || sl->retire_fence == 0ULL || sl->retire_fence > 0xFFFFFFFFULL) continue;
        if (retired32 != 0u && (int32_t)(retired32 - (uint32_t)sl->retire_fence) >= 0 &&
            (uint32_t)(retired32 - (uint32_t)sl->retire_fence) < 0x40000000u) {
            sl->active = false;
            sl->retire_fence = 0ULL;
            if (ctx->slab_used >= sl->size) {
                ctx->slab_used -= sl->size;
            } else {
                ctx->slab_used = 0u;
            }
        }
    }
    if (ctx->slab_used == 0u) {
        ctx->slab_head = 0u;
    }
}

static nmv2_status_t ensure_host_import_slab(nmv2_a830_ffi_ctx_t *ctx) {
    if (ctx->slab_initialized) return NMV2_OK;
    void *backing = NULL;
    if (posix_memalign(&backing, 4096u, NMV2_A830_HOST_IMPORT_SLAB_BYTES) != 0 || !backing) {
        return NMV2_ERR_OOM;
    }
    memset(backing, 0, NMV2_A830_HOST_IMPORT_SLAB_BYTES);
    nmv2_bo_t bo;
    memset(&bo, 0, sizeof(bo));
    const nmv2_status_t st = nmv2_transport_bo_import(
        ctx->transport,
        backing,
        NMV2_A830_HOST_IMPORT_SLAB_BYTES,
        NMV2_BO_FLAG_CPU_READ | NMV2_BO_FLAG_CPU_WRITE,
        &bo);
    if (st != NMV2_OK) {
        free(backing);
        return st;
    }
    ctx->slab_backing = backing;
    ctx->slab_bo = bo;
    ctx->slab_initialized = true;
    ctx->slab_head = 0u;
    ctx->slab_used = 0u;
    return NMV2_OK;
}

nmv2_status_t nmv2_a830_ffi_open_with_transport(nmv2_transport_t *transport,
                                                bool take_ownership,
                                                nmv2_a830_ffi_ctx_t **out_ctx) {
    if (!transport || !out_ctx) {
        return NMV2_ERR_INVALID_ARG;
    }
    *out_ctx = NULL;

    NativeAdrenoAbiParams params;
    memset(&params, 0, sizeof(params));
    nmv2_status_t st = nmv2_transport_query(transport, &params);
    if (st != NMV2_OK) return st;

    if (params.abi_version != NMV2_A830_ABI_VERSION) {
        return NMV2_ERR_UNSUPPORTED;
    }
    /* Hard-assert banning OwnedCoherent=2 on PianoA830 */
    if ((params.flags & NMV2_A830_FLAG_OWNED_COHERENT) != 0u) {
        return NMV2_ERR_UNSUPPORTED;
    }
    if ((params.flags & NMV2_A830_FLAG_HOST_IMPORT) == 0u) {
        return NMV2_ERR_UNSUPPORTED;
    }

    NativeAdrenoAbiDeviceInfo info;
    memset(&info, 0, sizeof(info));
    st = nmv2_transport_get_device_info(transport, &info);
    if (st != NMV2_OK) return st;

    if (info.chip_id != NMV2_A830_CHIP_ID) {
        return NMV2_ERR_UNSUPPORTED;
    }

    nmv2_a830_ffi_ctx_t *ctx = (nmv2_a830_ffi_ctx_t *)calloc(1u, sizeof(*ctx));
    if (!ctx) return NMV2_ERR_OOM;

    ctx->transport = transport;
    ctx->owns_transport = take_ownership;
    ctx->params = params;
    ctx->dev_info = info;
    ctx->queue_id = transport->default_queue;
    *out_ctx = ctx;
    return NMV2_OK;
}

nmv2_status_t nmv2_a830_ffi_open_iokit(nmv2_a830_ffi_ctx_t **out_ctx) {
    if (!out_ctx) return NMV2_ERR_INVALID_ARG;
    *out_ctx = NULL;
    nmv2_transport_t *t = NULL;
    nmv2_status_t st = nmv2_transport_open_iokit(&t);
    if (st != NMV2_OK || !t) {
        return (st != NMV2_OK) ? st : NMV2_ERR_TRANSPORT;
    }
    st = nmv2_a830_ffi_open_with_transport(t, true, out_ctx);
    if (st != NMV2_OK) {
        nmv2_transport_close(t);
    }
    return st;
}

/* Retryable close: on failure ctx, transport, slab BO and host backing all stay live for retry. */
nmv2_status_t nmv2_a830_ffi_close_ex(nmv2_a830_ffi_ctx_t *ctx, uint64_t timeout_ns) {
    if (!ctx) return NMV2_ERR_INVALID_ARG;
    ffi_closing_store(ctx, true); /* FFI-level closing: new alloc/free/submit rejected from here on */
    const uint64_t half = timeout_ns / 2u;
    uint64_t fence = ffi_fence_load(ctx);
    if (fence != 0u && ctx->transport) {
        if (nmv2_a830_ffi_wait_fence(ctx, fence, half) != NMV2_OK) {
            if (ctx->owns_transport && ctx->transport) {
                /* Latch CLOSING on the owned transport so new work stops, then stay retryable. */
                (void)nmv2_transport_close_ex(ctx->transport, 0u);
            }
            return NMV2_ERR_TIMEOUT;
        }
    }
    if (ctx->slab_initialized && ctx->transport) {
        /* Prove retirement, then free via the kernel-gated raw BoFree. Only a successful
         * BoFree clears the slab record; backing is freed after transport close succeeds. */
        NativeAdrenoAbiBoFree freq = { .handle = ctx->slab_bo.handle };
        const nmv2_status_t fst = nmv2_transport_raw_call(
            ctx->transport, NativeAdrenoMethodBoFree, &freq, sizeof(freq), NULL, 0u);
        if (fst != NMV2_OK) return NMV2_ERR_NOT_READY;
        (void)nmv2_iova_free(ctx->transport, ctx->slab_bo.iova, ctx->slab_bo.size);
        nmv2_transport_clear_fence_tag(ctx->transport, ctx->slab_bo.handle);
        ctx->slab_initialized = false;
        ctx->slab_bo.handle = 0;
    }
    if (ctx->owns_transport && ctx->transport) {
        if (nmv2_transport_close_ex(ctx->transport, half) != NMV2_OK) {
            return NMV2_ERR_TIMEOUT;
        }
        ctx->transport = NULL;
        ctx->slab_initialized = false;
    }
    free(ctx->slab_backing);
    ctx->slab_backing = NULL;
    free(ctx);
    return NMV2_OK;
}

void nmv2_a830_ffi_close(nmv2_a830_ffi_ctx_t *ctx) {
    /* Best-effort: never frees context/backing after a failed close. */
    (void)nmv2_a830_ffi_close_ex(ctx, UINT64_C(2000000000));
}

nmv2_status_t nmv2_a830_ffi_get_caps(const nmv2_a830_ffi_ctx_t *ctx,
                                     nmv2_a830_ffi_device_caps_t *out_caps) {
    if (!ctx || !out_caps) return NMV2_ERR_INVALID_ARG;
    memset(out_caps, 0, sizeof(*out_caps));
    out_caps->chip_id = ctx->dev_info.chip_id;
    out_caps->abi_version = ctx->params.abi_version;
    out_caps->params_flags = ctx->params.flags;
    out_caps->gmem_bytes = ctx->dev_info.gmem_bytes;
    out_caps->gmem_base = ctx->dev_info.gmem_base;
    out_caps->va_start = ctx->dev_info.va_start;
    out_caps->va_size = ctx->dev_info.va_size;
    out_caps->max_bo_bytes = ctx->params.max_bo_bytes;
    out_caps->default_queue = ctx->queue_id;
    out_caps->max_buffers_hw = NMV2_A830_MAX_BUFFERS_HW;
    out_caps->auto_split_limit = NMV2_A830_AUTO_SPLIT_BO_LIMIT;
    out_caps->host_import_slab_bytes = NMV2_A830_HOST_IMPORT_SLAB_BYTES;
    out_caps->display_hold_selector = NMV2_A830_DISPLAY_HOLD_SELECTOR;
    out_caps->fence_page_mapped = ctx->transport ? ctx->transport->fence_page_mapped : 0u;
    out_caps->fence_page_magic = (ctx->transport && ctx->transport->fence_page)
        ? ctx->transport->fence_page->magic
        : 0u;
    out_caps->owns_gpu_private =
        ((ctx->params.flags & NMV2_A830_FLAG_GPU_PRIVATE) != 0u) ? 1u : 0u;
    /* Bit 2 on PianoA830 is NativeAdrenoParamsGpuPrivate, NEVER memory pressure! */
    out_caps->memory_pressure_active = 0u;
    return NMV2_OK;
}

nmv2_status_t nmv2_a830_ffi_alloc(nmv2_a830_ffi_ctx_t *ctx,
                                  const nmv2_a830_ffi_alloc_req_t *req,
                                  nmv2_a830_ffi_alloc_rep_t *out_rep) {
    if (!ctx || !req || !out_rep || req->size_bytes == 0ULL) {
        return NMV2_ERR_INVALID_ARG;
    }
    if (ffi_closing_load(ctx)) return NMV2_ERR_NOT_READY;
    if ((ctx->params.flags & NMV2_A830_FLAG_OWNED_COHERENT) != 0u) {
        return NMV2_ERR_UNSUPPORTED;
    }
    memset(out_rep, 0, sizeof(*out_rep));

    const uint32_t align = (req->align_bytes >= 64u) ? req->align_bytes : 64u;
    if ((align & (align - 1u)) != 0u) return NMV2_ERR_INVALID_ARG;
    const uint64_t host_align = (align > 4096u) ? (uint64_t)align : 4096ULL;

    /* 1. GPU-only buffers, shaders, and TILE6_3 RTs -> GpuPrivate=4 */
    if (req->is_gpu_only && !req->is_iosurface && req->host_ptr == 0ULL) {
        if ((ctx->params.flags & NMV2_A830_FLAG_GPU_PRIVATE) == 0u) {
            return NMV2_ERR_UNSUPPORTED;
        }
        uint64_t page_sz = 0ULL;
        if (!align_up_checked_u64(req->size_bytes, host_align, &page_sz) ||
            page_sz > (uint64_t)SIZE_MAX) {
            return NMV2_ERR_INVALID_ARG;
        }
        nmv2_bo_t bo;
        memset(&bo, 0, sizeof(bo));
        const nmv2_status_t st = nmv2_transport_bo_alloc(
            ctx->transport, page_sz, NMV2_BO_FLAG_GPU_PRIVATE, &bo);
        if (st != NMV2_OK) return st;
        out_rep->handle = bo.handle;
        out_rep->iova = bo.iova;
        out_rep->size_bytes = bo.size;
        out_rep->slab_offset = 0ULL;
        out_rep->host_va = 0ULL;
        out_rep->route = NMV2_A830_ROUTE_GPU_PRIVATE;
        out_rep->bo_flags = bo.flags;
        out_rep->coherency_mode = 1u; /* CoherencyMode::NonCoherent (GpuPrivate=4, no CPU mapping) */
        return NMV2_OK;
    }

    /* 2. External IOSurface or explicit host VA or large Shared/Managed -> direct HostImport=1 */
    const uint64_t slab_threshold = 512ULL * 1024ULL;
    if (req->is_iosurface || req->host_ptr != 0ULL || req->size_bytes > slab_threshold) {
        const uint64_t size_align = (req->host_ptr != 0ULL) ? 4096ULL : host_align;
        uint64_t page_sz = 0ULL;
        if (host_align > (uint64_t)SIZE_MAX ||
            !align_up_checked_u64(req->size_bytes, size_align, &page_sz) ||
            page_sz > (uint64_t)SIZE_MAX) {
            return NMV2_ERR_INVALID_ARG;
        }
        void *host_mem = (void *)(uintptr_t)req->host_ptr;
        bool allocated_here = false;
        if (!host_mem) {
            if (posix_memalign(&host_mem, (size_t)host_align, (size_t)page_sz) != 0 || !host_mem) {
                return NMV2_ERR_OOM;
            }
            memset(host_mem, 0, (size_t)page_sz);
            allocated_here = true;
        } else if ((req->host_ptr & (host_align - 1ULL)) != 0ULL) {
            return NMV2_ERR_INVALID_ARG;
        }
        nmv2_bo_t bo;
        memset(&bo, 0, sizeof(bo));
        const nmv2_status_t st = nmv2_transport_bo_import(
            ctx->transport, host_mem, page_sz,
            NMV2_BO_FLAG_CPU_READ | NMV2_BO_FLAG_CPU_WRITE, &bo);
        if (st != NMV2_OK) {
            if (allocated_here) free(host_mem);
            return st;
        }
        out_rep->handle = bo.handle;
        out_rep->iova = bo.iova;
        out_rep->size_bytes = bo.size;
        out_rep->slab_offset = 0ULL;
        out_rep->host_va = (uint64_t)(uintptr_t)host_mem;
        out_rep->route = NMV2_A830_ROUTE_HOST_IMPORT_DIRECT;
        out_rep->bo_flags = bo.flags | (allocated_here ? 0x80000000u : 0u);
        out_rep->coherency_mode = 3u; /* HostImportExplicitMaint */
        return NMV2_OK;
    }

    if (ffi_closing_load(ctx)) return NMV2_ERR_NOT_READY;
    /* 3. Small/medium Shared & Managed allocations -> 16 MiB HostImport=1 ring slab */
    {
        uint64_t tf = 0u; bool tclosing = false;
        if (ctx->slab_initialized && ctx->transport &&
            nmv2_transport_handle_fence(ctx->transport, ctx->slab_bo.handle, &tf, &tclosing) == NMV2_OK &&
            tclosing) return NMV2_ERR_NOT_READY;
    }
    nmv2_status_t sst = ensure_host_import_slab(ctx);
    if (sst != NMV2_OK) return sst;
    reclaim_retired_slab_slots(ctx);

    uint32_t need = 0u;
    if (!slab_align_up_u32((uint32_t)req->size_bytes, align, &need) ||
        need == 0u || need > NMV2_A830_HOST_IMPORT_SLAB_BYTES) {
        return NMV2_ERR_OOM;
    }

    uint32_t off = 0u;
    if (!slab_scan_from(ctx->slab_slots, NMV2_A830_RING_SLAB_MAX_SLOTS,
                        NMV2_A830_HOST_IMPORT_SLAB_BYTES,
                        ctx->slab_head, need, align, &off)) {
        reclaim_retired_slab_slots(ctx);
        if (!slab_scan_from(ctx->slab_slots, NMV2_A830_RING_SLAB_MAX_SLOTS,
                            NMV2_A830_HOST_IMPORT_SLAB_BYTES,
                            0u, need, align, &off)) {
            return NMV2_ERR_OOM;
        }
    }

    uint32_t slot_idx = NMV2_A830_RING_SLAB_MAX_SLOTS;
    for (uint32_t i = 0u; i < NMV2_A830_RING_SLAB_MAX_SLOTS; ++i) {
        if (!ctx->slab_slots[i].active) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == NMV2_A830_RING_SLAB_MAX_SLOTS) {
        return NMV2_ERR_CAPACITY;
    }

    ctx->slab_slots[slot_idx].active = true;
    ctx->slab_slots[slot_idx].offset = off;
    ctx->slab_slots[slot_idx].size = need;
    ctx->slab_slots[slot_idx].retire_fence = 0ULL;
    ctx->slab_head = off + need;
    ctx->slab_used += need;

    out_rep->handle = ctx->slab_bo.handle;
    out_rep->iova = ctx->slab_bo.iova + off;
    out_rep->size_bytes = need;
    out_rep->slab_offset = off;
    out_rep->host_va = (uint64_t)(uintptr_t)((uint8_t *)ctx->slab_backing + off);
    out_rep->route = NMV2_A830_ROUTE_HOST_IMPORT_SLAB;
    out_rep->bo_flags = ctx->slab_bo.flags;
    out_rep->coherency_mode = 3u; /* HostImportExplicitMaint */
    return NMV2_OK;
}

nmv2_status_t nmv2_a830_ffi_free(nmv2_a830_ffi_ctx_t *ctx,
                                 const nmv2_a830_ffi_alloc_rep_t *rep) {
    if (!ctx || !rep) return NMV2_ERR_INVALID_ARG;
    if (ffi_closing_load(ctx)) return NMV2_ERR_NOT_READY;
    if (rep->route == NMV2_A830_ROUTE_HOST_IMPORT_SLAB) {
        /* Effective fence: FFI watermark AND the transport's tag/watermark for the slab BO. */
        uint64_t tfence = 0u;
        bool tclosing = false;
        if (ctx->transport &&
            nmv2_transport_handle_fence(ctx->transport, ctx->slab_bo.handle, &tfence, &tclosing) != NMV2_OK)
            return NMV2_ERR_NOT_READY;
        if (tclosing) return NMV2_ERR_NOT_READY;
        for (uint32_t i = 0u; i < NMV2_A830_RING_SLAB_MAX_SLOTS; ++i) {
            nmv2_slab_alloc_t *sl = &ctx->slab_slots[i];
            if (sl->active && sl->offset == (uint32_t)rep->slab_offset) {
                uint64_t ffi_f = ffi_fence_load(ctx);
                uint64_t fence = (ffi_f == 0u) ? tfence
                    : (tfence == 0u) ? ffi_f
                    : ((int32_t)((uint32_t)ffi_f - (uint32_t)tfence) > 0 ? ffi_f : tfence);
                if (fence == 0u) {
                    /* Pre-submit free: no GPU work can exist yet; reclaim directly. */
                    sl->active = false;
                    sl->retire_fence = 0ULL;
                    if (ctx->slab_used >= sl->size) ctx->slab_used -= sl->size;
                    else ctx->slab_used = 0u;
                    if (ctx->slab_used == 0u) ctx->slab_head = 0u;
                } else {
                    sl->retire_fence = fence;
                    reclaim_retired_slab_slots(ctx);
                }
                return NMV2_OK;
            }
        }
        return NMV2_ERR_INVALID_ARG;
    }

    /* Direct HostImport: prove retirement first, then free via the kernel-gated raw
     * BoFree. bo_free_async returning OK is not proof (it may queue into pending). */
    uint64_t fence = ffi_fence_load(ctx);
    if (fence != 0u) {
        const nmv2_status_t wst = nmv2_a830_ffi_wait_fence(ctx, fence, 0ULL);
        if (wst != NMV2_OK) return wst;
    }
    NativeAdrenoAbiBoFree freq = { .handle = rep->handle };
    const nmv2_status_t st = nmv2_transport_raw_call(
        ctx->transport, NativeAdrenoMethodBoFree, &freq, sizeof(freq), NULL, 0u);
    if (st != NMV2_OK) return st;
    /* Kernel tore the mapping down: return the client IOVA and clear the tag. */
    (void)nmv2_iova_free(ctx->transport, rep->iova, rep->size_bytes);
    nmv2_transport_clear_fence_tag(ctx->transport, rep->handle);
    if ((rep->bo_flags & 0x80000000u) != 0u && rep->host_va != 0ULL) {
        free((void *)(uintptr_t)rep->host_va);
    }
    return NMV2_OK;
}

nmv2_status_t nmv2_a830_ffi_submit_ibs(nmv2_a830_ffi_ctx_t *ctx,
                                       uint64_t queue_id,
                                       const nmv2_a830_ffi_ib_entry_t *ibs,
                                       uint32_t ib_count,
                                       uint64_t wait_fence,
                                       uint64_t wait_timeout_ns,
                                       nmv2_a830_ffi_submit_rep_t *out_rep) {
    if (ctx && ffi_closing_load(ctx)) return NMV2_ERR_NOT_READY;
    if (!ctx || !ibs || ib_count == 0u || !out_rep) {
        return NMV2_ERR_INVALID_ARG;
    }
    memset(out_rep, 0, sizeof(*out_rep));

    const uint64_t eff_queue = (queue_id != 0ULL) ? queue_id : ctx->queue_id;
    uint32_t offset = 0u;
    uint64_t last_fence = 0ULL;
    uint32_t chunks = 0u;
    uint32_t max_chunk = 0u;

    while (offset < ib_count) {
        uint32_t n = ib_count - offset;
        if (n > NMV2_A830_AUTO_SPLIT_BO_LIMIT) {
            n = NMV2_A830_AUTO_SPLIT_BO_LIMIT;
        }
        NativeAdrenoAbiSubmit sub;
        memset(&sub, 0, sizeof(sub));
        sub.buffer_count = n;
        sub.queue = eff_queue;
        sub.wait_fence = (chunks == 0u) ? wait_fence : last_fence;
        sub.wait_timeout_ns = (chunks == 0u) ? wait_timeout_ns : 0ULL;
        for (uint32_t i = 0u; i < n; ++i) {
            const nmv2_a830_ffi_ib_entry_t *e = &ibs[offset + i];
            if (e->handle == 0ULL || e->iova == 0ULL || e->dword_count == 0u) {
                return NMV2_ERR_INVALID_ARG;
            }
            sub.buffers[i].handle = e->handle;
            sub.buffers[i].iova = e->iova;
            sub.buffers[i].bytes = (uint64_t)e->dword_count * 4ULL;
        }
        NativeAdrenoAbiSubmitReply rep;
        memset(&rep, 0, sizeof(rep));
        const nmv2_status_t st = nmv2_transport_raw_call(
            ctx->transport, NativeAdrenoMethodSubmit,
            &sub, sizeof(sub), &rep, sizeof(rep));
        if (st != NMV2_OK) return st;
        if (rep.fence == 0u || rep.fence > 0xFFFFFFFFULL) return NMV2_ERR_TRANSPORT;

        last_fence = rep.fence;
        ffi_fence_store_max(ctx, rep.fence); /* atomic, half-range max; no regression on wrap */
        if (n > max_chunk) max_chunk = n;
        chunks++;
        offset += n;
    }

    out_rep->last_fence = last_fence;
    out_rep->chunk_count = chunks;
    out_rep->max_bos_per_chunk = max_chunk;
    return NMV2_OK;
}

int nmv2_a830_ffi_fast_poll_fence(const nmv2_a830_ffi_ctx_t *ctx, uint64_t fence_val) {
    if (!ctx || fence_val == 0ULL || fence_val > 0xFFFFFFFFULL) return 0;
    const uint32_t retired = read_retired_fence_fast(ctx);
    return (retired != 0u && (int32_t)(retired - (uint32_t)fence_val) >= 0) ? 1 : 0;
}

nmv2_status_t nmv2_a830_ffi_wait_fence(nmv2_a830_ffi_ctx_t *ctx,
                                       uint64_t fence_val,
                                       uint64_t timeout_ns) {
    if (!ctx) return NMV2_ERR_INVALID_ARG;
    if (nmv2_a830_ffi_fast_poll_fence(ctx, fence_val)) {
        return NMV2_OK;
    }
    return nmv2_transport_wait_fence(ctx->transport, fence_val, timeout_ns);
}

nmv2_status_t nmv2_a830_ffi_display_hold_acquire(nmv2_a830_ffi_ctx_t *ctx, uint64_t *out_ticket) {
    if (!ctx || !out_ticket) return NMV2_ERR_INVALID_ARG;
    return nmv2_transport_display_hold_acquire(ctx->transport, out_ticket);
}

nmv2_status_t nmv2_a830_ffi_display_hold_release(nmv2_a830_ffi_ctx_t *ctx, uint64_t ticket) {
    if (!ctx) return NMV2_ERR_INVALID_ARG;
    return nmv2_transport_display_hold_release(ctx->transport, ticket);
}
