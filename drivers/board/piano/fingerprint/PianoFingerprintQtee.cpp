// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprintQtee.cpp
#include "PianoFingerprintQtee.h"
#include "PianoBiometricNative.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>

extern "C" {
extern unsigned long gPhysBase, gPhysSize;
#ifdef KERNEL
boolean_t pmap_valid_page(ppnum_t pn);
bool arm_vm_outside_range(unsigned int index, uint64_t *base, uint64_t *end);
#endif
}

#define SM8750_SCM_LOCK_KERNEL 1
#include <Sm8750ScmLock.h>

namespace pianofp {
namespace {

SM8750_SCM_KERNEL_LOCK(gScmLock, 0x46504944u /* FPID */, "PianoFingerprint");

class ScmLock {
public:
    ScmLock() { sm8750_scm_kernel_take(&gScmLock); }
    ~ScmLock() { sm8750_scm_kernel_give(&gScmLock); }
};

using wire::SmcResult;

uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns / 1000000;
}

SmcResult smcOnce(const wire::SmcArgs &args, uint64_t session = 0) {
    register uint64_t x0 asm("x0") = args.fn, x1 asm("x1") = args.info, x2 asm("x2") = args.a;
    register uint64_t x3 asm("x3") = args.b, x4 asm("x4") = args.c, x5 asm("x5") = args.d;
    register uint64_t x6 asm("x6") = session, x7 asm("x7") = 0;
    asm volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                 :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return {int64_t(x0), x1, x2, x3, x6};
}

// All yielding calls use the shared SCM lock. Resume interrupted calls with
// their original argument registers and returned X6. WAITQ changes the
// active call, so busy after a resume retries that resume.
SmcResult smc(const wire::SmcArgs &request) {
    return wire::call(request, smcOnce, nowMs, [](uint32_t ms) { IOSleep(ms); }, [] {
        // Drain the SM8750 wait-queue context like the native SCM path.
        for (unsigned n = 0; n != 16; ++n) {
            const auto ctx = smcOnce({wire::kWaitContextFn, 0, 0, 0, 0, 0});
            if (ctx.status || !uint32_t(ctx.x3)) break;
        }
    });
}

void sync(const void *data, uint32_t size) {
    uint64_t ctr;
    asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t stride = uintptr_t(4) << ((ctr >> 16) & 15);
    const uintptr_t start = reinterpret_cast<uintptr_t>(data);
    for (uintptr_t p = start & ~(stride - 1); p < start + size; p += stride)
        asm volatile("dc civac, %0" :: "r"(p) : "memory");
    asm volatile("dsb sy" ::: "memory");
}

bool secureObject(uint32_t id) { return id > wire::kRoot && !(id & wire::kPrimordial); }

} // namespace

IOReturn Qtee::configure(const PianoFpStorageConfig &config) {
    constexpr uint32_t required = PianoFpListenerFs | PianoFpListenerGpfs;
    char root[PIANO_FP_PATH_BYTES];
    if (config.reserved || (config.listenerMask & required) != required ||
        (config.listenerMask & ~(required | PianoFpListenerTime)) ||
        !listener::storageRoot(config.root, root)) return kIOReturnBadArgument;
    if (config.listenerMask == requestedListeners_ && !strcmp(root, storageRoot_)) return kIOReturnSuccess;
    if (registration_ || faulted_) return kIOReturnBusy;
    storage_.clear();
    memcpy(storageRoot_, root, sizeof(root));
    requestedListeners_ = config.listenerMask;
    return kIOReturnSuccess;
}

bool Qtee::ready() const {
    return !faulted_ && loader_ && registeredListeners_ == requestedListeners_;
}

PianoFpQteeStatus Qtee::status() const {
    return {lastScm_, lastResult_, available_, registeredListeners_, ready(), callbacks_};
}

void Qtee::probe() {
    lastScm_ = lastResult_ = 0;
    if (faulted_) {
        lastResult_ = -EIO;
        return;
    }
    if (available_) return;
    SmcResult result;
    {
        ScmLock lock;
        constexpr uint32_t fn = wire::kInvokeFn & 0x3fffffffu;
        result = smc({0x42000601, 1, fn, 0, 0, 0});
        if (result.status < 0 && result.status != -12) result = smc({0xc2000601, 1, fn, 0, 0, 0});
    }
    lastScm_ = int32_t(result.status);
    available_ = !result.status && result.type != 0;
    if (!available_) lastResult_ = -ENOTSUP;
}

static_assert(Qtee::kMissingError == listener::kMissing, "missing error mismatch");

