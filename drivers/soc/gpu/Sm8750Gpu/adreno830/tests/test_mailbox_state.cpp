// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan regression test for NativeAdrenoMailboxState.h using a non-recursive lock model.
#include "NativeAdrenoMailboxState.h"
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace {

struct NonRecursiveLock {
    std::mutex mu;
    std::atomic<std::thread::id> holder{};

    void lock() {
        const auto self = std::this_thread::get_id();
        assert(holder.load(std::memory_order_relaxed) != self && "self-deadlock on non-recursive g.lock");
        mu.lock();
        holder.store(self, std::memory_order_relaxed);
    }

    void unlock() {
        holder.store(std::thread::id{}, std::memory_order_relaxed);
        mu.unlock();
    }

    bool heldBySelf() const {
        return holder.load(std::memory_order_relaxed) == std::this_thread::get_id();
    }
};

struct FakeClient {
    NonRecursiveLock *lock = nullptr;
    std::atomic<int> refs{1};
    std::atomic<int> frees{0};
    std::atomic<bool> freedUnderLock{false};

    void retain() { refs.fetch_add(1, std::memory_order_relaxed); }

    void release() {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            // Mirrors AGXDeviceUserClient::free(): locks g.lock directly.
            if (lock->heldBySelf()) {
                freedUnderLock.store(true, std::memory_order_relaxed);
            }
            lock->lock();
            frees.fetch_add(1, std::memory_order_relaxed);
            lock->unlock();
        }
    }
};

static void testTakeoverReleasesOutsideLockNoDeadlock() {
    NonRecursiveLock gLock;
    adreno830::MailboxState<FakeClient> state;

    FakeClient c1{&gLock};
    FakeClient c2{&gLock};

    // Initial render server mount takes ownership with a retain (refcount 1 -> 2, then caller drops -> 1).
    gLock.lock();
    c1.retain();
    FakeClient *old0 = state.beginReset(&c1);
    assert(old0 == nullptr);
    assert(state.canFinishReset());
    state.endReset();
    gLock.unlock();
    c1.release(); // simulate clientClose leaving only mailbox owner retain (refcount == 1)
    assert(c1.refs.load() == 1);
    assert(c1.frees.load() == 0);

    // Second render server reconnect replaces gMailboxOwner. Old owner has ONLY 1 ref left;
    // releasing it after unlock must trigger free() cleanly with zero deadlock and exactly 1 free.
    gLock.lock();
    c2.retain();
    FakeClient *old1 = state.beginReset(&c2);
    assert(old1 == &c1);
    assert(state.canFinishReset());
    state.endReset();
    gLock.unlock();

    if (old1) old1->release();
    assert(!c1.freedUnderLock.load());
    assert(c1.frees.load() == 1);
    assert(c1.refs.load() == 0);

    // clearOwner on non-owner is a no-op; on current owner clears and releases outside lock.
    gLock.lock();
    assert(state.clearOwner(&c1) == nullptr);
    FakeClient *cleared = state.clearOwner(&c2);
    assert(cleared == &c2);
    assert(state.owner == nullptr && !state.mapped);
    gLock.unlock();
    if (cleared) cleared->release();
    assert(c2.refs.load() == 1);
    c2.release();
    assert(c2.frees.load() == 1);
}

