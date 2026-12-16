// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility shim for apps RSC TCS completion waits: base Sm8750Gpu does not export
// shared RSC SPI 5 wake symbols, so rail votes fall back cleanly to 1 ms polling.
#ifndef PIANO_RSC_IRQ_H
#define PIANO_RSC_IRQ_H

#include <stdint.h>

#define PIANO_RSC_IRQ_ARG "piano-rsc-irq"

typedef struct PianoRscGuard {
  uint32_t run, total;
  uint8_t dead;
} PianoRscGuard;

static inline void pianoRscDelivered(PianoRscGuard *g) { g->run = 0; }
static inline int pianoRscMissed(PianoRscGuard *g, uint32_t limit)
{
  ++g->total;
  if (++g->run >= limit) g->dead = 1;
  return g->dead;
}

static inline int pianoRscWaitStep(int irqLive, int guardDead, uint32_t sliceMs, uint32_t remainingMs, uint32_t *waitMs)
{
  if (!irqLive || guardDead || !remainingMs) return 0;
  *waitMs = sliceMs < remainingMs ? sliceMs : remainingMs;
  return 1;
}

#ifdef KERNEL
static inline void piano_rsc_irq_start() {}
static inline bool piano_rsc_irq_arm(uint32_t) { return false; }
static inline void piano_rsc_irq_disarm() {}
static inline void piano_rsc_irq_finish(uint32_t) {}

namespace pianorsc {
namespace {
inline bool live() { return false; }
inline uint32_t now() { return 0; }
inline bool wait(uint32_t, uint32_t) { return false; }
inline uint64_t entries() { return 0; }
}  // namespace
}  // namespace pianorsc
#endif  // KERNEL

#endif
