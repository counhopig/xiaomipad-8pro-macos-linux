// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan regression test for NativeAdrenoClientGuard.h:
//   - AGXDeviceUserClient::clientClose() vs clientMemoryForType() across Scanout, FencePage, and BO views;
//   - concurrent noteMarker() row, line, and ordinary mark state updates under a shared mutex.
#include "NativeAdrenoClientGuard.h"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct FakeDesc {
    std::atomic<int> refs{1};
    std::atomic<bool> mapped{false};
    std::atomic<bool> pagesFreed{false};

    void retain() { refs.fetch_add(1, std::memory_order_relaxed); }
    void release() { refs.fetch_sub(1, std::memory_order_acq_rel); }
};

struct FakeClient {
    std::mutex lock;
    std::atomic<bool> closing{false};
    std::atomic<bool> released{false};
    bool live = true;
    bool handoffOnly = false;
    bool hasLock = true;
    FakeDesc scanout{};
    FakeDesc fencePage{};
    FakeDesc boView{};
    FakeDesc *cachedView = nullptr;
    std::atomic<bool> backingPagesFreed{false};
    std::atomic<int> mappedAfterClose{0};
    std::atomic<int> exposedFreedPages{0};

    void dropViews() {
        for (;;) {
            FakeDesc *view = nullptr;
            if (hasLock) {
                std::lock_guard<std::mutex> guard(lock);
                view = cachedView;
                cachedView = nullptr;
            }
            if (!view) return;
            view->mapped.store(false, std::memory_order_release);
            view->release();
        }
    }

    void close() {
        if (closing.exchange(true, std::memory_order_acq_rel)) return;
        dropViews();
        if (hasLock) {
            std::lock_guard<std::mutex> guard(lock);
            if (live) {
                assert(cachedView == nullptr);
                backingPagesFreed.store(true, std::memory_order_release);
                live = false;
                released.store(true, std::memory_order_release);
            }
        }
    }

    FakeDesc *mapScanout(bool *sawClosingAfterEntry = nullptr) {
        if (closing.load(std::memory_order_acquire)) return nullptr;
        bool ready = false;
        if (hasLock) {
            std::lock_guard<std::mutex> guard(lock);
            ready = adreno830::canMapScanout(closing.load(std::memory_order_acquire), live, handoffOnly);
        } else {
            ready = adreno830::canMapScanout(closing.load(std::memory_order_acquire), false, handoffOnly);
        }
        if (!ready) return nullptr;
        scanout.retain();
        if (closing.load(std::memory_order_acquire)) {
            if (sawClosingAfterEntry) *sawClosingAfterEntry = true;
            scanout.release();
            return nullptr;
        }
        return &scanout;
    }

    FakeDesc *mapFencePage() {
        if (closing.load(std::memory_order_acquire)) return nullptr;
        if (!hasLock) return nullptr;
        std::lock_guard<std::mutex> guard(lock);
        if (!adreno830::canMapFencePage(closing.load(std::memory_order_acquire), live)) return nullptr;
        fencePage.retain();
        return &fencePage;
    }

