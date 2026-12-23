// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for PianoPower LifecycleController and ChargeConfigStore (ASan+UBSan).
#include <assert.h>
#include <stdio.h>
#include "Sm8750PowerState.h"

using sm8750power::ChargeConfigStore;
using sm8750power::ChargeRequestSnapshot;
using sm8750power::LifecycleController;
using sm8750power::PowerLifecycle;
using sm8750power::StopPlan;

static void testLifecycleNormalAndStopOrder() {
    LifecycleController lc;
    assert(lc.state() == PowerLifecycle::Stopped);
    assert(!lc.acceptsRequests());
    assert(!lc.acceptsCallbacks());
    assert(!lc.exitRequested());

    // Start succeeds once; double start is rejected in Starting, Running, and Stopping.
    assert(lc.beginStart());
    assert(!lc.beginStart());
    assert(lc.state() == PowerLifecycle::Starting);
    assert(!lc.acceptsRequests());
    assert(lc.acceptsCallbacks());

    lc.setWorkerStarted(true);
    lc.setRetained(true);
    lc.markRunning();
    assert(lc.state() == PowerLifecycle::Running);
    assert(lc.acceptsRequests());
    assert(lc.acceptsCallbacks());
    assert(!lc.beginStart());

    // Stop enters quiesce phase first (callbacks/requests rejected, worker NOT asked to exit yet).
    const StopPlan p1 = lc.beginStop();
    assert(p1.clearSnapshotLock);
    assert(p1.runQuiesce);
    assert(p1.waitWorker);
    assert(lc.state() == PowerLifecycle::Stopping);
    assert(!lc.acceptsRequests());
    assert(!lc.acceptsCallbacks());
    assert(!lc.exitRequested());
    assert(!lc.beginStart());

    // Idempotent second beginStop() does not re-trigger quiesce or clearSnapshotLock.
    const StopPlan p2 = lc.beginStop();
    assert(!p2.clearSnapshotLock);
    assert(!p2.runQuiesce);
    assert(p2.waitWorker);

    // Cannot finishStop() while worker has not exited (prevents clearing service / UAF).
    lc.finishStop();
    assert(lc.state() == PowerLifecycle::Stopping);
    assert(lc.isRetained());

    // After quiesceMca completes, request worker exit and wait until markWorkerExited.
    lc.requestWorkerExit();
    assert(lc.exitRequested());
    lc.markWorkerExited();
    assert(lc.workerExited());

    // Retain is released at most once.
    assert(lc.takeRetained());
    assert(!lc.takeRetained());

    lc.finishStop();
    assert(lc.state() == PowerLifecycle::Stopped);
    assert(!lc.exitRequested());
    assert(!lc.workerStarted());
    assert(!lc.workerExited());

    // Clean restart after full stop.
    assert(lc.beginStart());
    lc.abortStartBeforeWorker();
    assert(lc.state() == PowerLifecycle::Stopped);
}

static void testLifecycleStartFailures() {
    LifecycleController lc;

    // Failure before worker starts cleanly resets to Stopped.
    assert(lc.beginStart());
    lc.abortStartBeforeWorker();
    assert(lc.state() == PowerLifecycle::Stopped);
    assert(!lc.isRetained());

    // Failure after worker started (e.g. ADSP channel registration failed) rolls back via exit wait.
    assert(lc.beginStart());
    lc.setWorkerStarted(true);
    lc.abortStartBeforeWorker(); // refused while worker is running
    assert(lc.state() == PowerLifecycle::Starting);

    lc.beginStartRollback();
    assert(lc.state() == PowerLifecycle::Stopping);
    assert(lc.exitRequested());
    assert(!lc.acceptsRequests());
    assert(!lc.acceptsCallbacks());

    lc.finishStop(); // still blocked until worker exits
    assert(lc.state() == PowerLifecycle::Stopping);
    lc.markWorkerExited();
    lc.finishStop();
    assert(lc.state() == PowerLifecycle::Stopped);
    assert(!lc.isRetained());

    // Stopping from Stopped is a safe no-op.
    const StopPlan noop = lc.beginStop();
    assert(!noop.clearSnapshotLock && !noop.runQuiesce && !noop.waitWorker);
}

