// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintMemory.h"
#include "../PianoFingerprintBio.h"
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace pianofp {

using IOReturn = int;
using IOOptionBits = unsigned;
using IOByteCount = size_t;
constexpr int kernel_task = 0, kIOReturnSuccess = 0, kIOMemoryMapperNone = 0;
constexpr unsigned kIODirectionInOut = 1, kIOMemoryPhysicallyContiguous = 2;
constexpr uint64_t gPhysBase = 0x900000000, gPhysSize = 0x10000000;
unsigned budget = 4, allocated, completed, released, attempts, lowAttempts;
bool allowLow, failPrepare, shortSegment, unalignedLow, expectDirtyReject;
uint64_t scriptedLowPa = 0xe3800000ULL;
std::vector<AddrSpan> outsideSpans = {
    {0x89d80000ULL, 0x9b000000ULL}, {0x9ee00000ULL, 0xa3400000ULL},
    {0xa8000000ULL, 0xb8000000ULL}, {0xbd980000ULL, 0xd4e23000ULL},
    {0xd5100000ULL, 0xd7f00000ULL}, {0xe3720000ULL, 0xf3800000ULL},
};
uint64_t invalidOutsidePage = 0;
bool hostOutsideRange(unsigned index, uint64_t *from, uint64_t *to) {
    if (index >= outsideSpans.size()) return false;
    *from = outsideSpans[index].base;
    *to = outsideSpans[index].end;
    return true;
}
bool hostOutsideValid(uint64_t page) { return page != invalidOutsidePage; }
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
        return new IOBufferMemoryDescriptor{std::vector<uint8_t>(n, 0xa5),
            low ? scriptedLowPa + (unalignedLow ? 0x100ULL : 0ULL) : gPhysBase + ((allocated - 1) % 12 + 1) * 0x1000000};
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
    bool untouched() const { return std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b == 0xa5; }); }
    void complete() {
        assert(prepared && (shortSegment || (expectDirtyReject ? untouched() : clean())));
        prepared = false;
        ++completed;
    }
    void release() { assert(!prepared); ++released; delete this; }
};

