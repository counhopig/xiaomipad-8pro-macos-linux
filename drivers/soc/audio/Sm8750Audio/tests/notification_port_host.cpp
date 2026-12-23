// SPDX-License-Identifier: BSD-2-Clause-Patent
// Multi-threaded ASan+UBSan regression tests for Sm8750AudioUserClient's
// NotificationPortSlot lifecycle: concurrent register/replace/clear, send,
// close, and free must release every port strictly once with zero
// send-after-release and zero leaks for post-close registrations.
#include <assert.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
#include "AudioNotificationPort.h"

namespace {

struct FakePort {
    uint64_t id = 0;
    std::atomic<int> releases{0};
    std::atomic<int> inFlightSends{0};
    std::atomic<bool> sendAfterRelease{false};
    std::atomic<bool> lockHeldOnRelease{false};
};

// Verify pointer-typed ports (matching XNU kernel mach_port_t = ipc_port_t) and
// integer-typed ports (matching host mach_port_t = uint32_t) both compile cleanly.
void testIntegerPortType() {
    sm8750audio::NotificationPortSlot<uint32_t, uint64_t> slot;
    assert(!slot.closing());
    auto r1 = slot.set(17u, 0x1111ULL);
    assert(r1.accepted && r1.toRelease == 0u);

    uint32_t seenPort = 0;
    uint64_t seenRef = 0;
    assert(slot.withActive([&](uint32_t p, uint64_t ref) {
        seenPort = p;
        seenRef = ref;
    }));
    assert(seenPort == 17u && seenRef == 0x1111ULL);

    auto r2 = slot.set(17u, 0x2222ULL);
    assert(r2.accepted && r2.toRelease == 17u);

    auto r3 = slot.set(0u, 0x3333ULL);
    assert(r3.accepted && r3.toRelease == 17u);
    assert(!slot.withActive([&](uint32_t, uint64_t) { assert(false); }));

    auto r4 = slot.set(29u, 0x4444ULL);
    assert(r4.accepted && r4.toRelease == 0u);
    assert(slot.close() == 29u);
    assert(slot.closing());
    assert(slot.close() == 0u);

    auto r5 = slot.set(31u, 0x5555ULL);
    assert(!r5.accepted && r5.toRelease == 31u);
    assert(!slot.withActive([&](uint32_t, uint64_t) { assert(false); }));
}

void testDeterministicCloseAndFree() {
    FakePort p1{1}, p2{2}, p3{3};
    sm8750audio::NotificationPortSlot<FakePort *, uint64_t> slot;
    auto release = [](FakePort *p) {
        if (!p) return;
        if (p->inFlightSends.load(std::memory_order_acquire) != 0) p->sendAfterRelease.store(true);
        p->releases.fetch_add(1, std::memory_order_acq_rel);
    };

    auto r1 = slot.set(&p1, 100);
    assert(r1.accepted && !r1.toRelease);
    auto r2 = slot.set(&p2, 200);
    assert(r2.accepted && r2.toRelease == &p1);
    release(r2.toRelease);

    // clientClose() detaches and releases p2 once.
    release(slot.close());
    // free() calling close() again returns nullptr and never double-releases.
    release(slot.close());
    // Registration after close is rejected and hands back p3 for release.
    auto r3 = slot.set(&p3, 300);
    assert(!r3.accepted && r3.toRelease == &p3);
    release(r3.toRelease);

    assert(p1.releases.load() == 1 && !p1.sendAfterRelease.load());
    assert(p2.releases.load() == 1 && !p2.sendAfterRelease.load());
    assert(p3.releases.load() == 1 && !p3.sendAfterRelease.load());
}

void testConcurrentStress() {
    constexpr int kRounds = 200;
    constexpr int kPortsPerRegThread = 80;
    constexpr int kRegThreads = 3;
    constexpr int kSendThreads = 3;

    for (int round = 0; round < kRounds; ++round) {
        std::vector<FakePort> ports(kRegThreads * kPortsPerRegThread);
        for (size_t i = 0; i < ports.size(); ++i) ports[i].id = i + 1;

        thread_local bool holdingLock = false;
        std::mutex lock;
        sm8750audio::NotificationPortSlot<FakePort *, uint64_t> slot;
        std::atomic<bool> start{false};
        std::atomic<bool> regDone{false};
        std::atomic<uint64_t> sendsCompleted{0};
        std::atomic<uint64_t> postCloseRejected{0};

        auto releaseOutOfLock = [&](FakePort *p) {
            if (!p) return;
            if (holdingLock) p->lockHeldOnRelease.store(true, std::memory_order_release);
            if (p->inFlightSends.load(std::memory_order_acquire) != 0)
                p->sendAfterRelease.store(true, std::memory_order_release);
            const int prev = p->releases.fetch_add(1, std::memory_order_acq_rel);
            assert(prev == 0);
        };

        auto regPort = [&](FakePort *p, uint64_t refCon) {
            sm8750audio::NotificationPortSlot<FakePort *, uint64_t>::SwapResult res;
            {
                std::lock_guard<std::mutex> guard(lock);
                holdingLock = true;
                res = slot.set(p, refCon);
                holdingLock = false;
            }
            if (!res.accepted) postCloseRejected.fetch_add(1, std::memory_order_relaxed);
            releaseOutOfLock(res.toRelease);
        };

        auto closePort = [&]() {
            FakePort *old = nullptr;
            {
                std::lock_guard<std::mutex> guard(lock);
                holdingLock = true;
                old = slot.close();
                holdingLock = false;
            }
            releaseOutOfLock(old);
        };

        std::vector<std::thread> threads;
        threads.reserve(kRegThreads + kSendThreads + 1);

        std::atomic<int> remainingReg{kRegThreads};
        for (int t = 0; t < kRegThreads; ++t) {
            threads.emplace_back([&, t]() {
                while (!start.load(std::memory_order_acquire)) {}
                for (int i = 0; i < kPortsPerRegThread; ++i) {
                    FakePort *p = &ports[static_cast<size_t>(t * kPortsPerRegThread + i)];
                    regPort(p, p->id);
                    if ((i % 7) == 0) regPort(nullptr, 0);
                }
                if (remainingReg.fetch_sub(1, std::memory_order_acq_rel) == 1)
                    regDone.store(true, std::memory_order_release);
            });
        }

        for (int t = 0; t < kSendThreads; ++t) {
            threads.emplace_back([&]() {
                while (!start.load(std::memory_order_acquire)) {}
                while (!regDone.load(std::memory_order_acquire)) {
                    std::lock_guard<std::mutex> guard(lock);
                    holdingLock = true;
                    slot.withActive([&](FakePort *p, uint64_t refCon) {
                        assert(refCon == p->id);
                        if (p->releases.load(std::memory_order_acquire) != 0)
                            p->sendAfterRelease.store(true, std::memory_order_release);
                        p->inFlightSends.fetch_add(1, std::memory_order_acq_rel);
                        std::atomic_signal_fence(std::memory_order_seq_cst);
                        p->inFlightSends.fetch_sub(1, std::memory_order_acq_rel);
                        sendsCompleted.fetch_add(1, std::memory_order_relaxed);
                    });
                    holdingLock = false;
                }
            });
        }

        threads.emplace_back([&, round]() {
            while (!start.load(std::memory_order_acquire)) {}
            // Vary close timing across rounds so it hits before, during, and after registrations.
            if ((round % 3) != 0) {
                for (int spin = 0; spin < (round % 17) * 50; ++spin) std::this_thread::yield();
            }
            closePort();
        });

        start.store(true, std::memory_order_release);
        for (auto &th : threads) th.join();

        // Simulate free(): calling close() again must be idempotent.
        closePort();

        // Post-close registration check.
        FakePort late{99999};
        regPort(&late, late.id);
        assert(late.releases.load() == 1 && !late.sendAfterRelease.load() && !late.lockHeldOnRelease.load());

        for (const auto &p : ports) {
            assert(p.releases.load() == 1);
            assert(!p.sendAfterRelease.load());
            assert(!p.lockHeldOnRelease.load());
            assert(p.inFlightSends.load() == 0);
        }
        assert(postCloseRejected.load() >= 1);
        (void)sendsCompleted;
    }
}

}  // namespace

int main() {
    testIntegerPortType();
    testDeterministicCloseAndFree();
    testConcurrentStress();
    std::puts("audio-notification-port: ok");
    return 0;
}