static void testLifecycleConcurrentStopDuringStart() {
    LifecycleController lc;
    assert(lc.beginStart());
    lc.setWorkerStarted(true);

    // Concurrent stop() intervenes while start() is inside sm8750_adsp_channel().
    const StopPlan stopPlan = lc.beginStop();
    assert(stopPlan.clearSnapshotLock);
    assert(!stopPlan.runQuiesce);
    assert(stopPlan.waitWorker);
    assert(lc.state() == PowerLifecycle::Stopping);
    assert(!lc.acceptsCallbacks());
    assert(!lc.acceptsRequests());

    // stop() requests worker exit (waking &runtime.registered too) without taking a retain.
    lc.requestWorkerExit();
    assert(lc.exitRequested());
    assert(!lc.takeRetained());

    // When start() returns from sm8750_adsp_channel(), markRunning() must NOT leave Stopping.
    lc.markRunning();
    assert(lc.state() == PowerLifecycle::Stopping);
    assert(!lc.acceptsRequests());
    assert(!lc.isRetained());

    // Worker observes exitRequested and exits; finishStop() cleanly returns to Stopped (never stuck).
    lc.markWorkerExited();
    lc.finishStop();
    assert(lc.state() == PowerLifecycle::Stopped);
    assert(!lc.exitRequested());
    assert(!lc.workerStarted());
    assert(!lc.workerExited());
    assert(!lc.isRetained());

    // Subsequent start() succeeds cleanly.
    assert(lc.beginStart());
    lc.abortStartBeforeWorker();
    assert(lc.state() == PowerLifecycle::Stopped);
}

static void testLifecycleDeferredFinalizeAfterTimeout() {
    // Path A: stop() times out while worker is still running, then worker exits later and finalizes.
    {
        LifecycleController lc;
        int releases = 0;
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();

        const StopPlan p1 = lc.beginStop();
        assert(p1.clearSnapshotLock && p1.runQuiesce && p1.waitWorker && !p1.finalizeNow);
        lc.requestWorkerExit();
        // Simulated timeout: do NOT call finishStop(); defer finalize to exiting worker.
        lc.deferFinalize();
        assert(lc.deferredFinalize());
        assert(lc.state() == PowerLifecycle::Stopping);
        assert(lc.isRetained());
        assert(!lc.beginStart());

        // Worker later exits and becomes responsible for finalizing and releasing exactly once.
        assert(lc.finishWorkerExit());
        if (lc.takeRetained()) ++releases;
        lc.finishStop();
        assert(releases == 1);
        assert(!lc.isRetained());
        assert(!lc.deferredFinalize());
        assert(lc.state() == PowerLifecycle::Stopped);

        // Subsequent stop() is a no-op; no double release.
        const StopPlan after = lc.beginStop();
        assert(!after.waitWorker && !after.finalizeNow && !after.runQuiesce);
        if (lc.takeRetained()) ++releases;
        assert(releases == 1);

        // Clean restart succeeds.
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.markRunning();
        assert(lc.state() == PowerLifecycle::Running);
    }

    // Path B: timeout followed by worker exiting without finalizing, then second stop() finalizes once.
    {
        LifecycleController lc;
        int releases = 0;
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();

        const StopPlan p1 = lc.beginStop();
        assert(p1.waitWorker);
        lc.requestWorkerExit();
        lc.deferFinalize();

        // Worker exits at the boundary after timeout before second stop() acquires lock.
        const StopPlan p2 = lc.beginStop();
        assert(!p2.runQuiesce && !p2.clearSnapshotLock);
        // If worker had not yet called finishWorkerExit(), mark exited and finalize on p2.
        lc.markWorkerExited();
        const StopPlan p3 = lc.beginStop();
        assert(!p3.waitWorker && p3.finalizeNow);
        if (lc.takeRetained()) ++releases;
        lc.finishStop();
        assert(releases == 1);
        assert(!lc.isRetained());
        assert(!lc.deferredFinalize());
        assert(lc.state() == PowerLifecycle::Stopped);
        assert(lc.beginStart());
        lc.markRunning();
        assert(lc.state() == PowerLifecycle::Running);
    }

    // Path C: worker exits while stop() is still waiting (not deferred); stopper alone releases once.
    {
        LifecycleController lc;
        int releases = 0;
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();

        (void)lc.beginStop();
        lc.requestWorkerExit();
        assert(!lc.finishWorkerExit()); // not deferred: worker leaves finalization to stopper
        assert(lc.workerExited());
        assert(lc.isRetained());
        if (lc.takeRetained()) ++releases;
        lc.finishStop();
        assert(releases == 1);
        assert(lc.state() == PowerLifecycle::Stopped);
    }

    // Path D: worker exits at the exact timeout boundary (re-check workerExited() observes true
    // and finalizes immediately without leaving Stopping or retained_ set).
    {
        LifecycleController lc;
        int releases = 0;
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();

        const StopPlan p = lc.beginStop();
        assert(p.waitWorker && !p.finalizeNow);
        lc.requestWorkerExit();

        // Simulate waitForWorkerExitLocked() receiving THREAD_TIMED_OUT right after worker set exited.
        const bool timedOut = true;
        assert(!lc.finishWorkerExit()); // not deferred yet
        const bool exitedAtTimeout = timedOut ? lc.workerExited() : true;
        assert(exitedAtTimeout);
        if (exitedAtTimeout) {
            if (lc.takeRetained()) ++releases;
            lc.finishStop();
        } else {
            lc.deferFinalize();
        }
        assert(releases == 1);
        assert(!lc.deferredFinalize());
        assert(!lc.isRetained());
        assert(lc.state() == PowerLifecycle::Stopped);
    }
}

