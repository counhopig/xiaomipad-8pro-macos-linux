// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lock-free attach/notify/bounded-detach link for PianoPower's pump and pen wake callbacks.
#pragma once
#include <stdint.h>

namespace sm8750power {

// Match the existing 10 us IODelay spin step in piano_power_pump_detach and
// piano_power_pen_detach (PianoPower.cpp), capped at 100 iterations (~1 ms).
constexpr uint32_t kWakeDetachSpinIters = 100u;
constexpr uint32_t kWakeDetachSpinUs = 10u;
// After the brief busy-spin, yield via 1 ms IOSleep up to a 2000 ms teardown
// drain bound in piano_power_pump_detach and piano_power_pen_detach.
constexpr uint32_t kWakeDetachSleepMs = 1u;
constexpr uint32_t kWakeDetachTimeoutMs = 2000u;

struct WakeLinkState {
    static constexpr uint32_t kDetached = 0u;
    static constexpr uint32_t kAttaching = 1u;
    static constexpr uint32_t kAttached = 2u;

    void (*wake)(void *) = nullptr;
    void *ctx = nullptr;
    uint32_t state = kDetached;
    uint32_t calls = 0;

    void notify()
    {
        if (__atomic_load_n(&state, __ATOMIC_SEQ_CST) != kAttached) return;
        __atomic_add_fetch(&calls, 1u, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&state, __ATOMIC_SEQ_CST) == kAttached) {
            // Both wake and ctx are immutable while calls > 0 because attach()
            // refuses to modify them unless state == kAttaching and calls == 0.
            void (*fn)(void *) = __atomic_load_n(&wake, __ATOMIC_SEQ_CST);
            void *arg = __atomic_load_n(&ctx, __ATOMIC_SEQ_CST);
            if (fn) fn(arg);
        }
        __atomic_sub_fetch(&calls, 1u, __ATOMIC_SEQ_CST);
    }

    bool attach(void (*fn)(void *), void *arg)
    {
        if (!fn) return false;
        uint32_t expected = kDetached;
        if (!__atomic_compare_exchange_n(&state, &expected, kAttaching, false,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            return false;
        }
        if (__atomic_load_n(&calls, __ATOMIC_SEQ_CST) != 0u) {
            __atomic_store_n(&state, kDetached, __ATOMIC_SEQ_CST);
            return false;
        }
        __atomic_store_n(&ctx, arg, __ATOMIC_SEQ_CST);
        __atomic_store_n(&wake, fn, __ATOMIC_SEQ_CST);
        __atomic_store_n(&state, kAttached, __ATOMIC_SEQ_CST);
        return true;
    }

    // Attempts to clear wake and ctx once calls reaches 0 without racing a new
    // attach(). Returns true if the prior callback is guaranteed finished.
    bool tryFinishDrain()
    {
        for (;;) {
            if (__atomic_load_n(&calls, __ATOMIC_SEQ_CST) != 0u) return false;
            uint32_t expected = kDetached;
            if (__atomic_compare_exchange_n(&state, &expected, kAttaching, false,
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                if (__atomic_load_n(&calls, __ATOMIC_SEQ_CST) == 0u) {
                    __atomic_store_n(&wake, nullptr, __ATOMIC_SEQ_CST);
                    __atomic_store_n(&ctx, nullptr, __ATOMIC_SEQ_CST);
                    __atomic_store_n(&state, kDetached, __ATOMIC_SEQ_CST);
                    return true;
                }
                __atomic_store_n(&state, kDetached, __ATOMIC_SEQ_CST);
                return false;
            }
            if (expected == kAttached) {
                // A concurrent attach() succeeded after observing calls == 0, so
                // prior callbacks are done; leave the new registration intact.
                return true;
            }
            // expected == kAttaching: let the in-flight attach() attempt complete.
        }
    }

    // Transitions state out of kAttached so no new callbacks start, then drains
    // in-flight calls with a brief busy-spin followed by yielding sleeps up to
    // timeoutMs. Leaves wake and ctx untouched while calls > 0 so a stalled
    // callback cannot observe null or torn state on timeout. Returns true if
    // drained, false if timed out.
    template <typename DelayUsFn, typename SleepMsFn>
    bool detachBounded(DelayUsFn &&delayUs, SleepMsFn &&sleepMs,
                       uint32_t spinIters = kWakeDetachSpinIters,
                       uint32_t spinUs = kWakeDetachSpinUs,
                       uint32_t sleepMsStep = kWakeDetachSleepMs,
                       uint32_t timeoutMs = kWakeDetachTimeoutMs)
    {
        for (;;) {
            uint32_t s = __atomic_load_n(&state, __ATOMIC_SEQ_CST);
            if (s == kDetached) break;
            if (s == kAttaching) continue;
            uint32_t expected = kAttached;
            if (__atomic_compare_exchange_n(&state, &expected, kDetached, false,
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                break;
            }
        }
        for (uint32_t i = 0; i < spinIters; ++i) {
            if (tryFinishDrain()) return true;
            delayUs(spinUs);
        }
        uint32_t waitedMs = 0;
        while (!tryFinishDrain()) {
            if (waitedMs >= timeoutMs) return false;
            const uint32_t remaining = timeoutMs - waitedMs;
            const uint32_t rawStep = sleepMsStep ? sleepMsStep : 1u;
            const uint32_t step = remaining < rawStep ? remaining : rawStep;
            sleepMs(step);
            waitedMs += step;
        }
        return true;
    }
};

}  // namespace sm8750power
