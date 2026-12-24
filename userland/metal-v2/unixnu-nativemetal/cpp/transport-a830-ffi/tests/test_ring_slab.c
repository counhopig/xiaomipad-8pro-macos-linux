/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan+UBSan regression tests for nmv2_transport_a830_ffi.c ring slab
 * allocation: verifies strict non-overlap across wrap-around, mid-slab pinned
 * entries, un-retired GPU slots, OOM/fragmentation recovery, and randomized
 * out-of-order alloc/free stress against the real C implementation. */
#define _POSIX_C_SOURCE 200809L

#include "nmv2_transport_a830_ffi.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal stub transport backed by a fake FNC1 fence page ---- */
static NativeAdrenoAbiFencePage g_fence_page;
static uint32_t g_next_fence = 1u;
static uint64_t g_next_handle = 1u;
static uint64_t g_next_iova = UINT64_C(0x10000000);
static bool g_reject_bo_free = false;
static uint64_t g_handle_fence = 0u;

static void reset_stub(void) {
    memset(&g_fence_page, 0, sizeof(g_fence_page));
    g_fence_page.magic = NMV2_A830_FENCE_MAGIC_FNC1;
    g_fence_page.version = 2u;
    g_fence_page.epoch = 1u;
    g_fence_page.flags = 0u;
    g_fence_page.retired = 0u;
    g_next_fence = 1u;
    g_next_handle = 1u;
    g_next_iova = UINT64_C(0x10000000);
    g_reject_bo_free = false;
    g_handle_fence = 0u;
}

static void init_stub_transport(nmv2_transport_t *t) {
    memset(t, 0, sizeof(*t));
    t->fence_page = &g_fence_page;
    t->fence_page_mapped = 1u;
    t->last_fence_epoch = 1u;
    t->default_queue = 1u;
}

static void advance_retired(uint32_t fence) {
    __atomic_store_n(&g_fence_page.retired, fence, __ATOMIC_RELEASE);
}

nmv2_status_t nmv2_transport_open_iokit(nmv2_transport_t **out_t) {
    (void)out_t;
    return NMV2_ERR_UNSUPPORTED;
}

void nmv2_transport_close(nmv2_transport_t *t) { (void)t; }

