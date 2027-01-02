// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PianoBiometricServices.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <Sm8750Bio.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/random.h>

OSDefineMetaClassAndStructors(AppleBiometricServices, IOService)
OSDefineMetaClassAndStructors(AppleBiometricServicesUserClient, IOUserClient)

namespace {

using namespace pianofp::biometric;

struct QueuePlace {};

} // namespace

namespace native = pianofp::native;

inline void *operator new(size_t, QueuePlace, void *ptr) noexcept { return ptr; }

namespace {

template<typename T>
struct ScopedWipe {
    T &value;
    ~ScopedWipe() { mesawire::wipe(&value, sizeof(value)); }
};

bool hasMesaEntitlement(task_t task) {
    if (!task) return false;
    OSObject *value = IOUserClient::copyClientEntitlement(task, kMesaEntitlement);
    const bool ok = value == kOSBooleanTrue;
    if (value) value->release();
    return ok;
}

uint64_t monotonicNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}

IOReturn toIOReturn(Status status) {
    switch (status) {
        case Status::Ok: return kIOReturnSuccess;
        case Status::BadArgument: return kIOReturnBadArgument;
        case Status::NotPermitted: return kIOReturnNotPermitted;
        case Status::NoSpace: return kIOReturnNoSpace;
        case Status::NotFound: return kIOReturnNotFound;
        case Status::NotReady: return kIOReturnNotReady;
        case Status::Busy: return kIOReturnBusy;
        case Status::LockedOut: return kIOReturnNotPermitted;
        case Status::Unsupported: return kIOReturnUnsupported;
        case Status::Offline: return kIOReturnOffline;
        case Status::NoMemory: return kIOReturnNoMemory;
    }
    return kIOReturnError;
}

void clearOutputSize(IOExternalMethodArguments *args) {
    if (!args) return;
    if (args->structureOutputDescriptor) {
        args->structureOutputDescriptorSize = 0;
    } else {
        args->structureOutputSize = 0;
    }
}

IOReturn readInputPrefix(IOExternalMethodArguments *args, uint8_t *buf, size_t cap,
                         size_t &copiedLen, size_t &totalLen) {
    copiedLen = 0;
    totalLen = 0;
    if (args->structureInputDescriptor) {
        const size_t n = args->structureInputDescriptor->getLength();
        if (n < mesawire::kRequestHeaderSize || n > mesawire::kMaxRequestFrameSize) {
            return kIOReturnBadArgument;
        }
        const size_t toRead = n < cap ? n : cap;
        const IOReturn rc = args->structureInputDescriptor->prepare();
        if (rc != kIOReturnSuccess) return rc;
        const IOByteCount got = args->structureInputDescriptor->readBytes(0, buf, toRead);
        args->structureInputDescriptor->complete();
        if (got != toRead) return kIOReturnVMError;
        copiedLen = toRead;
        totalLen = n;
        return kIOReturnSuccess;
    }
    const size_t n = args->structureInputSize;
    if (!args->structureInput || n < mesawire::kRequestHeaderSize ||
        n > mesawire::kMaxRequestFrameSize) {
        return kIOReturnBadArgument;
    }
    const size_t toRead = n < cap ? n : cap;
    memcpy(buf, args->structureInput, toRead);
    copiedLen = toRead;
    totalLen = n;
    return kIOReturnSuccess;
}

IOReturn writeOutput(IOExternalMethodArguments *args, const uint8_t *data, size_t n) {
    if (args->structureOutputDescriptor) {
        if (n > args->structureOutputDescriptor->getLength()) {
            args->structureOutputDescriptorSize = 0;
            return kIOReturnNoSpace;
        }
        if (n > 0) {
            const IOReturn rc = args->structureOutputDescriptor->prepare();
            if (rc != kIOReturnSuccess) {
                args->structureOutputDescriptorSize = 0;
                return rc;
            }
            const IOByteCount written = args->structureOutputDescriptor->writeBytes(0, data, n);
            args->structureOutputDescriptor->complete();
            if (written != n) {
                args->structureOutputDescriptorSize = 0;
                return kIOReturnVMError;
            }
        }
        args->structureOutputDescriptorSize = static_cast<uint32_t>(n);
        return kIOReturnSuccess;
    }
    if (n > 0 && (!args->structureOutput || n > args->structureOutputSize)) {
        args->structureOutputSize = 0;
        return kIOReturnNoSpace;
    }
    if (n > 0) memcpy(args->structureOutput, data, n);
    args->structureOutputSize = static_cast<uint32_t>(n);
    return kIOReturnSuccess;
}

bool queueTicketedNotify(Queue *queue, uint32_t type, uint32_t version, uint64_t nowNs,
                         uint64_t ordinal, const uint8_t *payload, size_t payloadLen,
                         uint8_t *notifyBuf, size_t notifyCap, size_t &notifyLen) {
    notifyLen = 0;
    if (!queue || !payload || !notifyBuf) return false;
    mesawire::McMessageHeader hdr = {};
    if (!queue->push(type, version, nowNs, ordinal, payload, payloadLen, hdr)) return false;
    return mesawire::encodeMcMessage(notifyBuf, notifyCap, hdr.ticket, type, version,
                                     nowNs, ordinal, nullptr, payloadLen, notifyLen);
}

} // namespace

