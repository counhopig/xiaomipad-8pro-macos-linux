// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprintQtee.h
#pragma once

#include <IOKit/IOBufferMemoryDescriptor.h>
#include "PianoFingerprintMemory.h"
#include "PianoFingerprintBio.h"
#include "PianoFingerprintStorage.h"

namespace pianofp {

class Qtee {
public:
    enum class AddrClass : uint8_t { Unallocated, Low32, High64 };
    enum class MapClass : uint8_t {
        None, Low32, High64, MmioDenied, BadArg, NotFound, Pinned, Retired, RefOverflow
    };
    enum class ReserveReason : uint8_t {
        NotTried, Ok, InUse, BadSize, NullAlloc, PrepareFail, BadExtent, Unaligned,
        SafeInvalid, SafeCarveout, SafeAboveLow32, SafeInXnu, SafeOutsideXnu,
        SafeNotAllowed, SafeNotAdopted
    };
    struct Diag {
        uint32_t callbacks, fsCalls, gpfsCalls, gpfsMissing, pathMissing;
        uint32_t lastFsOp, lastGpfsOp, lastStorageError, lastAnyError;
        uint32_t timeCalls, primordialMap, primordialSleep, releaseCalls, retainCalls, unknownCalls;
        uint32_t lastMapOp, lastMapPages;
        int32_t lastMapResult;
        MapClass lastMapClass;
        uint32_t diagLogs, diagSuppressed, refusalLogs, refusalSuppressed;
        uint32_t lastRefusalCmd, lastRefusalGoodix, lastRefusalCb, lastRefusalGpfs;
        uint32_t lastRefusalGpfsMissing, lastRefusalGpfsOp;
        uint32_t lastRefusalMap, lastRefusalSleep, lastRefusalRetain;
        uint32_t lastRefusalRelease, lastRefusalTime, lastRefusalUnknown;
        uint32_t lastRefusalMapOp, lastRefusalMapPages;
        int32_t lastRefusalMapResult;
        MapClass lastRefusalMapClass;
        int32_t lastRefusalStatus;
        const char *lastErrorClass, *lastMissingClass;
    };
    static constexpr uint32_t kDiagLogLimit = 16u, kGpfsMissingOp = 0xcu, kLow32SkipMax = 32u;
    static constexpr int32_t kMissingError = 2;
    static constexpr AddrClass addrClassFor(uint64_t pa, uint32_t size) {
        if (!pa || !size) return AddrClass::Unallocated;
        return (pa <= UINT32_MAX && uint64_t(size) <= (UINT64_C(1) << 32) - pa)
            ? AddrClass::Low32 : AddrClass::High64;
    }
    static const char *addrClassName(AddrClass c) {
        return c == AddrClass::Low32 ? "low32" : c == AddrClass::High64 ? "high64" : "none";
    }
    static const char *mapClassName(MapClass c) {
        switch (c) {
            case MapClass::Low32: return "low32";
            case MapClass::High64: return "high64";
            case MapClass::MmioDenied: return "mmio-denied";
            case MapClass::BadArg: return "bad-arg";
            case MapClass::NotFound: return "not-found";
            case MapClass::Pinned: return "pinned";
            case MapClass::Retired: return "retired";
            case MapClass::RefOverflow: return "ref-overflow";
            default: return "none";
        }
    }
    static const char *reserveReasonName(ReserveReason r) {
        switch (r) {
            case ReserveReason::Ok: return "ok";
            case ReserveReason::InUse: return "in-use";
            case ReserveReason::BadSize: return "bad-size";
            case ReserveReason::NullAlloc: return "null-alloc";
            case ReserveReason::PrepareFail: return "prepare-fail";
            case ReserveReason::BadExtent: return "bad-extent";
            case ReserveReason::Unaligned: return "unaligned";
            case ReserveReason::SafeInvalid: return "safe-invalid";
            case ReserveReason::SafeCarveout: return "safe-carveout";
            case ReserveReason::SafeAboveLow32: return "safe-above-low32";
            case ReserveReason::SafeInXnu: return "safe-in-xnu";
            case ReserveReason::SafeOutsideXnu: return "safe-outside-xnu";
            case ReserveReason::SafeNotAllowed: return "safe-not-allowed";
            case ReserveReason::SafeNotAdopted: return "safe-not-adopted";
            default: return "none";
        }
    }
    static void formatReserveReason(ReserveReason r, const char *tag, char *out, size_t cap) {
        if (!out || !cap) return;
        size_t pos = 0;
        const char *base = reserveReasonName(r);
        while (base[pos] && pos + 1 < cap) { out[pos] = base[pos]; ++pos; }
        if (r == ReserveReason::SafeCarveout && tag && tag[0] && pos + 1 < cap) {
            out[pos++] = ':';
            for (size_t i = 0; tag[i] && pos + 1 < cap; ++i) out[pos++] = tag[i];
        }
        out[pos] = '\0';
    }
    static constexpr ReserveReason reasonFromRegionCheck(RegionCheck c) {
        switch (c) {
            case RegionCheck::Ok: return ReserveReason::Ok;
            case RegionCheck::Invalid: return ReserveReason::SafeInvalid;
            case RegionCheck::Carveout: return ReserveReason::SafeCarveout;
            case RegionCheck::AboveLow32: return ReserveReason::SafeAboveLow32;
            case RegionCheck::InsideXnuWindow: return ReserveReason::SafeInXnu;
            case RegionCheck::OutsideXnuWindow: return ReserveReason::SafeOutsideXnu;
            case RegionCheck::NotAllowed: return ReserveReason::SafeNotAllowed;
            case RegionCheck::NotAdopted: return ReserveReason::SafeNotAdopted;
        }
        return ReserveReason::SafeInvalid;
    }
    static bool allowDiagLog(uint32_t &emitted, uint32_t &suppressed) {
        if (emitted < kDiagLogLimit) { ++emitted; return true; }
        if (suppressed != UINT32_MAX) ++suppressed;
        return false;
    }

