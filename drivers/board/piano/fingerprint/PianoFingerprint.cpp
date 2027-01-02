// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprint.cpp
#include "PianoFingerprint.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include "PianoFingerprintMesa.h"
#include "PianoBiometricSensor.h"
#include "PianoBiometricServices.h"
#include "PianoBiometricNative.h"
#include <Sm8750PowerContract.h>
#include <Sm8750RpmhAbi.h>
#include <CmdDb.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/random.h>

OSDefineMetaClassAndStructors(PianoFingerprint, IOService)

namespace {

using namespace pianofp;
// PR 18 e28f14af polls GPIO85 only inside a bounded IRQ wait.
constexpr uint32_t kPollIdlePeriodMs = 20;
constexpr uint32_t kPollActivePeriodMs = 5;

class Lock {
public:
    explicit Lock(IOLock *lock) : lock_(lock) { IOLockLock(lock_); }
    ~Lock() { IOLockUnlock(lock_); }
private:
    IOLock *const lock_;
};

IOMemoryMap *mapDevice(uint64_t pa, uint32_t bytes) {
    auto *memory = IODeviceMemory::withRange(pa, bytes);
    if (!memory) return nullptr;
    auto *map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (map && !map->getVirtualAddress()) {
        map->release();
        return nullptr;
    }
    return map;
}

uint32_t findRail() {
    constexpr uint64_t kCmdDbPa = 0x81C60000ULL;
    constexpr uint32_t kCmdDbSize = 0x20000u;
    constexpr uint32_t kCmdDbSlvVrm = 4u;
    auto *map = mapDevice(kCmdDbPa, kCmdDbSize);
    if (!map) return 0;
    auto *db = static_cast<uint32_t *>(IOMallocData(kCmdDbSize));
    uint32_t address = 0;
    if (db) {
        const auto va = uintptr_t(map->getVirtualAddress());
        for (unsigned i = 0; i < kCmdDbSize / sizeof(*db); ++i)
            db[i] = sm8750irq::rd32(va + i * sizeof(*db));
        if (sm8750_rpmh::cmdDbFind(reinterpret_cast<uint8_t *>(db), kCmdDbSize, "ldob9", &address) != 0)
            address = 0;
        IOFreeData(db, kCmdDbSize);
    }
    map->release();
    // VRM base address must leave room for the enable and mode registers.
    return ((address >> 16) & 7) == kCmdDbSlvVrm && !(address & 0xf) ? address : 0;
}

IOReturn rpmhWriteActive(const uint32_t *addrs, const uint32_t *vals, unsigned count) {
    // As in Sm8750Adsp::writeBatch, XNU owns DRV-2 and completion.
    if (!count || count > 3) return kIOReturnBadArgument;
    sm8750_rpmh_cmd batch[3];
    for (unsigned i = 0; i < count; ++i) batch[i] = {addrs[i], vals[i], 1};
    return sm8750_rpmh_write_batch(0, batch, count) ? kIOReturnIOError : kIOReturnSuccess;
}

uint64_t continuousNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}

uint64_t continuousMs() { return continuousNs() / 1000000ULL; }

} // namespace

uint32_t PianoFingerprint::PinIo::readReset(uint32_t offset) const {
    const uint32_t v = sm8750irq::rd32(reset + offset);
    sm8750irq::dsb();
    return v;
}
uint32_t PianoFingerprint::PinIo::readIrq(uint32_t offset) const {
    const uint32_t v = sm8750irq::rd32(irq + offset);
    sm8750irq::dsb();
    return v;
}
void PianoFingerprint::PinIo::writeReset(uint32_t offset, uint32_t value) const {
    sm8750irq::wr32(reset + offset, value);
    sm8750irq::dsb();
}
void PianoFingerprint::PinIo::writeIrq(uint32_t offset, uint32_t value) const {
    sm8750irq::wr32(irq + offset, value);
    sm8750irq::dsb();
}
void PianoFingerprint::PinIo::sleepMs(uint32_t ms) const { IOSleep(ms); }

bool PianoFingerprint::start(IOService *provider) {
    return startEnabled(PE_boot_args(), [&] { return startHardware(provider); });
}

bool PianoFingerprint::startHardware(IOService *provider) {
    if (!IOService::start(provider)) return false;
    mode_ = 1;
    uint32_t sleep = 0, mask = 0, gpio = 0;
    sleepWake_ = PE_parse_boot_argn("sm8750-sleep", &sleep, sizeof(sleep)) && sleep == 1 &&
                 PE_parse_boot_argn("sm8750-sleep-wake", &mask, sizeof(mask)) && (mask & 0x20u) &&
                 PE_parse_boot_argn("sm8750-sleep-fp-gpio", &gpio, sizeof(gpio)) && gpio == kIrqGpio;
    sessionLock_ = IOLockAlloc();
    pinsLock_ = IOLockAlloc();
    powerCall_ = thread_call_allocate(powerWorker, this);
    resetMap_ = mapDevice(kResetPa, kStride);
    irqMap_ = mapDevice(kIrqPa, kStride);
    if (!sessionLock_ || !pinsLock_ || !powerCall_ || !resetMap_ || !irqMap_) return false;

    io_ = {uintptr_t(resetMap_->getVirtualAddress()), uintptr_t(irqMap_->getVirtualAddress())};
    // Reserve the 12 MiB contiguous TA staging buffer early at boot while RAM is unfragmented,
    // preventing late-boot -ENOMEM (-12) failures when loading the 11.7 MiB gfpia.mdt image.
    const bool preallocOk = qtee_.preallocateTaBuffer();
    if (sm8750power::join(this) != kIOReturnSuccess) {
        PMstop();
        qtee_.shutdown();
        qtee_.releasePreallocatedTaBuffer();
        return false;
    }
    pmJoined_ = true;
    setProperty("PianoFingerprintABI", PIANO_FP_ABI_VERSION, 32);
    setProperty("PianoFingerprintBootMode", mode_, 32);
    setProperty("PianoFingerprintSensor", "Goodix gf3656zs1");
    setProperty("PianoFingerprintRail", "vreg_l9b_3p3");
    setProperty("PianoFingerprintIrqMode", "TLMM raw latch poll");
    setProperty("PianoFingerprintPreallocOk", preallocOk ? 1u : 0u, 32);
    publishDiag();
    if (sm8750bio::native(PE_boot_args())) {
        expiry_ = thread_call_allocate(expireReceipt, this);
        nativeCall_ = thread_call_allocate(nativeWorker, this);
        if (expiry_ && nativeCall_) {
            mesa_ = publishMesa(PE_boot_args());
            if (mesa_) {
                bioSensor_ = startBiometricSensor(this, PE_boot_args());
                biometric::NativeBridge bridge = {};
                bridge.ctx = this;
                bridge.aksBegin = [](void *ctx, biometric::AksContext &out) {
                    return static_cast<PianoFingerprint *>(ctx)->nativeAksBegin(out);
                };
                bridge.startEnroll = [](void *ctx, uint32_t userId, uint64_t epoch) {
                    return static_cast<PianoFingerprint *>(ctx)->startNativeEnroll(userId, epoch);
                };
                bridge.continueEnroll = [](void *ctx) {
                    return static_cast<PianoFingerprint *>(ctx)->continueNativeEnroll();
                };
                bridge.startMatch = [](void *ctx, uint32_t userId, uint32_t flags,
                                       const uint8_t *acmCtx, uint32_t acmCtxLen,
                                       const mesawire::IdentityV1 *sel, uint32_t selCount,
                                       uint64_t epoch) {
                    return static_cast<PianoFingerprint *>(ctx)->startNativeMatch(
                        userId, flags, acmCtx, acmCtxLen, sel, selCount, epoch);
                };
                bridge.aksRemove = [](void *ctx, uint32_t fid) {
                    return static_cast<PianoFingerprint *>(ctx)->nativeAksRemove(fid);
                };
                bridge.sendRemove = [](void *ctx, uint32_t fid) {
                    return static_cast<PianoFingerprint *>(ctx)->nativeSendRemove(fid);
                };
                bridge.cancelOp = [](void *ctx, uint64_t epoch, bool forRemoval) {
                    return static_cast<PianoFingerprint *>(ctx)->cancelNativeOp(epoch, forRemoval);
                };
                bridge.finishRemoval = [](void *ctx, uint64_t epoch) {
                    static_cast<PianoFingerprint *>(ctx)->finishRemoval(epoch);
                };
                bioServices_ = bioSensor_ ? startBiometricServices(this, PE_boot_args(), &bridge) : nullptr;
                if (!bioSensor_ || !bioServices_) {
                    stopBiometricServices(bioServices_);
                    stopBiometricSensor(bioSensor_);
                    detachMesa(mesa_);
                }
            }
        }
    }
    registerService();
    return true;
}

