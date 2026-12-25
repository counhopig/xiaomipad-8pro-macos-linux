// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared cross-kext atomic owner words and GCC vote-lock helpers (owned by Sm8750Gpu).
#ifndef SM8750_SHARED_LOCKS_H
#define SM8750_SHARED_LOCKS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t sm8750_gcc_vote_owner;
extern volatile uint32_t sm8750_rpmh_drv2_owner;
extern volatile uint32_t sm8750_scm_owner;

#ifdef __cplusplus
}
#endif

static inline int sm8750_gcc_vote_lock(uint32_t tag, uint32_t steps, uint32_t step_us,
                                       void (*delay_us)(void *, uint32_t), void *ctx,
                                       uint32_t *waits_out)
{
    uint32_t waits = 0;
    for (;;) {
        uint32_t expected = 0u;
        if (__atomic_compare_exchange_n(&sm8750_gcc_vote_owner, &expected, tag, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            if (waits_out) *waits_out = waits;
            return 1;
        }
        if (waits >= steps) {
            if (waits_out) *waits_out = waits;
            return 0;
        }
        ++waits;
        if (delay_us) delay_us(ctx, step_us);
    }
}

static inline void sm8750_gcc_vote_unlock(uint32_t tag)
{
    uint32_t expected = tag;
    (void)__atomic_compare_exchange_n(&sm8750_gcc_vote_owner, &expected, 0u, 0,
                                      __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

#endif
