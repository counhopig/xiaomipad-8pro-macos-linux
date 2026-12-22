/* SPDX-License-Identifier: MIT */
/*
 * nmv2_owned_tex_pool.c — B6-3a OwnedTexPool + SKIP_PURGE_ZERO decision core.
 * See nmv2_owned_tex_pool.h. Pure C, host unit-testable; the ObjC++ resource
 * layer (NMV2Resource.mm) and kext wire into this core (device gate).
 */

#include "nmv2_owned_tex_pool.h"

#include <string.h>

void nmv2_owned_tex_pool_init(nmv2_owned_tex_pool_t *pool) {
    if (pool) {
        memset(pool->slots, 0, sizeof(pool->slots));
    }
}

static bool key_eq(const nmv2_owned_tex_key_t *a, const nmv2_owned_tex_key_t *b) {
    return a->width == b->width && a->height == b->height &&
           a->format == b->format && a->usage_flags == b->usage_flags &&
           a->storage_mode == b->storage_mode && a->samples == b->samples;
}

bool nmv2_owned_tex_pool_get(nmv2_owned_tex_pool_t *pool,
                             const nmv2_owned_tex_key_t *key,
                             uint64_t now_ns, nmv2_bo_t *out_bo) {
    if (!pool || !key || !out_bo) return false;
    for (uint32_t i = 0; i < NMV2_OWNED_TEX_POOL_COUNT; i++) {
        nmv2_owned_tex_slot_t *s = &pool->slots[i];
        if (!s->occupied || s->busy) continue;
        if (!key_eq(&s->key, key)) continue;
        /* Hit: hand the BO to the caller and free the slot (agy Must-Fix #1,
         * 2026-12-16: the caller owns the BO until put() re-pools it; the old
         * busy/occupied checkout leaked one slot per get()+put() cycle until
         * all 64 slots locked up). now_ns is unused at checkout; kept for API
         * stability. */
        (void)now_ns;
        *out_bo = s->bo;
        memset(s, 0, sizeof(*s));
        return true;
    }
    return false;
}

bool nmv2_owned_tex_pool_put(nmv2_owned_tex_pool_t *pool,
                             const nmv2_owned_tex_key_t *key,
                             const nmv2_bo_t *bo,
                             uint64_t now_ns, bool is_volatile) {
    if (!pool || !key || !bo) return false;
    for (uint32_t i = 0; i < NMV2_OWNED_TEX_POOL_COUNT; i++) {
        nmv2_owned_tex_slot_t *s = &pool->slots[i];
        if (s->occupied) continue; /* no free slot */
        memset(s, 0, sizeof(*s));
        s->occupied = true;
        s->busy = false;
        s->is_volatile = is_volatile;
        s->last_used_ns = now_ns;
        s->key = *key;
        s->bo = *bo;
        return true;
    }
    return false; /* pool full: caller frees the BO via the normal path */
}

uint32_t nmv2_owned_tex_pool_sweep(nmv2_owned_tex_pool_t *pool,
                                   uint64_t now_ns, bool is_ws,
                                   nmv2_bo_t *out_evicted, uint32_t cap) {
    if (!pool) return 0;
    uint32_t evicted = 0;
    for (uint32_t i = 0; i < NMV2_OWNED_TEX_POOL_COUNT; i++) {
        nmv2_owned_tex_slot_t *s = &pool->slots[i];
        if (!s->occupied || s->busy) continue; /* never evict a checked-out BO */
        uint64_t ttl = NMV2_OWNED_TEX_TTL_OTHER_NS;
        if (is_ws) {
            ttl = s->is_volatile ? NMV2_OWNED_TEX_TTL_WS_VOLATILE_NS
                                 : NMV2_OWNED_TEX_TTL_WS_OWNED_NS;
        }
        uint64_t idle = (now_ns >= s->last_used_ns) ? (now_ns - s->last_used_ns) : 0;
        if (idle < ttl) continue;
        if (out_evicted && evicted < cap) {
            out_evicted[evicted] = s->bo;
        }
        memset(s, 0, sizeof(*s));
        evicted++;
    }
    return evicted;
}

bool nmv2_owned_tex_skip_purge_zero(uint32_t storage_mode, uint32_t usage_flags) {
    bool private_or_memoryless =
        (storage_mode == NMV2_TEX_STORAGE_PRIVATE) ||
        (storage_mode == NMV2_TEX_STORAGE_MEMORYLESS);
    return private_or_memoryless &&
           ((usage_flags & NMV2_TEX_USAGE_RENDER_TARGET) != 0u);
}