static void testPollerAndTakeoverSerializeSharedPageReset() {
    NonRecursiveLock gLock;
    std::condition_variable_any cv;
    adreno830::MailboxState<FakeClient> state;
    FakeClient c1{&gLock};
    FakeClient c2{&gLock};
    alignas(4096) uint32_t words[1024]{};
    bool wordsPresent = true;

    std::atomic<bool> pollerInCore{false};
    std::atomic<bool> allowPollerFinish{false};
    std::atomic<bool> resetRanDuringPoller{false};
    std::atomic<bool> resetFinished{false};
    std::atomic<uint32_t> observedAfterReset{0};

    // Mount c1 and map mailbox.
    gLock.lock();
    c1.retain();
    assert(state.beginReset(&c1) == nullptr);
    state.endReset();
    state.mapped = true;
    words[0] = 0x4D425831u;
    words[1] = 7u;
    const uint32_t epoch1 = state.epoch;
    gLock.unlock();

    std::thread poller([&] {
        gLock.lock();
        while (!state.hasWordsReady(wordsPresent)) cv.wait(gLock);
        FakeClient *owner = state.beginPoller(wordsPresent);
        assert(owner == &c1);
        assert(state.epoch == epoch1);
        owner->retain();
        gLock.unlock();

        pollerInCore.store(true, std::memory_order_release);
        while (!allowPollerFinish.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        // Page must NOT have been zeroed by takeover while poller is in flight.
        if (words[0] != 0x4D425831u || words[1] != 7u) {
            resetRanDuringPoller.store(true, std::memory_order_relaxed);
        }
        words[2] = 7u;
        owner->release();

        gLock.lock();
        if (state.endPoller()) cv.notify_all();
        gLock.unlock();
    });

    while (!pollerInCore.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::thread takeover([&] {
        FakeClient *oldOwner = nullptr;
        gLock.lock();
        while (!state.canStartReset()) cv.wait(gLock);
        c2.retain();
        oldOwner = state.beginReset(&c2);
        // Must NOT reset while poller is in flight.
        assert(!state.canFinishReset());
        while (!state.canFinishReset()) cv.wait(gLock);
        // Now poller has exited: safe to zero the shared page and bump epoch.
        std::memset(words, 0, sizeof(words));
        words[0] = 0x4D425831u;
        state.endReset();
        observedAfterReset.store(state.epoch, std::memory_order_release);
        cv.notify_all();
        gLock.unlock();

        if (oldOwner) oldOwner->release();
        resetFinished.store(true, std::memory_order_release);
    });

    // Give takeover time to hit the canFinishReset() wait while poller is still active.
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    assert(!resetFinished.load(std::memory_order_acquire));
    assert(words[0] == 0x4D425831u && words[1] == 7u);

    allowPollerFinish.store(true, std::memory_order_release);
    poller.join();
    takeover.join();

    assert(!resetRanDuringPoller.load());
    assert(resetFinished.load());
    assert(words[0] == 0x4D425831u && words[1] == 0u && words[2] == 0u);
    assert(observedAfterReset.load() == epoch1 + 1u);

    gLock.lock();
    FakeClient *rem = state.clearOwner(&c2);
    gLock.unlock();
    if (rem) rem->release();
    c1.release();
    c2.release();
    assert(c1.frees.load() == 1);
    assert(c2.frees.load() == 1);
}

static void testBroadcastWakeupAcrossConcurrentResetWaiters() {
    // Models the shared &gMailboxResetWait event channel: both canStartReset() waiters
    // (a second takeover) and canFinishReset() waiters (the active takeover waiting on
    // inFlight) share one condition variable. Waking only one waiter (notify_one /
    // oneThread=true) would strand the other waiter when the wrong predicate becomes true,
    // so broadcast (notify_all / oneThread=false) is required.
    NonRecursiveLock gLock;
    std::condition_variable_any resetWait;
    adreno830::MailboxState<FakeClient> state;
    FakeClient c1{&gLock};
    FakeClient c2{&gLock};
    FakeClient c3{&gLock};

    std::atomic<bool> pollerInCore{false};
    std::atomic<bool> allowPollerFinish{false};
    std::atomic<bool> t1WaitingFinish{false};
    std::atomic<bool> t2WaitingStart{false};
    std::atomic<bool> t1Done{false};
    std::atomic<bool> t2Done{false};

    gLock.lock();
    c1.retain();
    assert(state.beginReset(&c1) == nullptr);
    state.endReset();
    state.mapped = true;
    const uint32_t epoch0 = state.epoch;
    gLock.unlock();

    std::thread poller([&] {
        gLock.lock();
        FakeClient *owner = state.beginPoller(true);
        assert(owner == &c1);
        owner->retain();
        gLock.unlock();

        pollerInCore.store(true, std::memory_order_release);
        while (!allowPollerFinish.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        owner->release();

        gLock.lock();
        if (state.endPoller()) resetWait.notify_all();
        gLock.unlock();
    });

    while (!pollerInCore.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    // First takeover enters resetting and sleeps on canFinishReset().
    std::thread t1([&] {
        FakeClient *oldOwner = nullptr;
        gLock.lock();
        while (!state.canStartReset()) resetWait.wait(gLock);
        c2.retain();
        oldOwner = state.beginReset(&c2);
        t1WaitingFinish.store(true, std::memory_order_release);
        while (!state.canFinishReset()) resetWait.wait(gLock);
        state.endReset();
        resetWait.notify_all();
        gLock.unlock();
        if (oldOwner) oldOwner->release();
        t1Done.store(true, std::memory_order_release);
    });

    while (!t1WaitingFinish.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    // Second takeover arrives while resetting==true and sleeps on canStartReset() on the SAME event.
    std::thread t2([&] {
        FakeClient *oldOwner = nullptr;
        gLock.lock();
        t2WaitingStart.store(true, std::memory_order_release);
        while (!state.canStartReset()) resetWait.wait(gLock);
        c3.retain();
        oldOwner = state.beginReset(&c3);
        while (!state.canFinishReset()) resetWait.wait(gLock);
        state.endReset();
        resetWait.notify_all();
        gLock.unlock();
        if (oldOwner) oldOwner->release();
        t2Done.store(true, std::memory_order_release);
    });

    while (!t2WaitingStart.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    assert(!t1Done.load(std::memory_order_acquire));
    assert(!t2Done.load(std::memory_order_acquire));

    allowPollerFinish.store(true, std::memory_order_release);
    poller.join();
    t1.join();
    t2.join();

    assert(t1Done.load() && t2Done.load());
    assert(state.epoch == epoch0 + 2u);
    assert(state.owner == &c3 && !state.resetting && !state.inFlight);

    gLock.lock();
    FakeClient *rem = state.clearOwner(&c3);
    gLock.unlock();
    if (rem) rem->release();
    c1.release();
    c2.release();
    c3.release();
    assert(c1.frees.load() == 1);
    assert(c2.frees.load() == 1);
    assert(c3.frees.load() == 1);
}

static void testEpochBumpResetsLastBeforeShouldSleep() {
    adreno830::MailboxState<FakeClient> state;
    NonRecursiveLock gLock;
    FakeClient c1{&gLock};
    FakeClient c2{&gLock};

    uint32_t seenEpoch = 0;
    uint32_t last = 0;
    auto shouldSleep = [](uint32_t req, uint32_t lastSeq, uint32_t ack) {
        return !(req != lastSeq && req != ack);
    };

    // First owner submits request 1; poller processes it (last == 1).
    state.beginReset(&c1);
    state.endReset();
    assert(state.syncEpoch(seenEpoch, last));
    assert(seenEpoch == state.epoch && last == 0);
    assert(!state.syncEpoch(seenEpoch, last));
    last = 1u;
    assert(shouldSleep(1u, last, 1u));

    // Reconnect resets the shared page and bumps epoch. The new owner's first request
    // reuses sequence 1 (ack == 0). syncEpoch() before shouldSleep must clear last to 0
    // so the poller wakes immediately instead of sleeping with stale last == 1.
    state.beginReset(&c2);
    state.endReset();
    const uint32_t newReq = 1u;
    const uint32_t newAck = 0u;
    assert(shouldSleep(newReq, last, newAck)); // stale last would have masked req=1
    assert(state.syncEpoch(seenEpoch, last));
    assert(seenEpoch == state.epoch && last == 0u);
    assert(!shouldSleep(newReq, last, newAck)); // reset last exposes req=1 immediately
}

} // namespace

int main() {
    testTakeoverReleasesOutsideLockNoDeadlock();
    testPollerAndTakeoverSerializeSharedPageReset();
    testBroadcastWakeupAcrossConcurrentResetWaiters();
    testEpochBumpResetsLastBeforeShouldSleep();
    std::puts("PASS: gpu-mailbox-state");
    return 0;
}
