// SPDX-License-Identifier: BSD-2-Clause-Patent
// Multi-threaded ASan+UBSan lifecycle tests for Sm8750Bluetooth worker teardown
// (BtWorkerLifecycle): normal start/stop, thread-start failure, slow worker
// timeout with deferred teardown, idempotent stop(), concurrent stop during
// start/failure, and multi-waiter wakeup.
#include <cassert>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
#include "BtWorkerLifecycle.h"

namespace {

using sm8750bt::BtFinalizeActions;
using sm8750bt::BtLifecycleState;
using sm8750bt::BtStopPlan;
using sm8750bt::BtWorkerLifecycle;

struct FakeIrq {
  std::atomic<uint32_t> wakeGen{0};
  std::atomic<int> masks{0};
  std::atomic<bool> alive{true};
  std::mutex wakeMu;
  std::condition_variable wakeCv;

  void kick() {
    assert(alive.load(std::memory_order_acquire));
    wakeGen.fetch_add(1u, std::memory_order_seq_cst);
    wakeCv.notify_all();
  }
  void mask() {
    assert(alive.load(std::memory_order_acquire));
    masks.fetch_add(1, std::memory_order_acq_rel);
  }
  void touch() {
    assert(alive.load(std::memory_order_acquire));
  }
};

struct FakeShim {
  std::atomic<uint64_t> ticks{0};
  std::atomic<bool> alive{true};

  void work() {
    assert(alive.load(std::memory_order_acquire));
    ticks.fetch_add(1, std::memory_order_acq_rel);
  }
};

struct BtHarness {
  std::mutex lifecycleMu;
  std::condition_variable stopCv;
  std::condition_variable exitCv;
  BtWorkerLifecycle lifecycle;

  std::mutex lockMu;
  std::atomic<bool> gStopRequested{false};
  std::atomic<bool> gAbort{false};
  std::atomic<bool> lockFreed{false};

  std::atomic<int> refs{1};
  std::atomic<int> retains{0};
  std::atomic<int> releases{0};
  std::atomic<int> irqDestroys{0};
  std::atomic<int> sysctlUnregs{0};
  std::atomic<int> shimDestroys{0};

  FakeIrq *irq = nullptr;
  FakeShim *shim = nullptr;
  bool transport = false;
  std::atomic<bool> workerInSlowWork{false};
  std::atomic<bool> releaseSlowWorker{false};
  std::atomic<bool> workerFinished{false};
  std::thread workerThread;

  void retain() {
    retains.fetch_add(1, std::memory_order_acq_rel);
    refs.fetch_add(1, std::memory_order_acq_rel);
  }

  void release() {
    releases.fetch_add(1, std::memory_order_acq_rel);
    const int prev = refs.fetch_sub(1, std::memory_order_acq_rel);
    assert(prev >= 1);
  }

  bool stopRequested() const {
    return gStopRequested.load(std::memory_order_seq_cst);
  }

  void destroyResources() {
    if (irq) {
      irq->mask();
      irq->alive.store(false, std::memory_order_release);
      delete irq;
      irq = nullptr;
      irqDestroys.fetch_add(1, std::memory_order_acq_rel);
    }
    if (transport) {
      sysctlUnregs.fetch_add(1, std::memory_order_acq_rel);
      transport = false;
    }
    if (shim) {
      shim->alive.store(false, std::memory_order_release);
      delete shim;
      shim = nullptr;
      shimDestroys.fetch_add(1, std::memory_order_acq_rel);
    }
  }

  void sleepInterruptibleMs(int ms) {
    if (ms <= 0 || stopRequested()) return;
    std::unique_lock<std::mutex> ul(lifecycleMu);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    stopCv.wait_until(ul, deadline, [&] { return lifecycle.stopRequested(); });
  }

  void finishWorker() {
    BtFinalizeActions act{};
    {
      std::lock_guard<std::mutex> g(lifecycleMu);
      act = lifecycle.finishWorkerExit();
      exitCv.notify_all();
    }
    if (act.destroyResources) destroyResources();
    if (act.releaseService) release();
    workerFinished.store(true, std::memory_order_release);
  }

