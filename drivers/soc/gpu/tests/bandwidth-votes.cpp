/* SPDX-License-Identifier: MIT */
// Host test for Sm8750BandwidthVotes.h: piano 3200x2136@120/144/90/60 Hz scanout bandwidth,
// 8 ms CPU cluster rise debounce, 64 ms drop hysteresis, immediate display/underrun rises,
// split average vs peak aggregation, RPMh refusal retry, system sleep park/unpark, and concurrency.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
#include "Sm8750BandwidthVotes.h"

static int failures;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

using Rate = Sm8750BandwidthRate;
static constexpr uint32_t Lowest = Sm8750BandwidthVotes::LowestPeak;
static constexpr uint32_t Highest = Sm8750BandwidthVotes::HighestPeak;
static constexpr uint32_t Window = Sm8750BandwidthVotes::WindowMs;
static constexpr uint32_t Hold = Sm8750BandwidthVotes::HoldMs;
// Piano 3200x2136 scanout rates (Linux dpu_plane.c _dpu_plane_calc_bw * 120/100):
static constexpr Rate Piano120{4257792u, 800000u};
static constexpr Rate Piano144{5109350u, 800000u};
static constexpr Rate Piano90{3193344u, 800000u};
static constexpr Rate Piano60{4257792u, 800000u};

struct FakeEnv {
    std::atomic<uint64_t> clockNs{1000000};
    std::atomic<int> spinDepth{0};
    std::atomic<int> armCallDepth{0};
    std::mutex sendMu;
    std::mutex spinMu;
    std::mutex stateMu;
    int refusal = 0;
    uint32_t wokenNow = 0;
    uint64_t delayedDeadline = UINT64_MAX;
    uint32_t cancels = 0;
    std::vector<Rate> sent;

    Sm8750BandwidthEnv env()
    {
        Sm8750BandwidthEnv e{};
        e.ctx = this;
        e.now = [](void *c) { return static_cast<FakeEnv *>(c)->clockNs.load(); };
        e.nsToAbs = [](void *, uint64_t ns) { return ns; };
        e.mutexLock = [](void *c) { static_cast<FakeEnv *>(c)->sendMu.lock(); };
        e.mutexUnlock = [](void *c) { static_cast<FakeEnv *>(c)->sendMu.unlock(); };
        e.spinLock = [](void *c) -> uintptr_t {
            auto *f = static_cast<FakeEnv *>(c);
            f->spinMu.lock();
            f->spinDepth.fetch_add(1);
            return 0;
        };
        e.spinUnlock = [](void *c, uintptr_t) {
            auto *f = static_cast<FakeEnv *>(c);
            f->spinDepth.fetch_sub(1);
            f->spinMu.unlock();
        };
        e.callNow = [](void *c) {
            auto *f = static_cast<FakeEnv *>(c);
            CHECK(f->spinDepth.load() == 0);
            std::lock_guard<std::mutex> g(f->stateMu);
            ++f->wokenNow;
        };
        e.callDelayed = [](void *c, uint64_t d) {
            auto *f = static_cast<FakeEnv *>(c);
            CHECK(f->spinDepth.load() == 0);
            CHECK(f->armCallDepth.fetch_add(1) == 0);
            {
                std::lock_guard<std::mutex> g(f->stateMu);
                f->delayedDeadline = d;
            }
            f->armCallDepth.fetch_sub(1);
        };
        e.callCancel = [](void *c) {
            auto *f = static_cast<FakeEnv *>(c);
            CHECK(f->spinDepth.load() == 0);
            CHECK(f->armCallDepth.fetch_add(1) == 0);
            {
                std::lock_guard<std::mutex> g(f->stateMu);
                f->delayedDeadline = UINT64_MAX;
                ++f->cancels;
            }
            f->armCallDepth.fetch_sub(1);
        };
        e.send = [](void *c, uint32_t avg, uint32_t peak) -> int {
            auto *f = static_cast<FakeEnv *>(c);
            CHECK(f->spinDepth.load() == 0);
            if (f->refusal) return f->refusal;
            f->sent.push_back({avg, peak});
            return Sm8750RpmhOk;
        };
        return e;
    }