bool Qtee::reserve(Region &region, uint32_t size, bool low) {
    const bool trackPayload = &region == &stagedPayload_;
    auto recordReason = [&](ReserveReason reason, const char *tag = nullptr) {
        if (!trackPayload) return;
        if (low) {
            payloadLowReason_ = reason;
            payloadLowCarveoutTag_ = reason == ReserveReason::SafeCarveout ? tag : nullptr;
        } else {
            payloadHighReason_ = reason;
        }
    };
    if (trackPayload && low) {
        payloadLowCarveoutTag_ = nullptr;
        payloadLowSkipTag_ = nullptr;
        payloadLowSkipped_ = 0;
    }
    if (region.inUse()) { recordReason(ReserveReason::InUse); return false; }
    if (!size || size > PIANO_FP_IMAGE_MAX) { recordReason(ReserveReason::BadSize); return false; }
    // Both address classes require descriptor-owned pages validated by checkRegion.
    // Low32 additionally confirms XNU outside-memory adoption on every 4 KiB page.
    // For the live-adopted unreserved/legacy/unconfirmed gaps (low-gap, qdss-gap,
    // ramoops, eva-lo, eva-hi), keep them strictly denied and hold rejected descriptors
    // untouched while retrying so an ascending allocator advances into kLow32Adopted.
    const uint64_t mask = low ? 0xfffff000ULL : 0xfffffffff000ULL;
    const uint32_t maxAttempts = low ? (kLow32SkipMax + 1u) : 1u;
    IOBufferMemoryDescriptor *skipped[kLow32SkipMax] = {};
    uint64_t skippedPa[kLow32SkipMax] = {};
    uint32_t skippedCount = 0;
    const char *firstSkipTag = nullptr;
    ReserveReason failReason = ReserveReason::NullAlloc;
    const char *failTag = nullptr;
    bool reserved = false;

    for (uint32_t attempt = 0; attempt < maxAttempts; ++attempt) {
        auto *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, IOOptionBits(kIODirectionInOut) | kIOMemoryPhysicallyContiguous, size, mask);
        if (!memory) {
            if (!skippedCount) { failReason = ReserveReason::NullAlloc; failTag = nullptr; }
            break;
        }
        if (memory->prepare() != kIOReturnSuccess) {
            memory->release();
            failReason = ReserveReason::PrepareFail;
            failTag = nullptr;
            break;
        }
        IOByteCount extent = 0;
        const auto pa = memory->getPhysicalSegment(0, &extent, kIOMemoryMapperNone);
        auto *va = static_cast<uint8_t *>(memory->getBytesNoCopy());
        const char *carveoutTag = nullptr;
        bool skippable = false;
        ReserveReason reason = ReserveReason::Ok;
        if (!va || extent < size) {
            reason = ReserveReason::BadExtent;
        } else if (pa & 0xfff) {
            reason = ReserveReason::Unaligned;
        } else {
            const auto check = checkRegion(pa, size, gPhysBase, gPhysSize, low, &carveoutTag);
            if (check != RegionCheck::Ok) {
                reason = reasonFromRegionCheck(check);
                if (low && check == RegionCheck::Carveout) {
                    const auto *hit = low32CarveoutHit(pa, size);
                    skippable = hit && hit->skippable;
                }
            } else if (low) {
#ifdef KERNEL
                const bool adopted = isAdoptedOutside(
                    pa, size, arm_vm_outside_range,
                    [](uint64_t page) { return pmap_valid_page(ppnum_t(page >> 12)) != 0; });
#else
                const bool adopted = isAdoptedOutside(pa, size, hostOutsideRange, hostOutsideValid);
#endif
                if (!adopted) reason = ReserveReason::SafeNotAdopted;
            }
        }
        if (reason == ReserveReason::Ok) {
            region.memory = memory;
            region.va = va;
            region.pa = pa;
            region.size = region.capacity = size;
            region.addrClass = addrClassFor(pa, size);
            reserved = true;
            break;
        }
        if (skippable && skippedCount < kLow32SkipMax) {
            bool duplicate = false;
            for (uint32_t i = 0; i < skippedCount; ++i)
                if (skippedPa[i] == pa) { duplicate = true; break; }
            if (!duplicate) {
                skipped[skippedCount] = memory;
                skippedPa[skippedCount] = pa;
                if (!firstSkipTag) firstSkipTag = carveoutTag;
                ++skippedCount;
                failReason = reason;
                failTag = carveoutTag;
                continue;
            }
        }
        memory->complete();
        memory->release();
        failReason = reason;
        failTag = carveoutTag;
        break;
    }

    for (uint32_t i = 0; i < skippedCount; ++i) {
        skipped[i]->complete();
        skipped[i]->release();
    }
    if (trackPayload && low) {
        payloadLowSkipped_ = skippedCount;
        payloadLowSkipTag_ = firstSkipTag;
    }
    if (!reserved) {
        recordReason(failReason, failTag);
        return false;
    }
    recordReason(ReserveReason::Ok);
    if (trackPayload) {
        payloadClass_ = region.addrClass;
        payloadCapacity_ = size;
    }
    return true;
}

void Qtee::recordListenerDiag(bool isFs, uint32_t opcode, int32_t error, const char *pathClass) {
    const char *safePath = pathClass ? pathClass : "none";
    auto update = [&](Diag &d) {
        if (isFs) {
            ++d.fsCalls;
            d.lastFsOp = opcode;
        } else {
            ++d.gpfsCalls;
            d.lastGpfsOp = opcode;
            if (opcode == kGpfsMissingOp && error == kMissingError) ++d.gpfsMissing;
        }
        if (error) {
            d.lastAnyError = uint32_t(error);
            if (error == kMissingError) {
                if (isFs || opcode != kGpfsMissingOp) ++d.pathMissing;
                if (opcode != kGpfsMissingOp || !d.lastMissingClass) d.lastMissingClass = safePath;
            }
            if (isFs || opcode != kGpfsMissingOp) {
                d.lastStorageError = uint32_t(error);
                d.lastErrorClass = safePath;
            }
        }
    };
    update(diag_);
    update(runDiag_);
    if (error && allowDiagLog(diag_.diagLogs, diag_.diagSuppressed)) {
        IOLog("PianoFingerprint: %s op=0x%x err=%d class=%s gpfsMissing=%u storageErr=%u\n",
              isFs ? "FS" : "GPFS", opcode, error, safePath,
              diag_.gpfsMissing, storageError_);
    }
}

void Qtee::recordMapDiag(uint32_t op, int32_t result, MapClass cls, uint32_t pages) {
    auto update = [&](Diag &d) {
        d.lastMapOp = op;
        d.lastMapResult = result;
        d.lastMapClass = cls;
        d.lastMapPages = pages;
    };
    update(diag_);
    update(runDiag_);
    if (result && allowDiagLog(diag_.diagLogs, diag_.diagSuppressed)) {
        IOLog("PianoFingerprint: primordialMap fail op=0x%x res=%d class=%s pages=%u\n",
              op, result, mapClassName(cls), pages);
    }
}

