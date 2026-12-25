// SPDX-License-Identifier: BSD-2-Clause-Patent
// Unified XNU kernel ABI contracts shared by native SM8750 drivers.
#ifndef SM8750_KERNEL_ABI_H
#define SM8750_KERNEL_ABI_H

#include <stdint.h>
#ifdef KERNEL
#include <mach/vm_types.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// osfmk/console/serial_console.c: wake reader waiting on console ring word (NULL clears).
void console_pstore_follow(volatile uint32_t *word);

#ifdef KERNEL
// osfmk/arm64: bytes left on the current thread's kernel stack (or the interrupt stack it is on).
vm_offset_t ml_stack_remaining(void);
#endif

#ifdef __cplusplus
}
#endif

#endif