    FakeDesc *mapBo(std::atomic<bool> *passedEntry = nullptr, std::atomic<bool> *allowLock = nullptr) {
        if (closing.load(std::memory_order_acquire)) return nullptr;
        if (passedEntry) passedEntry->store(true, std::memory_order_release);
        if (allowLock) {
            while (!allowLock->load(std::memory_order_acquire)) std::this_thread::yield();
        }
        if (!hasLock) return nullptr;
        std::lock_guard<std::mutex> guard(lock);
        if (!adreno830::canMapBo(closing.load(std::memory_order_acquire), live)) return nullptr;
        if (backingPagesFreed.load(std::memory_order_acquire)) {
            exposedFreedPages.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        if (!cachedView) {
            boView.retain();
            cachedView = &boView;
            cachedView->mapped.store(true, std::memory_order_release);
        }
        cachedView->retain();
        return cachedView;
    }
};

static void testEntryPassedBeforeCloseIsRefusedUnderLock() {
    // Deterministic interleaving: mapper passes the entry closing() check, then clientClose()
    // sets closing_=1, runs dropViews(), and frees backing pages via releaseAll(). When the
    // mapper later acquires lock_, it must see closing()==true and return nullptr without
    // creating a view or touching freed backing pages.
    FakeClient client;
    std::atomic<bool> passedEntry{false};
    std::atomic<bool> allowLock{false};
    FakeDesc *got = reinterpret_cast<FakeDesc *>(0x1);

    std::thread mapper([&] {
        got = client.mapBo(&passedEntry, &allowLock);
    });
    while (!passedEntry.load(std::memory_order_acquire)) std::this_thread::yield();

    client.close();
    assert(client.released.load(std::memory_order_acquire));
    assert(client.backingPagesFreed.load(std::memory_order_acquire));
    allowLock.store(true, std::memory_order_release);
    mapper.join();

    assert(got == nullptr);
    assert(client.cachedView == nullptr);
    assert(client.exposedFreedPages.load() == 0);
    assert(client.mapScanout() == nullptr);
    assert(client.mapFencePage() == nullptr);
    assert(client.mapBo() == nullptr);
}

static void testViewCreatedBeforeCloseIsDroppedBeforeReleaseAll() {
    FakeClient client;
    FakeDesc *d = client.mapBo();
    assert(d == &client.boView);
    assert(client.cachedView == &client.boView);
    assert(client.boView.mapped.load());

    client.close();
    assert(client.cachedView == nullptr);
    assert(!client.boView.mapped.load());
    assert(client.backingPagesFreed.load());
    d->release();
    assert(client.boView.refs.load() == 1);
}

static void testHandoffOnlyClientRespectsClosingWithoutLock() {
    FakeClient client;
    client.hasLock = false;
    client.live = false;
    client.handoffOnly = true;

    FakeDesc *d = client.mapScanout();
    assert(d == &client.scanout);
    d->release();
    assert(client.mapFencePage() == nullptr);
    assert(client.mapBo() == nullptr);

    client.close();
    assert(client.mapScanout() == nullptr);
}

static void testConcurrentCloseAndAllThreeMapPaths() {
    for (int iter = 0; iter < 200; ++iter) {
        FakeClient client;
        std::atomic<bool> start{false};
        std::vector<std::thread> threads;

        for (int t = 0; t < 6; ++t) {
            threads.emplace_back([&, t] {
                while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
                for (int i = 0; i < 64; ++i) {
                    const bool wasReleasedBefore = client.released.load(std::memory_order_acquire);
                    FakeDesc *d = nullptr;
                    if (t % 3 == 0) d = client.mapBo();
                    else if (t % 3 == 1) d = client.mapScanout();
                    else d = client.mapFencePage();
                    if (d) {
                        if (wasReleasedBefore) {
                            client.mappedAfterClose.fetch_add(1, std::memory_order_relaxed);
                        }
                        d->release();
                    }
                }
            });
        }

        threads.emplace_back([&] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            std::this_thread::yield();
            client.close();
        });

        start.store(true, std::memory_order_release);
        for (auto &th : threads) th.join();

        assert(client.cachedView == nullptr);
        assert(client.exposedFreedPages.load() == 0);
        assert(client.mappedAfterClose.load() == 0);
        assert(client.boView.refs.load() == 1);
        assert(client.scanout.refs.load() == 1);
        assert(client.fencePage.refs.load() == 1);
    }
}

struct ClientText {
    char name[20];
    char text[64];
};