bool AppleBiometricServices::start(IOService *provider) {
    if (!sm8750bio::native(PE_boot_args())) return false;
    if (!IOService::start(provider)) return false;
    lock_ = IOLockAlloc();
    void *queueMem = IOMallocData(sizeof(Queue));
    void *nativeMem = IOMallocData(sizeof(native::NativeState));
    if (!lock_ || !queueMem || !nativeMem) {
        if (nativeMem) {
            mesawire::wipe(nativeMem, sizeof(native::NativeState));
            IOFreeData(nativeMem, sizeof(native::NativeState));
        }
        if (queueMem) IOFreeData(queueMem, sizeof(Queue));
        if (lock_) {
            IOLockFree(lock_);
            lock_ = nullptr;
        }
        IOService::stop(provider);
        return false;
    }
    queue_ = new (QueuePlace{}, queueMem) Queue(Queue::OverflowPolicy::RejectNew, 1u);
    native_ = new (QueuePlace{}, nativeMem) native::NativeState();
    uint8_t catacombKey[mesawire::kCatacombMacSize] = {};
    read_random(catacombKey, static_cast<unsigned int>(sizeof(catacombKey)));
    native_->setCatacombKey(catacombKey);
    mesawire::wipe(catacombKey, sizeof(catacombKey));
    state_.initDefaults();
    logger_.reset();
    registerService();
    return true;
}

bool AppleBiometricServices::enterBridge(NativeBridge &out) {
    out = {};
    if (!lock_) return false;
    IOLockLock(lock_);
    const bool ok = !stopping_ && hasBridge_;
    if (ok) {
        out = bridge_;
        ++inFlightBridge_;
    }
    IOLockUnlock(lock_);
    return ok;
}

void AppleBiometricServices::leaveBridge() {
    if (!lock_) return;
    IOLockLock(lock_);
    if (inFlightBridge_ > 0u) --inFlightBridge_;
    if (stopping_ && inFlightBridge_ == 0u) {
        IOLockWakeup(lock_, &inFlightBridge_, false);
    }
    IOLockUnlock(lock_);
}

void AppleBiometricServices::setBridge(const NativeBridge *bridge) {
    if (!lock_) return;
    IOLockLock(lock_);
    if (bridge) {
        bridge_ = *bridge;
        hasBridge_ = true;
    } else {
        mesawire::wipe(&bridge_, sizeof(bridge_));
        hasBridge_ = false;
    }
    IOLockUnlock(lock_);
}

void AppleBiometricServices::setSensorReady(uint64_t epoch, bool ready) {
    if (!lock_) return;
    IOLockLock(lock_);
    if (!stopping_ && native_ && native_->activeEpoch == epoch) state_.sensorReady = ready;
    IOLockUnlock(lock_);
}

bool AppleBiometricServices::copyNativeIdentities(native::NativeIdentity out[mesawire::kMaxIdentityCount],
                                                  uint32_t &outCount,
                                                  native::LockoutState &outLockout) {
    outCount = 0;
    outLockout.reset();
    mesawire::wipe(out, sizeof(native::NativeIdentity) * mesawire::kMaxIdentityCount);
    if (!lock_) return false;
    IOLockLock(lock_);
    const bool ok = !stopping_ && native_ != nullptr;
    if (ok) {
        memcpy(out, native_->identities, sizeof(native::NativeIdentity) * mesawire::kMaxIdentityCount);
        outCount = native_->countAll();
        outLockout = native_->lockout;
    }
    IOLockUnlock(lock_);
    return ok;
}

void AppleBiometricServices::deactivate() {
    if (!lock_) return;
    IOLockLock(lock_);
    stopping_ = true;
    activeClient_ = nullptr;
    stagingClient_ = nullptr;
    if (native_) {
        ++native_->activeEpoch;
        native_->clearTransient();
    }
    if (queue_) queue_->cancel();
    mesawire::wipe(&bridge_, sizeof(bridge_));
    hasBridge_ = false;
    state_.sensorReady = false;
    while (inFlightBridge_ > 0u) {
        IOLockSleep(lock_, &inFlightBridge_, THREAD_UNINT);
    }
    IOLockUnlock(lock_);
}

void AppleBiometricServices::stop(IOService *provider) {
    deactivate();
    IOService::stop(provider);
}

void AppleBiometricServices::free() {
    if (native_) {
        native_->wipeAll();
        IOFreeData(native_, sizeof(native::NativeState));
        native_ = nullptr;
    }
    if (queue_) {
        queue_->~Queue();
        mesawire::wipe(queue_, sizeof(Queue));
        IOFreeData(queue_, sizeof(Queue));
        queue_ = nullptr;
    }
    mesawire::wipe(&bridge_, sizeof(bridge_));
    hasBridge_ = false;
    if (lock_) {
        IOLockFree(lock_);
        lock_ = nullptr;
    }
    IOService::free();
}

void AppleBiometricServices::emitNotification(const uint8_t *msg, size_t len) {
    if (!msg || !len) return;
    messageClients(mesawire::kMessageTypeVendor, const_cast<uint8_t *>(msg), len);
}