void PianoFingerprint::stop(IOService *provider) {
    AppleBiometricServices *services = nullptr;
    {
        Lock lock(sessionLock_);
        Lock pins(pinsLock_);
        stopping_ = true;
        nativeCancelRequested_ = true;
        ++nativeEpoch_;
        nativePaused_ = false;
        owner_ = nullptr;
        ownerKind_ = OwnerKind::None;
        nativeActive_ = false;
        services = bioServices_;
        parkSensor();
    }
    // Deactivate services (draining in-flight bridge calls) and wait for async workers with no locks held.
    if (services) services->deactivate();
    if (nativeCall_) thread_call_cancel_wait(nativeCall_);
    {
        Lock lock(sessionLock_);
        wire::wipe(&nativeOp_, sizeof(nativeOp_));
    }
    if (pmJoined_) {
        PMstop();
        pmJoined_ = false;
    }
    thread_call_cancel_wait(powerCall_);
    {
        Lock lock(sessionLock_);
        qtee_.shutdown();
        qtee_.releasePreallocatedTaBuffer();
    }
    if (expiry_) thread_call_cancel_wait(expiry_);
    stopBiometricServices(bioServices_);
    stopBiometricSensor(bioSensor_);
    detachMesa(mesa_);
    IOService::stop(provider);
}

void PianoFingerprint::free() {
    stopBiometricServices(bioServices_);
    stopBiometricSensor(bioSensor_);
    detachMesa(mesa_);
    if (nativeCall_) {
        thread_call_cancel_wait(nativeCall_);
        thread_call_free(nativeCall_);
    }
    if (expiry_) {
        thread_call_cancel_wait(expiry_);
        thread_call_free(expiry_);
    }
    if (powerCall_) thread_call_free(powerCall_);
    if (resetMap_) resetMap_->release();
    if (irqMap_) irqMap_->release();
    if (sessionLock_) IOLockFree(sessionLock_);
    if (pinsLock_) IOLockFree(pinsLock_);
    IOService::free();
}

// Lock order is session, then pins. IRQ polling only takes pins. PM takes the
// same locks so VFS/SMC work and new GPIO commands cannot cross the park.
bool PianoFingerprint::restoreSensor(bool pulse) {
    if (!powered_) {
        if (!rail_) rail_ = findRail();
        if (!rail_) {
            powerError_ = kIOReturnNotFound;
            return false;
        }
        const uint32_t addrs[3] = {rail_ + 8, rail_, rail_ + 4};
        const uint32_t vals[3] = {kSupplyMode, kSupplyMillivolts, 1};
        railVoted_ = true; // a failed batch may still have applied its enable
        powerError_ = rpmhWriteActive(addrs, vals, 3);
        if (powerError_) {
            const uint32_t disAddr = rail_ + 4, disVal = 0;
            if (!rpmhWriteActive(&disAddr, &disVal, 1)) railVoted_ = false;
            return false;
        }
        // PR 18 e28f14af restoreSensor rail settling interval.
        IOSleep(2); // let vreg_l9b_3p3 settle before releasing GPIO73 reset
        pins_.configure(io_);
        powered_ = true;
    }
    if (pulse) {
        pins_.pulse(io_);
        sensorReady_ = true;
        ++generation_;
    }
    powerError_ = 0;
    return true;
}

void PianoFingerprint::parkSensor() {
    bio_.nativeCancel();
    sleepArmed_ = false;
    if (powered_) {
        pins_.disarm(io_);
        // disarm masks the SPI but leaves RAW_STATUS set. Withdraw the sleep latch too.
        if (sleepWake_) io_.writeIrq(kIntrCfg, io_.readIrq(kIntrCfg) & ~kCfgRawStatus);
        pins_.reset(io_, false);
        powered_ = sensorReady_ = false;
        pins_.level = 0;
        ++generation_;
        qtee_.invalidateController();
    }
    if (railVoted_) {
        const uint32_t disAddr = rail_ + 4, disVal = 0;
        powerError_ = rpmhWriteActive(&disAddr, &disVal, 1);
        if (!powerError_) railVoted_ = false;
    }
    IOLockWakeup(pinsLock_, &pins_, false);
}

void PianoFingerprint::applyPower(bool on) {
    Lock pins(pinsLock_);
    if (nativeActive_ || mesa_) {
        nativeCancelRequested_ = true;
        nativePaused_ = false;
        bio_.nativeCancel();
    } else if (!on) {
        bio_.clear();
    }
    systemOn_ = on;
    if (!on && !stopping_ && sleepWake_ && owner_ && ownerKind_ == OwnerKind::RouteB &&
        powered_ && sensorReady_ && qtee_.controller()) {
        if (!sleepArmed_) pins_.rearm(io_);
        sleepArmed_ = true;
    } else if (!on || stopping_) {
        // Keep OwnerKind::Native until an executing nativeWorker finishes so Route B cannot overlap it.
        if (nativeActive_ && !nativeRunning_) {
            ownerKind_ = OwnerKind::None;
            nativeActive_ = false;
        }
        parkSensor();
    } else if (sleepArmed_) {
        pins_.sample(io_);
        sleepArmed_ = false;
    } else if (owner_ && !sensorReady_) {
        restoreSensor(true);
    }
    if (!bioServices_) powerTransition_ = false;
    IOLockWakeup(pinsLock_, &pins_, false);
}

// Keep admission closed while the service issues one epoch for this PM
// transition. No service lock may nest inside the driver session lock.
void PianoFingerprint::finishPower(AppleBiometricServices *services) {
    if (!services) return;
    const uint64_t epoch = services->onSleepCancel();
    Lock lock(sessionLock_);
    Lock pins(pinsLock_);
    if (epoch > nativeEpoch_) nativeEpoch_ = epoch;
    powerTransition_ = false;
    IOLockWakeup(pinsLock_, &pins_, false);
}

void PianoFingerprint::powerWorker(thread_call_param_t context, thread_call_param_t param) {
    auto *self = static_cast<PianoFingerprint *>(context);
    AppleBiometricServices *services = nullptr;
    {
        Lock lock(self->sessionLock_);
        self->applyPower(reinterpret_cast<uintptr_t>(param) == sm8750power::kOn);
        services = self->bioServices_;
    }
    self->finishPower(services);
    self->acknowledgeSetPowerState();
}

IOReturn PianoFingerprint::setPowerState(unsigned long state, IOService *) {
    {
        Lock lock(pinsLock_);
        if (stopping_) return sm8750power::kAckNow;
        powerTransition_ = true;
        if (nativeActive_ || mesa_) {
            nativeCancelRequested_ = true;
            nativePaused_ = false;
        }
        IOLockWakeup(pinsLock_, &pins_, false);
    }
    if (!IOLockTryLock(sessionLock_)) {
        thread_call_enter1(powerCall_, reinterpret_cast<void *>(uintptr_t(state)));
        return 30000000; // microseconds, with explicit acknowledgment by powerWorker
    }
    applyPower(state == sm8750power::kOn);
    AppleBiometricServices *services = bioServices_;
    IOLockUnlock(sessionLock_);
    finishPower(services);
    return sm8750power::kAckNow;
}

IOReturn PianoFingerprint::newUserClient(task_t task, void *security, UInt32 type,
                                         OSDictionary *properties, IOUserClient **out) {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    if (!mode_ || !sessionLock_ || type != PIANO_FP_OPEN_TYPE) return kIOReturnUnsupported;
    if (!rootCaller(task, current_task(), [](task_t caller) {
            return IOUserClient::clientHasPrivilege(caller, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        }))
        return kIOReturnNotPrivileged;

    Lock lock(sessionLock_);
    if (stopping_) return kIOReturnOffline;
    if (ownerKind_ != OwnerKind::None || owner_ || nativeRunning_ || removalEpoch_) return kIOReturnExclusiveAccess;
    auto *client = new PianoFingerprintUserClient;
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
    {
        Lock pins(pinsLock_);
        owner_ = client;
        ownerKind_ = OwnerKind::RouteB;
        nativeActive_ = false;
        bio_.clear();
        if (systemOn_ && !powerTransition_ && !sensorReady_) restoreSensor(true);
    }
    *out = client;
    return kIOReturnSuccess;
}

IOReturn PianoFingerprint::newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) {
    return newUserClient(task, security, type, nullptr, out);
}

void PianoFingerprint::releaseClient(PianoFingerprintUserClient *client) {
    Lock lock(sessionLock_);
    Lock pins(pinsLock_);
    if (owner_ == client) {
        owner_ = nullptr;
        ownerKind_ = OwnerKind::None;
        nativeActive_ = false;
        parkSensor();
    }
}

void PianoFingerprint::fillIrq(PianoFpIrqStatus &out, uint32_t flags) {
    out = {pins_.count, pins_.level, flags | (pins_.armed ? uint32_t(PianoFpIrqArmed) : 0u), generation_};
}

IOReturn PianoFingerprint::irqMethod(PianoFingerprintUserClient *client, uint32_t selector,
                                     const PianoFpIrqWaitRequest *wait, PianoFpIrqStatus &out) {
    Lock lock(pinsLock_);
    if (owner_ != client || stopping_) return kIOReturnOffline;
    if (!systemOn_ || powerTransition_ || !sensorReady_) return kIOReturnNotReady;
    if (selector == PianoFpIrqRearm) {
        pins_.sample(io_);
        pins_.rearm(io_);
        fillIrq(out);
        IOLockWakeup(pinsLock_, &pins_, false);
        return kIOReturnSuccess;
    }
    if (wait->timeoutMs > PIANO_FP_IRQ_WAIT_MAX_MS) return kIOReturnBadArgument;
    const uint32_t generation = generation_;
    const uint64_t expires = continuousMs() + wait->timeoutMs;
    for (;;) {
        if (owner_ != client || stopping_) return kIOReturnOffline;
        if (!systemOn_ || powerTransition_ || !sensorReady_) return kIOReturnNotReady;
        if (pins_.sample(io_)) IOLockWakeup(pinsLock_, &pins_, false);
        if (pins_.count != wait->lastCount || generation_ != generation) break;
        const uint64_t now = continuousMs();
        if (now >= expires) {
            fillIrq(out, PianoFpIrqTimedOut);
            return kIOReturnSuccess;
        }
        const uint64_t remain = expires - now;
        const uint32_t pollPeriod = pins_.level ? kPollActivePeriodMs : kPollIdlePeriodMs;
        const uint32_t interval = pins_.armed && remain > pollPeriod ? pollPeriod : uint32_t(remain);
        uint64_t deadline;
        clock_interval_to_deadline(interval, NSEC_PER_MSEC, &deadline);
        if (IOLockSleepDeadline(pinsLock_, &pins_, deadline, THREAD_INTERRUPTIBLE) == THREAD_INTERRUPTED)
            return kIOReturnAborted;
    }
    fillIrq(out, pins_.count != wait->lastCount ? PianoFpIrqChanged : 0u);
    return kIOReturnSuccess;
}

IOReturn PianoFingerprint::reset(const PianoFpResetRequest &req, PianoFpIrqStatus &out) {
    if (req.reserved || req.action > PianoFpResetRelease) return kIOReturnBadArgument;
    Lock lock(pinsLock_);
    if (!systemOn_ || powerTransition_ || !restoreSensor(false)) return kIOReturnNotReady;
    if (req.action == PianoFpResetPulse) {
        pins_.pulse(io_);
    } else {
        pins_.disarm(io_);
        pins_.reset(io_, req.action == PianoFpResetRelease);
        // Same release interval as GoodixPins::pulse in PianoFingerprintGpio.h.
        if (req.action == PianoFpResetRelease) io_.sleepMs(10);
    }
    sensorReady_ = req.action != PianoFpResetAssert;
    pins_.sample(io_);
    qtee_.invalidateController();
    ++generation_;
    fillIrq(out);
    IOLockWakeup(pinsLock_, &pins_, false);
    return kIOReturnSuccess;
}

void PianoFingerprint::publishDiag() {
    const auto &d = qtee_.diag();
    setProperty("PianoFingerprintPayloadClass", Qtee::addrClassName(qtee_.payloadClass()));
    setProperty("PianoFingerprintPayloadCap", qtee_.payloadCapacity(), 32);
    char lowReasonBuf[48];
    Qtee::formatReserveReason(qtee_.payloadLowReason(), qtee_.payloadLowCarveoutTag(),
                              lowReasonBuf, sizeof(lowReasonBuf));
    setProperty("PianoFingerprintLowReason", lowReasonBuf);
    setProperty("PianoFingerprintHighReason", Qtee::reserveReasonName(qtee_.payloadHighReason()));
    setProperty("PianoFingerprintLowSkip", qtee_.payloadLowSkipped(), 32);
    setProperty("PianoFingerprintLowSkipTag", qtee_.payloadLowSkipTag() ? qtee_.payloadLowSkipTag() : "none");
    setProperty("PianoFingerprintCallbacks", d.callbacks, 32);
    setProperty("PianoFingerprintFsCalls", d.fsCalls, 32);
    setProperty("PianoFingerprintGpfsCalls", d.gpfsCalls, 32);
    setProperty("PianoFingerprintGpfsMissing", d.gpfsMissing, 32);
    setProperty("PianoFingerprintPathMissing", d.pathMissing, 32);
    setProperty("PianoFingerprintPrimordialMap", d.primordialMap, 32);
    setProperty("PianoFingerprintLastMapOp", d.lastMapOp, 32);
    setProperty("PianoFingerprintLastMapResult", uint32_t(d.lastMapResult), 32);
    setProperty("PianoFingerprintLastMapClass", Qtee::mapClassName(d.lastMapClass));
    setProperty("PianoFingerprintLastMapPages", d.lastMapPages, 32);
    setProperty("PianoFingerprintPrimordialSleep", d.primordialSleep, 32);
    setProperty("PianoFingerprintRetainCalls", d.retainCalls, 32);
    setProperty("PianoFingerprintReleaseCalls", d.releaseCalls, 32);
    setProperty("PianoFingerprintTimeCalls", d.timeCalls, 32);
    setProperty("PianoFingerprintUnknownCalls", d.unknownCalls, 32);
    setProperty("PianoFingerprintLastFsOp", d.lastFsOp, 32);
    setProperty("PianoFingerprintLastGpfsOp", d.lastGpfsOp, 32);
    setProperty("PianoFingerprintLastStorageErr", qtee_.storageError(), 32);
    setProperty("PianoFingerprintLastAnyErr", d.lastAnyError, 32);
    setProperty("PianoFingerprintLastErrClass", d.lastErrorClass ? d.lastErrorClass : "none");
    setProperty("PianoFingerprintLastMissingClass", d.lastMissingClass ? d.lastMissingClass : "none");
    setProperty("PianoFingerprintDiagSuppressed", d.diagSuppressed, 32);
    if (d.lastRefusalStatus) {
        setProperty("PianoFingerprintLastRefusalCmd", d.lastRefusalCmd, 32);
        setProperty("PianoFingerprintLastRefusalGoodix", d.lastRefusalGoodix, 32);
        setProperty("PianoFingerprintLastRefusalStatus", uint32_t(d.lastRefusalStatus), 32);
        setProperty("PianoFingerprintLastRefusalCb", d.lastRefusalCb, 32);
        setProperty("PianoFingerprintLastRefusalGpfs", d.lastRefusalGpfs, 32);
        setProperty("PianoFingerprintLastRefusalGpfsMissing", d.lastRefusalGpfsMissing, 32);
        setProperty("PianoFingerprintLastRefusalGpfsOp", d.lastRefusalGpfsOp, 32);
        setProperty("PianoFingerprintLastRefusalMap", d.lastRefusalMap, 32);
        setProperty("PianoFingerprintLastRefusalMapOp", d.lastRefusalMapOp, 32);
        setProperty("PianoFingerprintLastRefusalMapResult", uint32_t(d.lastRefusalMapResult), 32);
        setProperty("PianoFingerprintLastRefusalMapClass", Qtee::mapClassName(d.lastRefusalMapClass));
        setProperty("PianoFingerprintLastRefusalMapPages", d.lastRefusalMapPages, 32);
        setProperty("PianoFingerprintLastRefusalSleep", d.lastRefusalSleep, 32);
        setProperty("PianoFingerprintLastRefusalRetain", d.lastRefusalRetain, 32);
        setProperty("PianoFingerprintLastRefusalRelease", d.lastRefusalRelease, 32);
        setProperty("PianoFingerprintLastRefusalTime", d.lastRefusalTime, 32);
        setProperty("PianoFingerprintLastRefusalUnknown", d.lastRefusalUnknown, 32);
    }
}

void PianoFingerprint::fillInfo(PianoFpInfo &out) {
    Lock lock(pinsLock_);
    if (powered_ && systemOn_ && !powerTransition_ && pins_.sample(io_)) IOLockWakeup(pinsLock_, &pins_, false);
    const auto qtee = qtee_.status();
    uint32_t state = PianoFpPollingIrq;
    if (powered_) state |= PianoFpPowered;
    if (sensorReady_) state |= PianoFpSensorReady;
    if (qtee.ready) state |= PianoFpQteeReady;
    if (qtee_.controller()) state |= PianoFpControllerReady;
    if (qtee_.faulted()) state |= PianoFpTransportFaulted;
    out = {PIANO_FP_ABI_VERSION, mode_, state, qtee.listenerMask, generation_, pins_.count, pins_.level, qtee_.controller(),
           PIANO_FP_IMAGE_MAX, PIANO_FP_PAYLOAD_MAX, qtee.scmStatus, qtee.qteeResult, qtee.callbackCount, qtee_.storageError(),
           powerError_, 0};
}

void PianoFingerprint::expireReceipt(thread_call_param_t context, thread_call_param_t) {
    auto *self = static_cast<PianoFingerprint *>(context);
    AppleBiometricServices *services = nullptr;
    uint64_t epoch = 0;
    {
        Lock lock(self->sessionLock_);
        auto &bio = self->bio_;
        if (bio.stage == Bio::Matched && !Bio::receiptFresh(bio.issued, continuousMs())) {
            bio.clear();
            if (self->ownerKind_ == OwnerKind::Native && !self->nativeRunning_) {
                self->releaseNative();
                services = self->bioServices_;
                epoch = self->nativeEpoch_;
            }
        }
    }
    if (services) services->setSensorReady(epoch, false);
}

bool pianofp::Bio::aks(sm8750bio::Event &event) {
    auto *match = IOService::serviceMatching("AppleKeyStore");
    if (!match) return false;
    auto *it = IOService::getMatchingServices(match);
    match->release();
    if (!it) return false;
    auto *store = OSDynamicCast(IOService, it->getNextObject());
    const bool ok = store && store->callPlatformFunction("pianoAksBioUnlocked", true, &event, nullptr,
                                                        nullptr, nullptr) == kIOReturnSuccess;
    it->release();
    return ok;
}

IOReturn PianoFingerprint::send(const PianoFpSendRequestData &req, PianoFpSendResponse &out) {
    if (!mesa_) return qtee_.send(req, out, nullptr);
    bio_.begin(req.command, generation_, Bio::aks);
    const bool pending = bio_.stage == Bio::Identifying;
    const auto rc = qtee_.send(req, out, &bio_);
    const bool success = rc == kIOReturnSuccess && out.payloadBytes == req.payloadBytes &&
                         out.qtee.ready && !out.qtee.scmStatus && !out.qtee.qteeResult &&
                         !out.refusalStatus && qtee_.controller() &&
                         (!out.commandStatus || req.command == PianoFpServiceIrq);
    using Action = sm8750bio::Action;
    if (!success || generation_ != bio_.generation) {
        bio_.clear();
    } else if (pending && bio_.stage == Bio::Matched) {
        uint64_t deadline;
        clock_interval_to_deadline(Bio::kReceiptMs, NSEC_PER_MSEC, &deadline);
        thread_call_enter1_delayed(expiry_, nullptr, deadline);
    } else if (req.command == PianoFpDbSave && bio_.stage == Bio::Finished) {
        bio_.event.action = Action::Bind;
        // A replacement revoked its old session before the TA call. Never
        // refresh that session here or silently inherit its password grant.
        if (Bio::aks(bio_.event)) out.bindingStatus = PianoFpBindingBound;
        bio_.clear();
    }
    return rc;
}

IOReturn PianoFingerprint::method(PianoFingerprintUserClient *client, uint32_t selector, const void *in, void *out) {
    if (selector == PianoFpIrqWait || selector == PianoFpIrqRearm)
        return irqMethod(client, selector, static_cast<const PianoFpIrqWaitRequest *>(in), *static_cast<PianoFpIrqStatus *>(out));

    Lock lock(sessionLock_);
    {
        Lock pins(pinsLock_);
        if (owner_ != client || stopping_) return kIOReturnOffline;
        if (selector != PianoFpGetInfo && selector != PianoFpConfigureStorage &&
            (!systemOn_ || powerTransition_))
            return kIOReturnNotReady;
    }
    IOReturn result = kIOReturnSuccess;
    if (selector == PianoFpArmBioUnlock) {
        if (!mesa_) return kIOReturnUnsupported;
        sm8750bio::Event event{};
        wire::ScopedWipe<sm8750bio::Event> wipeEvent{event};
        if (!bio_.consume(*static_cast<const PianoFpBioRequest *>(in), generation_, continuousMs(), event) ||
            !sensorReady_ || !qtee_.controller() || !qtee_.status().ready || !Bio::aks(event))
            return kIOReturnNotPermitted;
        return kIOReturnSuccess;
    }
    if (selector == PianoFpReset || selector == PianoFpLoadTa || selector == PianoFpUnloadTa ||
        selector == PianoFpQteeInit) bio_.clear();
    switch (selector) {
        case PianoFpGetInfo:
            fillInfo(*static_cast<PianoFpInfo *>(out));
            return kIOReturnSuccess;
        case PianoFpReset:
            result = reset(*static_cast<const PianoFpResetRequest *>(in), *static_cast<PianoFpIrqStatus *>(out));
            break;
        case PianoFpQteeProbe:
            qtee_.probe();
            *static_cast<PianoFpQteeStatus *>(out) = qtee_.status();
            break;
        case PianoFpQteeInit:
            qtee_.init();
            *static_cast<PianoFpQteeStatus *>(out) = qtee_.status();
            publishDiag();
            break;
        case PianoFpLoadTa:
            if (!sensorReady_) return kIOReturnNotReady;
            result = qtee_.load(*static_cast<const PianoFpLoadRequest *>(in), *static_cast<PianoFpLoadResponse *>(out));
            publishDiag();
            break;
        case PianoFpSendRequest:
            if (!sensorReady_) return kIOReturnNotReady;
            result = send(*static_cast<const PianoFpSendRequestData *>(in), *static_cast<PianoFpSendResponse *>(out));
            publishDiag();
            break;
        case PianoFpConfigureStorage:
            result = qtee_.configure(*static_cast<const PianoFpStorageConfig *>(in));
            *static_cast<PianoFpQteeStatus *>(out) = qtee_.status();
            break;
        case PianoFpUnloadTa:
            qtee_.unload();
            *static_cast<PianoFpQteeStatus *>(out) = qtee_.status();
            break;
        default:
            return kIOReturnUnsupported;
    }
    return result;
}

IOReturn PianoFingerprint::acquireNative() {
    Lock pins(pinsLock_);
    if (stopping_ || !mesa_ || !bioServices_) return kIOReturnOffline;
    if (ownerKind_ == OwnerKind::RouteB || owner_) return kIOReturnExclusiveAccess;
    if (!systemOn_ || powerTransition_) return kIOReturnNotReady;
    if (ownerKind_ == OwnerKind::None) {
        ownerKind_ = OwnerKind::Native;
        nativeActive_ = true;
        bio_.nativeCancel();
        if (!sensorReady_ && !restoreSensor(true)) {
            ownerKind_ = OwnerKind::None;
            nativeActive_ = false;
            return kIOReturnNotReady;
        }
    }
    return kIOReturnSuccess;
}

void PianoFingerprint::releaseNative() {
    Lock pins(pinsLock_);
    if (ownerKind_ == OwnerKind::Native) {
        bio_.nativeCancel();
        ownerKind_ = OwnerKind::None;
        nativeActive_ = false;
        parkSensor();
    }
}

IOReturn PianoFingerprint::ensureNativeController() {
    if (qtee_.controller() && qtee_.status().ready && sensorReady_) return kIOReturnSuccess;
    qtee_.probe();
    qtee_.init();
    if (!qtee_.status().ready) return kIOReturnNotReady;
    {
        Lock pins(pinsLock_);
        if (!systemOn_ || powerTransition_ || stopping_ || !restoreSensor(true)) {
            return kIOReturnNotReady;
        }
    }
    uint32_t chip = 0;
    const IOReturn rc = qtee_.loadNativeAssets(continuousMs() % 86400000ULL, chip);
    publishDiag();
    if (rc != kIOReturnSuccess) return rc;
    uint8_t screenOn[0x6cu] = {};
    PianoFpSendResponse resp = {};
    const IOReturn scrRc = qtee_.sendKernel(PianoFpScreenOn, screenOn, sizeof(screenOn),
                                            continuousMs() % 86400000ULL, resp, nullptr);
    wire::wipe(screenOn, sizeof(screenOn));
    if (scrRc != kIOReturnSuccess || resp.qtee.scmStatus || resp.qtee.qteeResult ||
        resp.refusalStatus || resp.commandStatus) {
        return scrRc != kIOReturnSuccess ? scrRc : kIOReturnIOError;
    }
    Lock pins(pinsLock_);
    pins_.sample(io_);
    pins_.rearm(io_);
    return kIOReturnSuccess;
}

bool PianoFingerprint::nativeAksBegin(biometric::AksContext &out) {
    out = {};
    sm8750bio::Event event = {sm8750bio::Action::QueryState, 0, 0, 0, 0};
    wire::ScopedWipe<sm8750bio::Event> wipeEvent{event};
    if (!Bio::aks(event) || !event.session) return false;
    out.authorized = true;
    out.unlocked = (event.authenticator & sm8750bio::kStateUnlocked) != 0ULL;
    out.enrollActive = (event.authenticator & sm8750bio::kStateEnrollActive) != 0ULL;
    out.uid = event.uid;
    out.session = event.session;
    return true;
}

bool PianoFingerprint::nativeAksRemove(uint32_t fid) {
    if (!fid) return false;
    sm8750bio::Event revoke = {sm8750bio::Action::Remove, 0, fid, 0, 0};
    wire::ScopedWipe<sm8750bio::Event> wipeRevoke{revoke};
    return Bio::aks(revoke);
}

bool PianoFingerprint::nativeSendRemove(uint32_t fid) {
    if (!fid) return false;
    Lock lock(sessionLock_);
    if (!removalEpoch_ || removalEpoch_ != nativeEpoch_ || nativeRunning_ ||
        acquireNative() != kIOReturnSuccess || ensureNativeController() != kIOReturnSuccess) return false;
    return removeNativeFid(fid);
}

bool PianoFingerprint::nativeRemoveOrphan(uint64_t epoch, uint32_t fid) {
    Lock lock(sessionLock_);
    // Cancellation may advance nativeEpoch_, but only the worker that issued
    // DbSave can compensate, while it still owns the same native operation.
    if (!nativeRunning_ || nativeOp_.epoch != epoch || nativeOp_.kind != NativeOp::Kind::Enroll ||
        !fid || nativeOp_.savedFid != fid) return false;
    nativeOp_.savedFid = 0;
    return removeNativeFid(fid);
}

bool PianoFingerprint::removeNativeFid(uint32_t fid) {
    {
        Lock pins(pinsLock_);
        if (!fid || stopping_ || powerTransition_ || !systemOn_ || ownerKind_ != OwnerKind::Native ||
            !sensorReady_ || !qtee_.controller()) return false;
    }
    uint8_t buf[0xccu] = {};
    wire::put32(buf + 0x6cu, native::kGoodixGroup);
    wire::put32(buf + 0x70u, fid);
    PianoFpSendResponse resp = {};
    const IOReturn rc = qtee_.sendKernel(PianoFpRemoveTemplate, buf, sizeof(buf),
                                         continuousMs() % 86400000ULL, resp, nullptr);
    const bool ok = rc == kIOReturnSuccess && resp.payloadBytes == sizeof(buf) &&
                    resp.qtee.ready && qtee_.controller() && !resp.qtee.scmStatus && !resp.qtee.qteeResult &&
                    !resp.refusalStatus && !resp.commandStatus && !buf[0];
    wire::wipe(buf, sizeof(buf));
    return ok;
}

bool PianoFingerprint::nativeReconnect(uint64_t epoch) {
    Lock lock(sessionLock_);
    {
        Lock pins(pinsLock_);
        if (!nativeRunning_ || nativeOp_.epoch != epoch || !nativeOp_.savedFid || stopping_ ||
            ownerKind_ != OwnerKind::Native || !systemOn_ || powerTransition_) return false;
    }
    qtee_.invalidateController();
    return ensureNativeController() == kIOReturnSuccess;
}

void PianoFingerprint::nativeClearReceipt(uint64_t epoch) {
    Lock lock(sessionLock_);
    Lock pins(pinsLock_);
    if (ownerKind_ != OwnerKind::Native) return;
    if (epoch != nativeEpoch_) return;
    bio_.nativeCancel();
}

IOReturn PianoFingerprint::startNativeEnroll(uint32_t userId, uint64_t epoch) {
    if (!nativeCall_) return kIOReturnOffline;
    AppleBiometricServices *services = nullptr;
    {
        Lock lock(sessionLock_);
        {
            Lock pins(pinsLock_);
            if (epoch <= nativeEpoch_) return kIOReturnAborted;
            if (nativeRunning_ || removalEpoch_) return kIOReturnBusy;
        }
        IOReturn rc = acquireNative();
        if (rc != kIOReturnSuccess) return rc;
        rc = ensureNativeController();
        if (rc != kIOReturnSuccess) {
            releaseNative();
            return rc;
        }
        biometric::AksContext aks = {};
        wire::ScopedWipe<biometric::AksContext> wipeAks{aks};
        if (!nativeAksBegin(aks) || aks.uid != userId || !aks.unlocked || !aks.enrollActive) {
            releaseNative();
            return kIOReturnNotPermitted;
        }
        bool aborted = false;
        {
            Lock pins(pinsLock_);
            if (epoch <= nativeEpoch_ || powerTransition_ || !systemOn_) {
                aborted = true;
            } else {
                bio_.nativeCancel();
                nativeCancelRequested_ = false;
                nativePaused_ = false;
                nativeEpoch_ = epoch;
                nativeOp_ = {};
                nativeOp_.kind = NativeOp::Kind::Enroll;
                nativeOp_.userId = userId;
                nativeOp_.epoch = epoch;
                nativeRunning_ = true;
                services = bioServices_;
            }
        }
        if (aborted) {
            releaseNative();
            return kIOReturnAborted;
        }
    }
    if (services) services->setSensorReady(epoch, true);
    thread_call_enter(nativeCall_);
    return kIOReturnSuccess;
}

IOReturn PianoFingerprint::continueNativeEnroll() {
    Lock pins(pinsLock_);
    if (stopping_) return kIOReturnOffline;
    if (nativePaused_) {
        nativePaused_ = false;
        IOLockWakeup(pinsLock_, &pins_, false);
    }
    return kIOReturnSuccess;
}

IOReturn PianoFingerprint::startNativeMatch(uint32_t userId, uint32_t flags,
                                            const uint8_t *acmCtx, uint32_t acmCtxLen,
                                            const mesawire::IdentityV1 *selected,
                                            uint32_t selectedCount, uint64_t epoch) {
    if (!nativeCall_) return kIOReturnOffline;
    if (acmCtxLen > mesawire::kAcmContextMaxSize || selectedCount > mesawire::kMaxIdentityCount) {
        return kIOReturnBadArgument;
    }
    // Validate and immediately wipe ACM context copy (not used until ACM Option B).
    if (acmCtxLen > 0u) {
        if (!acmCtx) return kIOReturnBadArgument;
        uint8_t localAcm[mesawire::kAcmContextMaxSize] = {};
        memcpy(localAcm, acmCtx, acmCtxLen);
        wire::wipe(localAcm, sizeof(localAcm));
    }
    AppleBiometricServices *services = nullptr;
    {
        Lock lock(sessionLock_);
        {
            Lock pins(pinsLock_);
            if (epoch <= nativeEpoch_) return kIOReturnAborted;
            if (nativeRunning_ || removalEpoch_) return kIOReturnBusy;
        }
        IOReturn rc = acquireNative();
        if (rc != kIOReturnSuccess) return rc;
        rc = ensureNativeController();
        if (rc != kIOReturnSuccess) {
            releaseNative();
            return rc;
        }
        biometric::AksContext aks = {};
        wire::ScopedWipe<biometric::AksContext> wipeAks{aks};
        if (!nativeAksBegin(aks) || (userId != mesawire::kNoCatacombAllUsers && aks.uid != userId)) {
            releaseNative();
            return kIOReturnNotPermitted;
        }
        uint64_t challenge = 0;
        do {
            read_random(&challenge, static_cast<unsigned int>(sizeof(challenge)));
        } while (!challenge);
        bool aborted = false;
        {
            Lock pins(pinsLock_);
            if (epoch <= nativeEpoch_ || powerTransition_ || !systemOn_) {
                wire::wipe(&challenge, sizeof(challenge));
                aborted = true;
            } else {
                bio_.nativeCancel();
                nativeCancelRequested_ = false;
                nativePaused_ = false;
                nativeEpoch_ = epoch;
                nativeOp_ = {};
                nativeOp_.kind = NativeOp::Kind::Match;
                nativeOp_.userId = userId;
                nativeOp_.flags = flags;
                nativeOp_.challenge = challenge;
                nativeOp_.epoch = epoch;
                nativeOp_.selectedCount = selectedCount;
                if (selectedCount > 0u && selected) {
                    memcpy(nativeOp_.selected, selected, selectedCount * sizeof(mesawire::IdentityV1));
                }
                wire::wipe(&challenge, sizeof(challenge));
                nativeRunning_ = true;
                services = bioServices_;
            }
        }
        if (aborted) {
            releaseNative();
            return kIOReturnAborted;
        }
    }
    if (services) services->setSensorReady(epoch, true);
    thread_call_enter(nativeCall_);
    return kIOReturnSuccess;
}

IOReturn PianoFingerprint::cancelNativeOp(uint64_t epoch, bool forRemoval) {
    {
        Lock lock(sessionLock_);
        {
            Lock pins(pinsLock_);
            if (stopping_) return kIOReturnOffline;
            if (epoch <= nativeEpoch_) return kIOReturnAborted;
            if (removalEpoch_) return kIOReturnBusy;
            nativeEpoch_ = epoch;
            nativeCancelRequested_ = true;
            nativePaused_ = false;
            if (ownerKind_ == OwnerKind::Native) bio_.nativeCancel();
            IOLockWakeup(pinsLock_, &pins_, false);
            if (forRemoval) {
                if (ownerKind_ == OwnerKind::RouteB || owner_) return kIOReturnExclusiveAccess;
                removalEpoch_ = epoch;
            }
        }
        if (!nativeRunning_ && !forRemoval) releaseNative();
    }
    if (forRemoval) {
        // A worker can still be recording a committed Bind. Drain it before
        // snapshotting FIDs, without holding sessionLock_ across the wait.
        Lock pins(pinsLock_);
        while (nativeRunning_) IOLockSleep(pinsLock_, &pins_, THREAD_UNINT);
    }
    return kIOReturnSuccess;
}

void PianoFingerprint::finishRemoval(uint64_t epoch) {
    Lock lock(sessionLock_);
    if (removalEpoch_ != epoch) return;
    releaseNative();
    removalEpoch_ = 0;
}

bool PianoFingerprint::nativeIsCancelled(uint64_t epoch) {
    Lock pins(pinsLock_);
    return stopping_ || nativeCancelRequested_ || !systemOn_ || powerTransition_ ||
           !sensorReady_ || ownerKind_ != OwnerKind::Native || epoch != nativeEpoch_;
}

