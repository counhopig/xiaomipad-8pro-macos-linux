// SPDX-License-Identifier: BSD-2-Clause-Patent
// Owned worker-thread lifecycle state machine for Sm8750Bluetooth.
// Pure C++ (no IOKit or STL headers) so host tests verify start rollback,
// stop ordering, timeout deferral, idempotent stop(), and strictly-once
// resource destruction and retain/release balance under ASan+UBSan.
#pragma once
#include <stdint.h>

namespace sm8750bt {

enum class BtLifecycleState : uint8_t {
  Stopped = 0,
  Starting,
  Running,
  Stopping,
};

struct BtStopPlan {
  bool signalStop = false;
  bool waitWorker = false;
  bool finalizeNow = false;
};

struct BtFinalizeActions {
  bool destroyResources = false;
  bool releaseService = false;
};

// Lifecycle contract (all transitions serialized under fLifecycleLock, which is
// allocated in start() and freed ONLY in free() — never in stop()):
//   Stopped -> Starting -> Running -> Stopping -> Stopped
// - start() calls beginWorkerLaunch() and retains the IOService BEFORE
//   launching the worker thread (releasing immediately if thread start fails).
// - stop() signals stopRequested_, wakes any interruptible sleep and the UART
//   wait event, and waits up to a bounded deadline for workerExited_.
// - If waiting times out before workerExited_, stop() calls deferFinalize()
//   and leaves fUartIrq, transport sysctls, fShim, and the worker's service
//   reference alive so the worker finishes teardown cleanly on exit (zero UAF,
//   zero double-destroy, zero double-release).
class BtWorkerLifecycle {
 public:
  bool beginStart() {
    if (state_ != BtLifecycleState::Stopped) return false;
    state_ = BtLifecycleState::Starting;
    stopRequested_ = false;
    workerStarted_ = false;
    workerExited_ = false;
    retained_ = false;
    resourcesDestroyed_ = false;
    deferredFinalize_ = false;
    startPendingFinalize_ = false;
    return true;
  }

  void setRetained(bool retained) { retained_ = retained; }

  bool beginWorkerLaunch() {
    if (state_ != BtLifecycleState::Starting) return false;
    workerStarted_ = true;
    workerExited_ = false;
    startPendingFinalize_ = false;
    return true;
  }

  void markRunning() {
    if (state_ == BtLifecycleState::Starting) state_ = BtLifecycleState::Running;
  }

  BtFinalizeActions abortStartBeforeWorker() {
    BtFinalizeActions act{};
    if (workerStarted_) return act;
    if (state_ == BtLifecycleState::Stopping) return finalizeStopped();
    if (state_ != BtLifecycleState::Starting) return act;
    if (retained_) {
      retained_ = false;
      act.releaseService = true;
    }
    state_ = resetFlags_();
    return act;
  }

  BtFinalizeActions finishThreadStartFailure() {
    BtFinalizeActions act{};
    workerStarted_ = false;
    if (state_ == BtLifecycleState::Stopping) return finalizeStopped();
    if (retained_) {
      retained_ = false;
      act.releaseService = true;
    }
    state_ = resetFlags_();
    return act;
  }

  BtStopPlan beginStop() {
    BtStopPlan plan{};
    if (state_ == BtLifecycleState::Stopped) return plan;
    const bool wasStarting = (state_ == BtLifecycleState::Starting);
    state_ = BtLifecycleState::Stopping;
    if (!stopRequested_) {
      stopRequested_ = true;
      plan.signalStop = true;
    }
    if (wasStarting && !workerStarted_) startPendingFinalize_ = true;
    plan.waitWorker = workerStarted_ && !workerExited_;
    plan.finalizeNow = !startPendingFinalize_ && (!workerStarted_ || workerExited_);
    return plan;
  }

  bool shouldWaitForWorker() const {
    return state_ == BtLifecycleState::Stopping && workerStarted_ && !workerExited_;
  }

  bool canFinalizeStop() const {
    return state_ == BtLifecycleState::Stopping &&
           !startPendingFinalize_ &&
           (!workerStarted_ || workerExited_);
  }

  void deferFinalize() {
    if (state_ == BtLifecycleState::Stopping && workerStarted_ && !workerExited_) {
      deferredFinalize_ = true;
    }
  }

  // Marks the worker exited. If stop() already timed out and deferred teardown,
  // finalizes under the same lock acquisition and returns the cleanup actions.
  BtFinalizeActions finishWorkerExit() {
    BtFinalizeActions act{};
    if (workerStarted_) workerExited_ = true;
    if (state_ == BtLifecycleState::Stopping && deferredFinalize_) {
      return finalizeStopped();
    }
    return act;
  }

  BtFinalizeActions finalizeStopped() {
    BtFinalizeActions act{};
    if (workerStarted_ && !workerExited_) return act;
    if (!resourcesDestroyed_) {
      resourcesDestroyed_ = true;
      act.destroyResources = true;
    }
    if (retained_) {
      retained_ = false;
      act.releaseService = true;
    }
    state_ = resetFlags_();
    return act;
  }

  bool claimResourceDestroy() {
    if (resourcesDestroyed_) return false;
    resourcesDestroyed_ = true;
    return true;
  }

  BtLifecycleState state() const { return state_; }
  bool stopRequested() const { return stopRequested_; }
  bool workerStarted() const { return workerStarted_; }
  bool workerExited() const { return workerExited_; }
  bool isRetained() const { return retained_; }
  bool resourcesDestroyed() const { return resourcesDestroyed_; }
  bool deferredFinalize() const { return deferredFinalize_; }
  bool startPendingFinalize() const { return startPendingFinalize_; }

 private:
  BtLifecycleState resetFlags_() {
    stopRequested_ = false;
    workerStarted_ = false;
    workerExited_ = false;
    deferredFinalize_ = false;
    startPendingFinalize_ = false;
    return BtLifecycleState::Stopped;
  }

  BtLifecycleState state_ = BtLifecycleState::Stopped;
  bool stopRequested_ = false;
  bool workerStarted_ = false;
  bool workerExited_ = false;
  bool retained_ = false;
  bool resourcesDestroyed_ = false;
  bool deferredFinalize_ = false;
  bool startPendingFinalize_ = false;
};

}  // namespace sm8750bt
