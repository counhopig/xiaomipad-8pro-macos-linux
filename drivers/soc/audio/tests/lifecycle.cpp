// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit and multi-threaded ASan+UBSan regression tests for PianoAudio lifecycle
// and double-UAF fixes (service lifetime, never-freed atomic lock, start rollback,
// concurrent stop, deferred worker-exit finalization, and sm8750_pcm_dsp gating).
#include <assert.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
#include "Sm8750AudioState.h"

using piano::AudioLifecycle;
using piano::AudioLifecycleController;
using piano::AudioStopPlan;

namespace {

// Deterministic state-machine tests mirroring Sm8750PowerState coverage.
void testStateMachineTransitionsAndGuards() {
    AudioLifecycleController lc;
    assert(lc.state() == AudioLifecycle::Stopped);
    assert(!lc.acceptsRequests());
    assert(!lc.acceptsCallbacks());
    assert(!lc.hasActiveTransport(true, true));

    assert(lc.beginStart());
    assert(!lc.beginStart());
    assert(lc.state() == AudioLifecycle::Starting);
    assert(!lc.acceptsRequests());
    assert(lc.acceptsCallbacks());
    assert(!lc.hasActiveTransport(true, false));

    lc.setRetained(true);
    lc.setWorkerStarted(true);
    lc.markRunning();
    assert(lc.state() == AudioLifecycle::Running);
    assert(lc.acceptsRequests());
    assert(lc.hasActiveTransport(true, false));
    assert(lc.hasActiveTransport(false, true));
    assert(!lc.hasActiveTransport(false, false));

    const AudioStopPlan p1 = lc.beginStop();
    assert(p1.clearReady && p1.waitWorker && !p1.finalizeNow);
    assert(lc.state() == AudioLifecycle::Stopping);
    assert(!lc.acceptsRequests());
    assert(!lc.acceptsCallbacks());
    assert(!lc.hasActiveTransport(true, true));
    assert(!lc.beginStart());

    const AudioStopPlan p2 = lc.beginStop();
    assert(!p2.clearReady && p2.waitWorker && !p2.finalizeNow);

    lc.finishStop();
    assert(lc.state() == AudioLifecycle::Stopping);
    lc.requestWorkerExit();
    assert(lc.exitRequested());
    assert(!lc.finishWorkerExit());
    assert(lc.workerExited());
    assert(lc.canFinalizeStop());
    assert(lc.takeRetained());
    assert(!lc.takeRetained());
    lc.finishStop();
    assert(lc.state() == AudioLifecycle::Stopped);
}

void testStateMachineStopBeforeWorkerAndDeferredTimeout() {
    // Stop arrives during Starting before worker starts: start() owns cleanup.
    {
        AudioLifecycleController lc;
        int releases = 0;
        assert(lc.beginStart());
        lc.setRetained(true);

        const AudioStopPlan s1 = lc.beginStop();
        assert(s1.clearReady && !s1.waitWorker && !s1.finalizeNow);
        assert(lc.startPendingFinalize());
        assert(!lc.canFinalizeStop());

        const AudioStopPlan s2 = lc.beginStop();
        assert(!s2.clearReady && !s2.waitWorker && !s2.finalizeNow);
        assert(!lc.canFinalizeStop());

        assert(lc.state() != AudioLifecycle::Starting);
        if (lc.takeRetained()) ++releases;
        lc.finishStop();
        assert(releases == 1 && lc.state() == AudioLifecycle::Stopped);
        assert(!lc.startPendingFinalize());
        assert(lc.beginStart());
        lc.abortStartBeforeWorker();
        assert(lc.state() == AudioLifecycle::Stopped);
    }

    // Timeout defers finalization to the exiting worker; single release, clean restart.
    {
        AudioLifecycleController lc;
        int releases = 0;
        assert(lc.beginStart());
        lc.setRetained(true);
        lc.setWorkerStarted(true);
        lc.markRunning();

        const AudioStopPlan s1 = lc.beginStop();
        assert(s1.waitWorker);
        lc.requestWorkerExit();
        lc.deferFinalize();
        assert(lc.deferredFinalize());
        assert(!lc.beginStart());

        // Stale Stop #2 grabs waitWorker while unlocked; worker finalizes; new session starts.
        const AudioStopPlan s2 = lc.beginStop();
        assert(s2.waitWorker);
        assert(lc.finishWorkerExit());
        if (lc.takeRetained()) ++releases;
        lc.finishStop();
        assert(releases == 1 && lc.state() == AudioLifecycle::Stopped);

        assert(lc.beginStart());
        lc.setRetained(true);
        lc.setWorkerStarted(true);
        lc.markRunning();
        // Live check prevents stale Stop #2 from touching the new session.
        assert(!lc.shouldWaitForWorker());
        assert(!lc.canFinalizeStop());
        assert(lc.state() == AudioLifecycle::Running);
        assert(lc.isRetained());
        assert(releases == 1);
    }
}

// Multi-threaded simulation mirroring PianoAudio.cpp under ASan+UBSan.
struct FakeService {
    std::atomic<int> refs{1};
    std::atomic<int> releases{0};
    std::atomic<uint64_t> props{0};
    std::atomic<bool> alive{true};