static void testConcurrentNoteMarkerStateUpdates() {
    std::mutex gLock;
    adreno830::MarkerStreamState state;
    char rows[48][96]{};
    volatile uint32_t rowsSeq = 0;
    char report[64]{};
    char report2[64]{};
    ClientText clients[32]{};
    uint32_t marksTotal = 0;
    uint32_t marks[16]{};
    char starter[3][17]{};

    constexpr int kThreads = 8;
    constexpr int kLoops = 400;
    std::atomic<uint32_t> expectedRowStarts{0};
    std::atomic<uint32_t> expectedMarks{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            char who[20]{};
            std::snprintf(who, sizeof(who), "proc-%d", t);
            for (int i = 0; i < kLoops; ++i) {
                if (i % 3 == 0) {
                    const uint32_t startRow = 0xC000u | uint32_t((t * 5 + i) % 48);
                    const uint32_t pair = 0x8000u | (uint32_t('A' + (t % 26)) << 7) | uint32_t('0' + (i % 10));
                    expectedRowStarts.fetch_add(1, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> guard(gLock);
                    state.applyRow(startRow, rows, rowsSeq);
                    state.applyRow(pair, rows, rowsSeq);
                } else if (i % 3 == 1) {
                    const uint32_t start = (t % 2 == 0) ? 0x7fffu : 0x7ffeu;
                    const bool clientLine = (start == 0x7fffu) && (t != 0);
                    std::lock_guard<std::mutex> guard(gLock);
                    state.applyLine(start, clientLine, who, report2, report, sizeof(report2), clients);
                    for (int c = 0; c < 4; ++c) {
                        state.applyLine(0x7000u | uint32_t('a' + ((t + c) % 26)), false, who, report2, report,
                                        sizeof(report2), clients);
                    }
                } else {
                    const uint32_t m = (i % 9 == 2) ? 1u : uint32_t(2 + (i & 0xff));
                    expectedMarks.fetch_add(1, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> guard(gLock);
                    state.recordMark(m, marksTotal, marks, starter, who);
                }
            }
        });
    }

    for (auto &th : threads) th.join();

    assert(rowsSeq == expectedRowStarts.load());
    assert(marksTotal == expectedMarks.load());
    for (const auto &r : rows) assert(r[sizeof(r) - 1] == 0);
    assert(report[sizeof(report) - 1] == 0);
    assert(report2[sizeof(report2) - 1] == 0);
    for (const auto &c : clients) {
        assert(c.name[sizeof(c.name) - 1] == 0);
        assert(c.text[sizeof(c.text) - 1] == 0);
    }
    for (const auto &s : starter) assert(s[sizeof(s) - 1] == 0);
    assert(starter[0][0] != 0);

    // Ensure sending characters before any 0x7fff/0x7ffe safely targets report2.
    adreno830::MarkerStreamState fresh;
    char r1[64]{}, r2[64]{};
    ClientText ct[32]{};
    fresh.applyLine(0x7000u | 'X', false, "boot", r2, r1, sizeof(r2), ct);
    assert(std::strcmp(r2, "X") == 0);
}

struct FakeViewSlot {
    uint32_t token = 0;
    FakeDesc *descriptor = nullptr;
};

struct BoEntry {
    uint64_t handle = 0;
    uint32_t token = 0;
    uint32_t leases = 0;
    bool active = false;
    bool unreleasable = false;
};

struct FakeUnmapClient {
    static constexpr int kOk = 0;
    static constexpr int kBadArg = -536870206; // kIOReturnBadArgument (0xe00002c2)
    static constexpr int kBusy = -536870187;   // kIOReturnBusy (0xe00002d5)
    static constexpr int kNotReady = -536870184;
    static constexpr size_t kMaxViews = 2;

    std::mutex lock;
    bool open = true;
    bool live = true;
    std::atomic<bool> closing{false};
    std::atomic<uint32_t> viewKept{0};
    std::atomic<uint32_t> forcedUnmaps{0};
    BoEntry entries[kMaxViews]{};
    FakeViewSlot views[kMaxViews]{};
    std::vector<FakeDesc *> ownedViews;

    FakeDesc *newViewLocked() {
        auto *d = new FakeDesc();
        d->mapped.store(true, std::memory_order_release);
        ownedViews.push_back(d);
        return d;
    }

    ~FakeUnmapClient() {
        for (FakeDesc *d : ownedViews) {
            assert(d->refs.load(std::memory_order_relaxed) == 0);
            delete d;
        }
    }

    FakeUnmapClient() {
        entries[0] = {0x101u, 1u, 1u, true, false};
        views[0] = {1u, newViewLocked()};
        entries[1] = {0x202u, 2u, 1u, true, false};
        views[1] = {2u, newViewLocked()};
    }

    BoEntry *findByHandle(uint64_t handle) {
        for (auto &e : entries) {
            if (e.active && e.handle == handle) return &e;
        }
        return nullptr;
    }

    uint32_t leasesForToken(uint32_t token) const {
        for (const auto &e : entries) {
            if (e.active && e.token == token) return e.leases;
        }
        return 0u;
    }

    FakeDesc *detachTokenViewLocked(uint32_t token) {
        return adreno830::detachTokenView(views, kMaxViews, token);
    }

    void releaseViewMappings(FakeDesc *view) {
        view->mapped.store(false, std::memory_order_release);
        forcedUnmaps.fetch_add(1u, std::memory_order_relaxed);
        view->release();
    }

    int boAllocRecycle(uint64_t handle, uint32_t *outToken) {
        std::lock_guard<std::mutex> guard(lock);
        if (!live || !open || closing.load(std::memory_order_acquire)) return kNotReady;
        for (size_t i = 0; i < kMaxViews; ++i) {
            if (!entries[i].active) {
                const uint32_t token = uint32_t(i + 1);
                entries[i] = {handle, token, 0u, true, false};
                if (outToken) *outToken = token;
                return kOk;
            }
        }
        return kBusy;
    }

    int cpuMap(uint64_t handle, uint32_t *outToken, FakeDesc **outView = nullptr) {
        std::lock_guard<std::mutex> guard(lock);
        if (!live || !open || closing.load(std::memory_order_acquire)) return kNotReady;
        BoEntry *e = findByHandle(handle);
        if (!e || e->unreleasable || !e->token) return kBadArg;
        ++e->leases;
        FakeViewSlot &slot = views[e->token - 1];
        if (!slot.descriptor) {
            slot.token = e->token;
            slot.descriptor = newViewLocked();
        }
        if (outToken) *outToken = e->token;
        if (outView) *outView = slot.descriptor;
        return kOk;
    }

    int boFree(uint64_t handle,
               std::atomic<bool> *afterUnlock = nullptr, std::atomic<bool> *allowRelease = nullptr) {
        FakeDesc *detached = nullptr;
        int status = kOk;
        {
            std::lock_guard<std::mutex> guard(lock);
            if (!open || !live) status = kNotReady;
            else {
                BoEntry *e = findByHandle(handle);
                if (!e || e->unreleasable) status = kBadArg;
                else if (e->leases > 0u) status = kBusy;
                else {
                    const uint32_t freedToken = e->token;
                    e->active = false;
                    e->handle = 0u;
                    e->token = 0u;
                    detached = detachTokenViewLocked(freedToken);
                }
            }
        }
        if (detached && afterUnlock) afterUnlock->store(true, std::memory_order_release);
        if (detached && allowRelease) {
            while (!allowRelease->load(std::memory_order_acquire)) std::this_thread::yield();
        }
        if (detached) releaseViewMappings(detached);
        return status;
    }

    int cpuUnmap(uint64_t handle, uint32_t token, uint32_t reserved,
                 std::atomic<bool> *afterUnlock = nullptr, std::atomic<bool> *allowRelease = nullptr) {
        FakeDesc *detached = nullptr;
        int status = kOk;
        {
            std::lock_guard<std::mutex> guard(lock);
            if (!open || !live) status = kNotReady;
            else if (reserved != 0u) status = kBadArg;
            else {
                BoEntry *e = findByHandle(handle);
                if (!e || e->unreleasable || !e->token || e->token != token) status = kBadArg;
                else if (e->leases == 0u) status = kBusy;
                else {
                    --e->leases;
                    if (e->leases > 0u) viewKept.fetch_add(1u, std::memory_order_relaxed);
                    else detached = detachTokenViewLocked(token);
                }
            }
        }
        if (detached && afterUnlock) afterUnlock->store(true, std::memory_order_release);
        if (detached && allowRelease) {
            while (!allowRelease->load(std::memory_order_acquire)) std::this_thread::yield();
        }
        if (detached) releaseViewMappings(detached);
        return status;
    }

