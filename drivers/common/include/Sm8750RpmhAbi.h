// SPDX-License-Identifier: BSD-2-Clause-Patent
// Unified kernel-to-driver RPMh ABI contract (XNU sm8750_rpmh.h).
#ifndef SM8750_RPMH_ABI_H
#define SM8750_RPMH_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sm8750_rpmh_cmd {
    uint32_t addr;
    uint32_t data;
    uint32_t wait;
};

extern volatile uint32_t sm8750_rpmh_drv2_owner;

int sm8750_rpmh_write_batch(uint32_t state, const struct sm8750_rpmh_cmd *cmds, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif
