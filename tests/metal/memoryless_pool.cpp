// SPDX-License-Identifier: BSD-2-Clause-Patent
// Idle memoryless pool retention, best-fit reuse, memory-pressure drain and lock-free destruction.
#include "../../userland/metal/driver/MemorylessPool.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <memory>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

struct FakeClock {
    using rep = int64_t;
    using period = std::milli;
    using duration = std::chrono::duration<rep, period>;
    using time_point = std::chrono::time_point<FakeClock>;
    static constexpr bool is_steady = true;
    static inline time_point current{duration{0}};
    static time_point now() { return current; }
};
static_assert(FakeClock::is_steady);

int failures;
void expect(const char *what, bool right) {
    if (right) return;
    failures++;
    fprintf(stderr, "%s: no\n", what);
}

using Pool = MemorylessPool<std::shared_ptr<int>, FakeClock>;

// Re-entering pool.size() inside a handle's destructor deadlocks immediately if the pool destroys it under its own lock.
struct GuardedHandle {
    int id = 0;
    MemorylessPool<GuardedHandle, FakeClock> *pool = nullptr;
    std::atomic<int> *destroyed = nullptr;

    GuardedHandle() = default;
    GuardedHandle(int id, MemorylessPool<GuardedHandle, FakeClock> *pool, std::atomic<int> *destroyed)
        : id(id), pool(pool), destroyed(destroyed) {}
    GuardedHandle(const GuardedHandle &) = delete;
    GuardedHandle &operator=(const GuardedHandle &) = delete;
    GuardedHandle(GuardedHandle &&other) noexcept : id(other.id), pool(other.pool), destroyed(other.destroyed) {
        other.id = 0;
        other.pool = nullptr;
        other.destroyed = nullptr;
    }
    GuardedHandle &operator=(GuardedHandle &&other) noexcept {
        if (this != &other) {
            release();
            id = other.id;
            pool = other.pool;
            destroyed = other.destroyed;
            other.id = 0;
            other.pool = nullptr;
            other.destroyed = nullptr;
        }
        return *this;
    }
    ~GuardedHandle() { release(); }

    explicit operator bool() const { return id != 0; }

private:
    void release() {
        if (!pool) return;
        (void)pool->size();
        if (destroyed) destroyed->fetch_add(1, std::memory_order_relaxed);
        pool = nullptr;
        destroyed = nullptr;
        id = 0;
    }
};

void bestFitAndBounds() {
    Pool pool;
    const auto t0 = FakeClock::time_point{FakeClock::duration{0}};
    (void)pool.give(std::make_shared<int>(1), 100, t0);
    (void)pool.give(std::make_shared<int>(2), 250, t0);
    (void)pool.give(std::make_shared<int>(3), 140, t0);

    expect("too large for any entry misses", !pool.take(300));
    expect("more than twice wanted is not reused", !pool.take(40));
    auto hit = pool.take(100);
    expect("exact smallest match wins", hit && *hit == 1);
    hit = pool.take(100);
    expect("next best fit within 2x wins", hit && *hit == 3);
    hit = pool.take(125);
    expect("exact 2x boundary matches", hit && *hit == 2);
    expect("pool is empty after taking all", pool.size() == 0);

    // Overflow guard on 2 * wanted near UINT64_MAX.
    const uint64_t huge = std::numeric_limits<uint64_t>::max() - 16;
    (void)pool.give(std::make_shared<int>(9), huge, t0);
    hit = pool.take(huge);
    expect("large size does not overflow 2x bound", hit && *hit == 9);
}

void keepsAcrossBriefPauseAndExpiresAtDefaultIdle() {
    static_assert(Pool::defaultKept == 4);
    static_assert(Pool::defaultIdle == std::chrono::seconds{15});

    Pool pool;
    const auto t0 = FakeClock::time_point{FakeClock::duration{1000}};
    auto delay = pool.give(std::make_shared<int>(1), 88 * 1024 * 1024, t0);
    expect("first give arms trim at 15 s", delay && *delay == std::chrono::seconds{15});

    const auto t2600 = t0 + std::chrono::milliseconds{2600};
    delay = pool.trim(t2600);
    expect("entry survives a 2.6 s reading pause", pool.size() == 1);
    expect("next trim waits for remaining 12.4 s", delay && *delay == std::chrono::milliseconds{12400});

    const auto t14999 = t0 + std::chrono::milliseconds{14999};
    delay = pool.trim(t14999);
    expect("entry survives just before 15 s", pool.size() == 1 && delay && *delay == std::chrono::milliseconds{1});

    // Add a second newer entry before the first expires.
    const auto t10000 = t0 + std::chrono::seconds{10};
    delay = pool.give(std::make_shared<int>(2), 64 * 1024 * 1024, t10000);
    expect("second give while armed does not re-arm", !delay);

    const auto t15000 = t0 + std::chrono::seconds{15};
    delay = pool.trim(t15000);
    expect("oldest entry expires at 15 s while newer stays", pool.size() == 1);
    expect("next trim targets newer entry at 10 s remaining", delay && *delay == std::chrono::seconds{10});

    auto hit = pool.take(64 * 1024 * 1024);
    expect("newer entry is still reusable", hit && *hit == 2);

    delay = pool.trim(t0 + std::chrono::seconds{25});
    expect("empty trim disarms timer", !delay && pool.size() == 0);
}