    void teardownAll() {
        closing.store(true, std::memory_order_release);
        for (auto &v : views) {
            FakeDesc *toDrop = nullptr;
            {
                std::lock_guard<std::mutex> guard(lock);
                toDrop = v.descriptor;
                v.descriptor = nullptr;
                v.token = 0u;
            }
            if (toDrop) toDrop->release();
        }
    }
};

static void testBoCpuUnmapZeroTokenLeavesAllViewsIntact() {
    FakeUnmapClient client;
    FakeDesc *v0 = client.views[0].descriptor;
    FakeDesc *v1 = client.views[1].descriptor;
    assert(adreno830::detachTokenView(client.views, FakeUnmapClient::kMaxViews, 0u) == nullptr);

    assert(client.cpuUnmap(0u, 0u, 0u) == FakeUnmapClient::kBadArg);
    assert(client.views[0].descriptor == v0 && v0->mapped.load());
    assert(client.entries[0].leases == 1u);
    assert(client.views[1].descriptor == v1 && v1->mapped.load());
    assert(client.entries[1].leases == 1u);
    assert(client.forcedUnmaps.load() == 0u);
    client.teardownAll();
}

static void testBoCpuUnmapInvalidHandleOrReservedKeepsActiveView() {
    FakeUnmapClient client;
    FakeDesc *v0 = client.views[0].descriptor;
    FakeDesc *v1 = client.views[1].descriptor;
    assert(client.cpuUnmap(0x202u, 1u, 0u) == FakeUnmapClient::kBadArg);
    assert(client.cpuUnmap(0x101u, 1u, 1u) == FakeUnmapClient::kBadArg);
    assert(client.cpuUnmap(0x999u, 1u, 0u) == FakeUnmapClient::kBadArg);

    assert(client.views[0].descriptor == v0 && v0->mapped.load());
    assert(client.entries[0].leases == 1u);
    assert(client.views[1].descriptor == v1 && v1->mapped.load());
    assert(client.entries[1].leases == 1u);
    assert(client.forcedUnmaps.load() == 0u);

    // Valid unmap of the sole lease detaches and tears down only token 1.
    assert(client.cpuUnmap(0x101u, 1u, 0u) == FakeUnmapClient::kOk);
    assert(client.views[0].descriptor == nullptr && !v0->mapped.load());
    assert(client.entries[0].leases == 0u);
    assert(client.views[1].descriptor == v1 && v1->mapped.load());
    assert(client.forcedUnmaps.load() == 1u);
    client.teardownAll();
}