void Qtee::logRefusal(uint32_t command, uint32_t payloadBytes, uint32_t reqOutBytes,
                      uint32_t responseBytes, uint32_t commandStatus, int32_t refusalStatus) {
    diag_.lastRefusalCmd = command;
    diag_.lastRefusalGoodix = commandStatus;
    diag_.lastRefusalStatus = refusalStatus;
    diag_.lastRefusalCb = runDiag_.callbacks;
    diag_.lastRefusalGpfs = runDiag_.gpfsCalls;
    diag_.lastRefusalGpfsMissing = runDiag_.gpfsMissing;
    diag_.lastRefusalGpfsOp = runDiag_.lastGpfsOp;
    diag_.lastRefusalMap = runDiag_.primordialMap;
    diag_.lastRefusalSleep = runDiag_.primordialSleep;
    diag_.lastRefusalRetain = runDiag_.retainCalls;
    diag_.lastRefusalRelease = runDiag_.releaseCalls;
    diag_.lastRefusalTime = runDiag_.timeCalls;
    diag_.lastRefusalUnknown = runDiag_.unknownCalls;
    diag_.lastRefusalMapOp = runDiag_.lastMapOp;
    diag_.lastRefusalMapResult = runDiag_.lastMapResult;
    diag_.lastRefusalMapClass = runDiag_.lastMapClass;
    diag_.lastRefusalMapPages = runDiag_.lastMapPages;
    if (!allowDiagLog(diag_.refusalLogs, diag_.refusalSuppressed)) return;
    IOLog("PianoFingerprint: GoodixCall refusal cmd=%u payload=%u reqOut=%u resp=%u "
          "status=%u refusal=%d cb=%u fs=%u gpfs=%u gpfsMissing=%u lastGpfsOp=0x%x "
          "map=%u mapOp=0x%x mapRes=%d mapClass=%s mapPages=%u "
          "sleep=%u retain=%u release=%u time=%u unknown=%u "
          "storageErr=%u lastErr=%u errClass=%s missingClass=%s payloadClass=%s cap=%u suppressed=%u\n",
          command, payloadBytes, reqOutBytes, responseBytes,
          commandStatus, refusalStatus, runDiag_.callbacks, runDiag_.fsCalls,
          runDiag_.gpfsCalls, runDiag_.gpfsMissing, runDiag_.lastGpfsOp,
          runDiag_.primordialMap, runDiag_.lastMapOp, runDiag_.lastMapResult,
          mapClassName(runDiag_.lastMapClass), runDiag_.lastMapPages,
          runDiag_.primordialSleep, runDiag_.retainCalls,
          runDiag_.releaseCalls, runDiag_.timeCalls, runDiag_.unknownCalls,
          storageError_, runDiag_.lastAnyError,
          runDiag_.lastErrorClass ? runDiag_.lastErrorClass : "none",
          runDiag_.lastMissingClass ? runDiag_.lastMissingClass : "none",
          addrClassName(payloadClass_), payloadCapacity_, diag_.diagSuppressed);
}

bool Qtee::preallocateTaBuffer(uint32_t bytes) {
    payloadLowReason_ = ReserveReason::NotTried;
    payloadHighReason_ = ReserveReason::NotTried;
    payloadLowCarveoutTag_ = nullptr;
    payloadLowSkipTag_ = nullptr;
    payloadLowSkipped_ = 0;
    const bool ok = reserve(stagedTa_, wire::sharedBytes(bytes), false);
    const bool invokeOk = reserve(stagedInvoke_, wire::kInvokeBytes, false);
    const bool gpfsOk = reserve(stagedGpfs_, wire::sharedBytes(wire::kGpfsBytes), false);

    // Prefer the original low slots' address class. GoodixCall sends an
    // object ID, not a PA. Both mappingInfo and bridgeCreate carry 64-bit
    // addresses, so we can also use the same wired RAM as the TA image.
    constexpr auto payload = wire::sharedBytes(wire::goodixSpan(PIANO_FP_PAYLOAD_MAX));
    const bool reserved = reserve(stagedPayload_, payload, true) || reserve(stagedPayload_, payload, false);
    if (!reserved) {
        payloadClass_ = AddrClass::Unallocated;
        payloadCapacity_ = 0;
    }
    char lowReasonBuf[48];
    formatReserveReason(payloadLowReason_, payloadLowCarveoutTag_, lowReasonBuf, sizeof(lowReasonBuf));
    IOLog("PianoFingerprint: prealloc ta=%u invoke=%u gpfs=%u payload=%u payloadClass=%s payloadCap=%u "
          "lowReason=%s highReason=%s lowSkip=%u lowSkipTag=%s\n",
          unsigned(ok), unsigned(invokeOk), unsigned(gpfsOk), unsigned(reserved),
          addrClassName(payloadClass_), payloadCapacity_,
          lowReasonBuf, reserveReasonName(payloadHighReason_),
          payloadLowSkipped_, payloadLowSkipTag_ ? payloadLowSkipTag_ : "none");
    return ok && reserved;
}

bool Qtee::allocate(Region &region, uint32_t bytes, Usage usage) {
    if (region.bridged && !region.pinned) return usage == Usage::Shared && region.stagedKind != StagedKind::Payload;
    if (region.inUse() || !bytes || bytes > PIANO_FP_IMAGE_MAX) return false;
    const uint32_t size = wire::sharedBytes(bytes);
    Region *staged = nullptr;
    StagedKind kind = StagedKind::None;
    if (usage == Usage::Payload) {
        // A retained mapping or failed bridge deletion keeps the slot
        // checked out even after the serialized send returns.
        if (bytes > wire::goodixSpan(PIANO_FP_PAYLOAD_MAX)) {
            lastResult_ = -EINVAL;
            return false;
        }
        staged = &stagedPayload_;
        kind = StagedKind::Payload;
    } else if (usage == Usage::TaImage) {
        staged = &stagedTa_;
        kind = StagedKind::Ta;
    } else if (usage == Usage::Shared && size == wire::kInvokeBytes) {
        staged = &stagedInvoke_;
        kind = StagedKind::Invoke;
    } else if (usage == Usage::Shared && size == wire::sharedBytes(wire::kGpfsBytes)) {
        staged = &stagedGpfs_;
        kind = StagedKind::Gpfs;
    }
    if (staged && staged->capacity >= size) {
        region = *staged;
        *staged = {};
        region.size = size;
        region.stagedKind = kind;
    } else if (usage == Usage::Payload || !reserve(region, size, false)) {
        lastResult_ = -ENOMEM;
        return false;
    }

    memset(region.va, 0, size);
    sync(region.va, size);
    SmcResult result;
    {
        ScmLock lock;
        result = smc(wire::bridgeCreate(region.pa, size));
    }
    lastScm_ = int32_t(result.status);
    lastResult_ = result.status ? 0 : int32_t(result.type);
    if (!result.status && !result.type) {
        region.bridge = result.result;
        region.bridged = true;
        return true;
    }
    if (result.status > 0) {
        region.pinned = true;
        faulted_ = true;
    } else {
        destroy(region);
    }
    return false;
}