struct Storage { void clear() {} };
struct ScmLock { ~ScmLock() {} };
std::vector<std::string> logs;
void IOLog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) logs.emplace_back(buf, size_t(n) < sizeof(buf) ? size_t(n) : sizeof(buf) - 1);
}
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
bool scriptRefusal;
uint32_t refusalCmdStatus;
int32_t refusalValue = -1;
uint8_t refusalSentinel[0x38];
bool Qtee::run(const wire::Call &call) {
    if (scriptRefusal) {
        call.outLengths[0] = 0x80;
        call.outLengths[1] = wire::kGoodixResponseBytes;
        auto *resp = static_cast<uint8_t *>(call.buffers[5].out);
        wire::put32(resp, refusalCmdStatus);
        wire::put32(resp + 4, uint32_t(refusalValue));
        memcpy(resp + 8, refusalSentinel, sizeof(refusalSentinel));
        return true;
    }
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

void testDiagnostics() {
    using AddrClass = Qtee::AddrClass;
    static_assert(Qtee::addrClassFor(0, 0x1000) == AddrClass::Unallocated);
    static_assert(Qtee::addrClassFor(0xe3800000ULL, 0x7e000) == AddrClass::Low32);
    static_assert(Qtee::addrClassFor(0xfffff000ULL, 0x1000) == AddrClass::Low32);
    static_assert(Qtee::addrClassFor(0xfffff000ULL, 0x2000) == AddrClass::High64);
    static_assert(Qtee::addrClassFor(0x100000000ULL, 0x1000) == AddrClass::High64);
    static_assert(Qtee::addrClassFor(0x901000000ULL, 0x7e000) == AddrClass::High64);

    constexpr uint32_t ta = 0x20000;
    constexpr auto capacity = wire::sharedBytes(wire::goodixSpan(PIANO_FP_PAYLOAD_MAX));

    // High64 fallback logs class + capacity without any raw PA.
    logs.clear();
    allowLow = false;
    budget = 4;
    Qtee high;
    assert(high.preallocateTaBuffer(ta));
    assert(high.payloadClass() == AddrClass::High64 && high.payloadCapacity() == capacity);
    assert(logs.size() == 1);
    assert(logs[0].find("payloadClass=high64") != std::string::npos);
    assert(logs[0].find("payloadCap=516096") != std::string::npos);
    assert(logs[0].find("lowReason=null-alloc highReason=ok") != std::string::npos);
    assert(logs[0].find("901000000") == std::string::npos && logs[0].find("0x9") == std::string::npos);
    high.shutdown();
    high.releasePreallocatedTaBuffer();
    assert(high.payloadClass() == AddrClass::Unallocated && high.payloadCapacity() == 0);

    // Low32 allocation, checkout retention, GPFS 0xc non-clobbering, and redacted refusal summary.
    logs.clear();
    allowLow = true;
    budget = 4;
    Qtee q;
    assert(q.preallocateTaBuffer(ta));
    assert(q.payloadClass() == AddrClass::Low32 && q.payloadCapacity() == capacity);
    assert(logs.size() == 1 && logs[0].find("payloadClass=low32") != std::string::npos);
    assert(logs[0].find("lowReason=ok highReason=none") != std::string::npos);
    assert(logs[0].find("e3800000") == std::string::npos);

    logs.clear();
    q.runDiag_ = {};
    q.storageError_ = 13;
    q.recordListenerDiag(true, 0x202, 13, "data/vendor_de/0/fpdata/gf_other");
    q.recordListenerDiag(false, 0x0, 2, "persist/data/fingerprint_version");
    q.storageError_ = 2;
    q.recordListenerDiag(false, Qtee::kGpfsMissingOp, Qtee::kMissingError, "op-0xc");
    assert(q.storageError_ == 2);
    assert(q.diag().fsCalls == 1 && q.diag().gpfsCalls == 2);
    assert(q.diag().gpfsMissing == 1 && q.diag().pathMissing == 1);
    assert(q.diag().lastGpfsOp == 0xc && q.diag().lastFsOp == 0x202);
    assert(q.diag().lastStorageError == 2 && q.diag().lastAnyError == 2);
    assert(std::string(q.diag().lastErrorClass) == "persist/data/fingerprint_version");
    assert(std::string(q.diag().lastMissingClass) == "persist/data/fingerprint_version");
    assert(logs.size() == 3);

    // Rate-limit listener error logs without losing exact counters, and ensure 0xc never clobbers storageError_.
    q.storageError_ = 13;
    q.diag_.lastStorageError = 13;
    q.diag_.lastErrorClass = "data/vendor_de/0/fpdata/gf_other";
    q.runDiag_.lastStorageError = 13;
    q.runDiag_.lastErrorClass = "data/vendor_de/0/fpdata/gf_other";
    for (unsigned i = 0; i < 20; ++i)
        q.recordListenerDiag(false, Qtee::kGpfsMissingOp, Qtee::kMissingError, "op-0xc");
    assert(q.storageError_ == 13 && q.diag().lastStorageError == 13);
    assert(std::string(q.diag().lastErrorClass) == "data/vendor_de/0/fpdata/gf_other");
    assert(q.diag().gpfsMissing == 21 && q.diag().gpfsCalls == 22);
    assert(q.diag().diagLogs == Qtee::kDiagLogLimit && q.diag().diagSuppressed == 7);
    assert(logs.size() == Qtee::kDiagLogLimit);

    // Sanitized GoodixCall refusal summary never exposes remaining[0x38], payload bytes, or raw PA.
    logs.clear();
    q.controllerReady_ = true;
    q.controller_ = 5;
    q.runDiag_.callbacks = 4;
    q.runDiag_.fsCalls = 1;
    q.runDiag_.gpfsCalls = 2;
    q.runDiag_.gpfsMissing = 1;
    q.runDiag_.lastGpfsOp = 0xc;
    q.runDiag_.primordialMap = 3;
    q.runDiag_.lastMapOp = 0;
    q.runDiag_.lastMapResult = 0;
    q.runDiag_.lastMapClass = Qtee::MapClass::Low32;
    q.runDiag_.lastMapPages = 1;
    q.runDiag_.primordialSleep = 1;
    q.runDiag_.retainCalls = 2;
    q.runDiag_.releaseCalls = 5;
    q.runDiag_.timeCalls = 4;
    q.runDiag_.unknownCalls = 6;
    q.runDiag_.lastAnyError = 2;
    q.runDiag_.lastErrorClass = "data/vendor_de/0/fpdata/gf_other";
    q.runDiag_.lastMissingClass = "persist/data/fingerprint_version";
    constexpr char kRemSecret[] = "REMAINING_SECRET_TOKEN_NEVER_LOG_0123456789abcdef";
    static_assert(sizeof(kRemSecret) <= sizeof(refusalSentinel));
    memset(refusalSentinel, 0xaa, sizeof(refusalSentinel));
    memcpy(refusalSentinel, kRemSecret, sizeof(kRemSecret));
    std::vector<uint8_t> input(wire::goodixPayloadSize(1000), 'Z');
    memcpy(input.data(), "PAYLOAD_SECRET_TOKEN", 20);
    PianoFpSendRequestData req = {};
    PianoFpSendResponse resp = {};
    req.command = 1000;
    req.payloadBytes = uint32_t(input.size());
    req.payloadInAddress = req.payloadOutAddress = reinterpret_cast<uintptr_t>(input.data());
    scriptRefusal = true;
    refusalCmdStatus = 0;
    refusalValue = -1;
    // Qtee::send() invokes logRefusal() with the populated runDiag_ (harness run() preserves runDiag_).
    assert(q.send(req, resp, nullptr) == kIOReturnSuccess);
    assert(resp.commandStatus == 0 && resp.refusalStatus == -1 && resp.payloadBytes == 0);
    assert(resp.responseBytes == wire::kGoodixResponseBytes);
    assert(memcmp(resp.remaining, refusalSentinel, sizeof(refusalSentinel)) == 0);
    assert(logs.size() == 1);
    const auto &line = logs[0];
    assert(line.find("GoodixCall refusal cmd=1000 payload=640 reqOut=128 resp=64 status=0 refusal=-1") != std::string::npos);
    assert(line.find("cb=4 fs=1 gpfs=2 gpfsMissing=1 lastGpfsOp=0xc") != std::string::npos);
    assert(line.find("map=3 mapOp=0x0 mapRes=0 mapClass=low32 mapPages=1 sleep=1 retain=2 release=5 time=4 unknown=6") != std::string::npos);
    assert(line.find("storageErr=13 lastErr=2") != std::string::npos);
    assert(line.find("errClass=data/vendor_de/0/fpdata/gf_other") != std::string::npos);
    assert(line.find("missingClass=persist/data/fingerprint_version") != std::string::npos);
    assert(line.find("payloadClass=low32 cap=516096 suppressed=7") != std::string::npos);
    assert(line.find("REMAINING_SECRET") == std::string::npos);
    assert(line.find("PAYLOAD_SECRET") == std::string::npos);
    assert(line.find("aaaa") == std::string::npos && line.find("5a5a") == std::string::npos);
    assert(line.find("e3800000") == std::string::npos && line.find("ZZZZ") == std::string::npos);
    assert(q.diag().lastRefusalCmd == 1000 && q.diag().lastRefusalStatus == -1);
    assert(q.diag().lastRefusalCb == 4 && q.diag().lastRefusalGpfs == 2 && q.diag().lastRefusalGpfsMissing == 1);
    assert(q.diag().lastRefusalMap == 3 && q.diag().lastRefusalSleep == 1);
    assert(q.diag().lastRefusalMapOp == 0 && q.diag().lastRefusalMapResult == 0);
    assert(q.diag().lastRefusalMapClass == Qtee::MapClass::Low32 && q.diag().lastRefusalMapPages == 1);
    assert(q.diag().lastRefusalRetain == 2 && q.diag().lastRefusalRelease == 5);
    assert(q.diag().lastRefusalTime == 4 && q.diag().lastRefusalUnknown == 6);

    // Rate-limit refusal logs while still updating latest refusal metadata.
    for (unsigned i = 0; i < 20; ++i) {
        refusalValue = -int32_t(i + 2);
        assert(q.send(req, resp, nullptr) == kIOReturnSuccess);
    }
    assert(logs.size() == Qtee::kDiagLogLimit);
    assert(q.diag().refusalLogs == Qtee::kDiagLogLimit && q.diag().refusalSuppressed == 5);
    assert(q.diag().lastRefusalStatus == -21);
    scriptRefusal = false;
    q.shutdown();
    q.releasePreallocatedTaBuffer();
    assert(q.payloadClass() == AddrClass::Unallocated && q.payloadCapacity() == 0);
}

void testLow32Allocation() {
    using AddrClass = Qtee::AddrClass;
    using Reason = Qtee::ReserveReason;
    constexpr uint32_t ta = 0x20000;
    constexpr auto capacity = wire::sharedBytes(wire::goodixSpan(PIANO_FP_PAYLOAD_MAX));
    const auto savedSpans = outsideSpans;
    allowLow = true;

    // Every verified sub-4 GiB adopted span (including Kernel and DXE_Heap) allocates low32.
    for (uint64_t pa : {0x89d80000ULL, 0x9ee00000ULL, 0xa8000000ULL, 0xbd980000ULL,
                        0xd5100000ULL, 0xe3720000ULL, 0xe3800000ULL}) {
        logs.clear();
        scriptedLowPa = pa;
        budget = 4;
        Qtee q;
        assert(q.preallocateTaBuffer(ta));
        assert(q.payloadClass() == AddrClass::Low32 && q.payloadCapacity() == capacity);
        assert(q.payloadLowReason() == Reason::Ok && q.payloadHighReason() == Reason::NotTried);
        assert(logs.size() == 1 && logs[0].find("payloadClass=low32") != std::string::npos);
        assert(logs[0].find("lowReason=ok highReason=none") != std::string::npos);
        char hex[32];
        snprintf(hex, sizeof(hex), "%llx", static_cast<unsigned long long>(pa));
        assert(logs[0].find(hex) == std::string::npos);
        q.shutdown();
        q.releasePreallocatedTaBuffer();
    }

    // Valid adopted range outside arm_vm_outside_range fails closed to high64 with safe-not-adopted.
    logs.clear();
    scriptedLowPa = 0xa8000000ULL;
    outsideSpans = {{0xe3800000ULL, 0xf3800000ULL}};
    budget = 5;
    expectDirtyReject = true;
    Qtee notOutside;
    assert(notOutside.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(notOutside.payloadClass() == AddrClass::High64);
    assert(notOutside.payloadLowReason() == Reason::SafeNotAdopted);
    assert(notOutside.payloadHighReason() == Reason::Ok);
    assert(logs[0].find("lowReason=safe-not-adopted highReason=ok") != std::string::npos);
    notOutside.shutdown();
    notOutside.releasePreallocatedTaBuffer();

    // Single invalid page inside the 0x7e000 run fails pmap_valid_page check -> safe-not-adopted.
    outsideSpans = savedSpans;
    invalidOutsidePage = 0xbd980000ULL + 0x10000ULL;
    scriptedLowPa = 0xbd980000ULL;
    budget = 5;
    expectDirtyReject = true;
    Qtee badPage;
    assert(badPage.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(badPage.payloadClass() == AddrClass::High64);
    assert(badPage.payloadLowReason() == Reason::SafeNotAdopted);
    badPage.shutdown();
    badPage.releasePreallocatedTaBuffer();
    invalidOutsidePage = 0;

    // Carveouts are rejected with safe-carveout even if mistakenly listed in arm_vm_outside_range.
    outsideSpans = {{0x80000000ULL, 0x100000000ULL}};
    for (uint64_t pa : {0xbd930000ULL, 0xd4e23000ULL, 0xd7f00000ULL, 0xd8000000ULL, 0xa7601000ULL}) {
        scriptedLowPa = pa;
        budget = 5;
        expectDirtyReject = true;
        Qtee carved;
        assert(carved.preallocateTaBuffer(ta));
        expectDirtyReject = false;
        assert(carved.payloadClass() == AddrClass::High64);
        assert(carved.payloadLowReason() == Reason::SafeCarveout);
        assert(carved.payloadHighReason() == Reason::Ok);
        carved.shutdown();
        carved.releasePreallocatedTaBuffer();
    }

    // Above-4 GiB, unaligned, prepare-fail, and bad-extent diagnostics report exact reasons.
    outsideSpans = savedSpans;
    scriptedLowPa = 0x100000000ULL;
    budget = 5;
    expectDirtyReject = true;
    Qtee above;
    assert(above.preallocateTaBuffer(ta) && above.payloadLowReason() == Reason::SafeAboveLow32);
    expectDirtyReject = false;
    above.shutdown();
    above.releasePreallocatedTaBuffer();

    scriptedLowPa = 0xe3800000ULL;
    unalignedLow = true;
    budget = 5;
    expectDirtyReject = true;
    Qtee unaligned;
    assert(unaligned.preallocateTaBuffer(ta) && unaligned.payloadLowReason() == Reason::Unaligned);
    expectDirtyReject = false;
    unaligned.shutdown();
    unaligned.releasePreallocatedTaBuffer();
    unalignedLow = false;

    const unsigned completedBefore = completed;
    failPrepare = true;
    budget = 1;
    Qtee prepFail;
    assert(!prepFail.reserve(prepFail.stagedPayload_, capacity, true));
    assert(prepFail.payloadLowReason() == Reason::PrepareFail);
    failPrepare = false;

    shortSegment = true;
    budget = 1;
    assert(!prepFail.reserve(prepFail.stagedPayload_, capacity, true));
    assert(prepFail.payloadLowReason() == Reason::BadExtent);
    shortSegment = false;
    assert(released == allocated && completed == completedBefore + 1);
}

} // namespace pianofp

int main() {
    pianofp::testSlots();
    pianofp::testDiagnostics();
    pianofp::testLow32Allocation();
    puts("PianoFingerprint QTEE slot recycling: PASS");
}