void releasesOutsideLockOnEvictTrimAndDrain() {
    MemorylessPool<GuardedHandle, FakeClock> pool(2, std::chrono::seconds{15});
    std::atomic<int> destroyed{0};
    const auto t0 = FakeClock::time_point{FakeClock::duration{0}};

    (void)pool.give(GuardedHandle{1, &pool, &destroyed}, 1024, t0);
    (void)pool.give(GuardedHandle{2, &pool, &destroyed}, 2048, t0 + std::chrono::seconds{1});
    expect("nothing evicted within capacity", destroyed.load() == 0);

    // Capacity eviction must destroy handle 1 outside the pool lock.
    (void)pool.give(GuardedHandle{3, &pool, &destroyed}, 4096, t0 + std::chrono::seconds{5});
    expect("oldest handle evicted outside lock", destroyed.load() == 1 && pool.size() == 2);

    // Trim expiry must destroy handle 2 outside the pool lock.
    auto next = pool.trim(t0 + std::chrono::seconds{16});
    expect("expired handle destroyed outside lock", destroyed.load() == 2 && pool.size() == 1);
    expect("next trim targets handle 3 in 4 s", next && *next == std::chrono::seconds{4});

    // Memory-pressure drain must destroy remaining handle 3 outside the pool lock.
    const size_t drained = pool.drain();
    expect("drain drops all remaining entries outside lock", drained == 1 && destroyed.load() == 3 && pool.size() == 0);
}

void drainInteractsCleanlyWithArmedTimer() {
    Pool pool;
    const auto t0 = FakeClock::time_point{FakeClock::duration{0}};
    auto delay = pool.give(std::make_shared<int>(1), 1024, t0);
    expect("initial give arms timer", delay && *delay == std::chrono::seconds{15});

    expect("drain removes pooled entry", pool.drain() == 1 && pool.size() == 0);

    // While the earlier timer is still armed, a new give does not double-arm; when the timer fires it reschedules accurately.
    delay = pool.give(std::make_shared<int>(2), 1024, t0 + std::chrono::seconds{10});
    expect("give during armed timer does not double-arm", !delay);
    delay = pool.trim(t0 + std::chrono::seconds{15});
    expect("firing timer keeps newer entry and waits 10 s", pool.size() == 1 && delay && *delay == std::chrono::seconds{10});

    // Drain again and let the armed timer observe an empty pool so the next give arms afresh.
    expect("second drain empties pool", pool.drain() == 1);
    delay = pool.trim(t0 + std::chrono::seconds{25});
    expect("empty trim clears armed state", !delay);
    delay = pool.give(std::make_shared<int>(3), 1024, t0 + std::chrono::seconds{30});
    expect("give after disarm arms a new timer", delay && *delay == std::chrono::seconds{15});
}

void reorderedReturns() {
    using namespace std::chrono_literals;
    Pool pool(2);
    const FakeClock::time_point t0{};
    (void)pool.give(std::make_shared<int>(1), 100, t0);
    (void)pool.give(std::make_shared<int>(3), 300, t0 + 10s);
    (void)pool.give(std::make_shared<int>(2), 200, t0 + 5s);
    expect("trim uses earliest timestamp after eviction", pool.trim(t0 + 15s) == 5s);
    expect("only newest entry survives", pool.trim(t0 + 20s) == 5s && pool.size() == 1);
    auto hit = pool.take(300);
    expect("newest entry is reusable", hit && *hit == 3);
}

void concurrentGiveTakeTrimDrain() {
    MemorylessPool<GuardedHandle, FakeClock> pool(4, std::chrono::milliseconds{50});
    std::atomic<int> destroyed{0};
    constexpr int perThread = 400;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 1; i <= perThread; ++i) {
                const auto now = FakeClock::time_point{FakeClock::duration{i}};
                const uint64_t bytes = uint64_t(1024) * uint64_t((i + t) % 4 + 1);
                (void)pool.give(GuardedHandle{t * perThread + i, &pool, &destroyed}, bytes, now);
                if (i % 2 == 0) (void)pool.take(bytes);
                if (i % 5 == 0) (void)pool.trim(now + std::chrono::milliseconds{60});
                if (i % 17 == 0) (void)pool.drain();
            }
        });
    }
    for (auto &thread : threads) thread.join();
    (void)pool.drain();
    expect("all handles destroyed cleanly without deadlock or leak", destroyed.load() == 4 * perThread && pool.size() == 0);
}

}  // namespace

int main() {
    alarm(30);                                         // a deadlock is a failure
    bestFitAndBounds();
    keepsAcrossBriefPauseAndExpiresAtDefaultIdle();
    releasesOutsideLockOnEvictTrimAndDrain();
    drainInteractsCleanlyWithArmedTimer();
    reorderedReturns();
    concurrentGiveTakeTrimDrain();
    return failures != 0;
}
