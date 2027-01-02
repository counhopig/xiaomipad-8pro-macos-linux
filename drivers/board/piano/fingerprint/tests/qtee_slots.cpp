// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintMemory.h"
#include "../PianoFingerprintWire.h"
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
unsigned budget = 3, allocated, completed, released;
struct IOBufferMemoryDescriptor {
    std::vector<uint8_t> bytes;
    uint64_t pa;
    bool prepared = false;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, unsigned, uint32_t n, uint64_t) {
        if (!budget) return nullptr;
        --budget;
        return new IOBufferMemoryDescriptor{std::vector<uint8_t>(n, 0xa5), gPhysBase + ++allocated * 0x1000000};
    }
    int prepare() { assert(!prepared); prepared = true; return 0; }
    uint64_t getPhysicalSegment(int, IOByteCount *extent, int) {
        *extent = bytes.size();
        return pa;
    }
    void *getBytesNoCopy() { return bytes.data(); }
    bool clean() const { return std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return !b; }); }
    void complete() { assert(prepared && clean()); prepared = false; ++completed; }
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
    q.shutdown();
    q.releasePreallocatedTaBuffer();
    q.releasePreallocatedTaBuffer();
    assert(allocated == 4 && completed == allocated && released == allocated);
}

} // namespace pianofp

int main() {
    pianofp::testSlots();
    puts("PianoFingerprint QTEE slot recycling: PASS");
}