static void testLifecycleStopBeforeWorkerStartAndStaleStop2() {
    // Race 1: stop() arrives during Starting && !workerStarted_.
    // Neither Stop #1 nor Stop #2 may finalize early; start() observes Stopping before launching
    // the worker, finalizes back to Stopped without launching an orphan thread, and next start() works.
    {
        LifecycleController lc;
        assert(lc.beginStart());
        assert(lc.state() == PowerLifecycle::Starting && !lc.workerStarted());

        const StopPlan s1 = lc.beginStop();
        assert(s1.clearSnapshotLock && !s1.runQuiesce && !s1.waitWorker && !s1.finalizeNow);
        assert(lc.state() == PowerLifecycle::Stopping);
        assert(lc.startPendingFinalize());
        assert(!lc.canFinalizeStop());

        // Second concurrent stop() while start() still holds init phase must also stay hands-off.
        const StopPlan s2 = lc.beginStop();
        assert(!s2.clearSnapshotLock && !s2.runQuiesce && !s2.waitWorker && !s2.finalizeNow);
        assert(!lc.canFinalizeStop());

        // start() re-acquires lock before setWorkerStarted(true), sees state != Starting, and finalizes.
        assert(lc.state() != PowerLifecycle::Starting);
        assert(!lc.workerStarted());
        lc.finishStop();
        assert(lc.state() == PowerLifecycle::Stopped);
        assert(!lc.startPendingFinalize());
        assert(!lc.isRetained());

        // Subsequent start() succeeds cleanly.
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();
        assert(lc.state() == PowerLifecycle::Running);
    }

    // Race 2: Stop #1 times out and defers; Stop #2 captures stale plan.waitWorker=true and unlocks;
    // worker finishes deferred finalize and a new session starts; Stop #2 re-acquires lock and must
    // inspect live state (not stale plan.waitWorker), never clearing new session state or waiting.
    {
        LifecycleController lc;
        int releases = 0;
        int up = 1;
        int count = 3;
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();

        // Stop #1 times out and defers finalization to worker.
        const StopPlan s1 = lc.beginStop();
        assert(s1.waitWorker);
        lc.requestWorkerExit();
        lc.deferFinalize();

        // Stop #2 grabs stale plan.waitWorker=true and unlocks.
        const StopPlan s2 = lc.beginStop();
        assert(s2.waitWorker);

        // Worker completes deferred finalize while Stop #2 is unlocked.
        assert(lc.finishWorkerExit());
        if (lc.takeRetained()) ++releases;
        lc.finishStop();
        assert(releases == 1 && lc.state() == PowerLifecycle::Stopped);

        // New session starts (or stays Stopped); Stop #2 re-acquires lock.
        assert(lc.beginStart());
        lc.setWorkerStarted(true);
        lc.setRetained(true);
        lc.markRunning();
        up = 1;
        count = 7;

        const bool shouldWait = (lc.state() == PowerLifecycle::Stopping &&
                                 lc.workerStarted() &&
                                 !lc.workerExited());
        const bool shouldFinalize = lc.canFinalizeStop();
        assert(!shouldWait);
        assert(!shouldFinalize);
        // Live session state is completely untouched.
        assert(lc.state() == PowerLifecycle::Running);
        assert(lc.isRetained());
        assert(up == 1 && count == 7);
        assert(releases == 1);
    }
}

