// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintMemory.h"
#include "../PianoFingerprintBio.h"
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <vector>

namespace pianofp {

using IOReturn = int;
using IOOptionBits = unsigned;
using IOByteCount = size_t;
constexpr int kernel_task = 0, kIOReturnSuccess = 0, kIOMemoryMapperNone = 0;
constexpr unsigned kIODirectionInOut = 1, kIOMemoryPhysicallyContiguous = 2;
constexpr uint64_t gPhysBase = 0x900000000, gPhysSize = 0x10000000;
unsigned budget = 4, allocated, completed, released, attempts, lowAttempts;
bool allowLow, failPrepare, shortSegment;
struct IOBufferMemoryDescriptor {
    std::vector<uint8_t> bytes;
    uint64_t pa;
    bool prepared = false;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, unsigned, uint32_t n, uint64_t mask) {
        ++attempts;
        const bool low = mask == 0xfffff000ULL;
        assert(low || mask == 0xfffffffff000ULL);
        if (low) {
            ++lowAttempts;
            if (!allowLow) return nullptr;
        }
        if (!budget) return nullptr;
        --budget;
        ++allocated;
        return new IOBufferMemoryDescriptor{std::vector<uint8_t>(n, 0xa5), low ? 0xe3800000ULL : gPhysBase + allocated * 0x1000000};
    }
    int prepare() {
        assert(!prepared);
        if (failPrepare) return -1;
        prepared = true;
        return 0;
    }
    uint64_t getPhysicalSegment(int, IOByteCount *extent, int) {
        *extent = bytes.size() - shortSegment;
        return pa;
    }
    void *getBytesNoCopy() { return bytes.data(); }
    bool clean() const { return std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return !b; }); }
    void complete() { assert(prepared && (shortSegment || clean())); prepared = false; ++completed; }
    void release() { assert(!prepared); ++released; delete this; }
};

struct Storage { void clear() {} };
struct ScmLock { ~ScmLock() {} };
void IOLog(const char *, ...) {}
uint32_t synced;
void sync(const void *, uint32_t n) { synced = n; }
using wire::SmcResult;
bool failCreate, failDelete;
SmcResult smc(const wire::SmcArgs &args) {
    if (args.fn == wire::bridgeCreate(0, 0).fn) return {0, failCreate, 42, 0, 0};
    assert(args.fn == wire::bridgeDelete(42).fn && args.a == 42);
    return {0, failDelete, 0, 0, 0};
}

#include <Qtee.inc>

constexpr int kIOReturnNotReady = 1, kIOReturnBadArgument = 2, kIOReturnNoMemory = 3,
              kIOReturnVMError = 4, kIOReturnNotPermitted = 5;
uint64_t nowMs() { return 0; }
bool Bio::aks(sm8750bio::Event &) { assert(false); return false; }
auto IOMallocData(size_t n) { return new uint8_t[n]; }
void IOFreeData(uint8_t *p, size_t n) {
    assert(std::all_of(p, p + n, [](uint8_t b) { return !b; }));
    delete[] p;
}
int copyin(uint64_t addr, void *p, size_t n) { memcpy(p, reinterpret_cast<void *>(addr), n); return 0; }
int copyout(void *, uint64_t, size_t) { assert(false); return -1; }
PianoFpQteeStatus Qtee::status() const { return {}; }
bool Qtee::run(const wire::Call &) {
    auto &r = regions_[0];
    assert(r.bridged && r.va[0] == 0x55 && r.size < r.capacity);
    memset(r.va, 0x55, r.capacity);
    lastScm_ = -1;
    return false;
}
#include <FingerprintSend.inc>

void Qtee::unload() {}
void Qtee::releaseRemote(uint32_t id) { assert(!id); }

