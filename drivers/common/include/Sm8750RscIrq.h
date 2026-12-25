// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility contract for apps RSC TCS completion waits: base Sm8750Gpu does not export
// shared RSC SPI 5 wake symbols, so rail votes fall back cleanly to 1 ms polling.
#ifndef SM8750_RSC_IRQ_H
#define SM8750_RSC_IRQ_H

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#define SM8750_RSC_IRQ_ARG "piano-rsc-irq"

typedef struct Sm8750RscGuard {
  uint32_t run, total;
  uint8_t dead;
} Sm8750RscGuard;

static inline void sm8750RscDelivered(Sm8750RscGuard *g) { g->run = 0; }
static inline int sm8750RscMissed(Sm8750RscGuard *g, uint32_t limit)
{
  ++g->total;
  if (++g->run >= limit) g->dead = 1;
  return g->dead;
}

static inline int sm8750RscWaitStep(int irqLive, int guardDead, uint32_t sliceMs, uint32_t remainingMs, uint32_t *waitMs)
{
  if (!irqLive || guardDead || !remainingMs) return 0;
  *waitMs = sliceMs < remainingMs ? sliceMs : remainingMs;
  return 1;
}

#ifdef KERNEL
static inline void sm8750_rsc_irq_start(void) {}
static inline bool sm8750_rsc_irq_arm(uint32_t bit) { (void)bit; return false; }
static inline void sm8750_rsc_irq_disarm(void) {}
static inline void sm8750_rsc_irq_finish(uint32_t completed) { (void)completed; }

#ifdef __cplusplus
namespace sm8750rsc {
namespace {
inline bool live() { return false; }
inline uint32_t now() { return 0; }
inline bool wait(uint32_t, uint32_t) { return false; }
inline uint64_t entries() { return 0; }
}  // namespace
}  // namespace sm8750rsc
#endif  // __cplusplus
#endif  // KERNEL

#endif