static void testBoCpuUnmapConcurrentMapDetachesBeforeUnlock() {
    // 1. Deterministic window: unmap detaches old view under lock_ before unlocking;
    // concurrent cpuMap allocates a brand-new descriptor and is untouched when the
    // unmapper finishes releasing the detached old view outside lock_.
    {
        FakeUnmapClient client;
        FakeDesc *oldView = client.views[0].descriptor;
        std::atomic<bool> afterUnlock{false};
        std::atomic<bool> allowRelease{false};
        int unmapRc = -1;

        std::thread unmapper([&] {
            unmapRc = client.cpuUnmap(0x101u, 1u, 0u, &afterUnlock, &allowRelease);
        });
        while (!afterUnlock.load(std::memory_order_acquire)) std::this_thread::yield();

        uint32_t tok = 0u;
        FakeDesc *newView = nullptr;
        assert(client.cpuMap(0x101u, &tok, &newView) == FakeUnmapClient::kOk && tok == 1u);
        assert(newView != nullptr && newView != oldView);
        assert(newView->mapped.load());

        allowRelease.store(true, std::memory_order_release);
        unmapper.join();

        assert(unmapRc == FakeUnmapClient::kOk);
        assert(oldView->refs.load() == 0 && !oldView->mapped.load());
        assert(client.entries[0].leases == 1u);
        assert(client.views[0].descriptor == newView && newView->mapped.load());
        assert(client.forcedUnmaps.load() == 1u);
        client.teardownAll();
    }

    // 2. Multithreaded stress: whenever leases > 0 under lock_, cached view must exist and be mapped.
    {
        FakeUnmapClient client;
        std::atomic<bool> stop{false};
        std::atomic<int> invariantViolations{0};

        std::thread mapper([&] {
            for (int i = 0; i < 2000; ++i) {
                uint32_t tok = 0u;
                assert(client.cpuMap(0x101u, &tok) == FakeUnmapClient::kOk && tok == 1u);
                {
                    std::lock_guard<std::mutex> guard(client.lock);
                    if (client.entries[0].leases > 0u &&
                        (client.views[0].descriptor == nullptr || !client.views[0].descriptor->mapped.load())) {
                        invariantViolations.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                (void)client.cpuUnmap(0x101u, 1u, 0u);
            }
            stop.store(true, std::memory_order_release);
        });

        std::thread unmapper([&] {
            while (!stop.load(std::memory_order_acquire)) {
                (void)client.cpuUnmap(0x101u, 1u, 0u);
                (void)client.cpuUnmap(0u, 0u, 0u);
                (void)client.cpuUnmap(0x202u, 1u, 0u);
                std::lock_guard<std::mutex> guard(client.lock);
                if (client.entries[0].leases > 0u &&
                    (client.views[0].descriptor == nullptr || !client.views[0].descriptor->mapped.load())) {
                    invariantViolations.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });

        mapper.join();
        unmapper.join();
        assert(invariantViolations.load() == 0);
        client.teardownAll();
    }
}

static void testBoFreeImmediateTokenReuseDetachesOldViewAtomically() {
    FakeUnmapClient client;
    // Simulate a lingering stale view on an unleased BO A (token 1, handle 0x101).
    FakeDesc *oldView = client.views[0].descriptor;
    client.entries[0].leases = 0u;

    // Pause BoFree right after unlocking lock_ (before releaseViewMappings(oldView) runs).
    std::atomic<bool> afterUnlock{false};
    std::atomic<bool> allowRelease{false};
    int freeRc = -1;

    std::thread freer([&] {
        freeRc = client.boFree(0x101u, &afterUnlock, &allowRelease);
    });
    while (!afterUnlock.load(std::memory_order_acquire)) std::this_thread::yield();

    // Immediately recycle token 1 for BO B (handle 0x303) and map it before oldView finishes tearing down.
    uint32_t recycledToken = 0u;
    assert(client.boAllocRecycle(0x303u, &recycledToken) == FakeUnmapClient::kOk && recycledToken == 1u);
    uint32_t mappedToken = 0u;
    FakeDesc *newView = nullptr;
    assert(client.cpuMap(0x303u, &mappedToken, &newView) == FakeUnmapClient::kOk && mappedToken == 1u);
    assert(newView != nullptr && newView != oldView);
    assert(client.views[0].descriptor == newView && newView->mapped.load());

    // Now let BoFree release the detached old view outside lock_.
    allowRelease.store(true, std::memory_order_release);
    freer.join();

    assert(freeRc == FakeUnmapClient::kOk);
    assert(oldView->refs.load() == 0 && !oldView->mapped.load());
    assert(client.views[0].descriptor == newView && newView->mapped.load() && newView->refs.load() == 1);
    assert(client.forcedUnmaps.load() == 1u);
    client.teardownAll();
}

} // namespace

int main() {
    testEntryPassedBeforeCloseIsRefusedUnderLock();
    testViewCreatedBeforeCloseIsDroppedBeforeReleaseAll();
    testHandoffOnlyClientRespectsClosingWithoutLock();
    testConcurrentCloseAndAllThreeMapPaths();
    testConcurrentNoteMarkerStateUpdates();
    testBoCpuUnmapZeroTokenLeavesAllViewsIntact();
    testBoCpuUnmapInvalidHandleOrReservedKeepsActiveView();
    testBoCpuUnmapConcurrentMapDetachesBeforeUnlock();
    testBoFreeImmediateTokenReuseDetachesOldViewAtomically();
    std::puts("PASS: gpu-client-lifecycle");
    return 0;
}