void Qtee::destroy(Region &region) {
    if (!region.inUse() || region.mapRefs || region.objectRefs) return;
    // A pinned payload with a known bridge can retry a rejected delete.
    // Never retry an uncertain transaction or a failed listener withdrawal.
    if (region.bridged && faulted_) return;
    if (region.pinned && (!region.bridged || region.stagedKind != StagedKind::Payload)) return;
    if (region.bridged) {
        SmcResult result;
        {
            ScmLock lock;
            result = smc(wire::bridgeDelete(region.bridge));
        }
        if (result.status || result.type) {
            region.pinned = true;
            if (result.status > 0) faulted_ = true;
            IOLog("PianoFingerprint: bridge delete failed (%lld/%llu); shared pages retained\n",
                  static_cast<long long>(result.status), static_cast<unsigned long long>(result.type));
            return;
        }
    }
    wire::wipe(region.va, region.capacity);
    sync(region.va, region.capacity);
    // Only checked-out regions carry a slot identity. Idle slots therefore
    // release normally when stop() drains them after shutdown().
    Region *slot = nullptr;
    switch (region.stagedKind) {
        case StagedKind::Ta: slot = &stagedTa_; break;
        case StagedKind::Invoke: slot = &stagedInvoke_; break;
        case StagedKind::Gpfs: slot = &stagedGpfs_; break;
        case StagedKind::Payload: slot = &stagedPayload_; break;
        case StagedKind::None: break;
    }
    if (slot && !slot->inUse()) {
        slot->memory = region.memory;
        slot->va = region.va;
        slot->pa = region.pa;
        slot->size = slot->capacity = region.capacity;
        slot->addrClass = region.addrClass;
    } else {
        region.memory->complete();
        region.memory->release();
        if (&region == &stagedPayload_) {
            payloadClass_ = AddrClass::Unallocated;
            payloadCapacity_ = 0;
        }
    }
    region = {};
}

Qtee::Region *Qtee::makeObject(uint32_t size, Usage usage) {
    reap();
    if (!faulted_) {
        for (auto &region : regions_) {
            if (region.inUse()) continue;
            if (!allocate(region, size, usage)) return nullptr;
            uint32_t id;
            do { id = 0x81000000u | (++objectSerial_ & 0xffffffu); } while (findObject(id, false));
            region.object = id;
            return &region;
        }
    }
    lastResult_ = faulted_ ? -EIO : -ENOSPC;
    return nullptr;
}

Qtee::Region *Qtee::findObject(uint32_t id, bool mapping) {
    if (!id) return nullptr;
    for (auto &region : regions_)
        if (region.inUse() && (mapping ? region.mapping : region.object) == id) return &region;
    return nullptr;
}

void Qtee::releaseLocal(uint32_t id) {
    if (auto *r = findObject(id, true)) {
        if (r->mapRefs && --r->mapRefs == 0) r->mapping = 0;
    } else if (auto *region = findObject(id, false)) {
        if (region->objectRefs) --region->objectRefs;
    }
}

void Qtee::releaseRemote(uint32_t id) {
    if (secureObject(id) && !faulted_) run({id, wire::kRelease, {0, 0, 0, 0}});
}

void Qtee::reap() {
    if (faulted_) return;
    for (auto &r : regions_) if (r.retired) destroy(r);
}

bool Qtee::handleListener(Listener &listener) {
    auto &r = *listener.region;
    sync(r.va, r.size);
    bool ok;
    listener::Event ev = {};
    if (listener.id == wire::kFsId) {
        ok = listener::dispatchFs(r.va, r.size, storage_, fsError_, &ev);
        if (ok) {
            if (ev.error) storageError_ = fsError_;
            recordListenerDiag(true, ev.opcode, ev.error, ev.pathClass);
        }
    } else if (listener.id == wire::kGpfsId) {
        ok = listener::dispatchGpfs(r.va, r.size, storage_, gpfsError_, &ev);
        if (ok) {
            if (ev.error && ev.opcode != kGpfsMissingOp) storageError_ = gpfsError_;
            recordListenerDiag(false, ev.opcode, ev.error, ev.pathClass);
        }
    } else {
        clock_sec_t seconds = 0;
        clock_nsec_t nanos = 0;
        clock_get_calendar_nanotime(&seconds, &nanos);
        ok = listener::dispatchTime(r.va, r.size, seconds, nanos);
        ++diag_.timeCalls;
        ++runDiag_.timeCalls;
    }
    sync(r.va, r.size);
    return ok;
}

