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

} // namespace

int main() {
    testEntryPassedBeforeCloseIsRefusedUnderLock();
    testViewCreatedBeforeCloseIsDroppedBeforeReleaseAll();
    testHandoffOnlyClientRespectsClosingWithoutLock();
    testConcurrentCloseAndAllThreeMapPaths();
    testConcurrentNoteMarkerStateUpdates();
    std::puts("PASS: gpu-client-lifecycle");
    return 0;
}