    void resetStats()
    {
        sent.clear();
        std::lock_guard<std::mutex> g(stateMu);
        wokenNow = 0;
        cancels = 0;
    }
    uint32_t woken() { std::lock_guard<std::mutex> g(stateMu); return wokenNow; }
    uint64_t deadline() { std::lock_guard<std::mutex> g(stateMu); return delayedDeadline; }

    void pass(Sm8750BandwidthVotes &v, uint64_t ms)
    {
        const uint64_t end = clockNs.load() + ms * 1000000ULL;
        for (;;) {
            const uint64_t dl = deadline();
            if (dl > end) break;
            clockNs.store(dl);
            {
                std::lock_guard<std::mutex> g(stateMu);
                delayedDeadline = UINT64_MAX;
            }
            v.settle();
        }
        clockNs.store(end);
    }
};

struct Quiet {
    FakeEnv f;
    Sm8750BandwidthVotes v;
    explicit Quiet(Rate disp = Piano120)
    {
        v.need(SM8750_BANDWIDTH_DISPLAY, disp);
        v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest});
        v.need(SM8750_BANDWIDTH_CPU1, {0, Lowest});
        CHECK(v.start(f.env()) == Sm8750RpmhOk);
        f.resetStats();
    }
};

static void testBoot()
{
    FakeEnv f;
    Sm8750BandwidthVotes v;
    v.need(SM8750_BANDWIDTH_DISPLAY, Piano120);
    CHECK(!v.active() && f.sent.empty() && v.settle() == Sm8750RpmhOk);
    /* Clusters start at HighestPeak until thermal driver reports. */
    CHECK(v.start(f.env()) == Sm8750RpmhOk);
    CHECK(v.active() && f.sent.size() == 1);
    CHECK(v.report().sent == (Rate{Piano120.average, Highest}));
    /* Once both clusters report min frequency, drops after 64 ms hold. */
    v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest});
    v.need(SM8750_BANDWIDTH_CPU1, {0, Lowest});
    CHECK(v.report().sent == (Rate{Piano120.average, Highest}));
    f.pass(v, Hold - 1);
    CHECK(f.sent.size() == 1);
    f.pass(v, 1);
    CHECK(f.sent.size() == 2 && v.report().sent == (Rate{Piano120.average, Lowest}));
    CHECK(v.report().lowered == 1);
}

static void testPianoModesImmediate()
{
    Quiet q(Piano120);
    CHECK(q.v.report().sent == (Rate{Piano120.average, Lowest}));
    /* 120 -> 144 Hz raises immediately (no 8 ms debounce for display). */
    q.v.need(SM8750_BANDWIDTH_DISPLAY, Piano144);
    CHECK(q.f.woken() == 1);
    CHECK(q.v.settle() == Sm8750RpmhOk);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent == (Rate{Piano144.average, Lowest}));
    /* 144 -> 90 Hz holds for 64 ms. */
    q.v.need(SM8750_BANDWIDTH_DISPLAY, Piano90);
    q.f.pass(q.v, Hold - 1);
    CHECK(q.f.sent.size() == 1);
    q.f.pass(q.v, 1);
    CHECK(q.f.sent.size() == 2 && q.v.report().sent == (Rate{Piano90.average, Lowest}));
    /* 90 -> 60 Hz (vtotal 4620 = same rate as 120 Hz) rises immediately. */
    q.v.need(SM8750_BANDWIDTH_DISPLAY, Piano60);
    CHECK(q.v.settle() == Sm8750RpmhOk);
    CHECK(q.v.report().sent == (Rate{Piano60.average, Lowest}));
    /* Underrun floor rises immediately too. */
    q.v.need(SM8750_BANDWIDTH_UNDERRUN, {0, 10687500u});
    CHECK(q.v.settle() == Sm8750RpmhOk);
    CHECK(q.v.report().sent == (Rate{Piano60.average, 10687500u}));
    q.v.need(SM8750_BANDWIDTH_UNDERRUN, {0, 0});
    q.f.pass(q.v, Hold);
    CHECK(q.v.report().sent == (Rate{Piano60.average, Lowest}));
}