int32_t Qtee::dispatch(const wire::Message &m) {
    const uint32_t op = m.op & 0xffff;
    const uint32_t counts = m.counts.word();
    if (op == wire::kRelease || op == wire::kRetain) {
        if (counts) return wire::kInvalid;
        if (op == wire::kRelease) {
            ++diag_.releaseCalls; ++runDiag_.releaseCalls;
            releaseLocal(m.object);
        } else {
            ++diag_.retainCalls; ++runDiag_.retainCalls;
            auto *r = findObject(m.object, true);
            if (r && r->mapRefs != UINT32_MAX) {
                ++r->mapRefs;
            } else if ((r = findObject(m.object, false)) && r->objectRefs != UINT32_MAX) {
                ++r->objectRefs;
            } else if (m.object != wire::kPrimordial) {
                for (const auto &listener : listeners_)
                    if (m.object == listener.callback && listener.region) return 0;
                ++diag_.unknownCalls; ++runDiag_.unknownCalls;
                if (allowDiagLog(diag_.diagLogs, diag_.diagSuppressed))
                    IOLog("PianoFingerprint: unknown retain op=0x%x counts=0x%x unknown=%u\n",
                          op, counts, diag_.unknownCalls);
                return wire::kUnavailable;
            }
        }
        return 0;
    }

    if (m.object == wire::kPrimordial) {
        if (op == 1 && counts == 0) return 0;
        if (op == 2 && counts == 1 && m.size(0) >= 4) {
            const uint32_t ms = wire::get32(m.buffer(0));
            ++diag_.primordialSleep; ++runDiag_.primordialSleep;
            // PR 18 e28f14af caps a single primordial sleep callback at 1 s.
            if (ms) IOSleep(ms > 1000 ? 1000 : ms);
            return 0;
        }
        if (op != 0) {
            ++diag_.unknownCalls; ++runDiag_.unknownCalls;
            if (allowDiagLog(diag_.diagLogs, diag_.diagSuppressed))
                IOLog("PianoFingerprint: unknown primordial op=0x%x counts=0x%x unknown=%u\n",
                      op, counts, diag_.unknownCalls);
            return wire::kInvalid;
        }
        ++diag_.primordialMap; ++runDiag_.primordialMap;
        if (counts != 0x1110 || m.size(0) < 20) {
            recordMapDiag(op, wire::kInvalid, MapClass::BadArg, 0);
            return wire::kInvalid;
        }
        auto *r = findObject(m.inObject(0), false);
        if (!r) {
            recordMapDiag(op, wire::kInvalid, MapClass::NotFound, 0);
            return wire::kInvalid;
        }
        const uint32_t pages = r->size ? ((r->size - 1u) >> 12) + 1u : 0u;
        if (!r->size || r->pa > UINT64_MAX - r->size) {
            recordMapDiag(op, wire::kInvalid, MapClass::BadArg, pages);
            return wire::kInvalid;
        }
        if (r->pinned) {
            recordMapDiag(op, wire::kInvalid, MapClass::Pinned, pages);
            return wire::kInvalid;
        }
        if (r->retired && !r->objectRefs && !r->mapRefs) {
            recordMapDiag(op, wire::kInvalid, MapClass::Retired, pages);
            return wire::kInvalid;
        }
        if (r->mapRefs == UINT32_MAX) {
            recordMapDiag(op, wire::kInvalid, MapClass::RefOverflow, pages);
            return wire::kInvalid;
        }
        if (r->pa < 0x80000000ULL) {
            recordMapDiag(op, wire::kInvalid, MapClass::MmioDenied, pages);
            return wire::kInvalid;
        }
        if (!r->mapping) {
            uint32_t id;
            bool collides;
            do {
                id = 0x80000000u | (0x1000u + (++mapSerial_ & 0xfffffu));
                collides = findObject(id, true) != nullptr;
                for (const auto &listener : listeners_)
                    if (listener.callback == id) collides = true;
            } while (collides);
            r->mapping = id;
        }
        ++r->mapRefs;
        wire::mappingInfo(m.buffer(0), r->pa, r->size);
        m.setSize(0, 20);
        m.setOutObject(0, r->mapping);
        const AddrClass ac = r->addrClass != AddrClass::Unallocated ? r->addrClass : addrClassFor(r->pa, r->size);
        const MapClass mc = ac == AddrClass::Low32 ? MapClass::Low32 :
                            (ac == AddrClass::High64 ? MapClass::High64 : MapClass::BadArg);
        recordMapDiag(op, 0, mc, pages);
        return 0;
    }

    for (auto &listener : listeners_) {
        if (listener.callback != m.object || !listener.region) continue;
        if (op == 1) return 0;
        if (op == 0 && wire::listenerReply(m) && handleListener(listener)) return 0;
        return wire::kInvalid;
    }
    ++diag_.unknownCalls; ++runDiag_.unknownCalls;
    if (allowDiagLog(diag_.diagLogs, diag_.diagSuppressed))
        IOLog("PianoFingerprint: unknown callback op=0x%x counts=0x%x unknown=%u\n",
              op, counts, diag_.unknownCalls);
    return wire::kUnavailable;
}

bool Qtee::run(const wire::Call &call) {
    lastScm_ = lastResult_ = 0;
    if (!in_.bridged || !out_.bridged || faulted_) {
        lastResult_ = -EIO;
        return false;
    }
    const uint32_t used = wire::pack(in_.va, in_.size, call);
    if (!used) {
        lastResult_ = -EINVAL;
        return false;
    }

    runDiag_ = {};
    bool malformed = false, finished = false, pending = false;
    {
        ScmLock lock;
        memset(out_.va, 0, out_.size);
        sync(in_.va, used);
        sync(out_.va, out_.size);
        auto result = smc(wire::invoke(in_.pa, out_.pa));
        const uint64_t start = nowMs();
        uint8_t lastCallbackHeader[16] = {};
        for (unsigned n = 0;; ++n) {
            sync(out_.va, out_.size);
            lastScm_ = int32_t(result.status);
            if (result.status) break;
            if (result.type != wire::kCallbackPending) {
                lastResult_ = int32_t(result.result);
                // Secure world may leave the callback response in place on
                // return. Consume new release records even on a TA error.
                if (!pending || memcmp(out_.va, lastCallbackHeader, sizeof(lastCallbackHeader)))
                    malformed |= !wire::asyncReleases(out_.va, out_.size, 0, [&](uint32_t id) { releaseLocal(id); });
                pending = false;
                finished = true;
                break;
            }
            pending = true;
            if (n >= 512 || nowMs() - start > 15000) break;
            ++callbacks_; ++diag_.callbacks; ++runDiag_.callbacks;
            wire::Message message;
            const bool parsed = wire::parse(out_.va, out_.size, true, message);
            malformed |= !parsed;
            int32_t answer = wire::kInvalid;
            if (parsed) {
                malformed |= !wire::asyncReleases(out_.va, out_.size, message.end, [&](uint32_t id) { releaseLocal(id); });
                if (!malformed) answer = dispatch(message);
                memset(out_.va + message.end, 0, out_.size - message.end);
            }
            wire::put32(out_.va, uint32_t(answer));
            memcpy(lastCallbackHeader, out_.va, sizeof(lastCallbackHeader));
            sync(out_.va, out_.size);
            result = smc(wire::response(out_.pa));
        }
        if (finished && !lastResult_ && !malformed) {
            sync(in_.va, used);
            malformed = !wire::unpack(in_.va, used, call);
        }
    }
    available_ |= finished;
    // A pending or malformed transaction leaves secure references uncertain;
    // stop using the session and retain its wired pages.
    if (pending || malformed || (!finished && lastScm_ != -12 && lastScm_ != -1)) {
        faulted_ = true;
        if (!lastScm_) lastResult_ = malformed ? -EPROTO : -ETIMEDOUT;
    }
    reap();
    return finished && !lastScm_ && !lastResult_ && !faulted_;
}