    void retain() {
        assert(alive.load(std::memory_order_acquire));
        refs.fetch_add(1, std::memory_order_acq_rel);
    }
    void release() {
        releases.fetch_add(1, std::memory_order_acq_rel);
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            alive.store(false, std::memory_order_release);
            delete this;
        }
    }
    void setProperty() {
        assert(alive.load(std::memory_order_acquire));
        props.fetch_add(1, std::memory_order_acq_rel);
    }
};

struct FakeLock {
    std::mutex mu;
    std::condition_variable cv;
};

struct AudioHarness {
    FakeLock *lock = nullptr;
    AudioLifecycleController lifecycle;
    FakeService *service = nullptr;
    void *channel = nullptr;
    bool gateOpen = false;
    bool available = false;
    bool inputAvailable = false;
    bool wakeup = false;
    std::atomic<bool> lockFreed{false};
    std::atomic<int> workerCount{0};
    std::thread workerThread;

    FakeLock *loadLock() { return __atomic_load_n(&lock, __ATOMIC_ACQUIRE); }
    FakeLock *acquireLock() {
        if (FakeLock *cur = loadLock()) return cur;
        FakeLock *fresh = new FakeLock();
        FakeLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&lock, &expected, fresh, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return fresh;
        }
        delete fresh;
        return expected;
    }

    FakeService *finalizeStoppedLocked() {
        if (lifecycle.workerStarted() && !lifecycle.workerExited()) return nullptr;
        available = false;
        inputAvailable = false;
        channel = nullptr;
        gateOpen = false;
        FakeService *toRelease = lifecycle.takeRetained() ? service : nullptr;
        service = nullptr;
        lifecycle.finishStop();
        return toRelease;
    }

    bool waitForWorkerExitLocked(std::unique_lock<std::mutex> &ul, FakeLock *l, int timeoutMs) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (!lifecycle.workerExited() && lifecycle.state() == AudioLifecycle::Stopping) {
            if (l->cv.wait_until(ul, deadline) == std::cv_status::timeout)
                return lifecycle.workerExited();
        }
        return lifecycle.workerExited();
    }

    bool pcmDspReady() {
        FakeLock *l = loadLock();
        if (!l) return false;
        assert(!lockFreed.load(std::memory_order_acquire));
        std::lock_guard<std::mutex> g(l->mu);
        return lifecycle.hasActiveTransport(available, inputAvailable);
    }

    void linkCallback() {
        FakeLock *l = loadLock();
        if (!l) return;
        std::lock_guard<std::mutex> g(l->mu);
        if (!lifecycle.acceptsCallbacks()) return;
        wakeup = true;
        l->cv.notify_all();
    }

    void workerBody(int exitDelayMs) {
        FakeLock *l = loadLock();
        assert(l != nullptr);
        FakeService *svc = nullptr;
        bool canAnnounce = false;
        {
            std::lock_guard<std::mutex> g(l->mu);
            svc = service;
            canAnnounce = svc != nullptr && lifecycle.acceptsCallbacks() && !lifecycle.exitRequested();
        }
        if (canAnnounce) svc->setProperty();

        bool registered = false;
        {
            std::unique_lock<std::mutex> ul(l->mu);
            l->cv.wait(ul, [&] { return gateOpen || lifecycle.exitRequested(); });
            registered = channel != nullptr && !lifecycle.exitRequested() &&
                         lifecycle.acceptsCallbacks() && svc != nullptr;
            if (!registered) {
                if (exitDelayMs > 0) {
                    ul.unlock();
                    std::this_thread::sleep_for(std::chrono::milliseconds(exitDelayMs));
                    ul.lock();
                }
                available = false;
                inputAvailable = false;
                FakeService *toRelease = lifecycle.finishWorkerExit() ? finalizeStoppedLocked() : nullptr;
                l->cv.notify_all();
                ul.unlock();
                if (toRelease) toRelease->release();
                return;
            }
            available = true;
            inputAvailable = true;
        }
        svc->setProperty();

        {
            std::unique_lock<std::mutex> ul(l->mu);
            l->cv.wait(ul, [&] { return lifecycle.exitRequested(); });
        }
        if (exitDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(exitDelayMs));
        }
        FakeService *toRelease = nullptr;
        {
            std::lock_guard<std::mutex> g(l->mu);
            available = false;
            inputAvailable = false;
            toRelease = lifecycle.finishWorkerExit() ? finalizeStoppedLocked() : nullptr;
            l->cv.notify_all();
        }
        if (toRelease) toRelease->release();
    }

    template <typename RegisterFn>
    bool start(FakeService *svc, RegisterFn &&regFn, int timeoutMs = 200, int workerExitDelayMs = 0,
               bool failThreadStart = false) {
        FakeLock *l = acquireLock();
        if (!l) return false;
        {
            std::lock_guard<std::mutex> g(l->mu);
            if (!lifecycle.beginStart()) return false;
            svc->retain();
            lifecycle.setRetained(true);
            service = svc;
            channel = nullptr;
            gateOpen = false;
            available = false;
            inputAvailable = false;
            wakeup = false;
        }
        svc->setProperty();
        const uint64_t myToken = lifecycle.startToken();
        {
            std::unique_lock<std::mutex> ul(l->mu);
            if (!lifecycle.isActiveStartSession(myToken) || lifecycle.state() != AudioLifecycle::Starting) {
                FakeService *toRelease = lifecycle.isActiveStartSession(myToken) ? finalizeStoppedLocked() : nullptr;
                ul.unlock();
                if (toRelease) toRelease->release();
                return false;
            }
            lifecycle.setWorkerStarted(true);
        }
        if (failThreadStart) {
            FakeService *toRelease = nullptr;
            {
                std::lock_guard<std::mutex> g(l->mu);
                if (!lifecycle.isActiveStartSession(myToken)) return false;
                lifecycle.setWorkerStarted(false);
                if (lifecycle.state() == AudioLifecycle::Starting) {
                    toRelease = lifecycle.takeRetained() ? service : nullptr;
                    service = nullptr;
                    channel = nullptr;
                    gateOpen = false;
                    lifecycle.abortStartBeforeWorker();
                } else {
                    toRelease = finalizeStoppedLocked();
                }
                l->cv.notify_all();
            }
            if (toRelease) toRelease->release();
            return false;
        }
        if (workerThread.joinable()) workerThread.join();
        workerCount.fetch_add(1, std::memory_order_acq_rel);
        workerThread = std::thread([this, workerExitDelayMs] { workerBody(workerExitDelayMs); });

        void *registered = regFn();
        FakeService *toRelease = nullptr;
        {
            std::unique_lock<std::mutex> ul(l->mu);
            if (!lifecycle.isActiveStartSession(myToken)) {
                return false;
            }
            channel = registered;
            gateOpen = true;
            if (!registered) {
                lifecycle.beginStartRollback();
                lifecycle.requestWorkerExit();
                l->cv.notify_all();
                if (waitForWorkerExitLocked(ul, l, timeoutMs)) {
                    toRelease = finalizeStoppedLocked();
                } else if (lifecycle.shouldWaitForWorker()) {
                    lifecycle.deferFinalize();
                }
                ul.unlock();
                if (toRelease) toRelease->release();
                return false;
            }
            lifecycle.markRunning();
            if (!lifecycle.acceptsRequests()) {
                lifecycle.requestWorkerExit();
                l->cv.notify_all();
                if (waitForWorkerExitLocked(ul, l, timeoutMs)) {
                    toRelease = finalizeStoppedLocked();
                } else if (lifecycle.shouldWaitForWorker()) {
                    lifecycle.deferFinalize();
                }
                ul.unlock();
                if (toRelease) toRelease->release();
                return false;
            }
            l->cv.notify_all();
        }
        return true;
    }

    void stop(int timeoutMs = 200) {
        FakeLock *l = loadLock();
        if (!l) return;
        AudioStopPlan plan;
        {
            std::lock_guard<std::mutex> g(l->mu);
            plan = lifecycle.beginStop();
            if (plan.clearReady) {
                available = false;
                inputAvailable = false;
                wakeup = true;
                l->cv.notify_all();
            }
        }
        if (!plan.waitWorker && !plan.finalizeNow) return;
        FakeService *toRelease = nullptr;
        {
            std::unique_lock<std::mutex> ul(l->mu);
            if (lifecycle.shouldWaitForWorker()) {
                lifecycle.requestWorkerExit();
                available = false;
                inputAvailable = false;
                wakeup = true;
                l->cv.notify_all();
                if (waitForWorkerExitLocked(ul, l, timeoutMs)) {
                    toRelease = finalizeStoppedLocked();
                } else if (lifecycle.shouldWaitForWorker()) {
                    lifecycle.deferFinalize();
                }
            } else if (lifecycle.canFinalizeStop()) {
                toRelease = finalizeStoppedLocked();
            }
        }
        if (toRelease) toRelease->release();
    }

    void joinAndTeardown() {
        if (workerThread.joinable()) workerThread.join();
        delete lock;
        lock = nullptr;
    }
};

