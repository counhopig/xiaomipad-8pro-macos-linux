// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../userland/metal/driver/Staging.h"

#include <atomic>
#include <cassert>
#include <memory>
#include <thread>
#include <vector>

using Handle = std::shared_ptr<int>;
using Pool = StagingPool<Handle>;

static void reuse() {
    int allocations = 0, releases = 0;
    Pool pool;
    auto allocate = [&](size_t) {
        ++allocations;
        return Handle(new int(0), [&](int *p) {
            delete p;
            ++releases;
            pool.drain(); // Must be outside the lock.
        });
    };
    auto write = [](const Handle &h) { *h = 42; return Transfer::done; };
    auto read = [](const Handle &h) { assert(*h == 42); return Transfer::done; };
    assert(pool.run(Pool::limit, allocate, write));
    assert(pool.run(1, allocate, read) && allocations == 1);
    pool.drain();
    assert(releases == 1);
    // A miss after a drain must allocate exactly the request, even below the old high-water mark.
    assert(pool.run(32, [&](size_t n) { assert(n == 32); return allocate(n); }, write));
    assert(pool.run(32, allocate, read));
    pool.drain();
    assert(releases == 2);
    assert(pool.run(Pool::limit + 1, allocate, write) && releases == 3);
    assert(pool.run(32, allocate, [&](const Handle &) { pool.drain(); return Transfer::done; }));
    assert(releases == 4);
    assert(pool.run(16, allocate, [&](const Handle &) {
        assert(!pool.run(16, allocate, write));
        return Transfer::done;
    }));
    assert(pool.run(32, allocate, write));
    assert(releases >= 5);
    pool.drain();
    assert(!pool.run(32, [](size_t) { return Handle{}; }, write));
    std::weak_ptr<int> held;
    {
        Pool other;
        assert(other.run(8, allocate, [&](const Handle &h) { held = h; return Transfer::done; }));
        assert(!held.expired());
    }
    assert(held.expired());
}

static void parallel() {
    Pool pool;
    std::atomic<int> active{}, allocated{};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) threads.emplace_back([&] {
        for (int j = 0; j < 500; ++j) {
            assert(pool.run(64, [&](size_t) { ++allocated; return std::make_shared<int>(); },
                            [&](const Handle &h) {
                                assert(++active == 1);
                                ++*h;
                                std::this_thread::yield();
                                assert(--active == 0);
                                return Transfer::done;
                            }));
        }
    });
    for (auto &thread : threads) thread.join();
    assert(allocated == 1);
    assert(pool.run(64, [](size_t) { return Handle{}; },
                    [](const Handle &h) { assert(*h == 4000); return Transfer::done; }));
}

struct Job { bool accepted; uint64_t previous, last; };

struct Fake {
    bool canBegin, canEnd;
    Job job;
    uint64_t newest;
    bool lose, interrupted, pending;
    uint64_t reached;
    int recycled = 0, submissions = 0, waits = 0, destination = -1;
    std::weak_ptr<int> buffer{};
    Pool pool{};

    bool begin() { return canBegin; }
    bool recordAndEnd() { assert(canBegin); return canEnd; }
    Job submit() { assert(canEnd); ++submissions; return job; }
    bool wait(uint64_t point) {
        assert(point == job.last && !recycled && !buffer.expired());
        ++waits;
        pool.drain();
        if (!lose && !pending) reached = point;
        return !lose && !interrupted;
    }
    uint64_t completed() { return reached; }
    uint64_t fault() { return newest; }
    bool lost() { return lose && waits; }
    void recycle() { assert(!submissions || reached >= job.last); ++recycled; }
    void unpack() { destination = *buffer.lock(); }
};

static void transfer(bool upload, bool begin, bool end, Job job, uint64_t fault, bool lost, bool interrupted, Transfer expected, bool pending = false) {
    Fake gpu{begin, end, job, fault, lost, interrupted, pending, job.previous};
    bool ok = gpu.pool.run(64, [](size_t) { return std::make_shared<int>(99); }, [&](const Handle &h) {
        gpu.buffer = h;
        return checkedTransfer(upload, gpu);
    });
    assert(ok == (expected == Transfer::done));
    assert(gpu.destination == (ok && !upload ? 99 : -1));
    assert(gpu.submissions == (begin && end));
    assert(gpu.waits == (gpu.submissions && job.last > job.previous));
    assert(gpu.recycled == (begin && expected != Transfer::uncertain));
    gpu.pool.drain();
    if (expected == Transfer::uncertain) {
        assert(!gpu.buffer.expired());
        assert(!gpu.pool.run(1, [](size_t) -> Handle { std::abort(); }, [](auto) { return Transfer::done; }));
    } else assert(gpu.buffer.expired());
}

int main() {
    reuse();
    parallel();
    const Job accepted{true, 5, 8};
    for (bool upload : {false, true}) {
        transfer(upload, false, true, accepted, 0, false, false, Transfer::failed);
        transfer(upload, true, false, accepted, 0, false, false, Transfer::failed);
        transfer(upload, true, true, {false, 5, 5}, 0, false, false, Transfer::failed);
        transfer(upload, true, true, {false, 5, 7}, 0, false, false, Transfer::failed);
        transfer(upload, true, true, {false, 5, 7}, 0, true, false, Transfer::uncertain);
        transfer(upload, true, true, accepted, 6, false, false, Transfer::failed);
        transfer(upload, true, true, accepted, 8, false, false, Transfer::failed);
        transfer(upload, true, true, accepted, 5, false, false, Transfer::done);
        transfer(upload, true, true, accepted, 0, false, true, Transfer::done);
        transfer(upload, true, true, accepted, 0, false, true, Transfer::uncertain, true);
        transfer(upload, true, true, accepted, 0, true, false, Transfer::uncertain);
    }
}