bool Qtee::registerListener(Listener &listener) {
    if (listener.registered) return true;
    if (!listener.region) listener.region = makeObject(listener.size);
    if (!listener.region) return false;
    const uint32_t objects[] = {listener.callback, listener.region->object};
    wire::Buffer buf;
    listener.registered = run(wire::registerListener(registration_, listener.id, buf, objects));
    if (listener.registered) registeredListeners_ |= listener.flag;
    return listener.registered;
}

void Qtee::init() {
    lastScm_ = lastResult_ = 0;
    if (ready()) return;
    if (faulted_) {
        lastResult_ = -EIO;
        return;
    }
    fsError_ = gpfsError_ = 0;
    storageError_ = uint32_t(storage_.bind(storageRoot_));
    if (storageError_) {
        lastResult_ = -int32_t(storageError_);
        return;
    }
    if (!allocate(in_, wire::kInvokeBytes) || !allocate(out_, wire::kCallbackBytes)) return;

    wire::Buffer buf;
    uint32_t object = 0;
    if (!env_) {
        if (!run(wire::registerLegacy(buf, object))) return;
        if (!secureObject(object)) { lastResult_ = -EPROTO; return; }
        env_ = object;
    }
    if (!loader_) {
        if (!run(wire::open(env_, wire::kLoaderUid, buf, object))) return;
        if (!secureObject(object)) { lastResult_ = -EPROTO; return; }
        loader_ = object;
    }
    if (!registration_) {
        if (!run(wire::open(env_, wire::kListenerUid, buf, object))) return;
        if (!secureObject(object)) { lastResult_ = -EPROTO; return; }
        registration_ = object;
    }
    for (auto &listener : listeners_) {
        if ((requestedListeners_ & listener.flag) && !registerListener(listener)) return;
    }
}

IOReturn Qtee::loadFromBuffer(const uint8_t *kernelImage, uint64_t userImageAddr,
                              uint32_t imageBytes, PianoFpLoadResponse &out) {
    if (!ready()) return kIOReturnNotReady;
    const bool hasKernel = kernelImage != nullptr;
    const bool hasUser = userImageAddr != 0;
    if ((hasKernel && hasUser) || imageBytes > PIANO_FP_IMAGE_MAX ||
        (imageBytes && (imageBytes < 64 || (!hasKernel && !hasUser))) ||
        (!imageBytes && (hasKernel || hasUser))) {
        return kIOReturnBadArgument;
    }

    wire::Buffer buf;
    uint32_t object = 0;
    IOReturn ret = kIOReturnSuccess;
    if (!controller()) {
        if (controller_) {
            const uint32_t stale = controller_;
            controller_ = 0;
            releaseRemote(stale);
            if (!faulted_) lastScm_ = lastResult_ = 0;
        }
        bool ok = !faulted_ && run(wire::ta(loader_, buf, nullptr, object));
        if (!ok && !lastScm_ && !faulted_ && (lastResult_ == 0x17 || lastResult_ == 2) && imageBytes) {
            auto *region = makeObject(imageBytes, Usage::TaImage);
            if (region) {
                if (hasKernel) {
                    memcpy(region->va, kernelImage, imageBytes);
                } else if (copyin(userImageAddr, region->va, imageBytes)) {
                    ret = kIOReturnVMError;
                }
                if (ret == kIOReturnSuccess) {
                    if (!wire::validTaImage(region->va, imageBytes)) {
                        ret = kIOReturnBadArgument;
                    } else {
                        sync(region->va, region->size);
                        ok = run(wire::ta(loader_, buf, &region->object, object));
                        out.newlyLoaded = ok && secureObject(object);
                    }
                }
                region->retired = true;
                reap();
            }
        }
        if (ok && secureObject(object)) {
            if (!faulted_) lastScm_ = lastResult_ = 0;
            controller_ = object;
            controllerReady_ = true;
        } else if (ok) {
            lastResult_ = -EPROTO;
        }
    } else {
        lastScm_ = lastResult_ = 0;
    }
    out.controller = controller();
    out.qtee = status();
    return ret;
}

IOReturn Qtee::load(const PianoFpLoadRequest &req, PianoFpLoadResponse &out) {
    if (req.imageAddress > UINT64_MAX - req.imageBytes || req.reserved) return kIOReturnBadArgument;
    return loadFromBuffer(nullptr, req.imageAddress, req.imageBytes, out);
}

IOReturn Qtee::loadKernel(const uint8_t *image, uint32_t bytes, PianoFpLoadResponse &out) {
    return loadFromBuffer(image, 0, bytes, out);
}

IOReturn Qtee::sendBounce(uint32_t command, uint8_t *bounce, uint32_t payloadBytes,
                          uint64_t localTimeMs, PianoFpSendResponse &out, Bio *bio,
                          bool &copyBack) {
    copyBack = false;
    IOReturn ret = kIOReturnSuccess;
    if (!wire::validGoodixPayload(command, bounce, payloadBytes)) {
        ret = kIOReturnBadArgument;
    } else if (bio && !bio->prepare(command, bounce, storageRoot_, Bio::aks)) {
        ret = kIOReturnNotPermitted;
    } else if (auto *region = makeObject(wire::goodixSpan(payloadBytes), Usage::Payload)) {
        memcpy(region->va, bounce, payloadBytes);
        wire::GoodixCall call(sequence_++, localTimeMs, command, payloadBytes, region->object);
        sync(region->va, region->size);
        if (run(call.send(controller_))) {
            if (call.lengths[1] != wire::kGoodixResponseBytes) {
                lastResult_ = -EPROTO;
            } else {
                out.responseBytes = call.lengths[1];
                out.commandStatus = wire::get32(call.response);
                out.refusalStatus = int32_t(wire::get32(call.response + 4));
                memcpy(out.remaining, call.response + 8, sizeof(out.remaining));
                if (out.refusalStatus) {
                    logRefusal(command, payloadBytes, call.lengths[0], out.responseBytes,
                               out.commandStatus, out.refusalStatus);
                } else {
                    sync(region->va, region->size);
                    memcpy(bounce, region->va, payloadBytes);
                    // Match GF_STALE before advancing capture or committing a save.
                    if (bio && bounce[0]) bio->clear();
                    else if (bio && command == PianoFpServiceIrq)
                        bio->irq(bounce, nowMs(), out.commandStatus);
                    copyBack = true;
                }
            }
        }
        region->retired = true;
        reap();
    }
    return ret;
}