void AppleBiometricServices::emitTemplateListUpdated() {
    if (!lock_) return;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(mesawire::kTemplateListV2Size));
    if (!buf) return;
    uint8_t notifyBuf[kNotifyBufSize] = {};
    ScopedWipe<decltype(notifyBuf)> wipeNotify{notifyBuf};
    size_t notifyLen = 0;
    const uint64_t nowNs = monotonicNs();

    IOLockLock(lock_);
    if (!stopping_ && queue_) {
        size_t payloadLen = 0;
        uint64_t ordinal = 0;
        uint32_t ver = 1;
        if (native::buildTemplateListUpdated(state_.activeProtoVer, buf, mesawire::kTemplateListV2Size,
                                             payloadLen, ordinal, ver)) {
            (void)queueTicketedNotify(queue_, mesawire::kMsgBioStatus, ver, nowNs, ordinal,
                                      buf, payloadLen, notifyBuf, sizeof(notifyBuf), notifyLen);
        }
    }
    IOLockUnlock(lock_);

    mesawire::wipe(buf, mesawire::kTemplateListV2Size);
    IOFreeData(buf, mesawire::kTemplateListV2Size);
    if (notifyLen > 0) emitNotification(notifyBuf, notifyLen);
}

void AppleBiometricServices::onClientClose(AppleBiometricServicesUserClient *client,
                                           bool hasEntitlement) {
    // Unentitled CMCM clients must never cancel active ops, staged catacombs, or live receipts.
    if (!lock_ || !client || !hasEntitlement) return;
    NativeBridge bridge = {};
    uint64_t cancelEpoch = 0;
    bool cancelBridge = false;
    IOLockLock(lock_);
    if (activeClient_ == client) {
        activeClient_ = nullptr;
        state_.sensorReady = false;
        if (native_) {
            cancelEpoch = ++native_->activeEpoch;
            native_->clearOperation();
        }
        if (queue_) queue_->cancel();
        if (!stopping_ && hasBridge_ && bridge_.cancelOp) {
            bridge = bridge_;
            ++inFlightBridge_;
            cancelBridge = true;
        }
    }
    if (stagingClient_ == client) {
        stagingClient_ = nullptr;
        if (native_) {
            native_->catacombStaging.clear();
            native_->clearPendingHash();
        }
    }
    IOLockUnlock(lock_);
    if (cancelBridge) {
        bridge.cancelOp(bridge.ctx, cancelEpoch, false);
        leaveBridge();
    }
}

uint64_t AppleBiometricServices::onSleepCancel() {
    if (!lock_) return 0;
    IOLockLock(lock_);
    uint64_t epoch = 0;
    if (native_) {
        epoch = ++native_->activeEpoch;
        native_->clearTransient();
    }
    if (queue_) queue_->cancel();
    activeClient_ = nullptr;
    stagingClient_ = nullptr;
    state_.sensorReady = false;
    IOLockUnlock(lock_);
    return epoch;
}

void AppleBiometricServices::onNativeFinished(uint64_t epoch, native::OpStatus status, bool ready) {
    if (!lock_) return;
    uint8_t msg[kNotifyBufSize] = {};
    size_t len = 0;
    IOLockLock(lock_);
    if (!stopping_ && native_ && native_->activeEpoch == epoch) {
        if (!ready) state_.sensorReady = false;
        activeClient_ = nullptr;
        native_->clearOperation();
        // Only Goodix no-match increments the attempt counter. A transport or
        // allocation failure reports sensor status without inventing an identity.
        using native::OpStatus;
        if (status != OpStatus::Ok && status != OpStatus::NoMatch && status != OpStatus::LockedOut) {
            IOReturn error = kIOReturnIOError;
            switch (status) {
                case OpStatus::NoMemory: error = kIOReturnNoMemory; break;
                case OpStatus::Cancelled: error = kIOReturnAborted; break;
                case OpStatus::TimedOut: error = kIOReturnTimeout; break;
                case OpStatus::NotPermitted: error = kIOReturnNotPermitted; break;
                case OpStatus::NotReady: error = kIOReturnNotReady; break;
                case OpStatus::NoSpace: error = kIOReturnNoSpace; break;
                default: break;
            }
            state_.lastMatchValid = false;
            memset(state_.lastMatchIdentity, 0xff, sizeof(state_.lastMatchIdentity));
            if (mesawire::encodeMcMessage(msg, sizeof(msg), 0, mesawire::kMsgSensorStatus, 1,
                                          monotonicNs(), uint32_t(error), nullptr, 0, len))
                native_->lastEmittedEpoch = epoch;
        }
    }
    IOLockUnlock(lock_);
    if (len) emitNotification(msg, len);
}

void AppleBiometricServices::onNativeStatus(uint64_t epoch, uint64_t ordinal) {
    if (!lock_) return;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(mesawire::kBioStatusV2BaseSize));
    if (!buf) return;
    uint8_t notifyBuf[kNotifyBufSize] = {};
    ScopedWipe<decltype(notifyBuf)> wipeNotify{notifyBuf};
    size_t notifyLen = 0;
    const uint64_t nowNs = monotonicNs();

    IOLockLock(lock_);
    if (!stopping_ && native_ && queue_ && native_->activeEpoch == epoch) {
        size_t payloadLen = 0;
        uint32_t ver = 1;
        if (native::buildBioStatus(state_.activeProtoVer, buf, mesawire::kBioStatusV2BaseSize,
                                   payloadLen, ver) &&
            queueTicketedNotify(queue_, mesawire::kMsgBioStatus, ver, nowNs, ordinal,
                                buf, payloadLen, notifyBuf, sizeof(notifyBuf), notifyLen)) {
            native_->lastEmittedEpoch = epoch;
        }
    }
    IOLockUnlock(lock_);

    mesawire::wipe(buf, mesawire::kBioStatusV2BaseSize);
    IOFreeData(buf, mesawire::kBioStatusV2BaseSize);
    if (notifyLen > 0) emitNotification(notifyBuf, notifyLen);
}

