// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan regression test for NativeGopDisplay's lock lifetime contract:
// fSwapWaitLock and fCopyLock must remain allocated across stop() / stopSwapWaiters() /
// stopCopies() and be freed strictly once in free(), preventing UAF when external threads
// (swap_wait, finishSwap) load the lock pointer right before stop() executes.
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

namespace {

constexpr int kIOReturnSuccess = 0;
constexpr int kIOReturnOffline = -536870160;

struct TrackedLock {
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> freed{false};

    void lock() {
        assert(!freed.load(std::memory_order_acquire) && "UAF: locked freed IOLock");
        mu.lock();
    }
    void unlock() {
        assert(!freed.load(std::memory_order_acquire) && "UAF: unlocked freed IOLock");
        mu.unlock();
    }
    void wakeAll() {
        assert(!freed.load(std::memory_order_acquire) && "UAF: woke freed IOLock");
        cv.notify_all();
    }
};

struct DisplayLockModel {
    std::atomic<TrackedLock *> fCopyLock{nullptr};
    std::atomic<TrackedLock *> fSwapWaitLock{nullptr};
    bool fCopyStop = false;
    bool fCopyThreadDone = false;
    bool fCopyThreadStarted = false;
    bool fSwapWaitStopping = false;
    uint32_t fSwapWaitActive = 0;
    uint32_t fFinishedSwaps = 0;
    std::atomic<int> allocCount{0};
    std::atomic<int> freeCount{0};

    TrackedLock *allocLock() {
        allocCount.fetch_add(1, std::memory_order_relaxed);
        return new TrackedLock();
    }

    void freeLock(TrackedLock *l) {
        assert(!l->freed.exchange(true, std::memory_order_acq_rel) && "double IOLockFree");
        freeCount.fetch_add(1, std::memory_order_relaxed);
        delete l;
    }

    bool start(bool failThreadStart = false) {
        if (!fCopyLock.load(std::memory_order_acquire))
            fCopyLock.store(allocLock(), std::memory_order_release);
        if (!fSwapWaitLock.load(std::memory_order_acquire))
            fSwapWaitLock.store(allocLock(), std::memory_order_release);
        TrackedLock *const copyLock = fCopyLock.load(std::memory_order_acquire);
        TrackedLock *const waitLock = fSwapWaitLock.load(std::memory_order_acquire);
        waitLock->lock();
        fSwapWaitStopping = false;
        fSwapWaitActive = 0;
        waitLock->unlock();
        copyLock->lock();
        fCopyStop = false;
        fCopyThreadDone = false;
        fCopyThreadStarted = true;
        copyLock->unlock();
        if (failThreadStart) {
            copyLock->lock();
            fCopyThreadStarted = false;
            fCopyStop = true;
            copyLock->unlock();
            waitLock->lock();
            fSwapWaitStopping = true;
            waitLock->wakeAll();
            waitLock->unlock();
            return false;
        }
        return true;
    }

    void finishCopyThread() {
        TrackedLock *const copyLock = fCopyLock.load(std::memory_order_acquire);
        if (!copyLock) return;
        copyLock->lock();
        fCopyThreadDone = true;
        copyLock->wakeAll();
        copyLock->unlock();
    }

    void stopCopies() {
        TrackedLock *const lock = fCopyLock.load(std::memory_order_acquire);
        if (!lock) return;
        std::unique_lock<std::mutex> guard(lock->mu);
        if (!fCopyThreadStarted) {
            fCopyStop = true;
            return;
        }
        fCopyStop = true;
        lock->cv.notify_all();
        lock->cv.wait(guard, [&] { return fCopyThreadDone; });
        fCopyThreadStarted = false;
    }

    void stopSwapWaiters() {
        TrackedLock *const lock = fSwapWaitLock.load(std::memory_order_acquire);
        if (!lock) return;
        std::unique_lock<std::mutex> guard(lock->mu);
        fSwapWaitStopping = true;
        lock->cv.notify_all();
        lock->cv.wait(guard, [&] { return fSwapWaitActive == 0; });
    }