IOReturn Qtee::sendKernel(uint32_t command, uint8_t *payload, uint32_t payloadBytes,
                          uint64_t localTimeMs, PianoFpSendResponse &out, Bio *bio) {
    if (!controller()) return kIOReturnNotReady;
    if (!payload || localTimeMs >= 86400000 ||
        !payloadBytes || payloadBytes != wire::goodixPayloadSize(command)) return kIOReturnBadArgument;

    lastScm_ = lastResult_ = 0;
    auto *bounce = static_cast<uint8_t *>(IOMallocData(payloadBytes));
    if (!bounce) {
        lastResult_ = -ENOMEM;
        out.qtee = status();
        return kIOReturnNoMemory;
    }
    memcpy(bounce, payload, payloadBytes);
    bool copyBack = false;
    const IOReturn ret = sendBounce(command, bounce, payloadBytes, localTimeMs, out, bio, copyBack);
    if (ret == kIOReturnSuccess && copyBack) {
        memcpy(payload, bounce, payloadBytes);
        out.payloadBytes = payloadBytes;
        if (bio && !bounce[0] && command == PianoFpDbSave && !out.commandStatus)
            out.bindingStatus = PianoFpBindingUnbound;
    }
    wire::wipe(bounce, payloadBytes);
    IOFreeData(bounce, payloadBytes);
    out.qtee = status();
    return ret;
}

IOReturn Qtee::send(const PianoFpSendRequestData &req, PianoFpSendResponse &out, Bio *bio) {
    if (!controller()) return kIOReturnNotReady;
    if (req.payloadInAddress > UINT64_MAX - req.payloadBytes || req.payloadOutAddress > UINT64_MAX - req.payloadBytes ||
        !req.payloadInAddress || !req.payloadOutAddress || req.localTimeMs >= 86400000 ||
        !req.payloadBytes || req.payloadBytes != wire::goodixPayloadSize(req.command)) return kIOReturnBadArgument;

    lastScm_ = lastResult_ = 0;
    auto *bounce = static_cast<uint8_t *>(IOMallocData(req.payloadBytes));
    if (!bounce) {
        lastResult_ = -ENOMEM;
        out.qtee = status();
        return kIOReturnNoMemory;
    }
    IOReturn ret = kIOReturnSuccess;
    bool copyBack = false;
    if (copyin(req.payloadInAddress, bounce, req.payloadBytes)) {
        ret = kIOReturnVMError;
    } else {
        ret = sendBounce(req.command, bounce, req.payloadBytes, req.localTimeMs, out, bio, copyBack);
        if (ret == kIOReturnSuccess && copyBack) {
            if (copyout(bounce, req.payloadOutAddress, req.payloadBytes)) ret = kIOReturnVMError;
            else {
                out.payloadBytes = req.payloadBytes;
                if (bio && !bounce[0] && req.command == PianoFpDbSave && !out.commandStatus)
                    out.bindingStatus = PianoFpBindingUnbound;
            }
        }
    }
    wire::wipe(bounce, req.payloadBytes);
    IOFreeData(bounce, req.payloadBytes);
    out.qtee = status();
    return ret;
}