    void unload();
    bool preallocateTaBuffer(uint32_t bytes = 12u * 1024u * 1024u);
    void releasePreallocatedTaBuffer();
    IOReturn configure(const PianoFpStorageConfig &);
    void probe();
    void init();
    IOReturn load(const PianoFpLoadRequest &, PianoFpLoadResponse &);
    IOReturn loadKernel(const uint8_t *image, uint32_t bytes, PianoFpLoadResponse &);
    IOReturn send(const PianoFpSendRequestData &, PianoFpSendResponse &, Bio *);
    IOReturn sendKernel(uint32_t command, uint8_t *payload, uint32_t payloadBytes,
                        uint64_t localTimeMs, PianoFpSendResponse &out, Bio *bio);
    IOReturn loadNativeAssets(uint64_t localTimeMs, uint32_t &chipOut);
    const char *storageRoot() const { return storageRoot_; }
    void invalidateController() { controllerReady_ = false; }
    void shutdown();
    PianoFpQteeStatus status() const;
    uint32_t controller() const { return controllerReady_ && !faulted_ ? controller_ : 0; }
    bool faulted() const { return faulted_; }
    uint32_t storageError() const { return storageError_; }
    AddrClass payloadClass() const { return payloadClass_; }
    uint32_t payloadCapacity() const { return payloadCapacity_; }
    ReserveReason payloadLowReason() const { return payloadLowReason_; }
    ReserveReason payloadHighReason() const { return payloadHighReason_; }
    const char *payloadLowCarveoutTag() const { return payloadLowCarveoutTag_; }
    const char *payloadLowSkipTag() const { return payloadLowSkipTag_; }
    uint32_t payloadLowSkipped() const { return payloadLowSkipped_; }
    const Diag &diag() const { return diag_; }
    const Diag &lastRunDiag() const { return runDiag_; }

private:
    enum class StagedKind : uint8_t { None, Ta, Invoke, Gpfs, Payload };
    struct Region {
        IOBufferMemoryDescriptor *memory;
        uint8_t *va;
        uint64_t pa, bridge;
        uint32_t size, capacity, object, mapping, mapRefs, objectRefs;
        StagedKind stagedKind;
        AddrClass addrClass;
        bool bridged, retired, pinned;
        bool inUse() const { return memory != nullptr; }
    };
    struct Listener {
        uint32_t flag, id, callback, size;
        Region *region;
        bool registered;
    };

