// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Ownership and failure-rollback rules for NativeUfs hostBringUp().
// Pure state machine (no kernel headers or MMIO) so host tests verify every
// failure stage and both quiesce outcomes under ASan+UBSan.

namespace ufs_lifecycle {

struct State {
  bool hcMapped = false;
  bool lockAllocated = false;
  bool dmaAllocated = false;
  bool slotsInitialized = false;
  bool smmuMapped = false;
  bool listDmaAllocated = false;
  bool regionBAllocated = false;
  bool queueProgrammed = false;
};

struct RollbackPlan {
  bool quiesceQueue = false;
  bool releaseRegionB = false;
  bool releaseListDma = false;
  bool releaseDma = false;
  bool resetSlots = false;
  bool unmapSmmu = false;
  bool unmapHc = false;
  bool freeLock = false;
  bool markTransportDown = false;
  bool dmaRetained = false;
};

static inline RollbackPlan planRollback (const State &state, bool quiesceOk)
{
  RollbackPlan plan;
  if (state.queueProgrammed) {
    plan.quiesceQueue = true;
    if (!quiesceOk) {
      // The controller may still fetch from DMA physical pages: retain all
      // DMA buffers, mappings, and the pool lock, and refuse future retries.
      plan.markTransportDown = true;
      plan.dmaRetained = state.dmaAllocated || state.listDmaAllocated || state.regionBAllocated;
      return plan;
    }
  }
  plan.releaseRegionB = state.regionBAllocated;
  plan.releaseListDma = state.listDmaAllocated;
  plan.releaseDma = state.dmaAllocated;
  plan.resetSlots = state.slotsInitialized;
  plan.unmapSmmu = state.smmuMapped;
  plan.unmapHc = state.hcMapped;
  plan.freeLock = state.lockAllocated;
  return plan;
}

template <class Ops>
static inline RollbackPlan executeRollback (const State &state, Ops &ops)
{
  bool quiesceOk = true;
  if (state.queueProgrammed) quiesceOk = ops.quiesceQueue ();
  const RollbackPlan plan = planRollback (state, quiesceOk);
  if (plan.markTransportDown) ops.markTransportDown ();
  if (plan.releaseRegionB) ops.releaseRegionB ();
  if (plan.releaseListDma) ops.releaseListDma ();
  if (plan.releaseDma) ops.releaseDma ();
  if (plan.resetSlots) ops.resetSlots ();
  if (plan.unmapSmmu) ops.unmapSmmu ();
  if (plan.unmapHc) ops.unmapHc ();
  if (plan.freeLock) ops.freeLock ();
  return plan;
}

}  // namespace ufs_lifecycle
