// SPDX-License-Identifier: BSD-2-Clause-Patent
// Owned runtime lifecycle state machine and atomic charge-configuration store for Sm8750Power / PianoPower.
// Pure C++ (no IOKit headers) so host tests verify stop ordering, double-start guards,
// retain/release balance, and multi-field configuration snapshots under ASan+UBSan.
#pragma once
#include <stdint.h>
#include "ChargeModel.h"
#include "SmcChargeLimit.h"

namespace sm8750power {

enum class PowerLifecycle : uint8_t {
    Stopped = 0,
    Starting,
    Running,
    Stopping,
};

struct StopPlan {
    bool runQuiesce = false;
    bool waitWorker = false;
    bool clearSnapshotLock = false;
};

// Lifecycle contract (all transitions serialized under runtime.lock):
//   Stopped -> Starting -> Running -> Stopping (quiesce) -> Stopping (exitRequested) -> Stopped
// - snapshotLock and runtime.lock are NEVER freed once exposed to cross-driver readers
//   (Sm8750UsbcObservation, PumpLink, PenLink, AppleSMCBridge) or ADSP callbacks (link/receive).
// - stop() clears snapshotLock so new external readers immediately bail out, leaves the worker
//   running while quiesceMca(true) completes withdrawal, then requests worker exit and waits
//   for workerExited before clearing runtime.service and balancing service->release().
// - If waiting for worker exit times out, runtime.service and the retain stay held to avoid UAF.
class LifecycleController {
public:
    bool beginStart() {
        if (state_ != PowerLifecycle::Stopped) return false;
        state_ = PowerLifecycle::Starting;
        exitRequested_ = false;
        workerStarted_ = false;
        workerExited_ = false;
        retained_ = false;
        return true;
    }

    void setWorkerStarted(bool started) {
        workerStarted_ = started;
        if (started) workerExited_ = false;
    }

    void setRetained(bool retained) { retained_ = retained; }

    bool takeRetained() {
        const bool had = retained_;
        retained_ = false;
        return had;
    }

    void markRunning() {
        if (state_ == PowerLifecycle::Starting) state_ = PowerLifecycle::Running;
    }

    void abortStartBeforeWorker() {
        if (state_ != PowerLifecycle::Starting || workerStarted_) return;
        state_ = PowerLifecycle::Stopped;
        exitRequested_ = false;
        workerExited_ = false;
        retained_ = false;
    }

    void beginStartRollback() {
        if (state_ != PowerLifecycle::Starting) return;
        state_ = PowerLifecycle::Stopping;
        exitRequested_ = true;
    }

    StopPlan beginStop() {
        StopPlan plan{};
        if (state_ == PowerLifecycle::Stopped) return plan;
        const bool wasRunning = (state_ == PowerLifecycle::Running);
        const bool wasStopping = (state_ == PowerLifecycle::Stopping);
        state_ = PowerLifecycle::Stopping;
        if (!wasStopping) {
            plan.clearSnapshotLock = true;
            plan.runQuiesce = wasRunning;
        }
        plan.waitWorker = workerStarted_ && !workerExited_;
        return plan;
    }

    void requestWorkerExit() {
        if (state_ == PowerLifecycle::Stopping && workerStarted_) exitRequested_ = true;
    }

    void markWorkerExited() {
        if (workerStarted_) workerExited_ = true;
    }

    void finishStop() {
        if (workerStarted_ && !workerExited_) return;
        state_ = PowerLifecycle::Stopped;
        exitRequested_ = false;
        workerStarted_ = false;
        workerExited_ = false;
    }

    PowerLifecycle state() const { return state_; }
    bool acceptsRequests() const { return state_ == PowerLifecycle::Running; }
    bool acceptsCallbacks() const {
        return state_ == PowerLifecycle::Starting || state_ == PowerLifecycle::Running;
    }
    bool exitRequested() const { return exitRequested_; }
    bool workerStarted() const { return workerStarted_; }
    bool workerExited() const { return workerExited_; }
    bool isRetained() const { return retained_; }

private:
    PowerLifecycle state_ = PowerLifecycle::Stopped;
    bool exitRequested_ = false;
    bool workerStarted_ = false;
    bool workerExited_ = false;
    bool retained_ = false;
};

// Complete consistent snapshot of requested charge policy/controls consumed by McaWorker
// as the single decision and hardware-execution writer.
struct ChargeRequestSnapshot {
    uint32_t generation = 0;
    uint32_t limitPct = 0;     // 0 or 55..100
    uint8_t chlsFlags = 0;     // CHLS byte 1
    bool manualBypass = false;
    bool inputSuspend = false;
    bool pdStop = false;
    bool refreshPending = false;

    bool stopRequested() const { return pdStop || inputSuspend; }
    uint64_t packedSmcState() const {
        return sm8750power::packSmcChargeState(limitPct, chlsFlags);
    }
};

// All mutators and snapshot() / consumeRefresh() run under runtime.lock.
// smcChargeStateAtomic() mirrors (limitPct, chlsFlags) in a single 64-bit atomic
// for the lock-free AppleSMC read path (piano_power_charge_state).
class ChargeConfigStore {
public:
    void reset(uint32_t bootLimitPct, uint8_t bootFlags = 0) {
        state_ = ChargeRequestSnapshot{};
        state_.limitPct = sm8750power::validSmcChargeLimit(bootLimitPct) ? bootLimitPct : 0u;
        state_.chlsFlags = (state_.limitPct == 0 || state_.limitPct == pianopower::ChargeModel::kLimitMax) ? 0u : bootFlags;
        state_.generation = 1u;
        publishSmcAtomic();
    }

    bool setSmcLimit(uint32_t percent, uint8_t flags) {
        if (!sm8750power::validSmcChargeLimit(percent)) return false;
        state_.limitPct = percent;
        state_.chlsFlags = flags;
        state_.refreshPending = true;
        ++state_.generation;
        publishSmcAtomic();
        return true;
    }

    // Returns true when immediate control withdrawal is required (inputSuspend).
    // Limit and bypass take effect seamlessly on the next poll without dropping an active 9 V / ICL session.
    bool applyControlUpdate(bool hasLimit, uint32_t limitPct,
                            bool hasBypass, bool bypass,
                            bool hasSuspend, bool suspend) {
        if (hasLimit) {
            state_.limitPct = limitPct;
            if (limitPct == 0 || limitPct == pianopower::ChargeModel::kLimitMax) state_.chlsFlags = 0;
            publishSmcAtomic();
        }
        if (hasBypass) state_.manualBypass = bypass;
        if (hasSuspend) state_.inputSuspend = suspend;
        state_.refreshPending = true;
        ++state_.generation;
        return hasSuspend;
    }

    bool setPdStop(bool stop) {
        if (state_.pdStop == stop) return false;
        state_.pdStop = stop;
        state_.refreshPending = true;
        ++state_.generation;
        return true;
    }

    void requestRefresh() {
        state_.refreshPending = true;
        ++state_.generation;
    }

    ChargeRequestSnapshot snapshot() const { return state_; }

    ChargeRequestSnapshot consumeRefresh() {
        const ChargeRequestSnapshot snap = state_;
        state_.refreshPending = false;
        return snap;
    }

    uint64_t smcChargeStateAtomic() const {
        return __atomic_load_n(&smcStateAtomic_, __ATOMIC_RELAXED);
    }

private:
    void publishSmcAtomic() {
        __atomic_store_n(&smcStateAtomic_, state_.packedSmcState(), __ATOMIC_RELAXED);
    }

    ChargeRequestSnapshot state_{};
    uint64_t smcStateAtomic_ = 0;
};

}  // namespace sm8750power