void testStartFailureRollbackAndRetryNoUaf() {
    AudioHarness h;
    std::atomic<bool> stopReaders{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            while (!stopReaders.load(std::memory_order_relaxed)) {
                assert(!h.pcmDspReady());
                h.linkCallback();
            }
        });
    }

    // Repeated registration failures must never UAF service or lock, always return to Stopped.
    for (int iter = 0; iter < 15; ++iter) {
        auto *svc = new FakeService();
        assert(!h.start(svc, []() -> void * { return nullptr; }));
        assert(h.workerThread.joinable());
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(h.service == nullptr);
        assert(svc->refs.load() == 1);
        assert(svc->releases.load() == 1);
        svc->release(); // destroys heap object; any stray worker deref triggers ASan!
    }

    stopReaders.store(true, std::memory_order_relaxed);
    for (auto &t : readers) t.join();

    // Retry succeeds cleanly after prior failures.
    auto *good = new FakeService();
    int dummyChannel = 1;
    assert(h.start(good, [&]() -> void * { return &dummyChannel; }));
    assert(h.lifecycle.state() == AudioLifecycle::Running);
    h.stop();
    h.workerThread.join();
    assert(h.lifecycle.state() == AudioLifecycle::Stopped);
    assert(good->refs.load() == 1 && good->releases.load() == 1);
    good->release();
    h.joinAndTeardown();
}