static void testMoreOnceItLasts()
{
    Quiet q;
    q.v.need(SM8750_BANDWIDTH_CPU1, {0, 3187 * 4000});
    CHECK(q.f.sent.empty() && !q.f.woken());
    q.f.pass(q.v, Window - 1);
    CHECK(q.f.sent.empty() && !q.v.settle() && q.f.sent.empty());
    q.f.pass(q.v, 1);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent == (Rate{Piano120.average, 3187 * 4000}) && q.v.report().raised == 1);
    /* Dips shorter than hold, and repeated identical writes, wake and send nothing. */
    q.f.resetStats();
    for (unsigned i = 0; i < 50; ++i) {
        q.v.need(SM8750_BANDWIDTH_CPU1, {0, Lowest});
        q.f.pass(q.v, 8);
        q.v.need(SM8750_BANDWIDTH_CPU1, {0, 3187 * 4000});
        q.v.need(SM8750_BANDWIDTH_CPU1, {0, 3187 * 4000});
        q.f.pass(q.v, 8);
    }
    CHECK(q.f.sent.empty() && !q.f.woken());
    /* Lower to the highest value that lasted during the hold, then finish dropping. */
    q.v.need(SM8750_BANDWIDTH_CPU1, {0, Lowest});
    q.f.pass(q.v, Hold / 2);
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 2092 * 4000});
    q.f.pass(q.v, Window);
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 3686 * 4000});   /* transient spike < 8 ms */
    q.f.pass(q.v, 1);
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest});
    q.f.pass(q.v, Hold / 2);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent.peak == 2092 * 4000);
    q.f.pass(q.v, Hold + 1);
    CHECK(q.f.sent.size() == 2 && q.v.report().sent.peak == Lowest && q.v.report().lowered >= 2);
}

static void testBurstsDebounced()
{
    Quiet q;
    /* 100 idle desktop 2 ms CPU bursts never wake the voter or send an RPMh request. */
    for (unsigned i = 0; i < 100; ++i) {
        q.v.need(SM8750_BANDWIDTH_CPU0, {0, 3187 * 4000});
        q.f.pass(q.v, 2);
        q.v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest});
        q.f.pass(q.v, 98);
    }
    CHECK(q.f.sent.empty() && !q.f.woken());
    /* Sustained 20 ms burst does vote once. */
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 3187 * 4000});
    q.f.pass(q.v, 20);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent.peak == 3187 * 4000);
    /* Short 2 ms bursts do not keep a pending drop up. */
    for (unsigned i = 0; i < Hold / 10 + 1; ++i) {
        q.v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest});
        q.f.pass(q.v, 8);
        q.v.need(SM8750_BANDWIDTH_CPU0, {0, 3187 * 4000});
        q.f.pass(q.v, 2);
    }
    CHECK(q.f.sent.size() == 2 && q.v.report().sent.peak == Lowest);
}

static void testRiseThenDrop()
{
    Quiet q;
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 3686 * 4000});
    q.f.clockNs += Window * 1000000ULL;
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest});
    CHECK(q.v.settle() == Sm8750RpmhOk);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent.peak == 3686 * 4000);
    q.f.pass(q.v, Hold);
    CHECK(q.f.sent.size() == 2 && q.v.report().sent.peak == Lowest);
}

static void testSumsAndSplit()
{
    Quiet q;
    q.v.need(SM8750_BANDWIDTH_CPU0, {1000000u, 1353 * 4000});
    q.v.need(SM8750_BANDWIDTH_CPU1, {2000000u, 1555 * 4000});
    q.f.pass(q.v, Window);
    CHECK(q.v.report().sent == (Rate{Piano120.average + 3000000u, 1555 * 4000}));
    q.v.need(SM8750_BANDWIDTH_DISPLAY, Piano144);
    CHECK(q.v.settle() == Sm8750RpmhOk);
    CHECK(q.v.report().sent == (Rate{Piano144.average + 3000000u, 1555 * 4000}));
}

static void testRefusedRetry()
{
    Quiet q;
    q.f.refusal = Sm8750RpmhTimeout;
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 2092 * 4000});
    q.f.pass(q.v, Window);
    CHECK(q.f.sent.empty() && q.v.report().failed == 1 && q.v.settle() == Sm8750RpmhTimeout);
    q.f.refusal = 0;
    q.v.need(SM8750_BANDWIDTH_CPU1, {0, 1353 * 4000});
    q.f.pass(q.v, Hold);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent.peak == 2092 * 4000);
}

