// SPDX-License-Identifier: BSD-2-Clause-Patent
// Multi-threaded host tests for WakeLinkState bounded detach drain.
// Build: c++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread -I.. wake_drain.cpp
#include "WakeLink.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using sm8750power::WakeLinkState;

namespace {

struct BarrierCtx {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<int> completed{0};
    std::atomic<void *> observedArg{nullptr};
    int sentinel = 0x5a5a1234;
};

struct CounterCtx {
    std::atomic<int> calls{0};
    std::atomic<void *> lastArg{nullptr};
    uint32_t tag = 0;
};

void barrierWake(void *arg)
{
    auto *ctx = static_cast<BarrierCtx *>(arg);
    assert(ctx != nullptr);
    assert(ctx->sentinel == 0x5a5a1234);
    ctx->observedArg.store(arg, std::memory_order_release);
    ctx->entered.store(true, std::memory_order_release);
    while (!ctx->release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    ctx->completed.fetch_add(1, std::memory_order_release);
}

void counterWake(void *arg)
{
    auto *ctx = static_cast<CounterCtx *>(arg);
    assert(ctx != nullptr);
    ctx->lastArg.store(arg, std::memory_order_release);
    ctx->calls.fetch_add(1, std::memory_order_release);
}

void taggedWakeA(void *arg)
{
    auto *ctx = static_cast<CounterCtx *>(arg);
    assert(ctx != nullptr);
    assert(ctx->tag == 0x1111u);
    ctx->calls.fetch_add(1, std::memory_order_relaxed);
}

void taggedWakeB(void *arg)
{
    auto *ctx = static_cast<CounterCtx *>(arg);
    assert(ctx != nullptr);
    assert(ctx->tag == 0x2222u);
    ctx->calls.fetch_add(1, std::memory_order_relaxed);
}

void testUnattachedAndAttachRules()
{
    WakeLinkState link;
    uint32_t delays = 0, sleeps = 0;
    assert(link.detachBounded([&](uint32_t) { ++delays; }, [&](uint32_t) { ++sleeps; }));
    assert(delays == 0 && sleeps == 0);
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);

    int x = 1;
    assert(!link.attach(nullptr, &x));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(link.attach(barrierWake, &x));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kAttached);
    assert(!link.attach(barrierWake, &x));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kAttached);
    assert(link.detachBounded([&](uint32_t) { ++delays; }, [&](uint32_t) { ++sleeps; }));
    assert(delays == 0 && sleeps == 0);
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
}

void testFastDrain()
{
    WakeLinkState link;
    BarrierCtx ctx;
    assert(link.attach(barrierWake, &ctx));

    std::thread caller([&] { link.notify(); });
    while (!ctx.entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::atomic<uint32_t> delays{0}, sleeps{0};
    const bool drained = link.detachBounded(
        [&](uint32_t us) {
            if (delays.fetch_add(1, std::memory_order_relaxed) == 2u) {
                ctx.release.store(true, std::memory_order_release);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(us));
        },
        [&](uint32_t ms) {
            sleeps.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        },
        /*spinIters=*/100, /*spinUs=*/50, /*sleepMsStep=*/1, /*timeoutMs=*/100);
    caller.join();

    assert(drained);
    assert(ctx.completed.load(std::memory_order_acquire) == 1);
    assert(delays.load() >= 3u);
    assert(sleeps.load() == 0u);
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 0u);
}

void testDelayedDrain()
{
    WakeLinkState link;
    BarrierCtx ctx;
    assert(link.attach(barrierWake, &ctx));

    std::thread caller([&] { link.notify(); });
    while (!ctx.entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::atomic<uint32_t> delays{0}, sleeps{0};
    const bool drained = link.detachBounded(
        [&](uint32_t us) {
            delays.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::microseconds(us));
        },
        [&](uint32_t ms) {
            if (sleeps.fetch_add(1, std::memory_order_relaxed) == 3u) {
                ctx.release.store(true, std::memory_order_release);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        },
        /*spinIters=*/4, /*spinUs=*/10, /*sleepMsStep=*/1, /*timeoutMs=*/200);
    caller.join();

    assert(drained);
    assert(ctx.completed.load(std::memory_order_acquire) == 1);
    assert(delays.load() == 4u);
    assert(sleeps.load() >= 4u);
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 0u);
}

void testBoundedTimeout()
{
    WakeLinkState link;
    BarrierCtx ctx;
    assert(link.attach(barrierWake, &ctx));

    std::thread caller([&] { link.notify(); });
    while (!ctx.entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    uint32_t delays = 0, sleptMs = 0;
    const bool drained = link.detachBounded(
        [&](uint32_t) { ++delays; },
        [&](uint32_t ms) {
            sleptMs += ms;
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        },
        /*spinIters=*/3, /*spinUs=*/10, /*sleepMsStep=*/2, /*timeoutMs=*/7);

    assert(!drained);
    assert(delays == 3u);
    assert(sleptMs == 7u);
    // state is kDetached so new notify() skips dispatch, while wake and ctx stay intact
    // until calls reaches 0 so any stalled callback cannot observe null or torn state.
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == barrierWake);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == &ctx);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 1u);

    // Subsequent notify() must not invoke the detached callback.
    link.notify();
    assert(ctx.completed.load(std::memory_order_acquire) == 0);

    // Now unblock the stalled callback and verify it finishes cleanly.
    ctx.release.store(true, std::memory_order_release);
    caller.join();
    assert(ctx.completed.load(std::memory_order_acquire) == 1);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 0u);

    // A subsequent detach drains immediately and clears wake and ctx.
    assert(link.detachBounded([&](uint32_t) {}, [&](uint32_t) {}));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
}