    Region in_ = {}, out_ = {}, regions_[16] = {};
    Region stagedTa_ = {}, stagedInvoke_ = {}, stagedGpfs_ = {}, stagedPayload_ = {};
    Listener listeners_[3] = {
        {PianoFpListenerFs, wire::kFsId, wire::kFsCbo, wire::kFsBytes, nullptr, false},
        {PianoFpListenerGpfs, wire::kGpfsId, wire::kGpfsCbo, wire::kGpfsBytes, nullptr, false},
        {PianoFpListenerTime, wire::kTimeId, wire::kTimeCbo, wire::kTimeBytes, nullptr, false}
    };
    Storage storage_;
    char storageRoot_[PIANO_FP_PATH_BYTES] = PIANO_FP_STORAGE_DEFAULT;
    uint32_t requestedListeners_ = PianoFpListenerFs | PianoFpListenerGpfs;
    uint32_t registeredListeners_ = 0, storageError_ = 0, fsError_ = 0, gpfsError_ = 0;
    uint32_t env_ = 0, loader_ = 0, registration_ = 0, controller_ = 0;
    uint32_t objectSerial_ = 0, mapSerial_ = 0, sequence_ = 1, callbacks_ = 0;
    int32_t lastScm_ = 0, lastResult_ = 0;
    AddrClass payloadClass_ = AddrClass::Unallocated;
    uint32_t payloadCapacity_ = 0;
    ReserveReason payloadLowReason_ = ReserveReason::NotTried;
    ReserveReason payloadHighReason_ = ReserveReason::NotTried;
    const char *payloadLowCarveoutTag_ = nullptr;
    const char *payloadLowSkipTag_ = nullptr;
    uint32_t payloadLowSkipped_ = 0;
    Diag diag_ = {}, runDiag_ = {};
    bool available_ = false, faulted_ = false, controllerReady_ = false;

    bool allocate(Region &, uint32_t size, Usage usage = Usage::Shared);
    bool reserve(Region &, uint32_t size, bool low);
    void recordListenerDiag(bool isFs, uint32_t opcode, int32_t error, const char *pathClass);
    void recordMapDiag(uint32_t op, int32_t result, MapClass cls, uint32_t pages);
    void logRefusal(uint32_t command, uint32_t payloadBytes, uint32_t reqOutBytes,
                    uint32_t responseBytes, uint32_t commandStatus, int32_t refusalStatus);
    Region *makeObject(uint32_t size, Usage usage = Usage::Shared);
    Region *findObject(uint32_t object, bool mapping);
    void releaseLocal(uint32_t object);
    void releaseRemote(uint32_t object);
    void reap();
    void destroy(Region &);
    bool run(const wire::Call &);
    IOReturn loadFromBuffer(const uint8_t *kernelImage, uint64_t userImageAddr,
                            uint32_t imageBytes, PianoFpLoadResponse &out);
    IOReturn sendBounce(uint32_t command, uint8_t *bounce, uint32_t payloadBytes,
                        uint64_t localTimeMs, PianoFpSendResponse &out, Bio *bio,
                        bool &copyBack);
    int32_t dispatch(const wire::Message &);
    bool handleListener(Listener &);
    bool registerListener(Listener &);
    bool ready() const;
};

} // namespace pianofp