void AppleBiometricServices::onNativeProgress(uint64_t epoch, uint32_t percent) {
    if (!lock_) return;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(mesawire::kEnrollProgressV2Size));
    if (!buf) return;
    uint8_t notifyBuf[kNotifyBufSize] = {};
    ScopedWipe<decltype(notifyBuf)> wipeNotify{notifyBuf};
    size_t notifyLen = 0;
    const uint64_t nowNs = monotonicNs();

    IOLockLock(lock_);
    if (!stopping_ && native_ && queue_ && native_->activeEpoch == epoch) {
        size_t payloadLen = 0;
        uint64_t ordinal = 0;
        uint32_t ver = 1;
        if (native::buildEnrollProgress(state_.activeProtoVer, percent, buf,
                                        mesawire::kEnrollProgressV2Size, payloadLen, ordinal, ver) &&
            queueTicketedNotify(queue_, mesawire::kMsgBioStatus, ver, nowNs, ordinal,
                                buf, payloadLen, notifyBuf, sizeof(notifyBuf), notifyLen)) {
            native_->lastEmittedEpoch = epoch;
        }
    }
    IOLockUnlock(lock_);

    mesawire::wipe(buf, mesawire::kEnrollProgressV2Size);
    IOFreeData(buf, mesawire::kEnrollProgressV2Size);
    if (notifyLen > 0) emitNotification(notifyBuf, notifyLen);
}

void AppleBiometricServices::onNativeEnrolled(uint64_t epoch,
                                              const native::NativeIdentity &id) {
    if (!lock_) return;
    uint8_t notifyBuf[kNotifyBufSize] = {};
    ScopedWipe<decltype(notifyBuf)> wipeNotify{notifyBuf};
    size_t notifyLen = 0;
    bool emitList = false;
    const uint64_t nowNs = monotonicNs();

    IOLockLock(lock_);
    if (!stopping_ && native_) {
        // Action::Bind already persisted (userId, fid) in KeyStoreStandIn NVRAM; record the
        // identity even if a cancel raced afterwards so 0x0d can always see and remove it.
        const bool inserted = native_->insertIdentity(id.userId, id.fid, id.uuid, id.createdNs);
        if (inserted) state_.enrolledIdentityCount = native_->countAll();
        const bool isCurrent = native_->activeEpoch == epoch;
        if (inserted && isCurrent) {
            emitList = native::buildEnrollResult(state_.activeProtoVer, nowNs, id.userId, id.uuid,
                                                 queue_, notifyBuf, sizeof(notifyBuf), notifyLen);
            if (emitList) native_->lastEmittedEpoch = epoch;
        } else if (inserted) {
            emitList = true;
        }
    }
    IOLockUnlock(lock_);

    if (notifyLen > 0) emitNotification(notifyBuf, notifyLen);
    if (emitList) emitTemplateListUpdated();
}

void AppleBiometricServices::onNativeMatched(uint64_t epoch,
                                             const native::NativeIdentity &id,
                                             uint64_t timestampNs, uint8_t *buf) {
    if (!lock_) return;
    constexpr size_t kMaxMatchBuf = mesawire::kMatchResultV2BaseSize +
                                    mesawire::kMaxIdentityCount * mesawire::kMatchResultEntrySize;
    static_assert(kMaxMatchBuf <= native::kGoodixIrqPayloadSize);
    uint8_t resNotify[kNotifyBufSize] = {};
    uint8_t evtNotify[kNotifyBufSize] = {};
    ScopedWipe<decltype(resNotify)> wipeRes{resNotify};
    ScopedWipe<decltype(evtNotify)> wipeEvt{evtNotify};
    size_t resLen = 0;
    size_t evtLen = 0;

    IOLockLock(lock_);
    if (!stopping_ && native_ && queue_ && native_->activeEpoch == epoch) {
        native_->lockout.reset();
        state_.lastMatchValid = true;
        state_.lastMatchTimestamp = timestampNs;
        mesawire::put32(state_.lastMatchIdentity, id.userId);
        memcpy(state_.lastMatchIdentity + 4u, id.uuid, mesawire::kUuidSize);
        size_t payloadLen = 0;
        uint32_t ver = 1;
        const uint32_t lotl = id.userId;
        if (native::buildMatchResult(state_.activeProtoVer, id.userId, id.uuid, &lotl, 1u,
                                     buf, kMaxMatchBuf, payloadLen, ver) &&
            queueTicketedNotify(queue_, mesawire::kMsgMatchResult, ver, timestampNs, 0u,
                                buf, payloadLen, resNotify, sizeof(resNotify), resLen)) {
            native_->lastEmittedEpoch = epoch;
        }
        if (native::buildMatchEvent(timestampNs, true, id.userId, id.uuid,
                                    queue_, evtNotify, sizeof(evtNotify), evtLen)) {
            native_->lastEmittedEpoch = epoch;
        }
    }
    IOLockUnlock(lock_);

    mesawire::wipe(buf, kMaxMatchBuf);
    if (resLen > 0) emitNotification(resNotify, resLen);
    if (evtLen > 0) emitNotification(evtNotify, evtLen);
}