nmv2_status_t nmv2_transport_close_ex(nmv2_transport_t *t, uint64_t timeout_ns) {
    (void)t;
    (void)timeout_ns;
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_query(nmv2_transport_t *t, NativeAdrenoAbiParams *out_params) {
    (void)t;
    memset(out_params, 0, sizeof(*out_params));
    out_params->abi_version = NMV2_A830_ABI_VERSION;
    out_params->flags = NMV2_A830_FLAG_HOST_IMPORT | NMV2_A830_FLAG_GPU_PRIVATE;
    out_params->max_bo_bytes = UINT64_C(64) * 1024ULL * 1024ULL;
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_get_device_info(nmv2_transport_t *t, NativeAdrenoAbiDeviceInfo *out_info) {
    (void)t;
    memset(out_info, 0, sizeof(*out_info));
    out_info->chip_id = NMV2_A830_CHIP_ID;
    out_info->gmem_bytes = 2048u * 1024u;
    out_info->gmem_base = UINT64_C(0x03800000);
    out_info->va_start = UINT64_C(0x10000000);
    out_info->va_size = UINT64_C(0x80000000);
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_bo_alloc(nmv2_transport_t *t, uint64_t size, uint32_t flags, nmv2_bo_t *out_bo) {
    (void)t;
    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle = g_next_handle++;
    out_bo->iova = g_next_iova;
    out_bo->size = size;
    out_bo->flags = flags;
    g_next_iova += (size + 4095ULL) & ~4095ULL;
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_bo_import(nmv2_transport_t *t, void *host_ptr, uint64_t size,
                                       uint32_t flags, nmv2_bo_t *out_bo) {
    (void)t;
    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle = g_next_handle++;
    out_bo->iova = g_next_iova;
    out_bo->size = size;
    out_bo->flags = flags | NMV2_BO_FLAG_IMPORTED;
    out_bo->cpu_ptr = host_ptr;
    g_next_iova += (size + 4095ULL) & ~4095ULL;
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_raw_call(nmv2_transport_t *t, uint32_t method,
                                      const void *in_buf, size_t in_size,
                                      void *out_buf, size_t out_size) {
    (void)t;
    (void)in_buf;
    (void)in_size;
    if (method == NativeAdrenoMethodSubmit) {
        assert(out_buf && out_size == sizeof(NativeAdrenoAbiSubmitReply));
        NativeAdrenoAbiSubmitReply rep;
        memset(&rep, 0, sizeof(rep));
        rep.fence = g_next_fence++;
        memcpy(out_buf, &rep, sizeof(rep));
        return NMV2_OK;
    }
    if (method == NativeAdrenoMethodBoFree) {
        return g_reject_bo_free ? NMV2_ERR_NOT_READY : NMV2_OK;
    }
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_wait_fence(nmv2_transport_t *t, uint64_t fence, uint64_t timeout_ns) {
    (void)t;
    (void)timeout_ns;
    const uint32_t retired = __atomic_load_n(&g_fence_page.retired, __ATOMIC_ACQUIRE);
    if (retired != 0u && (int32_t)(retired - (uint32_t)fence) >= 0) {
        return NMV2_OK;
    }
    return NMV2_ERR_TIMEOUT;
}

nmv2_status_t nmv2_transport_handle_fence(nmv2_transport_t *t, uint64_t handle,
                                          uint64_t *out_fence, bool *out_closing) {
    (void)t;
    (void)handle;
    if (out_fence) *out_fence = g_handle_fence;
    if (out_closing) *out_closing = false;
    return NMV2_OK;
}

void nmv2_transport_clear_fence_tag(nmv2_transport_t *t, uint64_t handle) {
    (void)t;
    (void)handle;
}

nmv2_status_t nmv2_iova_free(nmv2_transport_t *t, uint64_t iova, uint64_t size) {
    (void)t;
    (void)iova;
    (void)size;
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_display_hold_acquire(nmv2_transport_t *t, uint64_t *out_ticket) {
    (void)t;
    if (out_ticket) *out_ticket = 1u;
    return NMV2_OK;
}

nmv2_status_t nmv2_transport_display_hold_release(nmv2_transport_t *t, uint64_t ticket) {
    (void)t;
    (void)ticket;
    return NMV2_OK;
}

/* ---- Helpers ---- */
static bool ranges_overlap(uint64_t a_off, uint64_t a_sz, uint64_t b_off, uint64_t b_sz) {
    return a_off < b_off + b_sz && b_off < a_off + a_sz;
}

static void assert_all_disjoint(const nmv2_a830_ffi_alloc_rep_t *reps, const bool *live, size_t count) {
    for (size_t i = 0u; i < count; ++i) {
        if (!live[i]) continue;
        assert(reps[i].route == NMV2_A830_ROUTE_HOST_IMPORT_SLAB);
        assert(reps[i].size_bytes > 0u);
        assert(reps[i].slab_offset + reps[i].size_bytes <= NMV2_A830_HOST_IMPORT_SLAB_BYTES);
        for (size_t j = i + 1u; j < count; ++j) {
            if (!live[j]) continue;
            assert(!ranges_overlap(reps[i].slab_offset, reps[i].size_bytes,
                                   reps[j].slab_offset, reps[j].size_bytes));
        }
    }
}

static nmv2_status_t slab_alloc(nmv2_a830_ffi_ctx_t *ctx, uint64_t size, uint32_t align,
                                nmv2_a830_ffi_alloc_rep_t *out) {
    nmv2_a830_ffi_alloc_req_t req;
    memset(&req, 0, sizeof(req));
    req.size_bytes = size;
    req.align_bytes = align;
    return nmv2_a830_ffi_alloc(ctx, &req, out);
}

static uint64_t submit_dummy(nmv2_a830_ffi_ctx_t *ctx, const nmv2_a830_ffi_alloc_rep_t *bo) {
    nmv2_a830_ffi_ib_entry_t ib;
    memset(&ib, 0, sizeof(ib));
    ib.handle = bo->handle;
    ib.iova = bo->iova;
    ib.dword_count = 4u;
    nmv2_a830_ffi_submit_rep_t rep;
    assert(nmv2_a830_ffi_submit_ibs(ctx, 1u, &ib, 1u, 0u, 0u, &rep) == NMV2_OK);
    return rep.last_fence;
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* 1. Original P1 repro: pin [0, 4096), march head near 16 MiB tail, wrap with 512 KiB. */
static void test_wrap_skips_pinned_slot0(void) {
    reset_stub();
    nmv2_transport_t t;
    init_stub_transport(&t);
    nmv2_a830_ffi_ctx_t *ctx = NULL;
    assert(nmv2_a830_ffi_open_with_transport(&t, false, &ctx) == NMV2_OK);

    nmv2_a830_ffi_alloc_rep_t pinned;
    assert(slab_alloc(ctx, 4096u, 4096u, &pinned) == NMV2_OK);
    assert(pinned.route == NMV2_A830_ROUTE_HOST_IMPORT_SLAB);
    assert(pinned.slab_offset == 0u && pinned.size_bytes == 4096u);
    memset((void *)(uintptr_t)pinned.host_va, 0xA5, 4096u);

    /* Advance slab_head close to 16 MiB - 256 KiB via alloc+submit+retire+free. */
    const uint32_t chunk = 512u * 1024u;
    for (uint32_t i = 0u; i < 31u; ++i) {
        nmv2_a830_ffi_alloc_rep_t tmp;
        assert(slab_alloc(ctx, chunk, 4096u, &tmp) == NMV2_OK);
        const uint64_t f = submit_dummy(ctx, &tmp);
        assert(nmv2_a830_ffi_free(ctx, &tmp) == NMV2_OK);
        advance_retired((uint32_t)f);
    }
    /* Now head is at 4096 + 31 * 512 KiB = 15.5 MiB + 4 KiB (< 512 KiB remaining). */
    nmv2_a830_ffi_alloc_rep_t wrapped;
    assert(slab_alloc(ctx, chunk, 4096u, &wrapped) == NMV2_OK);
    assert(wrapped.route == NMV2_A830_ROUTE_HOST_IMPORT_SLAB);
    assert(!ranges_overlap(pinned.slab_offset, pinned.size_bytes,
                           wrapped.slab_offset, wrapped.size_bytes));
    assert(wrapped.slab_offset == 4096u);
    memset((void *)(uintptr_t)wrapped.host_va, 0x5A, chunk);

    /* Verify pinned bytes were never overwritten. */
    const uint8_t *pbytes = (const uint8_t *)(uintptr_t)pinned.host_va;
    for (size_t i = 0u; i < 4096u; ++i) {
        assert(pbytes[i] == 0xA5);
    }

    const uint64_t f = submit_dummy(ctx, &wrapped);
    advance_retired((uint32_t)f);
    assert(nmv2_a830_ffi_free(ctx, &wrapped) == NMV2_OK);
    assert(nmv2_a830_ffi_free(ctx, &pinned) == NMV2_OK);
    nmv2_a830_ffi_close(ctx);
}

/* 2. Mid-slab pinned slot skipped on second wrap with larger alignment. */
static void test_second_wrap_skips_mid_slab_pin(void) {
    reset_stub();
    nmv2_transport_t t;
    init_stub_transport(&t);
    nmv2_a830_ffi_ctx_t *ctx = NULL;
    assert(nmv2_a830_ffi_open_with_transport(&t, false, &ctx) == NMV2_OK);

    const uint32_t half = 512u * 1024u;
    nmv2_a830_ffi_alloc_rep_t pins[3];
    bool live[3] = { false, false, false };

    /* Fill to ~8 MiB, pin a mid-slab block, then keep wrapping twice. */
    for (uint32_t i = 0u; i < 16u; ++i) {
        nmv2_a830_ffi_alloc_rep_t tmp;
        assert(slab_alloc(ctx, half, 4096u, &tmp) == NMV2_OK);
        if (i == 0u) {
            pins[0] = tmp;
            live[0] = true;
        } else if (i == 10u) {
            pins[1] = tmp;
            live[1] = true;
        } else {
            assert(nmv2_a830_ffi_free(ctx, &tmp) == NMV2_OK);
        }
    }

    /* Continue allocating with 64 KiB alignment across two full wraps. */
    for (uint32_t i = 0u; i < 60u; ++i) {
        nmv2_a830_ffi_alloc_rep_t tmp;
        assert(slab_alloc(ctx, 256u * 1024u, 65536u, &tmp) == NMV2_OK);
        assert((tmp.slab_offset % 65536u) == 0u);
        assert(!ranges_overlap(pins[0].slab_offset, pins[0].size_bytes, tmp.slab_offset, tmp.size_bytes));
        assert(!ranges_overlap(pins[1].slab_offset, pins[1].size_bytes, tmp.slab_offset, tmp.size_bytes));
        if (i == 20u) {
            pins[2] = tmp;
            live[2] = true;
            assert_all_disjoint(pins, live, 3u);
        } else {
            const uint64_t f = submit_dummy(ctx, &tmp);
            assert(nmv2_a830_ffi_free(ctx, &tmp) == NMV2_OK);
            advance_retired((uint32_t)f);
        }
    }

    assert_all_disjoint(pins, live, 3u);
    for (size_t i = 0u; i < 3u; ++i) {
        assert(nmv2_a830_ffi_free(ctx, &pins[i]) == NMV2_OK);
    }
    nmv2_a830_ffi_close(ctx);
}

/* 3. Un-retired (still in-flight on GPU) slot must never be overwritten. */
static void test_unretired_slot_never_overwritten(void) {
    reset_stub();
    nmv2_transport_t t;
    init_stub_transport(&t);
    nmv2_a830_ffi_ctx_t *ctx = NULL;
    assert(nmv2_a830_ffi_open_with_transport(&t, false, &ctx) == NMV2_OK);

    const uint32_t half = 512u * 1024u;
    nmv2_a830_ffi_alloc_rep_t inflight;
    assert(slab_alloc(ctx, half, 4096u, &inflight) == NMV2_OK);
    const uint64_t inflight_fence = submit_dummy(ctx, &inflight);
    /* Caller frees it, but GPU retired fence is still 0 (not yet completed). */
    assert(nmv2_a830_ffi_free(ctx, &inflight) == NMV2_OK);

    /* Fill all remaining 31 * 512 KiB = 15.5 MiB. */
    nmv2_a830_ffi_alloc_rep_t others[31];
    for (uint32_t i = 0u; i < 31u; ++i) {
        assert(slab_alloc(ctx, half, 4096u, &others[i]) == NMV2_OK);
        assert(!ranges_overlap(inflight.slab_offset, inflight.size_bytes,
                               others[i].slab_offset, others[i].size_bytes));
    }

    /* 32nd allocation MUST fail with NMV2_ERR_OOM while inflight is un-retired. */
    nmv2_a830_ffi_alloc_rep_t denied;
    assert(slab_alloc(ctx, half, 4096u, &denied) == NMV2_ERR_OOM);
    assert(slab_alloc(ctx, 64u, 64u, &denied) == NMV2_ERR_OOM);

    /* Once GPU retires inflight_fence, that exact range becomes reusable. */
    advance_retired((uint32_t)inflight_fence);
    nmv2_a830_ffi_alloc_rep_t reused;
    assert(slab_alloc(ctx, half, 4096u, &reused) == NMV2_OK);
    assert(reused.slab_offset == inflight.slab_offset);

    advance_retired((uint32_t)submit_dummy(ctx, &reused));
    assert(nmv2_a830_ffi_free(ctx, &reused) == NMV2_OK);
    for (uint32_t i = 0u; i < 31u; ++i) {
        assert(nmv2_a830_ffi_free(ctx, &others[i]) == NMV2_OK);
    }
    nmv2_a830_ffi_close(ctx);
}

/* 4. Full/fragmented OOM, huge-align overflow guard, and recovery after free. */
static void test_oom_fragmentation_and_recovery(void) {
    reset_stub();
    nmv2_transport_t t;
    init_stub_transport(&t);
    nmv2_a830_ffi_ctx_t *ctx = NULL;
    assert(nmv2_a830_ffi_open_with_transport(&t, false, &ctx) == NMV2_OK);

    /* Overflow / oversize alignment guard: must return NMV2_ERR_OOM, never wrap to 0. */
    nmv2_a830_ffi_alloc_rep_t bad;
    assert(slab_alloc(ctx, 64u, 0x80000000u, &bad) == NMV2_ERR_OOM);
    assert(slab_alloc(ctx, 64u, 0x02000000u, &bad) == NMV2_ERR_OOM);

    /* Allocate 32 x 512 KiB = 16 MiB exactly, then free every other block to fragment. */
    const uint32_t half = 512u * 1024u;
    nmv2_a830_ffi_alloc_rep_t blocks[32];
    for (uint32_t i = 0u; i < 32u; ++i) {
        assert(slab_alloc(ctx, half, 4096u, &blocks[i]) == NMV2_OK);
    }
    nmv2_a830_ffi_alloc_rep_t extra;
    assert(slab_alloc(ctx, 64u, 64u, &extra) == NMV2_ERR_OOM);

    /* Free even blocks (isolated 512 KiB holes). */
    for (uint32_t i = 0u; i < 32u; i += 2u) {
        assert(nmv2_a830_ffi_free(ctx, &blocks[i]) == NMV2_OK);
    }
    /* A 512 KiB request fits into an even hole cleanly. */
    assert(slab_alloc(ctx, half, 4096u, &extra) == NMV2_OK);
    assert(nmv2_a830_ffi_free(ctx, &extra) == NMV2_OK);

    /* Free one more adjacent block (odd block 1) so [0, 1 MiB) is free; verify 512 KiB alloc succeeds. */
    assert(nmv2_a830_ffi_free(ctx, &blocks[1]) == NMV2_OK);
    assert(slab_alloc(ctx, half, 4096u, &extra) == NMV2_OK);
    assert(nmv2_a830_ffi_free(ctx, &extra) == NMV2_OK);

    for (uint32_t i = 3u; i < 32u; i += 2u) {
        assert(nmv2_a830_ffi_free(ctx, &blocks[i]) == NMV2_OK);
    }
    /* After full drain, slab_head resets and full 512 KiB allocates at offset 0. */
    assert(slab_alloc(ctx, half, 4096u, &extra) == NMV2_OK);
    assert(extra.slab_offset == 0u);
    assert(nmv2_a830_ffi_free(ctx, &extra) == NMV2_OK);
    nmv2_a830_ffi_close(ctx);
}

/* 5. Randomized alloc / out-of-order free / delayed GPU retirement stress (4000 ops). */
static void test_randomized_stress_disjoint(void) {
    reset_stub();
    nmv2_transport_t t;
    init_stub_transport(&t);
    nmv2_a830_ffi_ctx_t *ctx = NULL;
    assert(nmv2_a830_ffi_open_with_transport(&t, false, &ctx) == NMV2_OK);

    enum { kTracked = 256 };
    nmv2_a830_ffi_alloc_rep_t reps[kTracked];
    bool live[kTracked];
    memset(reps, 0, sizeof(reps));
    memset(live, 0, sizeof(live));

    static const uint32_t kSizes[] = { 64u, 256u, 4096u, 16384u, 65536u, 131072u, 262144u, 524288u };
    static const uint32_t kAligns[] = { 64u, 256u, 4096u, 65536u };
    uint32_t rng = 0xC0FFEE42u;
    uint32_t live_count = 0u;
    uint64_t last_fence = 0u;

    for (uint32_t step = 0u; step < 4000u; ++step) {
        const uint32_t action = xorshift32(&rng) % 100u;
        if (action < 58u && live_count < kTracked) {
            size_t slot = 0u;
            while (live[slot]) ++slot;
            const uint32_t sz = kSizes[xorshift32(&rng) % (sizeof(kSizes) / sizeof(kSizes[0]))];
            const uint32_t al = kAligns[xorshift32(&rng) % (sizeof(kAligns) / sizeof(kAligns[0]))];
            nmv2_a830_ffi_alloc_rep_t rep;
            const nmv2_status_t st = nmv2_a830_ffi_alloc(ctx, &(nmv2_a830_ffi_alloc_req_t){
                .size_bytes = sz, .align_bytes = al
            }, &rep);
            if (st == NMV2_OK) {
                assert((rep.slab_offset % al) == 0u);
                assert(rep.slab_offset + rep.size_bytes <= NMV2_A830_HOST_IMPORT_SLAB_BYTES);
                reps[slot] = rep;
                live[slot] = true;
                ++live_count;
                /* Stamp a unique pattern and verify existing live ranges stay untouched. */
                memset((void *)(uintptr_t)rep.host_va, (int)(slot & 0xFFu), (size_t)rep.size_bytes);
                assert_all_disjoint(reps, live, kTracked);
                if ((step & 7u) == 0u) {
                    last_fence = submit_dummy(ctx, &rep);
                }
            } else {
                assert(st == NMV2_ERR_OOM || st == NMV2_ERR_CAPACITY);
            }
        } else if (live_count > 0u) {
            size_t idx = xorshift32(&rng) % kTracked;
            while (!live[idx]) idx = (idx + 1u) % kTracked;
            const uint8_t *bytes = (const uint8_t *)(uintptr_t)reps[idx].host_va;
            const uint8_t expected = (uint8_t)(idx & 0xFFu);
            assert(bytes[0] == expected);
            assert(bytes[reps[idx].size_bytes - 1u] == expected);
            assert(nmv2_a830_ffi_free(ctx, &reps[idx]) == NMV2_OK);
            live[idx] = false;
            --live_count;
        }
        if ((step % 19u) == 0u && last_fence != 0u) {
            advance_retired((uint32_t)last_fence);
        }
    }

    if (last_fence != 0u) advance_retired((uint32_t)last_fence);
    for (size_t i = 0u; i < kTracked; ++i) {
        if (live[i]) {
            assert(nmv2_a830_ffi_free(ctx, &reps[i]) == NMV2_OK);
            live[i] = false;
        }
    }
    nmv2_a830_ffi_close(ctx);
}

/* 6. Direct HostImport alignment > 4 KiB, explicit host_ptr alignment, and size overflow guard. */
static void test_direct_host_import_alignment_and_overflow(void) {
    reset_stub();
    nmv2_transport_t t;
    init_stub_transport(&t);
    nmv2_a830_ffi_ctx_t *ctx = NULL;
    assert(nmv2_a830_ffi_open_with_transport(&t, false, &ctx) == NMV2_OK);

    nmv2_a830_ffi_alloc_rep_t rep;
    nmv2_a830_ffi_alloc_req_t req;
    memset(&req, 0, sizeof(req));
    req.size_bytes = 600u * 1024u;
    req.align_bytes = 65536u;
    assert(nmv2_a830_ffi_alloc(ctx, &req, &rep) == NMV2_OK);
    assert(rep.route == NMV2_A830_ROUTE_HOST_IMPORT_DIRECT);
    assert((rep.host_va % 65536ULL) == 0ULL);
    assert((rep.size_bytes % 65536ULL) == 0ULL);
    assert(rep.size_bytes >= req.size_bytes);
    assert(nmv2_a830_ffi_free(ctx, &rep) == NMV2_OK);

    /* Overflowing size_bytes must return NMV2_ERR_INVALID_ARG without wrap-around. */
    memset(&req, 0, sizeof(req));
    req.size_bytes = UINT64_MAX - 16ULL;
    req.align_bytes = 65536u;
    assert(nmv2_a830_ffi_alloc(ctx, &req, &rep) == NMV2_ERR_INVALID_ARG);

    req.is_gpu_only = 1u;
    assert(nmv2_a830_ffi_alloc(ctx, &req, &rep) == NMV2_ERR_INVALID_ARG);

    /* Unaligned caller-supplied host_ptr must be rejected cleanly. */
    memset(&req, 0, sizeof(req));
    req.size_bytes = 4096u;
    req.align_bytes = 65536u;
    req.host_ptr = UINT64_C(0x10001000);
    assert(nmv2_a830_ffi_alloc(ctx, &req, &rep) == NMV2_ERR_INVALID_ARG);

    /* Aligned caller-supplied host_ptr with size smaller than align_bytes must not be
     * rounded up past the caller's buffer end or freed by nmv2_a830_ffi_free(). */
    void *caller_buf = NULL;
    assert(posix_memalign(&caller_buf, 65536u, 8192u) == 0 && caller_buf != NULL);
    memset(caller_buf, 0x3C, 8192u);
    memset(&req, 0, sizeof(req));
    req.size_bytes = 8192u;
    req.align_bytes = 65536u;
    req.host_ptr = (uint64_t)(uintptr_t)caller_buf;
    assert(nmv2_a830_ffi_alloc(ctx, &req, &rep) == NMV2_OK);
    assert(rep.route == NMV2_A830_ROUTE_HOST_IMPORT_DIRECT);
    assert(rep.host_va == (uint64_t)(uintptr_t)caller_buf);
    assert(rep.size_bytes == 8192ULL);
    assert((rep.bo_flags & 0x80000000u) == 0u);
    assert(nmv2_a830_ffi_free(ctx, &rep) == NMV2_OK);
    assert(((const uint8_t *)caller_buf)[0] == 0x3Cu);
    free(caller_buf);

    nmv2_a830_ffi_close(ctx);
}

int main(void) {
    test_wrap_skips_pinned_slot0();
    test_second_wrap_skips_mid_slab_pin();
    test_unretired_slot_never_overwritten();
    test_oom_fragmentation_and_recovery();
    test_randomized_stress_disjoint();
    test_direct_host_import_alignment_and_overflow();
    puts("PASS: metal-v2-ring-slab");
    return 0;
}