void testSlots() {
    Qtee q;
    constexpr uint32_t ta = 0x20000;
    assert(q.preallocateTaBuffer(ta) && !budget);
    struct Slot {
        Qtee::Region &idle, &active;
        Usage usage;
        uint32_t size;
    };
    Slot slots[] = {{q.stagedTa_, q.regions_[0], Usage::TaImage, ta},
                    {q.stagedInvoke_, q.in_, Usage::Shared, wire::kInvokeBytes},
                    {q.stagedGpfs_, q.regions_[1], Usage::Shared, wire::kGpfsBytes}};
    constexpr auto span = wire::goodixSpan(PIANO_FP_PAYLOAD_MAX);
    constexpr auto capacity = wire::sharedBytes(span);
    static_assert(span == 0x7d080 && capacity == 0x7e000);
    auto &idlePayload = q.stagedPayload_;
    auto &payload = q.regions_[2];
    auto *backing = idlePayload.memory;
    assert(lowAttempts == 1 && idlePayload.pa > UINT32_MAX && idlePayload.capacity == capacity);
    const unsigned bootAttempts = attempts;
    assert(!q.allocate(payload, span + 1, Usage::Payload) && q.lastResult_ == -EINVAL);
    assert(!q.allocate(payload, capacity + 1, Usage::Payload) && q.lastResult_ == -EINVAL);
    assert(!q.allocate(payload, UINT32_MAX, Usage::Payload));
    failCreate = true;
    assert(!q.allocate(payload, span, Usage::Payload));
    failCreate = false;
    assert(backing->clean() && idlePayload.memory == backing);
    for (auto bytes : {0x280u, 308u * 1024, 298u * 1024, PIANO_FP_PAYLOAD_MAX, 0x280u}) {
        const auto request = wire::goodixSpan(bytes);
        assert(q.allocate(payload, request, Usage::Payload));
        assert(!q.allocate(payload, request, Usage::Payload));
        assert(payload.memory == backing && backing->clean() && !idlePayload.inUse());
        assert(payload.size == wire::sharedBytes(request) && payload.capacity == capacity);
        for (auto &slot : slots)
            assert(slot.idle.pa + slot.idle.capacity <= payload.pa || payload.pa + capacity <= slot.idle.pa);
        memset(payload.va, 0x55, capacity);
        payload.retired = true;
        payload.mapping = 0x80001001;
        payload.mapRefs = 1;
        q.reap();
        assert(!q.allocate(q.regions_[3], request, Usage::Payload));
        assert(payload.va[0] == 0x55 && !idlePayload.inUse());
        q.releaseLocal(payload.mapping);
        q.reap();
        assert(idlePayload.memory == backing && backing->clean() && synced == capacity);
    }
    assert(attempts == bootAttempts);
    auto *original = q.stagedTa_.memory;
    assert(!q.allocate(q.regions_[0], ta + 1, Usage::TaImage));
    assert(q.lastResult_ == -ENOMEM && q.stagedTa_.memory == original);
    for (unsigned cycle = 0; cycle < 6; ++cycle) {
        for (auto &[idle, active, usage, size] : slots) {
            auto *memory = idle.memory;
            const auto request = usage == Usage::TaImage && cycle % 2 == 0 ? ta / 2 : size;
            assert(q.allocate(active, request, usage));
            assert(!idle.inUse() && active.memory == memory && active.size == request);
            assert(std::all_of(active.va, active.va + request, [](uint8_t b) { return !b; }));
            memset(active.va, 0x55, size);
            active.retired = true;
            active.object = active.mapping = 1;
            active.mapRefs = active.objectRefs = 1;
            q.destroy(active);
            assert(active.inUse() && !idle.inUse());
            active.mapRefs = 0;
            q.destroy(active);
            assert(active.inUse() && !idle.inUse());
            active.objectRefs = 0;
            q.destroy(active);
            assert(!active.inUse() && idle.memory == memory && !completed);
            assert(memory->clean() && synced == size);
            assert(!idle.bridged && !idle.bridge && !idle.object && !idle.mapping && !idle.retired);
        }
    }
    failCreate = true;
    assert(!q.allocate(q.regions_[0], ta, Usage::TaImage));
    assert(q.stagedTa_.memory == original && !completed);
    failCreate = false;
    auto &image = q.regions_[0];
    assert(q.allocate(image, ta, Usage::TaImage));
    image.va[0] = 0x55;
    failDelete = true;
    q.destroy(image);
    failDelete = false;
    q.destroy(image);
    assert(image.pinned && image.va[0] == 0x55 && !q.stagedTa_.inUse() && !completed);
    // Simulate ownership recovery solely to drain the fixture.
    image.pinned = false;
    q.destroy(image);
    budget = 1;
    assert(q.allocate(q.regions_[0], ta + 1, Usage::TaImage));
    q.destroy(q.regions_[0]);
    assert(q.stagedTa_.memory == original && completed == 1 && released == 1);
    for (auto &[idle, active, usage, size] : slots) {
        assert(q.allocate(active, size, usage));
        memset(active.va, 0xff, size);
    }
    assert(q.allocate(payload, span, Usage::Payload));
    memset(payload.va, 0xff, capacity);
    q.shutdown();
    q.releasePreallocatedTaBuffer();
    q.releasePreallocatedTaBuffer();
    assert(allocated == 5 && completed == allocated && released == allocated);

    Qtee low;
    allowLow = true;
    budget = 4;
    assert(low.preallocateTaBuffer(ta) && lowAttempts == 2 && !budget);
    auto &lowPayload = low.regions_[0];
    auto *lowBacking = low.stagedPayload_.memory;
    assert(low.stagedPayload_.pa == 0xe3800000);
    low.controllerReady_ = true;
    low.controller_ = 1;
    PianoFpSendRequestData req = {};
    PianoFpSendResponse response = {};
    req.command = 1000;
    req.payloadBytes = wire::goodixPayloadSize(req.command);
    std::vector<uint8_t> input(req.payloadBytes, 0x55);
    req.payloadInAddress = req.payloadOutAddress = reinterpret_cast<uintptr_t>(input.data());
    auto failedSend = [&] {
        assert(low.send(req, response, nullptr) == kIOReturnSuccess && low.lastScm_ == -1);
    };
    auto checkPinned = [&] {
        assert(lowPayload.pinned && lowPayload.bridged && lowPayload.retired && !low.stagedPayload_.inUse());
        assert(std::all_of(lowBacking->bytes.begin(), lowBacking->bytes.end(), [](uint8_t b) { return b == 0x55; }));
    };
    failedSend();
    assert(low.stagedPayload_.memory == lowBacking && lowBacking->clean() && synced == capacity);
    failDelete = true;
    failedSend();
    checkPinned();
    budget = 1;
    assert(!low.makeObject(span, Usage::Payload) && budget == 1);
    checkPinned();
    failDelete = false;
    low.reap();
    assert(low.stagedPayload_.memory == lowBacking && lowBacking->clean() && synced == capacity);

    failDelete = true;
    failedSend();
    checkPinned();
    failDelete = false;
    low.shutdown();
    assert(low.stagedPayload_.memory == lowBacking && lowBacking->clean() && synced == capacity);
    low.releasePreallocatedTaBuffer();
    assert(completed == allocated && released == allocated);

    Qtee missing;
    budget = 3;
    assert(!missing.preallocateTaBuffer(ta) && !budget);
    assert(!missing.allocate(missing.regions_[0], span, Usage::Payload) && missing.lastResult_ == -ENOMEM);
    missing.releasePreallocatedTaBuffer();
    assert(completed == allocated && released == allocated);

    // Deletion can still be denied at shutdown. Only a successful final
    // drain may complete the descriptor (complete checks every byte).
    Qtee drain;
    budget = 1;
    assert(drain.reserve(drain.stagedPayload_, capacity, true));
    auto *pending = drain.makeObject(span, Usage::Payload);
    assert(pending);
    memset(pending->va, 0x55, capacity);
    pending->retired = true;
    failDelete = true;
    drain.reap();
    drain.shutdown();
    drain.releasePreallocatedTaBuffer();
    assert(pending->pinned && pending->va[0] == 0x55 && released + 1 == allocated);
    failDelete = false;
    drain.releasePreallocatedTaBuffer();
    assert(!pending->inUse() && completed == allocated && released == allocated);

    budget = 2;
    failPrepare = true;
    assert(!missing.reserve(missing.stagedPayload_, capacity, true));
    failPrepare = false;
    assert(!missing.stagedPayload_.inUse() && released == allocated && completed + 1 == allocated);
    shortSegment = true;
    assert(!missing.reserve(missing.stagedPayload_, capacity, true));
    shortSegment = false;
    assert(!missing.stagedPayload_.inUse() && released == allocated && completed + 1 == allocated);
}

} // namespace pianofp

int main() {
    pianofp::testSlots();
    puts("PianoFingerprint QTEE slot recycling: PASS");
}