void AppleBiometricServices::onNativeNoMatch(uint64_t epoch, uint32_t userId,
                                             bool lockedOut, uint64_t timestampNs, uint8_t *buf) {
    if (!lock_) return;
    constexpr size_t kMaxMatchBuf = mesawire::kMatchResultV2BaseSize +
                                    mesawire::kMaxIdentityCount * mesawire::kMatchResultEntrySize;
    static_assert(kMaxMatchBuf <= native::kGoodixIrqPayloadSize);
    uint8_t resNotify[kNotifyBufSize] = {};
    uint8_t evtNotify[kNotifyBufSize] = {};
    uint8_t lockNotify[kNotifyBufSize] = {};
    ScopedWipe<decltype(resNotify)> wipeRes{resNotify};
    ScopedWipe<decltype(evtNotify)> wipeEvt{evtNotify};
    ScopedWipe<decltype(lockNotify)> wipeLock{lockNotify};
    size_t resLen = 0, evtLen = 0, lockLen = 0;

    IOLockLock(lock_);
    if (!stopping_ && native_ && queue_ && native_->activeEpoch == epoch) {
        state_.lastMatchValid = false;
        state_.lastMatchTimestamp = timestampNs;
        memset(state_.lastMatchIdentity, 0xffu, sizeof(state_.lastMatchIdentity));
        const bool nowLocked = native_->lockout.recordFailure(timestampNs) || lockedOut;
        if (nowLocked) {
            state_.lockStateMask = uint16_t(state_.lockStateMask | mesawire::kLockStateBioLockout);
            (void)native::buildLockState(userId, state_.lockStateMask, timestampNs,
                                         lockNotify, sizeof(lockNotify), lockLen);
        }
        size_t payloadLen = 0;
        uint32_t ver = 1;
        const uint8_t zeroUuid[mesawire::kUuidSize] = {};
        if (native::buildMatchResult(state_.activeProtoVer, mesawire::kNoCatacombAllUsers, zeroUuid,
                                     nullptr, 0u, buf, kMaxMatchBuf, payloadLen, ver) &&
            queueTicketedNotify(queue_, mesawire::kMsgMatchResult, ver, timestampNs, 0u,
                                buf, payloadLen, resNotify, sizeof(resNotify), resLen)) {
            native_->lastEmittedEpoch = epoch;
        }
        if (native::buildMatchEvent(timestampNs, false, mesawire::kNoCatacombAllUsers, zeroUuid,
                                    queue_, evtNotify, sizeof(evtNotify), evtLen)) {
            native_->lastEmittedEpoch = epoch;
        }
    }
    IOLockUnlock(lock_);

    mesawire::wipe(buf, kMaxMatchBuf);
    if (resLen > 0) emitNotification(resNotify, resLen);
    if (evtLen > 0) emitNotification(evtNotify, evtLen);
    if (lockLen > 0) emitNotification(lockNotify, lockLen);
}

IOReturn AppleBiometricServices::newUserClient(task_t task, void *security, UInt32 type,
                                               OSDictionary *properties, IOUserClient **out) {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    if (type != kOpenType || !sm8750bio::native(PE_boot_args())) return kIOReturnUnsupported;
    if (!task || task != current_task()) return kIOReturnNotPermitted;
    if (!lock_) return kIOReturnOffline;

    IOLockLock(lock_);
    const bool stopping = stopping_;
    IOLockUnlock(lock_);
    if (stopping) return kIOReturnOffline;

    auto *client = new AppleBiometricServicesUserClient;
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
}

IOReturn AppleBiometricServices::newUserClient(task_t task, void *security, UInt32 type,
                                               IOUserClient **out) {
    return newUserClient(task, security, type, nullptr, out);
}

IOReturn AppleBiometricServices::removeIdentities(const NativeBridge &bridge,
                                                    const DispatchOutput &res, uint64_t epoch,
                                                    bool &changed) {
    if (!bridge.cancelOp || !bridge.finishRemoval || !bridge.aksRemove || !bridge.sendRemove)
        return kIOReturnNotReady;
    const IOReturn rc = bridge.cancelOp(bridge.ctx, epoch, true);
    if (rc != kIOReturnSuccess) return rc;
    struct Reservation {
        const NativeBridge &bridge;
        uint64_t epoch;
        ~Reservation() { bridge.finishRemoval(bridge.ctx, epoch); }
    } reservation{bridge, epoch};

    const bool single = res.bridgeAction == BridgeAction::RemoveTemplate;
    uint32_t fids[mesawire::kMaxIdentityCount] = {};
    ScopedWipe<decltype(fids)> wipeFids{fids};
    size_t count = 0;
    IOLockLock(lock_);
    if (!native_ || stopping_ || native_->activeEpoch != epoch) {
        IOLockUnlock(lock_);
        return kIOReturnAborted;
    }
    if (single) {
        if (auto *id = native_->findByUserUuid(res.bridgeUserId, res.bridgeUuid)) fids[count++] = id->fid;
    } else {
        for (const auto &id : native_->identities) {
            if ((id.active || id.removalPending) &&
                (res.bridgeUserId == mesawire::kNoCatacombAllUsers || id.userId == res.bridgeUserId))
                fids[count++] = id.fid;
        }
    }
    IOLockUnlock(lock_);
    if (single && !count) return kIOReturnNotFound;

    // Complete the entire revocation phase before the first physical removal.
    // A revoked slot is invisible to matches and listings. Retain its key until
    // the TA confirms deletion so a failed command can be explicitly retried.
    for (size_t i = 0; i < count; ++i) {
        if (!bridge.aksRemove(bridge.ctx, fids[i])) return kIOReturnNotPermitted;
        IOLockLock(lock_);
        if (native_->markRevoked(fids[i])) {
            state_.enrolledIdentityCount = native_->countAll();
            changed = true;
        }
        const bool current = !stopping_ && native_->activeEpoch == epoch;
        IOLockUnlock(lock_);
        if (!current) return kIOReturnAborted;
    }
    if (!single) {
        IOLockLock(lock_);
        clearCatacombState(state_, res.bridgeUserId);
        native_->clearUserProtectedConfig(res.bridgeUserId);
        IOLockUnlock(lock_);
    }
    for (size_t i = 0; i < count; ++i) {
        if (!bridge.sendRemove(bridge.ctx, fids[i])) return kIOReturnIOError;
        IOLockLock(lock_);
        native_->confirmRemoval(fids[i]);
        IOLockUnlock(lock_);
    }
    return kIOReturnSuccess;
}

