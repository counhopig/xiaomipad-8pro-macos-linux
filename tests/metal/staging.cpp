// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../userland/metal/driver/Staging.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <semaphore>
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
    int destination = 0;
    assert(!pool.run(16, &destination, allocate, [](const Handle &) { return false; },
                     [](const Handle &) -> Transfer { std::abort(); }));
    assert(pool.direct([] { return true; }));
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

// Hold a real checkedTransfer at the last issued point. The follower can consume
// client bytes but must neither submit nor return while the prefix is outstanding.
static void pipeline(bool accepted, bool pending) {
    struct Blocking : Fake {
        std::binary_semaphore waiting{0}, resume{0};
        bool wait(uint64_t point) {
            waiting.release();
            resume.acquire();
            return Fake::wait(point);
        }
    } gpu{{true, true, {accepted, 5, 7}, 0, false, pending, pending, 5}};
    int a = 0, b = 0;
    auto allocate = [](size_t) { return std::make_shared<int>(); };
    std::atomic<bool> returned{}, submitted{};
    std::binary_semaphore packed{0};
    std::weak_ptr<int> second;
    std::thread first([&] {
        const bool ok = gpu.pool.run(sizeof(int), &a, allocate, [&](const Handle &h) {
            gpu.buffer = h;
            *h = 17;
            return true;
        }, [&](const Handle &h) {
            const auto result = checkedTransfer(true, gpu);
            if (result == Transfer::done) a = *h;
            return result;
        });
        assert(ok == (accepted && !pending));
    });
    gpu.waiting.acquire();
    std::thread follower([&] {
        const bool ok = gpu.pool.run(sizeof(int), &b, allocate, [&](const Handle &h) {
            assert(h != gpu.buffer.lock());
            assert(!gpu.pool.direct([] { return true; })); // recursive packing
            second = h;
            *h = 29;
            packed.release();
            return true;
        }, [&](const Handle &h) {
            submitted = true;
            assert(gpu.recycled == 1 && gpu.reached == 7);
            b = *h;
            return Transfer::done;
        });
        assert(ok == !pending);
        returned = true;
    });
    assert(packed.try_acquire_for(std::chrono::seconds(5)));
    assert(!returned && !submitted && *gpu.buffer.lock() == 17);
    std::thread reader([&] {
        const bool ok = gpu.pool.direct([&] {
            assert(a == (accepted ? 17 : 0) && b == 29);
            return true;
        });
        assert(ok == !pending);
    });
    gpu.resume.release();
    first.join();
    follower.join();
    reader.join();
    // Fake::wait drained both active generations. Only an uncertain prefix survives.
    assert(second.expired() && gpu.buffer.expired() == !pending);
    assert(submitted == !pending && gpu.waits == 1 && gpu.recycled == !pending);
    assert(gpu.pool.direct([] { return true; }) == !pending);
}

static void serialized(const bool unknown, const bool readback) {
    Pool pool;
    int backing = 0;
    auto allocate = [](size_t) { return std::make_shared<int>(); };
    std::binary_semaphore waiting{0}, resume{0}, started{0}, preparing{0};
    std::thread owner([&] {
        assert(pool.run(4, unknown ? nullptr : &backing, allocate, [](const Handle &) { return true; },
                        [&](const Handle &) {
                            waiting.release();
                            resume.acquire();
                            backing = 19;
                            return Transfer::done;
                        }));
    });
    waiting.acquire();
    std::thread next([&] {
        started.release();
        assert(pool.run(4, readback ? nullptr : &backing, allocate, [&](const Handle &) {
            preparing.release();
            return backing == 19;
        }, [](const Handle &) { return Transfer::done; }));
    });
    started.acquire();
    assert(!preparing.try_acquire_for(std::chrono::milliseconds(30)));
    resume.release();
    owner.join();
    next.join();
}

static void contents() {
    using Bytes = std::vector<unsigned char>;
    StagingPool<std::shared_ptr<Bytes>> pool;
    std::atomic<int> jobs{}, slots{};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) threads.emplace_back([&, i] {
        Bytes destination;
        for (int j = 0; j < 500; ++j) {
            Bytes source(31 + (j % 97));
            for (size_t k = 0; k < source.size(); ++k) source[k] = (i * 31 + j + k) & 255;
            assert(pool.run(source.size(), &destination, [](size_t n) { return std::make_shared<Bytes>(n); },
                            [&](const auto &h) {
                                assert(++slots <= 2 && h->size() >= source.size());
                                std::copy(source.begin(), source.end(), h->begin());
                                std::this_thread::yield();
                                return true;
                            }, [&](const auto &h) {
                                assert(++jobs == 1);
                                std::this_thread::yield();
                                destination.assign(h->begin(), h->begin() + source.size());
                                --jobs;
                                --slots;
                                return Transfer::done;
                            }));
            assert(destination == source);
        }
    });
    for (auto &thread : threads) thread.join();
    assert(!jobs && !slots);
}

int main() {
    pipeline(true, false);
    pipeline(false, false);
    pipeline(false, true);
    serialized(false, false);
    serialized(true, false);
    serialized(false, true);
    contents();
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