static void testChargeConfigAtomicSnapshots() {
    ChargeConfigStore store;
    store.reset(80, 0x05);
    const ChargeRequestSnapshot s0 = store.snapshot();
    assert(s0.generation == 1u);
    assert(s0.limitPct == 80u);
    assert(s0.chlsFlags == 0x05u);
    assert(!s0.manualBypass && !s0.inputSuspend && !s0.pdStop && !s0.refreshPending);
    assert(!s0.stopRequested());
    assert(store.smcChargeStateAtomic() == s0.packedSmcState());

    // Invalid boot limit sanitizes to 0 and clears CHLS flags.
    store.reset(42, 0x07);
    assert(store.snapshot().limitPct == 0u);
    assert(store.snapshot().chlsFlags == 0u);

    // Invalid SMC limit is rejected without bumping generation.
    store.reset(80, 0x03);
    const uint32_t g0 = store.snapshot().generation;
    assert(!store.setSmcLimit(10, 0x01));
    assert(store.snapshot().generation == g0);

    // Valid SMC limit updates both snapshot and atomic mirror.
    assert(store.setSmcLimit(85, 0x09));
    const ChargeRequestSnapshot s1 = store.snapshot();
    assert(s1.generation == g0 + 1u);
    assert(s1.limitPct == 85u);
    assert(s1.chlsFlags == 0x09u);
    assert(s1.refreshPending);
    assert(store.smcChargeStateAtomic() == s1.packedSmcState());

    // Multi-field control update preserves CHLS flags for 55..99 and does NOT request immediate withdraw.
    assert(!store.applyControlUpdate(true, 80, true, true, false, false));
    const ChargeRequestSnapshot s2 = store.snapshot();
    assert(s2.generation == s1.generation + 1u);
    assert(s2.limitPct == 80u);
    assert(s2.chlsFlags == 0x09u);
    assert(s2.manualBypass);
    assert(!s2.inputSuspend);
    assert(s2.refreshPending);
    assert(store.smcChargeStateAtomic() == s2.packedSmcState());

    // consumeRefresh clears only refreshPending, preserving generation and all config fields.
    const ChargeRequestSnapshot consumed = store.consumeRefresh();
    assert(consumed.refreshPending);
    assert(consumed.generation == s2.generation);
    assert(!store.snapshot().refreshPending);
    assert(store.snapshot().generation == s2.generation);
    assert(store.snapshot().limitPct == 80u && store.snapshot().manualBypass);

    // Setting limit to 100 or 0 clears CHLS flags.
    assert(!store.applyControlUpdate(true, 100, false, false, false, false));
    assert(store.snapshot().limitPct == 100u && store.snapshot().chlsFlags == 0u);
    assert(store.smcChargeStateAtomic() == store.snapshot().packedSmcState());

    // inputSuspend requests immediate withdrawal.
    assert(store.applyControlUpdate(false, 0, false, false, true, true));
    assert(store.snapshot().inputSuspend && store.snapshot().stopRequested());

    // Clearing inputSuspend leaves pdStop independently authoritative.
    assert(store.setPdStop(true));
    assert(!store.setPdStop(true)); // duplicate is a no-op
    assert(store.applyControlUpdate(false, 0, false, false, true, false));
    assert(!store.snapshot().inputSuspend);
    assert(store.snapshot().pdStop && store.snapshot().stopRequested());

    // requestRefresh bumps generation and sets refreshPending without touching policy.
    const uint32_t gBefore = store.snapshot().generation;
    store.requestRefresh();
    assert(store.snapshot().generation == gBefore + 1u);
    assert(store.snapshot().refreshPending);
    assert(store.snapshot().pdStop);
}

int main() {
    testLifecycleNormalAndStopOrder();
    testLifecycleStartFailures();
    testLifecycleConcurrentStopDuringStart();
    testLifecycleDeferredFinalizeAfterTimeout();
    testLifecycleStopBeforeWorkerStartAndStaleStop2();
    testChargeConfigAtomicSnapshots();
    puts("power_state: OK");
    return 0;
}
