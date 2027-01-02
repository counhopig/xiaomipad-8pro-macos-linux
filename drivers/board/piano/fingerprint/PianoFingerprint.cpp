// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprint.cpp
#include "PianoFingerprint.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include "PianoFingerprintMesa.h"
#include "PianoBiometricSensor.h"
#include "PianoBiometricServices.h"
#include <Sm8750PowerContract.h>
#include <Sm8750RpmhAbi.h>
#include <CmdDb.h>
#include <pexpert/pexpert.h>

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
        if (expiry_) {
            mesa_ = publishMesa(PE_boot_args());
            if (mesa_) {
                bioSensor_ = startBiometricSensor(this, PE_boot_args());
                bioServices_ = bioSensor_ ? startBiometricServices(this, PE_boot_args()) : nullptr;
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
    {
        Lock lock(sessionLock_);
        Lock pins(pinsLock_);
        stopping_ = true;
        owner_ = nullptr;
        parkSensor();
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
    stopBiometricServices(bioServices_);
    stopBiometricSensor(bioSensor_);
    if (expiry_) thread_call_cancel_wait(expiry_);
    detachMesa(mesa_);
    IOService::stop(provider);
}

void PianoFingerprint::free() {
    stopBiometricServices(bioServices_);
    stopBiometricSensor(bioSensor_);
    detachMesa(mesa_);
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
    bio_.clear();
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
    if (!on) bio_.clear();
    systemOn_ = on;
    if (!on && !stopping_ && sleepWake_ && owner_ && powered_ && sensorReady_ && qtee_.controller()) {
        if (!sleepArmed_) pins_.rearm(io_);
        sleepArmed_ = true;
    } else if (!on || stopping_) {
        parkSensor();
    } else if (sleepArmed_) {
        pins_.sample(io_);
        sleepArmed_ = false;
    } else if (owner_ && !sensorReady_) {
        restoreSensor(true);
    }
    powerTransition_ = false;
    IOLockWakeup(pinsLock_, &pins_, false);
}

void PianoFingerprint::powerWorker(thread_call_param_t context, thread_call_param_t param) {
    auto *self = static_cast<PianoFingerprint *>(context);
    {
        Lock lock(self->sessionLock_);
        self->applyPower(reinterpret_cast<uintptr_t>(param) == sm8750power::kOn);
    }
    self->acknowledgeSetPowerState();
}

IOReturn PianoFingerprint::setPowerState(unsigned long state, IOService *) {
    {
        Lock lock(pinsLock_);
        if (stopping_) return sm8750power::kAckNow;
        powerTransition_ = true;
        IOLockWakeup(pinsLock_, &pins_, false);
    }
    if (!IOLockTryLock(sessionLock_)) {
        thread_call_enter1(powerCall_, reinterpret_cast<void *>(uintptr_t(state)));
        return 30000000; // microseconds, with explicit acknowledgment by powerWorker
    }
    applyPower(state == sm8750power::kOn);
    IOLockUnlock(sessionLock_);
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
    if (owner_) return kIOReturnExclusiveAccess;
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
    const uint64_t expires = sm8750irq::nowMs() + wait->timeoutMs;
    for (;;) {
        if (owner_ != client || stopping_) return kIOReturnOffline;
        if (!systemOn_ || powerTransition_ || !sensorReady_) return kIOReturnNotReady;
        if (pins_.sample(io_)) IOLockWakeup(pinsLock_, &pins_, false);
        if (pins_.count != wait->lastCount || generation_ != generation) break;
        const uint64_t now = sm8750irq::nowMs();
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
    Lock lock(self->sessionLock_);
    auto &bio = self->bio_;
    if (bio.stage == Bio::Matched && sm8750irq::nowMs() - bio.issued >= Bio::kReceiptMs) bio.clear();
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
        if (!bio_.consume(*static_cast<const PianoFpBioRequest *>(in), generation_, sm8750irq::nowMs(), event) ||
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