bool PianoFingerprint::nativeRearm(uint64_t epoch, uint32_t &count, uint32_t &level,
                                   uint32_t &flags, uint32_t &gen) {
    Lock pins(pinsLock_);
    if (stopping_ || nativeCancelRequested_ || !systemOn_ || powerTransition_ ||
        !sensorReady_ || ownerKind_ != OwnerKind::Native || epoch != nativeEpoch_) {
        return false;
    }
    pins_.sample(io_);
    pins_.rearm(io_);
    count = pins_.count;
    level = pins_.level;
    flags = pins_.armed ? uint32_t(PianoFpIrqArmed) : 0u;
    gen = generation_;
    IOLockWakeup(pinsLock_, &pins_, false);
    return true;
}

bool PianoFingerprint::nativeWaitIrq(uint64_t epoch, uint32_t lastCount, uint32_t timeoutMs,
                                     uint32_t &count, uint32_t &level, uint32_t &flags, uint32_t &gen) {
    if (timeoutMs > PIANO_FP_IRQ_WAIT_MAX_MS) return false;
    Lock pins(pinsLock_);
    const uint32_t startGen = generation_;
    const uint64_t expires = native::addDeadline(continuousMs(), timeoutMs);
    for (;;) {
        if (stopping_ || nativeCancelRequested_ || !systemOn_ || powerTransition_ ||
            !sensorReady_ || ownerKind_ != OwnerKind::Native || epoch != nativeEpoch_) {
            return false;
        }
        if (pins_.sample(io_)) IOLockWakeup(pinsLock_, &pins_, false);
        if (pins_.count != lastCount || generation_ != startGen) break;
        const uint64_t now = continuousMs();
        if (now >= expires) {
            count = pins_.count;
            level = pins_.level;
            flags = PianoFpIrqTimedOut | (pins_.armed ? uint32_t(PianoFpIrqArmed) : 0u);
            gen = generation_;
            return true;
        }
        const uint64_t remain = expires - now;
        const uint32_t pollPeriod = pins_.level ? kPollActivePeriodMs : kPollIdlePeriodMs;
        const uint32_t interval = pins_.armed && remain > pollPeriod ? pollPeriod : uint32_t(remain);
        uint64_t deadline = 0;
        clock_interval_to_deadline(interval, NSEC_PER_MSEC, &deadline);
        if (IOLockSleepDeadline(pinsLock_, &pins_, deadline, THREAD_INTERRUPTIBLE) == THREAD_INTERRUPTED) {
            return false;
        }
    }
    count = pins_.count;
    level = pins_.level;
    flags = (pins_.count != lastCount ? uint32_t(PianoFpIrqChanged) : 0u) |
            (pins_.armed ? uint32_t(PianoFpIrqArmed) : 0u);
    gen = generation_;
    return true;
}

bool PianoFingerprint::nativeWaitContinue(uint64_t epoch, uint32_t timeoutMs) {
    Lock pins(pinsLock_);
    nativePaused_ = true;
    const uint64_t expires = native::addDeadline(continuousMs(), timeoutMs);
    while (nativePaused_) {
        if (stopping_ || nativeCancelRequested_ || !systemOn_ || powerTransition_ ||
            ownerKind_ != OwnerKind::Native || epoch != nativeEpoch_) {
            nativePaused_ = false;
            return false;
        }
        const uint64_t now = continuousMs();
        if (now >= expires) {
            nativePaused_ = false;
            return false;
        }
        const uint64_t rem = expires - now;
        const uint32_t interval = rem > 200u ? 200u : uint32_t(rem);
        uint64_t deadline = 0;
        clock_interval_to_deadline(interval, NSEC_PER_MSEC, &deadline);
        if (IOLockSleepDeadline(pinsLock_, &pins_, deadline, THREAD_INTERRUPTIBLE) == THREAD_INTERRUPTED) {
            nativePaused_ = false;
            return false;
        }
    }
    return true;
}

bool PianoFingerprint::nativeBeginSession(uint64_t epoch, uint32_t cmd, uint32_t userId,
                                          bool requireExactUid) {
    Lock lock(sessionLock_);
    if (nativeIsCancelled(epoch)) return false;
    bio_.begin(cmd, generation_, Bio::aks);
    if (cmd == PianoFpEnrollStart) {
        if (bio_.stage != Bio::Started || (requireExactUid && bio_.event.uid != userId)) {
            bio_.nativeCancel();
            return false;
        }
        return true;
    }
    if (cmd == PianoFpEnrollStep) return bio_.stage == Bio::Enrolling;
    if (cmd == PianoFpEnrollFinish) return bio_.stage == Bio::Captured || bio_.stage == Bio::Finished;
    if (cmd == PianoFpIdentify) {
        if (bio_.stage != Bio::Identifying || (requireExactUid && bio_.event.uid != userId)) {
            bio_.nativeCancel();
            return false;
        }
        return true;
    }
    return true;
}

bool PianoFingerprint::nativeBindSession(uint64_t epoch, uint32_t fid) {
    Lock lock(sessionLock_);
    if (nativeIsCancelled(epoch) ||
        bio_.stage != Bio::Finished || bio_.event.fid != fid || bio_.generation != generation_) {
        bio_.nativeCancel();
        return false;
    }
    bio_.event.action = sm8750bio::Action::Bind;
    const bool ok = Bio::aks(bio_.event);
    bio_.clear();
    return ok;
}

bool PianoFingerprint::nativeVerifyReceipt(uint64_t epoch, uint64_t challenge,
                                           uint32_t fid, uint32_t userId) {
    Lock lock(sessionLock_);
    const bool ok = !nativeIsCancelled(epoch) &&
                    bio_.stage == Bio::Matched && bio_.generation == generation_ &&
                    Bio::receiptFresh(bio_.issued, continuousMs()) &&
                    bio_.challenge == challenge && bio_.event.fid == fid &&
                    bio_.event.uid == userId;
    if (!ok) bio_.nativeCancel();
    return ok;
}

bool PianoFingerprint::nativeSendCmd(uint64_t epoch, uint32_t cmd, uint8_t *payload, uint32_t bytes,
                                     uint32_t &cmdStatus, bool &stale, bool useBio, bool allowCleanup) {
    cmdStatus = 0;
    stale = false;
    Lock lock(sessionLock_);
    if (stopping_ || ownerKind_ != OwnerKind::Native || !sensorReady_ ||
        !qtee_.controller() || (!allowCleanup && cmd != PianoFpCancel && nativeIsCancelled(epoch))) {
        return false;
    }
    if (allowCleanup && (cmd != PianoFpListTemplates || !nativeRunning_ ||
                         nativeOp_.epoch != epoch || !nativeOp_.savedFid)) return false;
    if (cmd == PianoFpDbSave) {
        if (!nativeRunning_ || nativeOp_.epoch != epoch || bytes != 0x78u ||
            bio_.stage != Bio::Finished || !bio_.event.fid ||
            wire::get32(payload + 0x70u) != bio_.event.fid) return false;
        nativeOp_.savedFid = bio_.event.fid;
    }
    if (useBio && cmd == PianoFpCancel) bio_.begin(PianoFpCancel, generation_, Bio::aks);
    PianoFpSendResponse resp = {};
    const IOReturn rc = qtee_.sendKernel(cmd, payload, bytes, continuousMs() % 86400000ULL,
                                         resp, useBio ? &bio_ : nullptr);
    const bool ok = rc == kIOReturnSuccess && resp.payloadBytes == bytes &&
                    resp.qtee.ready && !resp.qtee.scmStatus && !resp.qtee.qteeResult &&
                    !resp.refusalStatus && qtee_.controller();
    cmdStatus = resp.commandStatus;
    stale = payload[0] != 0;
    if (!ok || stale || generation_ != bio_.generation) {
        if (useBio) bio_.nativeCancel();
    } else if (useBio && cmd == PianoFpServiceIrq && bio_.stage == Bio::Matched) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(Bio::kReceiptMs, NSEC_PER_MSEC, &deadline);
        thread_call_enter1_delayed(expiry_, nullptr, deadline);
    }
    return ok;
}