  void workerBody(bool blockOnGate, int exitDelayMs) {
    if (stopRequested()) {
      finishWorker();
      return;
    }
    // Exercise interruptible initial sleep (must wake immediately on stop).
    sleepInterruptibleMs(5);
    while (!stopRequested()) {
      {
        std::lock_guard<std::mutex> g(lockMu);
        if (stopRequested()) break;
        shim->work();
        irq->touch();
      }
      if (blockOnGate) {
        workerInSlowWork.store(true, std::memory_order_release);
        while (!releaseSlowWorker.load(std::memory_order_acquire)) {
          // Keep touching resources to prove stop() did NOT destroy them early!
          shim->work();
          irq->touch();
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        blockOnGate = false;
      } else {
        std::unique_lock<std::mutex> ul(irq->wakeMu);
        const uint32_t obs = irq->wakeGen.load(std::memory_order_seq_cst);
        if (!stopRequested() && irq->wakeGen.load(std::memory_order_seq_cst) == obs) {
          irq->wakeCv.wait_for(ul, std::chrono::milliseconds(5));
        }
      }
    }
    if (exitDelayMs > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(exitDelayMs));
      // Still alive while worker finishes teardown!
      shim->work();
      irq->touch();
    }
    finishWorker();
  }

  bool start(bool failThreadStart = false, bool blockOnGate = false, int exitDelayMs = 0,
             std::atomic<bool> *beforeLaunchFlag = nullptr,
             std::atomic<bool> *allowLaunchFlag = nullptr) {
    {
      std::lock_guard<std::mutex> g(lifecycleMu);
      if (!lifecycle.beginStart()) return false;
      gStopRequested.store(false, std::memory_order_seq_cst);
      gAbort.store(false, std::memory_order_release);
    }
    irq = new FakeIrq();
    shim = new FakeShim();
    transport = true;

    if (beforeLaunchFlag) {
      beforeLaunchFlag->store(true, std::memory_order_release);
      if (allowLaunchFlag) {
        while (!allowLaunchFlag->load(std::memory_order_acquire)) std::this_thread::yield();
      }
    }

    BtFinalizeActions launchAbort{};
    bool canLaunch = false;
    {
      std::lock_guard<std::mutex> g(lifecycleMu);
      canLaunch = lifecycle.beginWorkerLaunch();
      if (canLaunch) {
        retain();
        lifecycle.setRetained(true);
      } else {
        launchAbort = lifecycle.finalizeStopped();
      }
    }
    if (!canLaunch) {
      if (launchAbort.destroyResources) destroyResources();
      if (launchAbort.releaseService) release();
      return false;
    }

    if (failThreadStart) {
      BtFinalizeActions act{};
      {
        std::lock_guard<std::mutex> g(lifecycleMu);
        act = lifecycle.finishThreadStartFailure();
        exitCv.notify_all();
      }
      if (act.destroyResources) destroyResources();
      if (act.releaseService) release();
      return false;
    }

    workerFinished.store(false, std::memory_order_release);
    workerThread = std::thread([this, blockOnGate, exitDelayMs] {
      workerBody(blockOnGate, exitDelayMs);
    });
    {
      std::lock_guard<std::mutex> g(lifecycleMu);
      lifecycle.markRunning();
    }
    return true;
  }

  void stop(int timeoutMs = 500) {
    BtStopPlan plan{};
    BtFinalizeActions act{};
    {
      std::lock_guard<std::mutex> g(lifecycleMu);
      plan = lifecycle.beginStop();
      if (plan.signalStop) {
        gStopRequested.store(true, std::memory_order_seq_cst);
        gAbort.store(true, std::memory_order_release);
        stopCv.notify_all();
      } else if (lifecycle.state() == BtLifecycleState::Stopped) {
        if (lifecycle.claimResourceDestroy()) act.destroyResources = true;
      }
    }
    if (plan.signalStop && irq) irq->kick();

    if (plan.waitWorker || plan.finalizeNow) {
      std::unique_lock<std::mutex> ul(lifecycleMu);
      if (lifecycle.shouldWaitForWorker()) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (lifecycle.shouldWaitForWorker()) {
          if (exitCv.wait_until(ul, deadline) == std::cv_status::timeout) break;
        }
      }
      if (lifecycle.shouldWaitForWorker()) {
        lifecycle.deferFinalize();
      } else if (lifecycle.canFinalizeStop()) {
        act = lifecycle.finalizeStopped();
      }
    }
    if (act.destroyResources) destroyResources();
    if (act.releaseService) release();
  }

