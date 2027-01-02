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
std::vector<uint64_t> scriptedLowQueue;
size_t scriptedLowPos = 0;
std::vector<AddrSpan> outsideSpans = {
    {0x81a40000ULL, 0x81c00000ULL}, {0x81cf5000ULL, 0x81d00000ULL},
    {0x82460000ULL, 0x824a0000ULL}, {0x84800000ULL, 0x84a00000ULL},
    {0x89d80000ULL, 0x9b000000ULL}, {0x9ee00000ULL, 0xa3500000ULL},
    {0xa6180000ULL, 0xa7601000ULL}, {0xa7602000ULL, 0xa7605000ULL},
    {0xa760d000ULL, 0xb8000000ULL}, {0xbd980000ULL, 0xd497f000ULL},
    {0xd4991000ULL, 0xd49cb000ULL}, {0xd49cf000ULL, 0xd49ed000ULL},
    {0xd4a5d000ULL, 0xd4b11000ULL}, {0xd4cd3000ULL, 0xd4e23000ULL},
    {0xd5100000ULL, 0xd7f00000ULL}, {0xe3720000ULL, 0xf3800000ULL},
    {0xfc400000ULL, 0xfc800000ULL}, {0xff300000ULL, 0xff800000ULL},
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
        uint64_t pa = 0;
        if (low) {
            if (!scriptedLowQueue.empty()) {
                if (scriptedLowPos >= scriptedLowQueue.size()) return nullptr;
                pa = scriptedLowQueue[scriptedLowPos++];
                if (!pa) return nullptr;
            } else {
                pa = scriptedLowPa;
            }
            pa += unalignedLow ? 0x100ULL : 0ULL;
        }
        --budget;
        ++allocated;
        return new IOBufferMemoryDescriptor{std::vector<uint8_t>(n, 0xa5),
            low ? pa : gPhysBase + ((allocated - 1) % 12 + 1) * 0x1000000};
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
bool scriptRefusal, scriptSuccess;
uint32_t refusalCmdStatus;
int32_t refusalValue = -1;
uint8_t refusalSentinel[0x38];
bool Qtee::run(const wire::Call &call) {
    if (scriptSuccess) {
        call.outLengths[0] = 0x80;
        call.outLengths[1] = wire::kGoodixResponseBytes;
        auto *resp = static_cast<uint8_t *>(call.buffers[5].out);
        wire::put32(resp, 0u);
        wire::put32(resp + 4, 0u);
        regions_[0].va[0x20] = 0x5au;
        return true;
    }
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

    // Every verified sub-4 GiB adopted span (including span #1, gap+BsData, BsData+Kernel, and DXE_Heap) allocates low32.
    for (uint64_t pa : {0x89d80000ULL, 0x9ee00000ULL, 0xa6180000ULL, 0xa7000000ULL,
                        0xa760d000ULL, 0xa8000000ULL, 0xbd980000ULL,
                        0xd5100000ULL, 0xe3720000ULL, 0xe3800000ULL}) {
        logs.clear();
        scriptedLowPa = pa;
        budget = 4;
        Qtee q;
        assert(q.preallocateTaBuffer(ta));
        assert(q.payloadClass() == AddrClass::Low32 && q.payloadCapacity() == capacity);
        assert(q.payloadLowReason() == Reason::Ok && q.payloadHighReason() == Reason::NotTried);
        assert(q.payloadLowCarveoutTag() == nullptr && q.payloadLowSkipped() == 0 && !q.payloadLowSkipTag());
        assert(logs.size() == 1 && logs[0].find("payloadClass=low32") != std::string::npos);
        assert(logs[0].find("lowReason=ok highReason=none lowSkip=0 lowSkipTag=none") != std::string::npos);
        char hex[32];
        snprintf(hex, sizeof(hex), "%llx", static_cast<unsigned long long>(pa));
        assert(logs[0].find(hex) == std::string::npos);
        q.shutdown();
        q.releasePreallocatedTaBuffer();
    }

    // Valid adopted range outside arm_vm_outside_range (including live DXE_Heap gap past 0xd497f000)
    // fails closed to high64 with safe-not-adopted.
    logs.clear();
    scriptedLowPa = 0xd497f000ULL;
    budget = 5;
    expectDirtyReject = true;
    Qtee gapOutside;
    assert(gapOutside.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(gapOutside.payloadClass() == AddrClass::High64);
    assert(gapOutside.payloadLowReason() == Reason::SafeNotAdopted);
    assert(gapOutside.payloadHighReason() == Reason::Ok);
    assert(logs[0].find("lowReason=safe-not-adopted highReason=ok") != std::string::npos);
    gapOutside.shutdown();
    gapOutside.releasePreallocatedTaBuffer();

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

    // Permanent carveouts fail fast on 1 attempt with exact redacted safe-carveout:<tag>
    // even if mistakenly listed in arm_vm_outside_range.
    outsideSpans = {{0x80000000ULL, 0x100000000ULL}};
    struct PermCase { uint64_t pa; const char *tag; };
    const PermCase permCases[] = {
        {0x80000000ULL, "gunyah-tz"}, {0x81200000ULL, "gunyah-tz"}, {0x81960000ULL, "gunyah-tz"},
        {0x81a00000ULL, "gunyah-tz"}, {0x81c00000ULL, "gunyah-tz"}, {0x81cf4000ULL, "gunyah-tz"},
        {0x81d00000ULL, "gunyah-tz"}, {0x81f00000ULL, "gunyah-tz"}, {0x823e0000ULL, "gunyah-tz"},
        {0x824a0000ULL, "gunyah-tz"}, {0x82600000ULL, "gunyah-tz"}, {0x82700000ULL, "gunyah-tz"},
        {0x82800000ULL, "qdss"}, {0x84a00000ULL, "dsm"},
        {0x9b000000ULL, "pil-subsys"}, {0x9cb00000ULL, "pil-subsys"},
        {0xa3500000ULL, "demura"}, {0xa7601000ULL, "uefi-rt"},
        {0xb8200000ULL, "xbl-slpi"}, {0xbd930000ULL, "xbl-slpi"},
        {0xd4e23000ULL, "hwfence"}, {0xd7f00000ULL, "piano-log"},
        {0xd8000000ULL, "tz-hole"}, {0xf3800000ULL, "vms"},
        {0xfc800000ULL, "splash"}, {0xff800000ULL, "llcc-lpi"},
    };
    for (const auto &pc : permCases) {
        logs.clear();
        const unsigned beforeLow = lowAttempts;
        scriptedLowPa = pc.pa;
        budget = 5;
        expectDirtyReject = true;
        Qtee carved;
        assert(carved.preallocateTaBuffer(ta));
        expectDirtyReject = false;
        assert(lowAttempts == beforeLow + 1);
        assert(carved.payloadClass() == AddrClass::High64);
        assert(carved.payloadLowReason() == Reason::SafeCarveout);
        assert(carved.payloadLowCarveoutTag() && std::string(carved.payloadLowCarveoutTag()) == pc.tag);
        assert(carved.payloadLowSkipped() == 0 && !carved.payloadLowSkipTag());
        assert(carved.payloadHighReason() == Reason::Ok);
        const std::string want = std::string("lowReason=safe-carveout:") + pc.tag + " highReason=ok";
        assert(logs.size() == 1 && logs[0].find(want) != std::string::npos);
        char hex[32];
        snprintf(hex, sizeof(hex), "%llx", static_cast<unsigned long long>(pc.pa));
        assert(logs[0].find(hex) == std::string::npos);
        carved.shutdown();
        carved.releasePreallocatedTaBuffer();
    }

    // Skippable live gaps (low-gap, qdss-gap, ramoops, eva-lo, eva-hi) stay strictly denied,
    // are held untouched and released, and advance allocation into kLow32Adopted memory.
    outsideSpans = savedSpans;
    const unsigned allocatedBeforeSkip = allocated, completedBeforeSkip = completed;

    // Replay the exact ascending RC5-FP path across [0x81a40000, 0x81c00000) (3 runs) and
    // [0x84800000, 0x84a00000) (4 runs) before landing in kLow32Adopted[0] (0x89d80000).
    logs.clear();
    scriptedLowQueue.clear();
    for (uint64_t i = 0; i < 3; ++i) scriptedLowQueue.push_back(0x81a40000ULL + i * capacity);
    for (uint64_t i = 0; i < 4; ++i) scriptedLowQueue.push_back(0x84800000ULL + i * capacity);
    scriptedLowQueue.push_back(0x89d80000ULL);
    scriptedLowPos = 0;
    budget = 11;
    expectDirtyReject = true;
    Qtee skipGunyahAndQdss;
    assert(skipGunyahAndQdss.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipGunyahAndQdss.payloadClass() == AddrClass::Low32 &&
           skipGunyahAndQdss.stagedPayload_.pa == 0x89d80000ULL);
    assert(skipGunyahAndQdss.payloadLowReason() == Reason::Ok && !skipGunyahAndQdss.payloadLowCarveoutTag());
    assert(skipGunyahAndQdss.payloadLowSkipped() == 7 &&
           std::string(skipGunyahAndQdss.payloadLowSkipTag()) == "low-gap");
    assert(logs[0].find("lowReason=ok highReason=none lowSkip=7 lowSkipTag=low-gap") != std::string::npos);
    assert(logs[0].find("81a40000") == std::string::npos && logs[0].find("84800000") == std::string::npos &&
           logs[0].find("89d80000") == std::string::npos);
    skipGunyahAndQdss.shutdown();
    skipGunyahAndQdss.releasePreallocatedTaBuffer();
    assert(released == allocated && completed == completedBeforeSkip + 11 && allocated == allocatedBeforeSkip + 11);

    // Direct qdss-gap hit skips cleanly into kLow32Adopted[0] with lowSkipTag=qdss-gap.
    logs.clear();
    scriptedLowQueue = {0x84800000ULL, 0x89d80000ULL};
    scriptedLowPos = 0;
    budget = 5;
    expectDirtyReject = true;
    Qtee skipQdssGap;
    assert(skipQdssGap.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipQdssGap.payloadClass() == AddrClass::Low32 && skipQdssGap.stagedPayload_.pa == 0x89d80000ULL);
    assert(skipQdssGap.payloadLowSkipped() == 1 && std::string(skipQdssGap.payloadLowSkipTag()) == "qdss-gap");
    assert(logs[0].find("lowReason=ok highReason=none lowSkip=1 lowSkipTag=qdss-gap") != std::string::npos);
    skipQdssGap.shutdown();
    skipQdssGap.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // low-gap followed by permanent gunyah-tz reservation fails fast and reports gunyah-tz.
    outsideSpans = {{0x80000000ULL, 0x100000000ULL}};
    logs.clear();
    scriptedLowQueue = {0x81a40000ULL, 0x81c00000ULL, 0x89d80000ULL};
    scriptedLowPos = 0;
    budget = 6;
    expectDirtyReject = true;
    Qtee skipLowThenPerm;
    assert(skipLowThenPerm.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipLowThenPerm.payloadClass() == AddrClass::High64);
    assert(skipLowThenPerm.payloadLowReason() == Reason::SafeCarveout);
    assert(std::string(skipLowThenPerm.payloadLowCarveoutTag()) == "gunyah-tz");
    assert(skipLowThenPerm.payloadLowSkipped() == 1 && std::string(skipLowThenPerm.payloadLowSkipTag()) == "low-gap");
    assert(logs[0].find("lowReason=safe-carveout:gunyah-tz highReason=ok lowSkip=1 lowSkipTag=low-gap") != std::string::npos);
    skipLowThenPerm.shutdown();
    skipLowThenPerm.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // Exhaust every skippable gap combined (3+4+2+8+10 = 27 runs) inside kLow32SkipMax (32).
    outsideSpans = savedSpans;
    logs.clear();
    scriptedLowQueue.clear();
    for (uint64_t i = 0; i < 3; ++i) scriptedLowQueue.push_back(0x81a40000ULL + i * capacity);
    for (uint64_t i = 0; i < 4; ++i) scriptedLowQueue.push_back(0x84800000ULL + i * capacity);
    for (uint64_t i = 0; i < 2; ++i) scriptedLowQueue.push_back(0xa3400000ULL + i * capacity);
    for (uint64_t i = 0; i < 8; ++i) scriptedLowQueue.push_back(0xfc400000ULL + i * capacity);
    for (uint64_t i = 0; i < 10; ++i) scriptedLowQueue.push_back(0xff300000ULL + i * capacity);
    scriptedLowQueue.push_back(0x89d80000ULL);
    scriptedLowPos = 0;
    budget = 31;
    expectDirtyReject = true;
    Qtee skipAll;
    assert(skipAll.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipAll.payloadClass() == AddrClass::Low32 && skipAll.stagedPayload_.pa == 0x89d80000ULL);
    assert(skipAll.payloadLowSkipped() == 27 && std::string(skipAll.payloadLowSkipTag()) == "low-gap");
    assert(logs[0].find("lowReason=ok highReason=none lowSkip=27 lowSkipTag=low-gap") != std::string::npos);
    skipAll.shutdown();
    skipAll.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    logs.clear();
    scriptedLowQueue = {0xa3400000ULL, 0xa347e000ULL, 0xa6180000ULL};
    scriptedLowPos = 0;
    budget = 6;
    expectDirtyReject = true;
    Qtee skipRamoops;
    assert(skipRamoops.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipRamoops.payloadClass() == AddrClass::Low32 && skipRamoops.stagedPayload_.pa == 0xa6180000ULL);
    assert(skipRamoops.payloadLowReason() == Reason::Ok && !skipRamoops.payloadLowCarveoutTag());
    assert(skipRamoops.payloadLowSkipped() == 2 && std::string(skipRamoops.payloadLowSkipTag()) == "ramoops");
    assert(logs[0].find("lowReason=ok highReason=none lowSkip=2 lowSkipTag=ramoops") != std::string::npos);
    assert(logs[0].find("a3400000") == std::string::npos && logs[0].find("a6180000") == std::string::npos);
    skipRamoops.shutdown();
    skipRamoops.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // Exhaust both eva-lo (8 runs) and eva-hi (10 runs) before landing in 0xbd980000.
    logs.clear();
    scriptedLowQueue.clear();
    for (uint64_t i = 0; i < 8; ++i) scriptedLowQueue.push_back(0xfc400000ULL + i * capacity);
    for (uint64_t i = 0; i < 10; ++i) scriptedLowQueue.push_back(0xff300000ULL + i * capacity);
    scriptedLowQueue.push_back(0xbd980000ULL);
    scriptedLowPos = 0;
    budget = 22;
    expectDirtyReject = true;
    Qtee skipEva;
    assert(skipEva.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipEva.payloadClass() == AddrClass::Low32 && skipEva.stagedPayload_.pa == 0xbd980000ULL);
    assert(skipEva.payloadLowSkipped() == 18 && std::string(skipEva.payloadLowSkipTag()) == "eva-lo");
    assert(logs[0].find("lowReason=ok highReason=none lowSkip=18 lowSkipTag=eva-lo") != std::string::npos);
    skipEva.shutdown();
    skipEva.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // Skippable gap followed by nullptr preserves safe-carveout:ramoops (not null-alloc).
    logs.clear();
    scriptedLowQueue = {0xa3400000ULL, 0ULL};
    scriptedLowPos = 0;
    budget = 5;
    expectDirtyReject = true;
    Qtee skipThenNull;
    assert(skipThenNull.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipThenNull.payloadClass() == AddrClass::High64);
    assert(skipThenNull.payloadLowReason() == Reason::SafeCarveout);
    assert(std::string(skipThenNull.payloadLowCarveoutTag()) == "ramoops");
    assert(skipThenNull.payloadLowSkipped() == 1 && std::string(skipThenNull.payloadLowSkipTag()) == "ramoops");
    assert(logs[0].find("lowReason=safe-carveout:ramoops highReason=ok lowSkip=1 lowSkipTag=ramoops") != std::string::npos);
    skipThenNull.shutdown();
    skipThenNull.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // Duplicate skippable PA breaks immediately without looping.
    logs.clear();
    scriptedLowQueue = {0xa3400000ULL, 0xa3400000ULL, 0xa6180000ULL};
    scriptedLowPos = 0;
    budget = 6;
    expectDirtyReject = true;
    Qtee skipDup;
    assert(skipDup.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipDup.payloadClass() == AddrClass::High64);
    assert(skipDup.payloadLowReason() == Reason::SafeCarveout);
    assert(std::string(skipDup.payloadLowCarveoutTag()) == "ramoops");
    assert(skipDup.payloadLowSkipped() == 1 && scriptedLowPos == 2);
    skipDup.shutdown();
    skipDup.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // Skippable gap followed by permanent carveout fails fast and reports the permanent tag.
    outsideSpans = {{0x80000000ULL, 0x100000000ULL}};
    logs.clear();
    scriptedLowQueue = {0xa3400000ULL, 0xa3500000ULL, 0xa6180000ULL};
    scriptedLowPos = 0;
    budget = 6;
    expectDirtyReject = true;
    Qtee skipThenPerm;
    assert(skipThenPerm.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipThenPerm.payloadClass() == AddrClass::High64);
    assert(skipThenPerm.payloadLowReason() == Reason::SafeCarveout);
    assert(std::string(skipThenPerm.payloadLowCarveoutTag()) == "demura");
    assert(skipThenPerm.payloadLowSkipped() == 1 && std::string(skipThenPerm.payloadLowSkipTag()) == "ramoops");
    assert(logs[0].find("lowReason=safe-carveout:demura highReason=ok lowSkip=1 lowSkipTag=ramoops") != std::string::npos);
    skipThenPerm.shutdown();
    skipThenPerm.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);

    // More than kLow32SkipMax skippable hits stops cleanly at the cap and releases every descriptor.
    outsideSpans = savedSpans;
    logs.clear();
    scriptedLowQueue.clear();
    for (uint64_t i = 0; i < Qtee::kLow32SkipMax + 1u; ++i)
        scriptedLowQueue.push_back(0xff300000ULL + i * 0x1000ULL);
    scriptedLowPos = 0;
    budget = Qtee::kLow32SkipMax + 8u;
    expectDirtyReject = true;
    Qtee skipCap;
    assert(skipCap.preallocateTaBuffer(ta));
    expectDirtyReject = false;
    assert(skipCap.payloadClass() == AddrClass::High64);
    assert(skipCap.payloadLowReason() == Reason::SafeCarveout);
    assert(std::string(skipCap.payloadLowCarveoutTag()) == "eva-hi");
    assert(skipCap.payloadLowSkipped() == Qtee::kLow32SkipMax && scriptedLowPos == Qtee::kLow32SkipMax + 1u);
    skipCap.shutdown();
    skipCap.releasePreallocatedTaBuffer();
    assert(released == allocated && completed + 1 == allocated);
    scriptedLowQueue.clear();
    scriptedLowPos = 0;

    // formatReserveReason() bounds, truncation, and non-carveout tag suppression.
    char rbuf[20];
    Qtee::formatReserveReason(Reason::SafeCarveout, "pil-subsys", rbuf, 0);
    Qtee::formatReserveReason(Reason::SafeCarveout, "pil-subsys", nullptr, sizeof(rbuf));
    Qtee::formatReserveReason(Reason::SafeCarveout, "pil-subsys", rbuf, 1);
    assert(rbuf[0] == '\0');
    Qtee::formatReserveReason(Reason::SafeCarveout, "pil-subsys", rbuf, sizeof(rbuf));
    assert(std::string(rbuf) == "safe-carveout:pil-s");
    char rfull[48];
    Qtee::formatReserveReason(Reason::SafeCarveout, "low-gap", rfull, sizeof(rfull));
    assert(std::string(rfull) == "safe-carveout:low-gap");
    Qtee::formatReserveReason(Reason::SafeCarveout, "qdss-gap", rfull, sizeof(rfull));
    assert(std::string(rfull) == "safe-carveout:qdss-gap");
    Qtee::formatReserveReason(Reason::SafeCarveout, "ramoops", rfull, sizeof(rfull));
    assert(std::string(rfull) == "safe-carveout:ramoops");
    Qtee::formatReserveReason(Reason::SafeCarveout, nullptr, rfull, sizeof(rfull));
    assert(std::string(rfull) == "safe-carveout");
    Qtee::formatReserveReason(Reason::SafeCarveout, "", rfull, sizeof(rfull));
    assert(std::string(rfull) == "safe-carveout");
    Qtee::formatReserveReason(Reason::NullAlloc, "ramoops", rfull, sizeof(rfull));
    assert(std::string(rfull) == "null-alloc");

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

void testSendKernel() {
    budget = 4;
    Qtee q;
    assert(q.preallocateTaBuffer(0x20000));
    q.controller_ = 1;
    q.controllerReady_ = true;
    uint8_t buf[0x6cu] = {};
    PianoFpSendResponse resp = {};
    // Reject null buffer, wrong size, and out-of-range localTimeMs.
    assert(q.sendKernel(PianoFpCancel, nullptr, sizeof(buf), 10, resp, nullptr) == kIOReturnBadArgument);
    assert(q.sendKernel(PianoFpCancel, buf, sizeof(buf) - 1u, 10, resp, nullptr) == kIOReturnBadArgument);
    assert(q.sendKernel(PianoFpCancel, buf, sizeof(buf), 86400000ULL, resp, nullptr) == kIOReturnBadArgument);
    q.controllerReady_ = false;
    assert(q.sendKernel(PianoFpCancel, buf, sizeof(buf), 10, resp, nullptr) == kIOReturnNotReady);
    // Valid kernel-buffer call bypasses copyin/copyout and reports refusal cleanly.
    q.controllerReady_ = true;
    scriptRefusal = true;
    refusalCmdStatus = 1045u;
    refusalValue = -7;
    assert(q.sendKernel(PianoFpCancel, buf, sizeof(buf), 10, resp, nullptr) == kIOReturnSuccess);
    assert(resp.commandStatus == 1045u && resp.refusalStatus == -7 && resp.payloadBytes == 0u);
    scriptRefusal = false;
    // Valid success path copies payload back without copyin/copyout and wipes bounce.
    resp = {};
    buf[0x20] = 0x11u;
    scriptSuccess = true;
    assert(q.sendKernel(PianoFpCancel, buf, sizeof(buf), 10, resp, nullptr) == kIOReturnSuccess);
    scriptSuccess = false;
    assert(resp.payloadBytes == sizeof(buf) && !resp.commandStatus && !resp.refusalStatus &&
           buf[0x20] == 0x5au);
    q.shutdown();
    q.releasePreallocatedTaBuffer();
}

} // namespace pianofp

int main() {
    pianofp::testSlots();
    pianofp::testDiagnostics();
    pianofp::testLow32Allocation();
    pianofp::testSendKernel();
    puts("PianoFingerprint QTEE slot recycling: PASS");
}