IOReturn AppleBiometricServices::handleCommand(AppleBiometricServicesUserClient *client,
                                               bool hasMesaEntitlement,
                                               IOExternalMethodArguments *args) {
    if (!args || args->scalarInputCount || args->scalarOutputCount || args->asyncWakePort) {
        clearOutputSize(args);
        return kIOReturnBadArgument;
    }
    if (!lock_ || !sm8750bio::native(PE_boot_args())) {
        clearOutputSize(args);
        return kIOReturnOffline;
    }
    if (!args->structureOutputDescriptor && args->structureOutputSize > 0 &&
        !args->structureOutput) {
        clearOutputSize(args);
        return kIOReturnBadArgument;
    }

    alignas(8) uint8_t inBuf[kMaxHandledInputSize] = {};
    ScopedWipe<decltype(inBuf)> wipeIn{inBuf};
    size_t copiedLen = 0;
    size_t totalLen = 0;
    const IOReturn readRc = readInputPrefix(args, inBuf, sizeof(inBuf), copiedLen, totalLen);
    if (readRc != kIOReturnSuccess) {
        clearOutputSize(args);
        return readRc;
    }

    const bool isBm = hasMesaEntitlement && mesawire::get16(inBuf) == mesawire::kBmMagic;
    const uint16_t cmd = isBm ? mesawire::get16(inBuf + 2u) : uint16_t(0);

    uint8_t *heapIn = nullptr;
    size_t heapInSize = 0;
    const uint8_t *workIn = inBuf;
    size_t workInCopied = copiedLen;
    if (isBm && cmd == mesawire::kCmdMatchMode && totalLen > sizeof(inBuf)) {
        if (totalLen > kMaxMatchFrameSize) {
            clearOutputSize(args);
            return kIOReturnBadArgument;
        }
        heapInSize = totalLen;
        heapIn = static_cast<uint8_t *>(IOMallocData(heapInSize));
        if (!heapIn) {
            clearOutputSize(args);
            return kIOReturnNoMemory;
        }
        memcpy(heapIn, inBuf, copiedLen);
        if (args->structureInputDescriptor) {
            const size_t tail = totalLen - copiedLen;
            const IOReturn prepRc = args->structureInputDescriptor->prepare();
            if (prepRc != kIOReturnSuccess) {
                mesawire::wipe(heapIn, heapInSize);
                IOFreeData(heapIn, heapInSize);
                clearOutputSize(args);
                return prepRc;
            }
            const IOByteCount got = args->structureInputDescriptor->readBytes(copiedLen, heapIn + copiedLen, tail);
            args->structureInputDescriptor->complete();
            if (got != tail) {
                mesawire::wipe(heapIn, heapInSize);
                IOFreeData(heapIn, heapInSize);
                clearOutputSize(args);
                return kIOReturnVMError;
            }
        } else {
            memcpy(heapIn + copiedLen,
                   static_cast<const uint8_t *>(args->structureInput) + copiedLen,
                   totalLen - copiedLen);
        }
        workIn = heapIn;
        workInCopied = totalLen;
    }

    const size_t outCap = args->structureOutputDescriptor
        ? args->structureOutputDescriptor->getLength()
        : size_t(args->structureOutput ? args->structureOutputSize : 0u);
    const bool isHeapOut = isBm &&
                           ((cmd == mesawire::kCmdRequestMessageData &&
                             totalLen >= mesawire::kRequestHeaderSize + 8u) ||
                            cmd == mesawire::kCmdCompleteSaveCatacomb);

    alignas(8) uint8_t stackOut[kMaxInlineOutputSize] = {};
    ScopedWipe<decltype(stackOut)> wipeStackOut{stackOut};
    uint8_t *heapOut = nullptr;
    size_t heapOutSize = 0;
    uint8_t *workOut = nullptr;
    size_t workOutCap = 0;
    if (isHeapOut && outCap > 0) {
        heapOutSize = outCap < kQueueMaxPayload ? outCap : kQueueMaxPayload;
        heapOut = static_cast<uint8_t *>(IOMallocData(heapOutSize));
        if (!heapOut) {
            if (heapIn) {
                mesawire::wipe(heapIn, heapInSize);
                IOFreeData(heapIn, heapInSize);
            }
            clearOutputSize(args);
            return kIOReturnNoMemory;
        }
        workOut = heapOut;
        workOutCap = heapOutSize;
    } else {
        workOutCap = outCap < sizeof(stackOut) ? outCap : sizeof(stackOut);
        workOut = workOutCap ? stackOut : nullptr;
    }

    // Enter bridge reference guard so deactivate()/stop() waits for every in-flight bridge call.
    NativeBridge bridge = {};
    const bool bridgeReady = enterBridge(bridge);
    struct BridgeGuard {
        AppleBiometricServices *self;
        bool active;
        ~BridgeGuard() { if (active) self->leaveBridge(); }
    } bridgeGuard{this, bridgeReady};

    AksContext aks = {};
    ScopedWipe<AksContext> wipeAks{aks};
    if (isBm && needsAksBegin(cmd) && bridgeReady && bridge.aksBegin) {
        (void)bridge.aksBegin(bridge.ctx, aks);
    }

    DispatchOutput res;
    ScopedWipe<DispatchOutput> wipeRes{res};
    const uint64_t nowNs = monotonicNs();
    uint64_t opEpoch = 0;

    IOLockLock(lock_);
    if (stopping_) {
        res.status = Status::Offline;
    } else if (removing_ && (cmd == mesawire::kCmdEnrollMode || cmd == mesawire::kCmdMatchMode ||
                             cmd == mesawire::kCmdEnrollContinue || cmd == mesawire::kCmdRemoveTemplate ||
                             cmd == mesawire::kCmdRemoveUserData || cmd == mesawire::kCmdSetProtectedConfig ||
                             cmd == mesawire::kCmdPrepareSaveCatacomb || cmd == mesawire::kCmdCompleteSaveCatacomb ||
                             cmd == mesawire::kCmdConfirmSaveCatacomb)) {
        res.status = Status::Busy;
    } else {
        res = dispatchRequest(true, hasMesaEntitlement, workIn, workInCopied, totalLen,
                              workOut, workOutCap, nowNs, state_, queue_, logger_, native_, &aks);
        if (res.status == Status::Ok) {
            if (res.catacombStaged) stagingClient_ = client;
            else if (res.catacombConsumed && cmd == mesawire::kCmdConfirmSaveCatacomb)
                stagingClient_ = nullptr;
            if (res.bridgeAction == BridgeAction::StartEnroll ||
                res.bridgeAction == BridgeAction::StartMatch) {
                if (!bridgeReady || !native_) {
                    res.status = Status::NotReady;
                } else if (activeClient_ != nullptr) {
                    res.status = Status::Busy;
                } else {
                    opEpoch = ++native_->activeEpoch;
                    native_->enrollActive = (res.bridgeAction == BridgeAction::StartEnroll);
                    native_->enrollPaused = false;
                    native_->activeOpUserId = res.bridgeUserId;
                    activeClient_ = client;
                }
            } else if (res.bridgeAction == BridgeAction::CancelRelease ||
                       res.bridgeAction == BridgeAction::RemoveTemplate ||
                       res.bridgeAction == BridgeAction::RemoveUserData) {
                if (res.bridgeAction != BridgeAction::CancelRelease) {
                    removing_ = true;
                    if (native_) native_->clearTransient();
                }
                if (native_) opEpoch = ++native_->activeEpoch;
                activeClient_ = nullptr;
                stagingClient_ = nullptr;
                state_.sensorReady = false;
                if (removing_) {
                    if (queue_) queue_->cancel();
                    state_.lastMatchValid = false;
                    memset(state_.lastMatchIdentity, 0xff, sizeof(state_.lastMatchIdentity));
                }
            }
        } else if (res.catacombConsumed) {
            stagingClient_ = nullptr;
        }
    }
    IOLockUnlock(lock_);

    IOReturn rc = toIOReturn(res.status);
    bool emitListAfterRemove = false;

    if (rc == kIOReturnSuccess && res.bridgeAction != BridgeAction::None) {
        switch (res.bridgeAction) {
            case BridgeAction::StartEnroll:
            case BridgeAction::StartMatch:
                if (res.bridgeAction == BridgeAction::StartEnroll) {
                    rc = bridge.startEnroll ? bridge.startEnroll(bridge.ctx, res.bridgeUserId, opEpoch)
                                            : kIOReturnNotReady;
                } else {
                    rc = bridge.startMatch
                        ? bridge.startMatch(bridge.ctx, res.bridgeUserId, res.bridgeMatchFlags,
                                            res.bridgeAcmContext, res.bridgeAcmCtxLen,
                                            res.bridgeSelected, res.bridgeSelectedCount, opEpoch)
                        : kIOReturnNotReady;
                }
                IOLockLock(lock_);
                if (native_ && native_->activeEpoch == opEpoch) {
                    if (rc == kIOReturnSuccess) {
                        native_->catacombStaging.clear();
                        native_->clearPendingHash();
                        stagingClient_ = nullptr;
                        if (queue_ && native_->lastEmittedEpoch < opEpoch) queue_->cancel();
                    } else {
                        native_->clearOperation();
                        activeClient_ = nullptr;
                        state_.sensorReady = false;
                    }
                }
                IOLockUnlock(lock_);
                break;
            case BridgeAction::ContinueEnroll:
                if (bridgeReady && bridge.continueEnroll) rc = bridge.continueEnroll(bridge.ctx);
                break;
            case BridgeAction::RemoveTemplate:
            case BridgeAction::RemoveUserData:
                rc = removeIdentities(bridge, res, opEpoch, emitListAfterRemove);
                IOLockLock(lock_);
                removing_ = false;
                IOLockUnlock(lock_);
                break;
            case BridgeAction::Cancel:
            case BridgeAction::CancelRelease:
                if (bridgeReady && bridge.cancelOp) bridge.cancelOp(bridge.ctx, opEpoch, false);
                break;
            case BridgeAction::None:
                break;
        }
    }

    // Log and deliver interest notifications outside all locks to avoid re-entrancy deadlocks.
    if (res.dryRunLogged) {
        IOLog("AppleBiometricServices: dry-run unsupported cmd=0x%02x ver=%u inVal=0x%04x "
              "inLen=%zu outCap=%zu\n",
              unsigned(res.dryRun.command), unsigned(res.dryRun.version),
              unsigned(res.dryRun.inValue), res.dryRun.inLen, res.dryRun.outCap);
    }
    if (res.emitNotify && res.notifyLen > 0) {
        emitNotification(res.notifyBuf, res.notifyLen);
    }
    if (emitListAfterRemove) {
        emitTemplateListUpdated();
    }

    if (rc == kIOReturnSuccess) {
        rc = writeOutput(args, workOut, res.outLen);
        if (res.saveSequence && (res.catacombConsumed || (res.catacombStaged && rc != kIOReturnSuccess))) {
            IOLockLock(lock_);
            if (native_ && native_->saveSequence == res.saveSequence) {
                if (res.catacombStaged) native_->catacombStaging.clear();
                native_->finishSaveOutput(res.saveSequence, rc == kIOReturnSuccess && !stopping_);
                if (!native_->pendingHashValid) stagingClient_ = nullptr;
            }
            IOLockUnlock(lock_);
        }
    } else {
        clearOutputSize(args);
    }
    if (heapOut) {
        mesawire::wipe(heapOut, heapOutSize);
        IOFreeData(heapOut, heapOutSize);
    }
    if (heapIn) {
        mesawire::wipe(heapIn, heapInSize);
        IOFreeData(heapIn, heapInSize);
    }
    return rc;
}