IOReturn Qtee::loadNativeAssets(uint64_t localTimeMs, uint32_t &chipOut) {
    chipOut = 0;
    if (!ready()) return kIOReturnNotReady;
    auto *assets = static_cast<Storage *>(IOMallocData(sizeof(Storage)));
    if (!assets) return kIOReturnNoMemory;
    memset(assets, 0, sizeof(Storage));
    IOReturn rc = kIOReturnSuccess;
    uint8_t *taBuf = nullptr;
    uint8_t *aspBuf = nullptr;
    uint8_t *palmBuf = nullptr;
    uint8_t *pktBuf = nullptr;
    uint32_t taLen = 0, aspLen = 0, palmLen = 0;
    bool synthesized = false;
    uint32_t modelTotal = 0;

    if (assets->bindAssets("/private/var/piano/fingerprint") != 0) {
        rc = kIOReturnNotFound;
        goto done;
    }
    // Try lookup first; load gfpia.mdt only when AppLoader reports missing TA.
    {
        PianoFpLoadResponse loadResp = {};
        rc = loadKernel(nullptr, 0, loadResp);
        if (!loadResp.controller && !loadResp.qtee.scmStatus && !faulted_ &&
            (loadResp.qtee.qteeResult == 0x17 || loadResp.qtee.qteeResult == 2)) {
            listener::Path path = {};
            strlcpy(path.bytes, "firmware/gfpia.mdt", sizeof(path.bytes));
            int err = assets->assetSize(path, PIANO_FP_IMAGE_MAX, taLen);
            if (err == kMissingError) {
                strlcpy(path.bytes, "gfpia.mdt", sizeof(path.bytes));
                err = assets->assetSize(path, PIANO_FP_IMAGE_MAX, taLen);
            }
            if (err != 0 || taLen < 64) { rc = kIOReturnNotFound; goto done; }
            taBuf = static_cast<uint8_t *>(IOMallocData(taLen));
            if (!taBuf) { rc = kIOReturnNoMemory; goto done; }
            uint32_t readBytes = 0;
            err = assets->readAsset(path, taBuf, taLen, readBytes);
            if (err != 0 || readBytes != taLen) { rc = kIOReturnNotFound; goto done; }
            loadResp = {};
            rc = loadKernel(taBuf, taLen, loadResp);
            wire::wipe(taBuf, taLen);
            IOFreeData(taBuf, taLen);
            taBuf = nullptr;
            taLen = 0;
        }
        if (rc != kIOReturnSuccess || !loadResp.controller) {
            if (rc == kIOReturnSuccess) rc = kIOReturnNotReady;
            goto done;
        }
    }

    pktBuf = static_cast<uint8_t *>(IOMallocData(PIANO_FP_PAYLOAD_MAX));
    if (!pktBuf) { rc = kIOReturnNoMemory; goto done; }
    for (size_t i = 0; i < native::kInitSpecCount; ++i) {
        const auto &spec = native::kInitSpecs[i];
        uint32_t pktLen = 0;
        if (!synthesized) {
            listener::Path path = {};
            strlcpy(path.bytes, spec.path, sizeof(path.bytes));
            const int err = assets->readAsset(path, pktBuf, spec.size, pktLen);
            if (i == 0 && err == kMissingError) {
                aspBuf = static_cast<uint8_t *>(IOMallocData(native::kRawModelMax));
                palmBuf = static_cast<uint8_t *>(IOMallocData(native::kRawModelMax));
                if (!aspBuf || !palmBuf) { rc = kIOReturnNoMemory; goto done; }
                // Verify no partial legacy payload files exist before synthesizing.
                for (size_t j = 1; j < native::kInitSpecCount; ++j) {
                    listener::Path check = {};
                    strlcpy(check.bytes, native::kInitSpecs[j].path, sizeof(check.bytes));
                    uint32_t dummy = 0;
                    if (assets->readAsset(check, pktBuf, native::kInitSpecs[j].size, dummy) != kMissingError) {
                        rc = kIOReturnBadArgument;
                        goto done;
                    }
                }
                listener::Path aspPath = {}, palmPath = {};
                strlcpy(aspPath.bytes, "cap-s-2.bin", sizeof(aspPath.bytes));
                strlcpy(palmPath.bytes, "mistouch.bin", sizeof(palmPath.bytes));
                if (assets->readAsset(aspPath, aspBuf, native::kRawModelMax, aspLen) != 0 ||
                    assets->readAsset(palmPath, palmBuf, native::kRawModelMax, palmLen) != 0) {
                    rc = kIOReturnNotFound;
                    goto done;
                }
                if (!native::validRawModel(aspLen, false) || !native::validRawModel(palmLen, true)) {
                    rc = kIOReturnBadArgument;
                    goto done;
                }
                synthesized = true;
            } else if (err != 0) {
                rc = kIOReturnNotFound;
                goto done;
            }
        }
        if (synthesized) {
            pktLen = spec.size;
            native::synthesizeInitPayload(i, aspBuf, aspLen, palmBuf, palmLen, pktBuf, PIANO_FP_PAYLOAD_MAX);
        }
        const uint32_t rawSize = synthesized ? (i >= 5u ? palmLen : aspLen) : 0u;
        if (!native::validateInitPayload(i, pktBuf, pktLen, modelTotal, rawSize)) {
            rc = kIOReturnBadArgument;
            goto done;
        }
        PianoFpSendResponse resp = {};
        rc = sendKernel(spec.command, pktBuf, pktLen, localTimeMs, resp, nullptr);
        if (rc != kIOReturnSuccess || resp.qtee.scmStatus || resp.qtee.qteeResult ||
            resp.refusalStatus || resp.commandStatus || pktBuf[0]) {
            if (rc == kIOReturnSuccess) rc = kIOReturnIOError;
            goto done;
        }
        if (spec.command == PianoFpDetect) {
            chipOut = pktBuf[0x70u];
            if (chipOut != 0x31u) { rc = kIOReturnUnsupported; goto done; }
        }
        wire::wipe(pktBuf, spec.size);
    }

done:
    if (taBuf) { wire::wipe(taBuf, taLen); IOFreeData(taBuf, taLen); }
    if (aspBuf) { wire::wipe(aspBuf, native::kRawModelMax); IOFreeData(aspBuf, native::kRawModelMax); }
    if (palmBuf) { wire::wipe(palmBuf, native::kRawModelMax); IOFreeData(palmBuf, native::kRawModelMax); }
    if (pktBuf) { wire::wipe(pktBuf, PIANO_FP_PAYLOAD_MAX); IOFreeData(pktBuf, PIANO_FP_PAYLOAD_MAX); }
    assets->clear();
    wire::wipe(assets, sizeof(Storage));
    IOFreeData(assets, sizeof(Storage));
    return rc;
}

void Qtee::unload() {
    if (faulted_) return;
    lastScm_ = lastResult_ = 0;
    controllerReady_ = false;
    const uint32_t old = controller_;
    controller_ = 0;
    releaseRemote(old);
}

void Qtee::shutdown() {
    unload();
    // Only withdraw services this instance successfully registered. Keep
    // allocations pinned if withdrawal or mapping release cannot be confirmed.
    for (auto &listener : listeners_) {
        if (!listener.region || !listener.registered || faulted_) continue;
        SmcResult result;
        {
            ScmLock lock;
            result = smc({0x72000202, 1, listener.id, 0, 0, 0});
        }
        if (!result.status && !result.type) listener.registered = false;
        else listener.region->pinned = true;
    }
    releaseRemote(registration_);
    releaseRemote(loader_);
    releaseRemote(env_);
    storage_.clear();
    if (!faulted_) {
        for (auto &r : regions_) destroy(r);
        destroy(out_);
        destroy(in_);
    }
}

void Qtee::releasePreallocatedTaBuffer() {
    // One last attempt after shutdown. Without confirmed withdrawal the
    // descriptor must stay wired until reboot, even when the driver goes away.
    for (auto &r : regions_)
        if (r.stagedKind == StagedKind::Payload && r.pinned) destroy(r);
    destroy(stagedTa_);
    destroy(stagedInvoke_);
    destroy(stagedGpfs_);
    destroy(stagedPayload_);
}

} // namespace pianofp