void testPostTimeoutAttachRejectedAndPreservesStalledCall()
{
    WakeLinkState link;
    BarrierCtx oldCtx;
    CounterCtx newCtx;
    assert(link.attach(barrierWake, &oldCtx));

    std::thread caller([&] { link.notify(); });
    while (!oldCtx.entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    const bool drained = link.detachBounded(
        [](uint32_t) {},
        [](uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); },
        /*spinIters=*/2, /*spinUs=*/10, /*sleepMsStep=*/1, /*timeoutMs=*/3);
    assert(!drained);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 1u);
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);

    // Post-timeout attach() while calls > 0 MUST fail without touching wake or ctx.
    assert(!link.attach(counterWake, &newCtx));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == barrierWake);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == &oldCtx);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 1u);

    // Stalled notify() must have received oldCtx, never newCtx.
    oldCtx.release.store(true, std::memory_order_release);
    caller.join();
    assert(oldCtx.observedArg.load(std::memory_order_acquire) == &oldCtx);
    assert(oldCtx.completed.load(std::memory_order_acquire) == 1);
    assert(newCtx.calls.load(std::memory_order_acquire) == 0);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 0u);

    // Once calls == 0, attach() succeeds and future notify() calls newFn(newCtx).
    assert(link.attach(counterWake, &newCtx));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kAttached);
    link.notify();
    assert(newCtx.calls.load(std::memory_order_acquire) == 1);
    assert(newCtx.lastArg.load(std::memory_order_acquire) == &newCtx);
    assert(oldCtx.completed.load(std::memory_order_acquire) == 1);

    assert(link.detachBounded([](uint32_t) {}, [](uint32_t) {}));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
}

void testConcurrentAttachOnlyOneWins()
{
    constexpr int kThreads = 8;
    constexpr int kRounds = 200;

    for (int round = 0; round < kRounds; ++round) {
        WakeLinkState link;
        CounterCtx ctxs[kThreads];
        std::atomic<bool> go{false};
        std::atomic<int> winners{0};
        std::atomic<int> winnerIdx{-1};

        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (int i = 0; i < kThreads; ++i) {
            threads.emplace_back([&, i] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                if (link.attach(counterWake, &ctxs[i])) {
                    winners.fetch_add(1, std::memory_order_relaxed);
                    winnerIdx.store(i, std::memory_order_release);
                }
            });
        }

        go.store(true, std::memory_order_release);
        for (auto &t : threads) t.join();

        assert(winners.load(std::memory_order_acquire) == 1);
        const int idx = winnerIdx.load(std::memory_order_acquire);
        assert(idx >= 0 && idx < kThreads);
        assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kAttached);
        assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == counterWake);
        assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == &ctxs[idx]);

        link.notify();
        for (int i = 0; i < kThreads; ++i) {
            assert(ctxs[i].calls.load(std::memory_order_acquire) == (i == idx ? 1 : 0));
        }

        assert(link.detachBounded([](uint32_t) {}, [](uint32_t) {}));
        assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
        assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
        assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
    }
}

void testConcurrentAttachNotifyDetachStress()
{
    WakeLinkState link;
    CounterCtx ctxA;
    CounterCtx ctxB;
    ctxA.tag = 0x1111u;
    ctxB.tag = 0x2222u;
    std::atomic<bool> stop{false};

    std::thread notifier([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            link.notify();
        }
    });
    std::thread ownerA([&] {
        for (int i = 0; i < 2000; ++i) {
            if (link.attach(taggedWakeA, &ctxA)) {
                std::this_thread::yield();
                assert(link.detachBounded([](uint32_t) {},
                                          [](uint32_t ms) {
                                              std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                                          },
                                          /*spinIters=*/100, /*spinUs=*/10,
                                          /*sleepMsStep=*/1, /*timeoutMs=*/500));
            }
        }
    });
    std::thread ownerB([&] {
        for (int i = 0; i < 2000; ++i) {
            if (link.attach(taggedWakeB, &ctxB)) {
                std::this_thread::yield();
                assert(link.detachBounded([](uint32_t) {},
                                          [](uint32_t ms) {
                                              std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                                          },
                                          /*spinIters=*/100, /*spinUs=*/10,
                                          /*sleepMsStep=*/1, /*timeoutMs=*/500));
            }
        }
    });

    ownerA.join();
    ownerB.join();
    stop.store(true, std::memory_order_relaxed);
    notifier.join();

    assert(link.detachBounded([](uint32_t) {}, [](uint32_t) {}));
    assert(__atomic_load_n(&link.state, __ATOMIC_SEQ_CST) == WakeLinkState::kDetached);
    assert(__atomic_load_n(&link.wake, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.ctx, __ATOMIC_SEQ_CST) == nullptr);
    assert(__atomic_load_n(&link.calls, __ATOMIC_SEQ_CST) == 0u);
}

}  // namespace

int main()
{
    testUnattachedAndAttachRules();
    testFastDrain();
    testDelayedDrain();
    testBoundedTimeout();
    testPostTimeoutAttachRejectedAndPreservesStalledCall();
    testConcurrentAttachOnlyOneWins();
    testConcurrentAttachNotifyDetachStress();
    std::puts("wake_drain: all checks passed");
    return 0;
}
