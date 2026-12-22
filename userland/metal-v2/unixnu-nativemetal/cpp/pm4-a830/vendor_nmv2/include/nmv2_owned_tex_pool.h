/* SPDX-License-Identifier: MIT */
/*
 * nmv2_owned_tex_pool.h — B6-3a OwnedTexPool + SKIP_PURGE_ZERO decision core.
 *
 * Platform-agnostic pool/decision logic for the WindowServer texture BO pool
 * (upstream air2ir3 / Snapdragon-Hackintosh OwnedTexPool: Count 64, TTL WS
 * owned 10s / volatile 15s vs other 2s; SKIP_PURGE_ZERO for
 * Private|Memoryless RenderTarget textures). Kept as pure C so it is host
 * unit-testable; the ObjC++ resource layer (NMV2Resource.mm texture
 * init/dealloc) and the kext wire into this core (integration = device gate).
 *
 * get() checks out a matching idle BO and frees the slot (avoiding a fresh
 * kext BoAlloc + zero-fill); the caller owns the checked-out BO until put()
 * re-pools it (agy Must-Fix #1: keeping the slot occupied/busy at checkout
 * leaked one slot per get()+put() cycle). put() returns a BO to a free slot
 * when it is retirement-safe; sweep() evicts idle slots past their TTL (WS
 * vs non-WS) so the evicted BOs can be freed — a checked-out BO is not in
 * the pool, so it is never swept.
 */

#ifndef NMV2_OWNED_TEX_POOL_H
#define NMV2_OWNED_TEX_POOL_H

#include "nmv2_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NMV2_OWNED_TEX_POOL_COUNT 64u

/* TTL budgets (nanoseconds). WS: owned 10s / volatile 15s; other: 2s. */
#define NMV2_OWNED_TEX_TTL_WS_OWNED_NS    (UINT64_C(10) * 1000u * 1000u * 1000u)
#define NMV2_OWNED_TEX_TTL_WS_VOLATILE_NS (UINT64_C(15) * 1000u * 1000u * 1000u)
#define NMV2_OWNED_TEX_TTL_OTHER_NS       (UINT64_C(2)  * 1000u * 1000u * 1000u)

/* SKIP_PURGE_ZERO decision inputs. The resource layer maps the raw
 * MTLStorageMode / MTLTextureUsage values onto these (see REPORT.md); the
 * decision itself is a pure truth table verified on the host. */
#define NMV2_TEX_STORAGE_PRIVATE    2u /* MTLStorageModePrivate  */
#define NMV2_TEX_STORAGE_MEMORYLESS 3u /* MTLStorageModeMemoryless */
#define NMV2_TEX_USAGE_RENDER_TARGET (1u << 2) /* MTLTextureUsageRenderTarget */

/* Texture descriptor key (what an OwnedTexPool slot is matched on). Two
 * textures reuse a slot's BO only when every field matches. */
typedef struct nmv2_owned_tex_key {
    uint64_t width;
    uint64_t height;
    uint32_t format;
    uint32_t usage_flags;   /* MTLTextureUsage* */
    uint32_t storage_mode;  /* MTLStorageMode* */
    uint32_t samples;
    uint32_t reserved;
} nmv2_owned_tex_key_t;

typedef struct nmv2_owned_tex_slot {
    bool occupied;
    bool busy;        /* reserved (ABI); get() frees the slot at checkout,
                       * so this is always false (agy Must-Fix #1) */
    bool is_volatile; /* source texture requested a purgeable (volatile) state */
    uint64_t last_used_ns;
    nmv2_owned_tex_key_t key;
    nmv2_bo_t bo;
} nmv2_owned_tex_slot_t;

typedef struct nmv2_owned_tex_pool {
    nmv2_owned_tex_slot_t slots[NMV2_OWNED_TEX_POOL_COUNT];
} nmv2_owned_tex_pool_t;

void nmv2_owned_tex_pool_init(nmv2_owned_tex_pool_t *pool);

/* Check out a BO matching `key` (idle slot). Returns true and fills *out_bo
 * on a hit — the slot is freed at checkout (the caller owns the BO until
 * put() re-pools it); false on a miss (caller falls back to a fresh
 * bo_alloc). */
bool nmv2_owned_tex_pool_get(nmv2_owned_tex_pool_t *pool,
                             const nmv2_owned_tex_key_t *key,
                             uint64_t now_ns, nmv2_bo_t *out_bo);

/* Return a BO to a free slot (retirement-safe; the caller has already confirmed
 * retirement or the transport probe will). `is_volatile` drives the TTL.
 * Returns true when the BO was adopted into the pool. */
bool nmv2_owned_tex_pool_put(nmv2_owned_tex_pool_t *pool,
                             const nmv2_owned_tex_key_t *key,
                             const nmv2_bo_t *bo,
                             uint64_t now_ns, bool is_volatile);

/* Evict idle slots whose TTL elapsed (WS: owned 10s / volatile 15s; other 2s).
 * Fills up to cap evicted BOs into out_evicted (caller frees them) and returns
 * the count. Busy slots are never evicted. */
uint32_t nmv2_owned_tex_pool_sweep(nmv2_owned_tex_pool_t *pool,
                                   uint64_t now_ns, bool is_ws,
                                   nmv2_bo_t *out_evicted, uint32_t cap);

/* SKIP_PURGE_ZERO decision (upstream: Private|Memoryless && RenderTarget ->
 * skip the CPU memset + mark_cpu_written). storage_mode/usage are the raw
 * MTLStorageMode / MTLTextureUsage values. */
bool nmv2_owned_tex_skip_purge_zero(uint32_t storage_mode, uint32_t usage_flags);

#ifdef __cplusplus
}
#endif

#endif /* NMV2_OWNED_TEX_POOL_H */