  void freeResources() {
    if (workerThread.joinable()) workerThread.join();
    assert(refs.load(std::memory_order_acquire) == 1);
    destroyResources();
    assert(irq == nullptr && shim == nullptr && !transport);
    lockFreed.store(true, std::memory_order_release);
  }
};

void testStateMachineBasics() {
  BtWorkerLifecycle lc;
  assert(lc.state() == BtLifecycleState::Stopped);
  assert(!lc.stopRequested());
  assert(!lc.resourcesDestroyed());

  const BtStopPlan noop = lc.beginStop();
  assert(!noop.signalStop && !noop.waitWorker && !noop.finalizeNow);

  assert(lc.beginStart());
  assert(!lc.beginStart());
  assert(lc.beginWorkerLaunch());
  lc.setRetained(true);
  lc.markRunning();
  assert(lc.state() == BtLifecycleState::Running);

  const BtStopPlan s1 = lc.beginStop();
  assert(s1.signalStop && s1.waitWorker && !s1.finalizeNow);
  assert(lc.stopRequested());
  assert(lc.shouldWaitForWorker());

  const BtStopPlan s2 = lc.beginStop();
  assert(!s2.signalStop && s2.waitWorker && !s2.finalizeNow);

  const BtFinalizeActions blocked = lc.finalizeStopped();
  assert(!blocked.destroyResources && !blocked.releaseService);
  assert(lc.state() == BtLifecycleState::Stopping);

  const BtFinalizeActions wExit = lc.finishWorkerExit();
  assert(!wExit.destroyResources && !wExit.releaseService);
  assert(lc.workerExited());
  assert(lc.canFinalizeStop());

  const BtFinalizeActions done = lc.finalizeStopped();
  assert(done.destroyResources && done.releaseService);
  assert(lc.state() == BtLifecycleState::Stopped);
  assert(lc.resourcesDestroyed() && !lc.isRetained());

  assert(!lc.claimResourceDestroy());
}

void testNormalStartStopAndIdempotentStop() {
  BtHarness h;
  assert(h.start());
  for (int i = 0; i < 200 && h.shim->ticks.load(std::memory_order_acquire) == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  assert(h.shim->ticks.load(std::memory_order_acquire) > 0);

  h.stop(500);
  assert(h.lifecycle.state() == BtLifecycleState::Stopped);
  // stop() observes finishWorkerExit under lifecycleMu. The final store follows the unlock.
  h.workerThread.join();
  assert(h.workerFinished.load(std::memory_order_acquire));
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.retains.load() == 1 && h.releases.load() == 1);
  assert(h.refs.load() == 1);

  // Repeated/idempotent stop() calls must do nothing and never double-free/double-release.
  h.stop(500);
  h.stop(0);
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.retains.load() == 1 && h.releases.load() == 1);
  assert(h.refs.load() == 1);

  h.freeResources();
}

void testThreadStartFailure() {
  BtHarness h;
  assert(!h.start(/*failThreadStart=*/true));
  assert(h.lifecycle.state() == BtLifecycleState::Stopped);
  assert(h.retains.load() == 1 && h.releases.load() == 1);
  assert(h.refs.load() == 1);
  assert(!h.lifecycle.isRetained());

  // Stop cleans up allocated resources strictly once.
  h.stop(500);
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);

  // Idempotent second stop.
  h.stop(500);
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.retains.load() == 1 && h.releases.load() == 1);
  h.freeResources();
}