void testConcurrentStopDuringStartAndDeferredTimeout() {
    // Interleave stop() while sm8750_adsp_channel() is running.
    {
        AudioHarness h;
        std::atomic<bool> inReg{false};
        std::atomic<bool> letRegFinish{false};
        auto *svc = new FakeService();
        int dummyChannel = 1;

        std::thread stopper([&] {
            while (!inReg.load(std::memory_order_acquire)) std::this_thread::yield();
            h.stop(500);
        });

        const bool ok = h.start(svc, [&]() -> void * {
            inReg.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            letRegFinish.store(true, std::memory_order_release);
            return &dummyChannel;
        }, 500, 10);

        stopper.join();
        assert(!ok);
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(!h.pcmDspReady());
        assert(svc->refs.load() == 1 && svc->releases.load() == 1);
        svc->release();
        h.joinAndTeardown();
    }

    // Timeout during stop() defers finalize to the slow exiting worker, releasing strictly once.
    {
        AudioHarness h;
        auto *svc = new FakeService();
        int dummyChannel = 1;
        assert(h.start(svc, [&]() -> void * { return &dummyChannel; }, 200, 80));
        // Wait briefly for worker to flip available/inputAvailable on.
        for (int i = 0; i < 100 && !h.pcmDspReady(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        assert(h.pcmDspReady());

        h.stop(10); // times out before worker's 80 ms delay finishes
        assert(!h.pcmDspReady());
        assert(h.lifecycle.state() == AudioLifecycle::Stopping);
        assert(h.lifecycle.deferredFinalize());
        assert(h.lifecycle.isRetained());

        // Worker exits and completes deferred finalize + single release.
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(!h.lifecycle.isRetained());
        assert(!h.lifecycle.deferredFinalize());
        assert(svc->refs.load() == 1 && svc->releases.load() == 1);
        svc->release();

        // Clean restart succeeds after deferred finalize.
        auto *svc2 = new FakeService();
        assert(h.start(svc2, [&]() -> void * { return &dummyChannel; }, 200, 0));
        h.stop(200);
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(svc2->refs.load() == 1 && svc2->releases.load() == 1);
        svc2->release();
        h.joinAndTeardown();
    }

    // Timeout during start() rollback defers finalize to slow exiting worker, single release.
    {
        AudioHarness h;
        auto *svc = new FakeService();
        assert(!h.start(svc, []() -> void * { return nullptr; }, 10, 60));
        assert(h.lifecycle.state() == AudioLifecycle::Stopping);
        assert(h.lifecycle.deferredFinalize());
        assert(h.lifecycle.isRetained());
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(svc->refs.load() == 1 && svc->releases.load() == 1);
        svc->release();
        h.joinAndTeardown();
    }
}

void testThreadStartFailurePath() {
    AudioHarness h;
    auto *svc = new FakeService();
    assert(!h.start(svc, []() -> void * { return nullptr; }, 200, 0, true));
    assert(h.lifecycle.state() == AudioLifecycle::Stopped);
    assert(h.service == nullptr);
    assert(!h.pcmDspReady());
    assert(svc->refs.load() == 1 && svc->releases.load() == 1);
    svc->release();
    h.joinAndTeardown();
}

void testMultiWaiterBroadcastOnWorkerExit() {
    // Both stop() callers wait simultaneously on workerExitWait; broadcast must wake both promptly.
    AudioHarness h;
    auto *svc = new FakeService();
    int dummyChannel = 1;
    assert(h.start(svc, [&]() -> void * { return &dummyChannel; }, 500, 30));
    for (int i = 0; i < 100 && !h.pcmDspReady(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    assert(h.pcmDspReady());

    std::atomic<int> doneCount{0};
    auto t0 = std::chrono::steady_clock::now();
    std::thread s1([&] {
        h.stop(2000);
        doneCount.fetch_add(1, std::memory_order_acq_rel);
    });
    std::thread s2([&] {
        h.stop(2000);
        doneCount.fetch_add(1, std::memory_order_acq_rel);
    });
    s1.join();
    s2.join();
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    assert(doneCount.load() == 2);
    assert(elapsedMs < 1000); // neither waiter stalled on the 2000 ms timeout
    h.workerThread.join();
    assert(h.lifecycle.state() == AudioLifecycle::Stopped);
    assert(svc->refs.load() == 1 && svc->releases.load() == 1);
    svc->release();
    h.joinAndTeardown();
}

void testPostChannelSessionTokenGuard() {
    // Case A: stop() finalizes session #1 to Stopped before sm8750_adsp_channel() returns.
    {
        AudioHarness h;
        auto *svc1 = new FakeService();
        int oldChannel = 1;
        std::atomic<bool> inReg{false};
        std::atomic<bool> allowReturn{false};

        std::thread starter([&] {
            const bool ok = h.start(svc1, [&]() -> void * {
                inReg.store(true, std::memory_order_release);
                while (!allowReturn.load(std::memory_order_acquire)) std::this_thread::yield();
                return &oldChannel;
            }, 500, 0);
            assert(!ok);
        });

        while (!inReg.load(std::memory_order_acquire)) std::this_thread::yield();
        h.stop(500);
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(h.channel == nullptr && !h.gateOpen && h.service == nullptr);

        // Now let old sm8750_adsp_channel() return after state is already Stopped.
        allowReturn.store(true, std::memory_order_release);
        starter.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(h.channel == nullptr && !h.gateOpen && h.service == nullptr);
        assert(svc1->refs.load() == 1 && svc1->releases.load() == 1);
        svc1->release();
        h.joinAndTeardown();
    }

    // Case B: session #1 stops AND session #2 starts before session #1's sm8750_adsp_channel() returns.
    {
        AudioHarness h;
        auto *svc1 = new FakeService();
        auto *svc2 = new FakeService();
        int oldChannel = 1;
        int newChannel = 2;
        std::atomic<bool> inReg{false};
        std::atomic<bool> allowReturn{false};

        std::thread starter1([&] {
            const bool ok = h.start(svc1, [&]() -> void * {
                inReg.store(true, std::memory_order_release);
                while (!allowReturn.load(std::memory_order_acquire)) std::this_thread::yield();
                return &oldChannel;
            }, 500, 0);
            assert(!ok);
        });

        while (!inReg.load(std::memory_order_acquire)) std::this_thread::yield();
        h.stop(500);
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(svc1->refs.load() == 1 && svc1->releases.load() == 1);
        svc1->release();

        // Start session #2 with a new service and channel.
        assert(h.start(svc2, [&]() -> void * { return &newChannel; }, 500, 0));
        assert(h.lifecycle.state() == AudioLifecycle::Running);
        assert(h.service == svc2 && h.channel == &newChannel && h.gateOpen);

        // Stale session #1 returns from sm8750_adsp_channel() and must not touch session #2.
        allowReturn.store(true, std::memory_order_release);
        starter1.join();
        assert(h.lifecycle.state() == AudioLifecycle::Running);
        assert(h.service == svc2 && h.channel == &newChannel && h.gateOpen);

        h.stop(500);
        h.workerThread.join();
        assert(h.lifecycle.state() == AudioLifecycle::Stopped);
        assert(svc2->refs.load() == 1 && svc2->releases.load() == 1);
        svc2->release();
        h.joinAndTeardown();
    }
}

}  // namespace

int main() {
    testStateMachineTransitionsAndGuards();
    testStateMachineStopBeforeWorkerAndDeferredTimeout();
    testStartFailureRollbackAndRetryNoUaf();
    testConcurrentStopDuringStartAndDeferredTimeout();
    testThreadStartFailurePath();
    testMultiWaiterBroadcastOnWorkerExit();
    testPostChannelSessionTokenGuard();
    std::puts("audio-lifecycle: OK");
    return 0;
}
