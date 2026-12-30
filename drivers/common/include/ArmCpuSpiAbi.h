// SPDX-License-Identifier: BSD-2-Clause-Patent
// Unified platform ArmCpu SPI registration ABI contract.
#ifndef ARMCPU_SPI_ABI_H
#define ARMCPU_SPI_ABI_H

#include <IOKit/IOTypes.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                           uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_set_enabled(uint32_t intid, bool enabled);
// With the SPI masked, select an online CPU by ordinal. Both outputs are required.
IOReturn armcpu_spi_distribute(uint32_t intid, uint32_t ordinal, uint32_t *cpu, uint64_t *router);
uint64_t armcpu_spi_count(uint32_t intid);

#ifdef __cplusplus
}
#endif

#endif