void testSlowWorkerStopTimeoutDefersTeardown() {
  BtHarness h;
  assert(h.start(/*failThreadStart=*/false, /*blockOnGate=*/true, /*exitDelayMs=*/20));
  while (!h.workerInSlowWork.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  // First stop() times out while worker is still actively using shim and irq.
  h.stop(15);
  assert(h.lifecycle.state() == BtLifecycleState::Stopping);
  assert(h.lifecycle.deferredFinalize());
  assert(h.lifecycle.isRetained());
  assert(h.irqDestroys.load() == 0);
  assert(h.sysctlUnregs.load() == 0);
  assert(h.shimDestroys.load() == 0);
  assert(h.releases.load() == 0);
  assert(h.refs.load() == 2);

  // Repeated stop() while worker is still blocked also times out safely without freeing.
  h.stop(10);
  assert(h.irqDestroys.load() == 0);
  assert(h.sysctlUnregs.load() == 0);
  assert(h.shimDestroys.load() == 0);
  assert(h.releases.load() == 0);
  assert(h.refs.load() == 2);

  // Let worker finish; worker itself performs deferred resource destruction and release.
  h.releaseSlowWorker.store(true, std::memory_order_release);
  h.workerThread.join();

  assert(h.lifecycle.state() == BtLifecycleState::Stopped);
  assert(!h.lifecycle.deferredFinalize());
  assert(!h.lifecycle.isRetained());
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.retains.load() == 1 && h.releases.load() == 1);
  assert(h.refs.load() == 1);

  // Subsequent stop() after deferred exit is a clean no-op.
  h.stop(500);
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.releases.load() == 1);
  h.freeResources();
}

void testConcurrentStopBeforeWorkerLaunch() {
  BtHarness h;
  std::atomic<bool> reachedBeforeLaunch{false};
  std::atomic<bool> allowLaunch{false};

  std::thread starter([&] {
    const bool ok = h.start(false, false, 0, &reachedBeforeLaunch, &allowLaunch);
    assert(!ok);
  });

  while (!reachedBeforeLaunch.load(std::memory_order_acquire)) std::this_thread::yield();
  h.stop(500);
  assert(h.lifecycle.startPendingFinalize());
  assert(h.irqDestroys.load() == 0);

  allowLaunch.store(true, std::memory_order_release);
  starter.join();

  assert(h.lifecycle.state() == BtLifecycleState::Stopped);
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.retains.load() == 0 && h.releases.load() == 0);
  assert(h.refs.load() == 1);
  h.freeResources();
}

void testMultiWaiterBroadcastOnExit() {
  BtHarness h;
  assert(h.start(/*failThreadStart=*/false, /*blockOnGate=*/false, /*exitDelayMs=*/25));
  for (int i = 0; i < 100 && h.shim->ticks.load(std::memory_order_acquire) == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  std::atomic<int> done{0};
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<std::thread> stoppers;
  for (int i = 0; i < 3; ++i) {
    stoppers.emplace_back([&] {
      h.stop(2000);
      done.fetch_add(1, std::memory_order_acq_rel);
    });
  }
  for (auto &t : stoppers) t.join();
  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - t0).count();
  assert(done.load() == 3);
  assert(elapsedMs < 1000);
  assert(h.lifecycle.state() == BtLifecycleState::Stopped);
  assert(h.irqDestroys.load() == 1);
  assert(h.sysctlUnregs.load() == 1);
  assert(h.shimDestroys.load() == 1);
  assert(h.retains.load() == 1 && h.releases.load() == 1);
  assert(h.refs.load() == 1);
  h.freeResources();
}

}  // namespace

int main() {
  testStateMachineBasics();
  testNormalStartStopAndIdempotentStop();
  testThreadStartFailure();
  testSlowWorkerStopTimeoutDefersTeardown();
  testConcurrentStopBeforeWorkerLaunch();
  testMultiWaiterBroadcastOnExit();
  std::puts("worker_lifecycle_host: OK");
  return 0;
}