static void testSleepParkUnpark()
{
    Quiet q;
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 1353 * 4000});
    q.f.pass(q.v, Window);
    /* Display still scanning: keep display avg + LowestPeak floor. */
    CHECK(!q.v.park(true) && q.v.report().parked && q.v.report().sent == (Rate{Piano120.average, Lowest}));
    /* While parked, cluster reports are stored without sending RPMh requests. */
    const size_t sentBefore = q.f.sent.size();
    q.v.need(SM8750_BANDWIDTH_CPU1, {0, 3187 * 4000});
    CHECK(q.f.sent.size() == sentBefore);
    /* Unpark restores latest needs. */
    CHECK(!q.v.unpark() && !q.v.report().parked && q.v.report().sent == (Rate{Piano120.average, 3187 * 4000}));
    /* Panel stopped: park drops to {0, 0} keepalive minimum. */
    CHECK(!q.v.park(false) && q.v.report().sent == (Rate{0, 0}));
    CHECK(!q.v.unpark() && q.v.report().sent == (Rate{Piano120.average, 3187 * 4000}));
}

static void testTogether()
{
    Quiet q;
    std::vector<std::thread> threads;
    for (unsigned round = 0; round < 16; ++round) {
        threads.clear();
        for (unsigned c = 0; c < 2; ++c) {
            threads.emplace_back([&, c, round] {
                for (unsigned i = 0; i < 64; ++i) {
                    const uint32_t peak = ((round + i + c) & 1) ? 3187 * 4000 : Lowest;
                    q.v.need(SM8750_BANDWIDTH_CPU0 + c, {0, peak});
                    q.f.clockNs.fetch_add(1000000ULL);
                }
            });
        }
        for (auto &t : threads) t.join();
        const uint32_t a = q.v.needOf(SM8750_BANDWIDTH_CPU0).peak;
        const uint32_t b = q.v.needOf(SM8750_BANDWIDTH_CPU1).peak;
        q.f.clockNs.fetch_add(Window * 1000000ULL);
        CHECK(!q.v.settle() && q.v.report().sent.peak >= std::max(a, b));
        q.f.clockNs.fetch_add(uint64_t(Hold) * 2000000ULL);
        CHECK(!q.v.settle() && q.v.report().sent.peak == std::max(a, b));
    }
}

static void testWakeUnsafeDeferral()
{
    Quiet q;
    /* Wake-unsafe rise records demand without calling callNow/callDelayed/callCancel. */
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, 3187 * 4000}, false);
    CHECK(q.f.woken() == 0 && q.f.deadline() == UINT64_MAX && q.f.cancels == 0 && q.f.sent.empty());
    /* Flushing arms the 8 ms delayed debounce timer outside spinlock. */
    q.v.flushDeferred();
    CHECK(q.f.deadline() != UINT64_MAX && q.f.woken() == 0);
    q.f.pass(q.v, Window);
    CHECK(q.f.sent.size() == 1 && q.v.report().sent.peak == 3187 * 4000);
    /* Wake-unsafe immediate display rise defers callNow until flushDeferred(). */
    q.v.need(SM8750_BANDWIDTH_DISPLAY, Piano144, false);
    CHECK(q.f.woken() == 0 && q.f.sent.size() == 1);
    q.v.flushDeferred();
    CHECK(q.f.woken() == 1 && q.v.settle() == Sm8750RpmhOk);
    CHECK(q.v.report().sent == (Rate{Piano144.average, 3187 * 4000}));
    /* Wake-unsafe drop defers timer arming until next wake-safe call. */
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest}, false);
    CHECK(q.f.deadline() == UINT64_MAX);
    q.v.need(SM8750_BANDWIDTH_CPU0, {0, Lowest}, true);
    CHECK(q.f.deadline() != UINT64_MAX);
    q.f.pass(q.v, Hold);
    CHECK(q.v.report().sent == (Rate{Piano144.average, Lowest}));
}

int main()
{
    testBoot();
    testPianoModesImmediate();
    testMoreOnceItLasts();
    testBurstsDebounced();
    testRiseThenDrop();
    testSumsAndSplit();
    testRefusedRetry();
    testSleepParkUnpark();
    testWakeUnsafeDeferral();
    testTogether();
    if (!failures) std::puts("PASS: bandwidth-votes (piano 3200x2136, 8 ms debounce, 64 ms hold, park/unpark)");
    return failures != 0;
}