bool AppleBiometricServicesUserClient::initWithTask(task_t task, void *security, UInt32 type,
                                                    OSDictionary *properties) {
    if (!IOUserClient::initWithTask(task, security, type, properties)) return false;
    task_ = task;
    hasMesaEntitlement_ = hasMesaEntitlement(task);
    setProperty("IOUserClientDefaultLocking", false);
    setProperty("IOUserClientDefaultLockingSetProperties", false);
    setProperty("IOUserClientDefaultLockingSingleThreadExternalMethod", false);
    return true;
}

bool AppleBiometricServicesUserClient::start(IOService *provider) {
    auto *service = OSDynamicCast(AppleBiometricServices, provider);
    if (!service || !IOUserClient::start(provider)) return false;
    service->retain();
    service_ = service;
    return true;
}

void AppleBiometricServicesUserClient::stop(IOService *provider) {
    IOUserClient::stop(provider);
}

void AppleBiometricServicesUserClient::free() {
    if (service_) {
        service_->release();
        service_ = nullptr;
    }
    IOUserClient::free();
}

IOReturn AppleBiometricServicesUserClient::clientClose() {
    if (service_) service_->onClientClose(this, hasMesaEntitlement_);
    terminate();
    return kIOReturnSuccess;
}

IOReturn AppleBiometricServicesUserClient::clientDied() { return clientClose(); }

