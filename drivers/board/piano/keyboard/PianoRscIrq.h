// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge to drivers/common/include/Sm8750RscIrq.h.
#ifndef PIANO_RSC_IRQ_H
#define PIANO_RSC_IRQ_H

#include "../../../common/include/Sm8750RscIrq.h"

#define PIANO_RSC_IRQ_ARG SM8750_RSC_IRQ_ARG

typedef Sm8750RscGuard PianoRscGuard;

static inline void pianoRscDelivered(PianoRscGuard *g) { sm8750RscDelivered(g); }
static inline int pianoRscMissed(PianoRscGuard *g, uint32_t limit) { return sm8750RscMissed(g, limit); }
static inline int pianoRscWaitStep(int irqLive, int guardDead, uint32_t sliceMs, uint32_t remainingMs, uint32_t *waitMs)
{
  return sm8750RscWaitStep(irqLive, guardDead, sliceMs, remainingMs, waitMs);
}

#ifdef KERNEL
static inline void piano_rsc_irq_start() { sm8750_rsc_irq_start(); }
static inline bool piano_rsc_irq_arm(uint32_t b) { return sm8750_rsc_irq_arm(b); }
static inline void piano_rsc_irq_disarm() { sm8750_rsc_irq_disarm(); }
static inline void piano_rsc_irq_finish(uint32_t c) { sm8750_rsc_irq_finish(c); }

namespace pianorsc {
namespace {
using sm8750rsc::entries;
using sm8750rsc::live;
using sm8750rsc::now;
using sm8750rsc::wait;
}  // namespace
}  // namespace pianorsc
#endif  // KERNEL

#endif
