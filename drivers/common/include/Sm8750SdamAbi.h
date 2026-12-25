// SPDX-License-Identifier: BSD-2-Clause-Patent
// Unified kernel-to-driver PMIC SDAM access ABI contract (XNU sm8750_sdam_*).
#ifndef SM8750_SDAM_ABI_H
#define SM8750_SDAM_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int sm8750_sdam_read8(uint16_t ppid, uint8_t reg, uint8_t *val);
int sm8750_sdam_write8(uint16_t ppid, uint8_t reg, uint8_t val);
int sm8750_sdam_update8(uint16_t ppid, uint8_t reg, uint8_t mask, uint8_t val);
int sm8750_sdam_write8_now(uint16_t ppid, uint8_t reg, uint8_t val);
int sm8750_sdam_update8_now(uint16_t ppid, uint8_t reg, uint8_t mask, uint8_t val);

#ifdef __cplusplus
}
#endif

#endif