IOReturn AppleBiometricServicesUserClient::externalMethod(uint32_t selector,
                                                          IOExternalMethodArguments *args,
                                                          IOExternalMethodDispatch *,
                                                          OSObject *, void *) {
    if (!service_ || isInactive()) {
        clearOutputSize(args);
        return kIOReturnOffline;
    }
    if (!task_ || task_ != current_task()) {
        clearOutputSize(args);
        return kIOReturnNotPermitted;
    }
    if (selector != kExternalSelector) {
        clearOutputSize(args);
        return kIOReturnUnsupported;
    }
    return service_->handleCommand(this, hasMesaEntitlement_, args);
}

namespace pianofp {

AppleBiometricServices *startBiometricServices(IOService *provider, const char *bootArgs,
                                               const biometric::NativeBridge *bridge) {
    if (!provider || !sm8750bio::native(bootArgs)) return nullptr;
    auto *service = new AppleBiometricServices;
    if (!service) return nullptr;
    if (!service->init() || !service->attach(provider)) {
        service->release();
        return nullptr;
    }
    if (!service->start(provider)) {
        service->detach(provider);
        service->release();
        return nullptr;
    }
    if (bridge) service->setBridge(bridge);
    return service;
}

void stopBiometricServices(AppleBiometricServices *&service) {
    if (!service) return;
    service->deactivate();
    service->terminate();
    service->release();
    service = nullptr;
}

} // namespace pianofp