    void stop() {
        stopCopies();
        stopSwapWaiters();
    }

    void free() {
        if (TrackedLock *const lock = fSwapWaitLock.exchange(nullptr, std::memory_order_acq_rel))
            freeLock(lock);
        if (TrackedLock *const lock = fCopyLock.exchange(nullptr, std::memory_order_acq_rel))
            freeLock(lock);
    }

    int swapWaitAfterLoad(TrackedLock *waitLock) {
        if (!waitLock) return kIOReturnOffline;
        waitLock->lock();
        if (fSwapWaitStopping) {
            waitLock->unlock();
            return kIOReturnOffline;
        }
        ++fSwapWaitActive;
        // Normal wait path would sleep here; stopping exits cleanly.
        --fSwapWaitActive;
        if (fSwapWaitStopping && fSwapWaitActive == 0)
            waitLock->wakeAll();
        waitLock->unlock();
        return kIOReturnSuccess;
    }

    void finishSwapAfterLoad(TrackedLock *waitLock) {
        if (!waitLock) return;
        waitLock->lock();
        ++fFinishedSwaps;
        waitLock->wakeAll();
        waitLock->unlock();
    }
};

static void testPreloadedWaiterAndFinishSwapAcrossStop() {
    DisplayLockModel d;
    assert(d.start());

    std::atomic<bool> waiterLoaded{false};
    std::atomic<bool> finisherLoaded{false};
    std::atomic<bool> stopReturned{false};
    std::atomic<int> waitResult{0};

    std::thread waiter([&] {
        TrackedLock *const lock = d.fSwapWaitLock.load(std::memory_order_acquire);
        assert(lock != nullptr);
        waiterLoaded.store(true, std::memory_order_release);
        // Simulate preemption between loading fSwapWaitLock and calling IOLockLock(waitLock).
        while (!stopReturned.load(std::memory_order_acquire))
            std::this_thread::yield();
        waitResult.store(d.swapWaitAfterLoad(lock), std::memory_order_release);
    });

    std::thread finisher([&] {
        TrackedLock *const lock = d.fSwapWaitLock.load(std::memory_order_acquire);
        assert(lock != nullptr);
        finisherLoaded.store(true, std::memory_order_release);
        while (!stopReturned.load(std::memory_order_acquire))
            std::this_thread::yield();
        d.finishSwapAfterLoad(lock);
    });

    while (!waiterLoaded.load(std::memory_order_acquire) ||
           !finisherLoaded.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    // Complete copy thread and run stop() twice (must stay idempotent and NOT free locks).
    d.finishCopyThread();
    d.stop();
    d.stop();
    assert(d.fSwapWaitLock.load(std::memory_order_acquire) != nullptr);
    assert(d.fCopyLock.load(std::memory_order_acquire) != nullptr);
    assert(d.freeCount.load() == 0);
    stopReturned.store(true, std::memory_order_release);

    waiter.join();
    finisher.join();

    assert(waitResult.load() == kIOReturnOffline);
    assert(d.fFinishedSwaps == 1u);

    // Re-start after stop reuses existing locks with zero leaks, and failed start does not free early.
    assert(!d.start(/*failThreadStart=*/true));
    assert(d.allocCount.load() == 2);
    assert(d.freeCount.load() == 0);
    d.stop();
    assert(d.start());
    assert(d.allocCount.load() == 2);
    assert(d.freeCount.load() == 0);
    d.finishCopyThread();
    d.stop();
    assert(d.freeCount.load() == 0);

    // Only free() releases both locks, strictly once.
    d.free();
    assert(d.freeCount.load() == 2);
    assert(d.fSwapWaitLock.load() == nullptr);
    assert(d.fCopyLock.load() == nullptr);
    d.free();
    assert(d.freeCount.load() == 2);
}

} // namespace

int main() {
    testPreloadedWaiterAndFinishSwapAcrossStop();
    std::puts("PASS: swap-wait-lock-lifetime");
    return 0;
}
