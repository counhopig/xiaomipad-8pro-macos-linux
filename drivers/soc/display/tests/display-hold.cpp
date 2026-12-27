// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "GopFrame.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
using namespace gopcompose;

void producerWaits()
{
    int layer, cursor;
    Job job;
    job.kind = Job::kFull;
    job.base = &layer;
    job.overlay = &cursor;
    const auto swap = frameForJob(job, 1100, 1000, 200, 5);
    assert(!std::strcmp(kGpuFrameFunction, "sm8750-gpu-frame"));
    assert(swap.surfaces[0] == &layer);
    assert(swap.surfaces[1] == &cursor);
    assert(swap.deadline == UINT64_MAX);
    assert(swap.wanted == 1195);
    assert(swap.period == 200);
    assert(!swap.fence);
    assert(!swap.done);
    assert(verdict(job, false, kRefreshOff, false) == Verdict::Unfinished);
    assert(verdict(job, true, kRefreshOff, true) == Verdict::Draw);

    job.refresh = true;
    job.overlay = nullptr;
    const auto retry = frameForJob(job, 1200, 1000, 200, 5);
    assert(retry.surfaces[0] == &layer);
    assert(!retry.surfaces[1]);
    assert(retry.deadline == 1200);
    assert(retry.wanted == 1395);
    assert(retry.period == 200);
    assert(verdict(job, false, kRefreshUncovered, true) == Verdict::Unfinished);
    assert(verdict(job, true, kRefreshUncovered, true) == Verdict::NotNeeded);
    job.last = true;
    assert(verdict(job, true, kRefreshUncovered, true) == Verdict::Draw);

    job.base = nullptr;
    job.overlay = &cursor;
    const auto overlay = frameForJob(job, 1400, 0, 0, 5);
    assert(!overlay.surfaces[0]);
    assert(overlay.surfaces[1] == &cursor);
    assert(overlay.wanted == 1400);
    assert(!overlay.period);
    assert(frameForJob(job, 100000, 1, 200, 5).wanted == 100195);
    assert(frameForJob(job, 3, 0, 2, 5).wanted == 0);
}

void copyAndSwap()
{
    int left, right, cursor;
    Job a;
    a.kind = Job::kFull;
    a.base = &left;
    a.overlay = &cursor;
    a.serial = 5;
    Slot slot;
    Busy busy;
    LayerChange change{};
    Job taken, displaced;
    assert(!takeJob(slot, busy, &taken));
    const auto first = admitSwap(slot, busy, a, change, kDeferAlways);
    assert(first.hadJob);
    assert(first.offer == Offer::Taken);
    assert(first.waitSerial == 5);
    assert(!first.abortBusy);
    assert(slot.busy);
    Job refresh = a;
    refresh.refresh = true;
    refresh.serial = 6;
    assert(offer(slot, refresh, &displaced) == Offer::Dropped);
    assert(slot.job.serial == 5);
    assert(!displaced.base);
    assert(takeJob(slot, busy, &taken));
    assert(!slot.busy);
    assert(!slot.job.base);
    assert(busy.serial == 5);
    assert(busy.base == &left);
    assert(busy.overlay == &cursor);
    assert(!busy.refresh);
    assert(!readsReleased(busy, change));
    change.released[1] = &cursor;
    assert(readsReleased(busy, change));
    change.released[1] = &right;
    assert(!readsReleased(busy, change));
    change.released[0] = &left;
    assert(readsReleased(busy, change));
    const auto release = admitSwap(slot, busy, Job{}, change, kDeferWhenRead);
    assert(!release.hadJob);
    assert(release.waitSerial == 5);
    assert(!release.abortBusy);
    assert(!admitSwap(slot, busy, Job{}, change, kDeferNever).waitSerial);
    assert(offer(slot, refresh, &displaced) == Offer::Taken);

    Job b;
    b.kind = Job::kCursor;
    b.serial = 7;
    b.base = &right;
    const auto next = admitSwap(slot, busy, b, change, kDeferAlways);
    assert(next.offer == Offer::Merged);
    assert(next.displaced.base == &left);
    assert(next.displaced.overlay == &cursor);
    assert(next.displaced.refresh);
    assert(next.waitSerial == 7);
    assert(slot.job.kind == Job::kFull);
    assert(!slot.job.refresh);
    assert(!slot.job.overlay);
    assert(slot.job.base == &right);
    uint64_t done = 0;
    assert(!finishJob(busy, &done, next.waitSerial));
    assert(done == 5);
    assert(!readsReleased(busy, change));
    assert(takeJob(slot, busy, &taken));
    assert(busy.serial == 7);
    assert(busy.base == &right);
    assert(!busy.overlay);
    assert(finishJob(busy, &done, next.waitSerial));
    assert(done == 7);
    assert(!busy.serial);
}

void screenshotHold()
{
    // Two simultaneous gop-shot readers pin completion, even as newer frames are composed and latched.
    InFlight<int, 3> q;
    int a, b, c, d;
    decltype(q)::Entry e;
    assert(q.empty());
    assert(!q.full());
    assert(!q.lastSerial());
    assert(!q.mustWait(0, 0));
    assert(!q.mustWait(7, 7));
    assert(q.mustWait(8, 7));
    assert(!q.popDone(UINT64_MAX, 0, &e));
    ++q.readers;
    ++q.readers;
    assert(q.mustWait(0, 0));
    assert(q.mustWait(7, 7));
    q.push({&a, 11, 7, 100});
    q.push({&b, 12, 7, 150});
    q.push({&c, 13, 9, 200});
    assert(q.full());
    assert(q.front().swap == &a);
    assert(q.lastSerial() == 9);
    assert(!q.popDone(10, 0, &e));
    --q.readers;
    assert(!q.popDone(UINT64_MAX, 0, &e));
    assert(q.count == 3);
    --q.readers;
    assert(!q.popDone(6, 0, &e));
    assert(q.popDone(7, 0, &e));
    assert(e.swap == &a);
    assert(e.id == 11);
    assert(e.start == 100);
    assert(!q.full());
    q.push({&d, 14, 10, 300}); // wrap to index zero
    assert(q.full());
    assert(q.mustWait(0, 10));
    assert(q.lastSerial() == 10);
    assert(q.popDone(7, 0, &e));
    assert(e.swap == &b);
    assert(!q.popDone(8, 0, &e));
    assert(q.front().swap == &c);
    assert(q.popDone(9, 0, &e));
    assert(e.id == 13);
    assert(!q.popDone(9, 0, &e));
    assert(q.popDone(10, 0, &e));
    assert(e.swap == &d);
    assert(e.serial == 10);
    assert(q.empty());
    assert(!q.mustWait(0, 10));
    assert(!q.popDone(10, 0, &e));
}
}

int main()
{
    producerWaits();
    copyAndSwap();
    screenshotHold();
    std::puts("PASS: per-surface GPU waits, swap ordering and simultaneous screenshot holds");
}
