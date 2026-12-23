// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan regression test for Sm8750VideoVTParavirtState.h:
//   - paired queue/queueMap and send/sendMap commit and rollback on failure;
//   - registerNotificationPort() propagates buffers() errors without binding a port;
//   - overlap-safe UUID removal when deleting the last UUID;
//   - concurrent sendToGuest vs buffers()/registerNotificationPort() lock serialization.
#include "../vt/Sm8750VideoVTParavirtState.h"
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace {

constexpr int kOk = 0;
constexpr int kNoMemory = -536870211;
constexpr int kNotReady = -536870184;

struct FakeObj {
    uint64_t addr = 0;
    int port = -1;
};

static void testQueueMapFailureLeavesPairNullAndRetrySucceeds() {
    FakeObj *queue = nullptr;
    FakeObj *queueMap = nullptr;
    volatile uint32_t failStep = 0;
    int queueAllocs = 0, queueFrees = 0;
    int mapAllocs = 0, mapFrees = 0;

    // 1. Queue allocation failure.
    assert(!sm8750video::vtparavirt::ensureQueuePair(
        queue, queueMap,
        [&]() -> FakeObj * { ++queueAllocs; return nullptr; },
        [&](FakeObj *) -> FakeObj * { ++mapAllocs; return new FakeObj{0x1000}; },
        [&](FakeObj *q) { ++queueFrees; delete q; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        [](auto &&publish) { publish(); },
        failStep));
    assert(failStep == 1 && !queue && !queueMap);
    assert(queueAllocs == 0 + 1 && queueFrees == 0 && mapAllocs == 0);

    // 2. Queue succeeds, createMappingInTask() fails -> queue released, pair stays null.
    failStep = 0;
    assert(!sm8750video::vtparavirt::ensureQueuePair(
        queue, queueMap,
        [&]() -> FakeObj * { ++queueAllocs; return new FakeObj{0x2000}; },
        [&](FakeObj *) -> FakeObj * { ++mapAllocs; return nullptr; },
        [&](FakeObj *q) { ++queueFrees; delete q; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        [](auto &&publish) { publish(); },
        failStep));
    assert(failStep == 2 && !queue && !queueMap);
    assert(queueAllocs == 2 && queueFrees == 1 && mapAllocs == 1 && mapFrees == 0);

    // 3. Retry succeeds -> both queue and queueMap committed together.
    failStep = 0;
    assert(sm8750video::vtparavirt::ensureQueuePair(
        queue, queueMap,
        [&]() -> FakeObj * { ++queueAllocs; return new FakeObj{0x3000}; },
        [&](FakeObj *) -> FakeObj * { ++mapAllocs; return new FakeObj{0x4000}; },
        [&](FakeObj *q) { ++queueFrees; delete q; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        [](auto &&publish) { publish(); },
        failStep));
    assert(failStep == 0 && queue && queueMap);
    assert(queueMap->addr == 0x4000);

    // 4. Subsequent call is a no-op because pair is already complete.
    assert(sm8750video::vtparavirt::ensureQueuePair(
        queue, queueMap,
        [&]() -> FakeObj * { ++queueAllocs; return new FakeObj{0x5000}; },
        [&](FakeObj *) -> FakeObj * { ++mapAllocs; return new FakeObj{0x6000}; },
        [&](FakeObj *q) { ++queueFrees; delete q; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        [](auto &&publish) { publish(); },
        failStep));
    assert(queueAllocs == 3 && mapAllocs == 2);

    delete queueMap;
    delete queue;
    assert(queueAllocs == 3 && queueFrees == 1 && mapAllocs == 2 && mapFrees == 0);
}

static void testSendMapFailurePreservesPriorPair() {
    FakeObj *send = nullptr;
    FakeObj *sendMap = nullptr;
    uint64_t capacity = 0;
    volatile uint32_t failStep = 0;
    int descFrees = 0, mapFrees = 0;

    // Initial allocation failure.
    assert(!sm8750video::vtparavirt::ensureSendPair(
        send, sendMap, capacity, 0x4000,
        [](uint64_t) -> FakeObj * { return nullptr; },
        [](FakeObj *) -> FakeObj * { return new FakeObj{0x1000}; },
        [&](FakeObj *d) { ++descFrees; delete d; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        failStep));
    assert(failStep == 3 && !send && !sendMap && capacity == 0);

    // First valid pair succeeds.
    failStep = 0;
    assert(sm8750video::vtparavirt::ensureSendPair(
        send, sendMap, capacity, 0x4000,
        [](uint64_t sz) -> FakeObj * { return new FakeObj{sz}; },
        [](FakeObj *) -> FakeObj * { return new FakeObj{0xA000}; },
        [&](FakeObj *d) { ++descFrees; delete d; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        failStep));
    FakeObj *oldSend = send;
    FakeObj *oldMap = sendMap;
    assert(capacity == 0x4000 && send && sendMap);

    // Growth fails at map step -> new desc released, old pair and capacity intact.
    assert(!sm8750video::vtparavirt::ensureSendPair(
        send, sendMap, capacity, 0x8000,
        [](uint64_t sz) -> FakeObj * { return new FakeObj{sz}; },
        [](FakeObj *) -> FakeObj * { return nullptr; },
        [&](FakeObj *d) { ++descFrees; delete d; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        failStep));
    assert(failStep == 4 && send == oldSend && sendMap == oldMap && capacity == 0x4000);
    assert(descFrees == 1 && mapFrees == 0);

    // Growth succeeds -> old pair released, new pair committed.
    assert(sm8750video::vtparavirt::ensureSendPair(
        send, sendMap, capacity, 0x8000,
        [](uint64_t sz) -> FakeObj * { return new FakeObj{sz}; },
        [](FakeObj *) -> FakeObj * { return new FakeObj{0xB000}; },
        [&](FakeObj *d) { ++descFrees; delete d; },
        [&](FakeObj *m) { ++mapFrees; delete m; },
        failStep));
    assert(send != oldSend && sendMap != oldMap && sendMap->addr == 0xB000 && capacity == 0x8000);
    assert(descFrees == 2 && mapFrees == 1);

    delete sendMap;
    delete send;
}

static void testRegisterNotificationPortPropagatesFailure() {
    FakeObj *queue = nullptr;
    FakeObj *queueMap = nullptr;
    int portCalls = 0;

    // 1. buffers() fails before queue exists -> error returned, port never bound.
    int rc = sm8750video::vtparavirt::registerPort(
        queue, queueMap,
        [] { return kNoMemory; },
        [&](FakeObj *q) { ++portCalls; q->port = 7; },
        kOk, kNotReady);
    assert(rc == kNoMemory && portCalls == 0);

    // 2. buffers() fails on sendMap after queue/queueMap exist -> still returns error, port never bound.
    FakeObj qObj{0x1000, -1};
    FakeObj mObj{0x2000, -1};
    rc = sm8750video::vtparavirt::registerPort(
        queue, queueMap,
        [&] {
            queue = &qObj;
            queueMap = &mObj;
            return kNoMemory;
        },
        [&](FakeObj *q) { ++portCalls; q->port = 7; },
        kOk, kNotReady);
    assert(rc == kNoMemory && portCalls == 0 && qObj.port == -1);

    // 3. buffers() returns kOk without mapping queueMap -> returns kNotReady, port never bound.
    queue = &qObj;
    queueMap = nullptr;
    rc = sm8750video::vtparavirt::registerPort(
        queue, queueMap,
        [] { return kOk; },
        [&](FakeObj *q) { ++portCalls; q->port = 7; },
        kOk, kNotReady);
    assert(rc == kNotReady && portCalls == 0 && qObj.port == -1);

    // 4. Both valid and buffers() returns kOk -> port bound and returns kOk.
    queue = nullptr;
    queueMap = nullptr;
    rc = sm8750video::vtparavirt::registerPort(
        queue, queueMap,
        [&] {
            queue = &qObj;
            queueMap = &mObj;
            return kOk;
        },
        [&](FakeObj *q) { ++portCalls; q->port = 42; },
        kOk, kNotReady);
    assert(rc == kOk && portCalls == 1 && qObj.port == 42);
}

static void testRemoveUuidNoSelfOverlap() {
    uint8_t uuids[32][16]{};
    unsigned count = 0;

    auto fill = [](uint8_t out[16], uint8_t tag) {
        std::memset(out, tag, 16);
    };

    uint8_t u1[16], u2[16], u3[16], missing[16];
    fill(u1, 0x11);
    fill(u2, 0x22);
    fill(u3, 0x33);
    fill(missing, 0x99);

    std::memcpy(uuids[count++], u1, 16);
    std::memcpy(uuids[count++], u2, 16);
    std::memcpy(uuids[count++], u3, 16);

    assert(!sm8750video::vtparavirt::removeUuid(uuids, count, missing));
    assert(count == 3);

    // Remove middle entry (swaps u3 into index 1).
    assert(sm8750video::vtparavirt::removeUuid(uuids, count, u2));
    assert(count == 2);
    assert(std::memcmp(uuids[0], u1, 16) == 0);
    assert(std::memcmp(uuids[1], u3, 16) == 0);

    // Remove last entry (index == --count): must skip memcpy cleanly.
    assert(sm8750video::vtparavirt::removeUuid(uuids, count, u3));
    assert(count == 1);
    assert(std::memcmp(uuids[0], u1, 16) == 0);

    // Remove sole remaining entry (index 0 == --count == 0): must skip memcpy cleanly.
    assert(sm8750video::vtparavirt::removeUuid(uuids, count, u1));
    assert(count == 0);
    assert(!sm8750video::vtparavirt::removeUuid(uuids, count, u1));
}

static void testConcurrentPublishAndSetPortSerializeWithSendLock() {
    struct SyncQueue {
        // Non-atomic fields deliberately catch any missing lock serialization under ASan/UBSan.
        int activeOps = 0;
        int port = 0;
        uint64_t enqueued = 0;
        uint64_t portSets = 0;
        uint64_t seenPortSum = 0;

        bool enqueue() {
            const int enter = ++activeOps;
            assert(enter == 1);
            seenPortSum += uint64_t(port);
            ++enqueued;
            std::this_thread::yield();
            const int exit = --activeOps;
            assert(exit == 0);
            return true;
        }

        void setNotificationPort(int p) {
            const int enter = ++activeOps;
            assert(enter == 1);
            port = p;
            ++portSets;
            std::this_thread::yield();
            const int exit = --activeOps;
            assert(exit == 0);
        }
    };

    struct ModelClient {
        std::mutex lock;
        std::mutex sendLock;
        SyncQueue *queue = nullptr;
        FakeObj *queueMap = nullptr;
        volatile uint32_t failStep = 0;
        uint64_t publishCalls = 0;

        static bool &holdingSendLock() {
            thread_local bool held = false;
            return held;
        }

        ~ModelClient() {
            delete queueMap;
            delete queue;
        }

        int buffersLocked() {
            const bool ok = sm8750video::vtparavirt::ensureQueuePair(
                queue, queueMap,
                []() -> SyncQueue * {
                    assert(!holdingSendLock());
                    std::this_thread::yield();
                    return new SyncQueue();
                },
                [](SyncQueue *) -> FakeObj * {
                    assert(!holdingSendLock());
                    std::this_thread::yield();
                    return new FakeObj{0x7000};
                },
                [](SyncQueue *q) {
                    assert(!holdingSendLock());
                    delete q;
                },
                [](FakeObj *m) {
                    assert(!holdingSendLock());
                    delete m;
                },
                [this](auto &&publish) {
                    std::lock_guard<std::mutex> sg(sendLock);
                    holdingSendLock() = true;
                    ++publishCalls;
                    publish();
                    holdingSendLock() = false;
                },
                failStep);
            return ok ? kOk : kNoMemory;
        }

        bool sendToGuest() {
            std::lock_guard<std::mutex> sg(sendLock);
            holdingSendLock() = true;
            const bool sent = queue && queue->enqueue();
            holdingSendLock() = false;
            return sent;
        }

        int registerNotificationPort(int port) {
            std::lock_guard<std::mutex> lg(lock);
            return sm8750video::vtparavirt::registerPort(
                queue, queueMap,
                [this] { return buffersLocked(); },
                [this, port](SyncQueue *q) {
                    std::lock_guard<std::mutex> sg(sendLock);
                    holdingSendLock() = true;
                    q->setNotificationPort(port);
                    holdingSendLock() = false;
                },
                kOk, kNotReady);
        }
    };

    uint64_t totalSent = 0;
    uint64_t totalPortSets = 0;
    for (int round = 0; round < 64; ++round) {
        ModelClient client;
        std::atomic<bool> stop{false};

        std::thread sender([&] {
            while (!stop.load(std::memory_order_acquire)) {
                (void)client.sendToGuest();
            }
        });

        std::thread control([&] {
            if (round % 2 == 0) {
                std::lock_guard<std::mutex> lg(client.lock);
                assert(client.buffersLocked() == kOk);
            }
            for (int p = 1; p <= 24; ++p) {
                assert(client.registerNotificationPort(p) == kOk);
            }
            stop.store(true, std::memory_order_release);
        });

        control.join();
        sender.join();

        assert(client.queue && client.queueMap);
        assert(client.publishCalls == 1);
        assert(client.queue->port == 24);
        assert(client.queue->portSets == 24);
        assert(client.queue->activeOps == 0);
        totalSent += client.queue->enqueued;
        totalPortSets += client.queue->portSets;
    }
    assert(totalPortSets == 64 * 24);
    (void)totalSent;
}

} // namespace

int main() {
    testQueueMapFailureLeavesPairNullAndRetrySucceeds();
    testSendMapFailurePreservesPriorPair();
    testRegisterNotificationPortPropagatesFailure();
    testRemoveUuidNoSelfOverlap();
    testConcurrentPublishAndSetPortSerializeWithSendLock();
    std::puts("PASS: video-vt-paravirt");
    return 0;
}