void PianoFingerprint::nativeWorker(thread_call_param_t context, thread_call_param_t) {
    static_cast<PianoFingerprint *>(context)->runNativeWorker();
}

void PianoFingerprint::runNativeWorker() {
    NativeOp op = {};
    AppleBiometricServices *services = nullptr;
    {
        Lock lock(sessionLock_);
        op = nativeOp_;
        services = bioServices_;
    }
    wire::ScopedWipe<NativeOp> wipeOp{op};
    if (!services || op.kind == NativeOp::Kind::None) {
        Lock lock(sessionLock_);
        Lock pins(pinsLock_);
        wire::wipe(&nativeOp_, sizeof(nativeOp_));
        nativeRunning_ = false;
        IOLockWakeup(pinsLock_, &pins_, false);
        return;
    }

    auto status = native::OpStatus::NoMemory;
    uint8_t *irqBuf = static_cast<uint8_t *>(IOMallocData(native::kGoodixIrqPayloadSize));
    auto *snapshot = static_cast<native::NativeState *>(IOMallocData(sizeof(native::NativeState)));
    if (irqBuf && snapshot) {
        snapshot->wipeAll();
        uint32_t activeCount = 0;
        (void)services->copyNativeIdentities(snapshot->identities, activeCount, snapshot->lockout);

        struct WorkerCtx {
            PianoFingerprint *self;
            AppleBiometricServices *services;
            uint64_t epoch;
            bool inCleanup;
            // Terminal match callbacks can reuse the worker's IRQ allocation.
            // A second allocation failure must not suppress the final result.
            uint8_t *resultBuf;
        } ctx = {this, services, op.epoch, false, irqBuf};

        native::Transport t = {};
        t.ctx = &ctx;
        t.irqBuf = irqBuf;
        t.send = [](void *p, uint32_t cmd, uint8_t *payload, uint32_t bytes,
                    uint32_t &cmdStatus, bool &stale) {
            auto *c = static_cast<WorkerCtx *>(p);
            const bool useBio = cmd != PianoFpListTemplates && cmd != PianoFpRemoveTemplate;
            return c->self->nativeSendCmd(c->epoch, cmd, payload, bytes, cmdStatus, stale,
                                          useBio, c->inCleanup && cmd == PianoFpListTemplates);
        };
        t.rearm = [](void *p, native::IrqInfo &out) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeRearm(c->epoch, out.count, out.level, out.flags, out.generation);
        };
        t.waitIrq = [](void *p, uint32_t lastCount, uint32_t timeoutMs, native::IrqInfo &out) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeWaitIrq(c->epoch, lastCount, timeoutMs,
                                          out.count, out.level, out.flags, out.generation);
        };
        t.cancelRequested = [](void *p) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeIsCancelled(c->epoch);
        };
        t.waitContinue = [](void *p, uint32_t timeoutMs) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeWaitContinue(c->epoch, timeoutMs);
        };
        t.beginSession = [](void *p, uint32_t cmd, uint32_t userId, bool requireExactUid) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeBeginSession(c->epoch, cmd, userId, requireExactUid);
        };
        t.bindSession = [](void *p, uint32_t fid) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeBindSession(c->epoch, fid);
        };
        t.verifyReceipt = [](void *p, uint64_t challenge, uint32_t fid, uint32_t userId) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeVerifyReceipt(c->epoch, challenge, fid, userId);
        };
        t.clearReceipt = [](void *p) {
            auto *c = static_cast<WorkerCtx *>(p);
            c->self->nativeClearReceipt(c->epoch);
        };
        t.reconnect = [](void *p) {
            auto *c = static_cast<WorkerCtx *>(p);
            if (!c->self->nativeReconnect(c->epoch)) return false;
            c->inCleanup = true;
            return true;
        };
        t.removeOrphan = [](void *p, uint32_t fid) {
            auto *c = static_cast<WorkerCtx *>(p);
            return c->self->nativeRemoveOrphan(c->epoch, fid);
        };
        t.randomBytes = [](void *, uint8_t *out, size_t n) {
            read_random(out, static_cast<unsigned int>(n));
        };
        t.nowMs = [](void *) { return continuousMs(); };
        t.nowNs = [](void *) { return continuousNs(); };
        t.onStatus = [](void *p, uint64_t ordinal) {
            auto *c = static_cast<WorkerCtx *>(p);
            c->services->onNativeStatus(c->epoch, ordinal);
        };
        t.onProgress = [](void *p, uint32_t percent) {
            auto *c = static_cast<WorkerCtx *>(p);
            c->services->onNativeProgress(c->epoch, percent);
        };
        t.onEnrolled = [](void *p, const native::NativeIdentity &id) {
            auto *c = static_cast<WorkerCtx *>(p);
            c->services->onNativeEnrolled(c->epoch, id);
        };
        t.onMatched = [](void *p, const native::NativeIdentity &id, uint64_t tsNs) {
            auto *c = static_cast<WorkerCtx *>(p);
            c->services->onNativeMatched(c->epoch, id, tsNs, c->resultBuf);
        };
        t.onNoMatch = [](void *p, uint32_t userId, bool lockedOut, uint64_t tsNs) {
            auto *c = static_cast<WorkerCtx *>(p);
            c->services->onNativeNoMatch(c->epoch, userId, lockedOut, tsNs, c->resultBuf);
        };

        if (op.kind == NativeOp::Kind::Enroll) {
            native::NativeIdentity enrolled = {};
            status = native::runEnroll(t, op.userId, activeCount, enrolled);
            wire::wipe(&enrolled, sizeof(enrolled));
        } else {
            native::MatchRequest req = {};
            req.active = true;
            req.processedFlags = op.flags;
            req.userId = op.userId;
            req.challenge = op.challenge;
            req.selectedCount = op.selectedCount;
            if (op.selectedCount > 0u) {
                memcpy(req.selected, op.selected, op.selectedCount * sizeof(mesawire::IdentityV1));
            }
            status = native::runMatch(t, *snapshot, req);
            req.clear();
        }
    }
    if (irqBuf) {
        wire::wipe(irqBuf, native::kGoodixIrqPayloadSize);
        IOFreeData(irqBuf, native::kGoodixIrqPayloadSize);
    }
    if (snapshot) {
        snapshot->wipeAll();
        IOFreeData(snapshot, sizeof(native::NativeState));
    }

    bool ready = false;
    {
        Lock lock(sessionLock_);
        {
            Lock pins(pinsLock_);
            wire::wipe(&nativeOp_, sizeof(nativeOp_));
            nativeRunning_ = false;
            nativePaused_ = false;
            ready = status == native::OpStatus::Ok && bio_.stage == Bio::Matched &&
                    ownerKind_ == OwnerKind::Native && systemOn_ && !powerTransition_ &&
                    !nativeCancelRequested_ && !stopping_ && sensorReady_;
            IOLockWakeup(pinsLock_, &pins_, false);
        }
        if (!ready) releaseNative();
    }
    services->onNativeFinished(op.epoch, status, ready);
}
