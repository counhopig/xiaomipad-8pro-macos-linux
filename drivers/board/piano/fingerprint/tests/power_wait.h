// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside fingerprint_host.cpp's anonymous namespace after MockPins.
// A cooperative scheduler hands control to PM only when the driver drops
// pinsLock_ in IOLockSleepDeadline. No wall clock, polling or thread races.
using IOReturn = int;
using thread_call_param_t = void *;
struct IOService {};
enum { kIOReturnSuccess, kIOReturnOffline, kIOReturnNotReady, kIOReturnBadArgument,
       kIOReturnAborted, kIOReturnNotFound, THREAD_INTERRUPTIBLE, THREAD_INTERRUPTED,
       kIOReturnNotPrivileged, kIOReturnUnsupported, kIOClientPrivilegeAdministrator,
       kIOReturnNoMemory, kIOReturnVMError, kIOReturnNotPermitted };
struct PianoFingerprint;
using task_t = int;
using OSObject = void;
using IOExternalMethodDispatch = void;
struct IOExternalMethodArguments {
    unsigned scalarInputCount, scalarOutputCount, asyncWakePort;
    void *structureInputDescriptor, *structureOutputDescriptor;
    unsigned structureInputSize, structureOutputSize;
    void *structureInput, *structureOutput;
};
struct PianoFingerprintUserClient {
    task_t task_ = 1;
    inline static bool root = false;
    PianoFingerprint *service_ = nullptr;
    bool isInactive() { return false; }
    task_t current_task() { return 1; }
    static int clientHasPrivilege(int, int) { return root ? kIOReturnSuccess : kIOReturnNotPrivileged; }
    int externalMethod(uint32_t, IOExternalMethodArguments *, void *, void *, void *);
};
namespace sm8750power { constexpr int kOff = 0, kOn = 1, kAckNow = 0; }

struct IOLock {
    bool held = false, signaled = false;
    void *waiter = nullptr;
    std::function<void()> onSleep;
};
void IOLockLock(IOLock *l) { assert(!l->held); l->held = true; }
void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; }
bool IOLockTryLock(IOLock *l) {
    if (l->held) return false;
    IOLockLock(l);
    return true;
}
void IOLockWakeup(IOLock *l, void *event, bool) {
    assert(l->held);
    if (event == l->waiter) l->signaled = true;
}
constexpr unsigned NSEC_PER_MSEC = 1000000;
void clock_interval_to_deadline(unsigned ms, unsigned scale, uint64_t *deadline) {
    assert(scale == NSEC_PER_MSEC);
    *deadline = sm8750irq::nowMs() + ms;
}
int IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int mode) {
    assert(mode == THREAD_INTERRUPTIBLE && event && !l->waiter && l->onSleep);
    assert(deadline > sm8750irq::nowMs());
    l->waiter = event;
    l->signaled = false;
    auto schedule = std::exchange(l->onSleep, {});
    IOLockUnlock(l);
    schedule();
    IOLockLock(l);
    if (!l->signaled) sm8750irq::clockMs = deadline;
    l->waiter = nullptr;
    return 0;
}

struct PowerCall { bool queued = false; void *param = nullptr; };
void thread_call_enter1(PowerCall *call, void *param) {
    assert(!call->queued);
    *call = {true, param};
}
void IOSleep(unsigned) {}
uint32_t findRail() { return 0x100; }
int rpmhWriteActive(const uint32_t *, const uint32_t *values, unsigned n) {
    assert((n == 1 && !values[0]) || (n == 3 && values[2] == 1));
    return 0;
}

#include "transport.h"

struct AppleBiometricServices {
    unsigned sleepCancels = 0;
    uint64_t onSleepCancel() { return ++sleepCancels; }
    void setSensorReady(uint64_t, bool) {}
};
struct PianoFingerprint {
    enum class OwnerKind : uint8_t { None, RouteB, Native };
    IOLock session, pins;
    IOLock *sessionLock_ = &session, *pinsLock_ = &pins;
    PowerCall worker, *powerCall_ = &worker;
    PianoFingerprintUserClient client, *owner_ = &client;
    OwnerKind ownerKind_ = OwnerKind::RouteB;
    AppleBiometricServices *bioServices_ = nullptr;
    bool nativeActive_ = false, nativeRunning_ = false, nativeCancelRequested_ = false, nativePaused_ = false;
    uint64_t nativeEpoch_ = 0;
    uint64_t removalEpoch_ = 0;
    void releaseNative() {
        IOLockLock(pinsLock_);
        if (ownerKind_ == OwnerKind::Native) {
            bio_.nativeCancel();
            ownerKind_ = OwnerKind::None;
            nativeActive_ = false;
            parkSensor();
        }
        IOLockUnlock(pinsLock_);
    }
    GoodixPins pins_;
    struct : MockPins {
        unsigned reads = 0;
        uint32_t readIrq(uint32_t reg) { ++reads; return MockPins::readIrq(reg); }
    } io_;
    Qtee qtee_;
    bool mesa_ = false;
    uint64_t expiry_ = 0;
    void releaseClient(PianoFingerprintUserClient *);
    IOReturn reset(const PianoFpResetRequest &, PianoFpIrqStatus &);
    void fillInfo(PianoFpInfo &) { assert(false); }
    void publishDiag() {}
    static void expireReceipt(void *, void *);
    IOReturn send(const PianoFpSendRequestData &, PianoFpSendResponse &);
    IOReturn method(PianoFingerprintUserClient *, uint32_t, const void *, void *);
    pianofp::Bio bio_;
    uint32_t generation_ = 0, rail_ = 0;
    int powerError_ = 0;
    bool powered_ = false, railVoted_ = false, sensorReady_ = false;
    bool systemOn_ = false, stopping_ = false, powerTransition_ = false;
    bool sleepWake_ = false, sleepArmed_ = false;
    unsigned acks = 0;
    void acknowledgeSetPowerState() { assert(!session.held && !pins.held); ++acks; }
    bool restoreSensor(bool);
    void parkSensor();
    void finishPower(AppleBiometricServices *services);
    void applyPower(bool);
    static void powerWorker(thread_call_param_t, thread_call_param_t);
    IOReturn setPowerState(unsigned long, IOService *);
    void fillIrq(PianoFpIrqStatus &, uint32_t = 0);
    IOReturn irqMethod(PianoFingerprintUserClient *, uint32_t, const PianoFpIrqWaitRequest *, PianoFpIrqStatus &);
};

#include <FingerprintMethods.inc>
#include <FingerprintClient.inc>

void testSleepDuringWait(bool busy) {
    PianoFingerprint d;
    PianoFpIrqStatus status{};
    auto rearm = [&] { return d.irqMethod(&d.client, PianoFpIrqRearm, nullptr, status); };
    auto wait = [&](uint32_t ms) {
        const PianoFpIrqWaitRequest request{status.count, ms};
        return d.irqMethod(&d.client, PianoFpIrqWait, &request, status);
    };
    auto idle = [&] {
        assert(!d.session.held && !d.pins.held && !d.pins.waiter && !d.pins.onSleep);
        assert(!d.worker.queued && !d.powerTransition_);
    };
    assert(d.setPowerState(1, nullptr) == sm8750power::kAckNow);
    assert(rearm() == kIOReturnSuccess && (status.flags & PianoFpIrqArmed));
    const auto gen = status.generation;
    const auto before = sm8750irq::nowMs();
    if (busy) IOLockLock(&d.session);
    d.pins.onSleep = [&] {
        assert(!d.pins.held && d.pins.waiter == &d.pins_);
        const auto rc = d.setPowerState(0, nullptr);
        assert(d.pins.signaled && !d.pins.held);
        assert(d.worker.queued == busy && d.powerTransition_ == busy);
        assert(busy ? rc > 0 : rc == sm8750power::kAckNow);
    };
    assert(wait(1000) == kIOReturnNotReady && sm8750irq::nowMs() == before);
    assert(!d.pins.held && !d.pins.waiter);
    if (busy) {
        assert(d.session.held && !d.acks && d.powered_);
        IOLockUnlock(&d.session);
        d.worker.queued = false;
        d.powerWorker(&d, d.worker.param);
        assert(d.acks == 1);
    }
    idle();
    assert(!d.systemOn_ && !d.powered_ && !d.sensorReady_ && !d.railVoted_);
    assert(!d.pins_.armed && !(d.io_.reset[1] & kOutputHigh));
    assert(!(d.io_.irq[2] & (kCfgEnable | kCfgWakeupEnable)));
    assert(d.qtee_.invalidations == 1 && d.generation_ == gen + 1);
    const auto writes = d.io_.writes.size();
    const auto reads = d.io_.reads;
    d.io_.irq[3] = 1; // stale latch while parked
    assert(wait(1000) == kIOReturnNotReady && rearm() == kIOReturnNotReady);
    assert(d.io_.reads == reads && d.io_.writes.size() == writes);
    idle();

    assert(d.setPowerState(1, nullptr) == sm8750power::kAckNow);
    assert(d.systemOn_ && d.powered_ && d.sensorReady_ && d.railVoted_);
    assert(!d.pins_.armed && !d.io_.irq[3] && (d.io_.reset[1] & kOutputHigh));
    assert(rearm() == kIOReturnSuccess && status.generation == gen + 2 && !status.count);
    assert(wait(0) == kIOReturnSuccess && (status.flags & PianoFpIrqTimedOut));
    d.pins.onSleep = [&] { d.io_.irq[3] = 1; }; // next poll sees a fresh edge
    assert(wait(1000) == kIOReturnSuccess && status.flags == PianoFpIrqChanged && status.count == 1);
    assert(sm8750irq::nowMs() == before + kPollIdlePeriodMs);
    idle();
}

void testFingerprintWake() {
    using namespace sm8750irq::tlmm;
    PianoFingerprint d;
    d.sleepWake_ = true;
    d.applyPower(true);
    const auto gen = d.generation_;
    d.io_.irq[3] = 1;
    d.io_.writes.clear();
    d.applyPower(false);
    assert(d.sleepArmed_ && d.powered_ && d.sensorReady_ && d.railVoted_);
    assert(d.io_.writes.size() == 2 && !d.io_.irq[3]);
    assert((d.io_.irq[2] & kCfgOwned) == intrCfg(0, Trigger::rising, false));
    d.io_.irq[3] = 1; // short pulse, already low at resume
    d.applyPower(false); // duplicate notification must not discard it
    d.applyPower(true);
    assert(!d.sleepArmed_ && !d.io_.irq[3] && d.pins_.count == 1);
    assert(!d.qtee_.invalidations && d.generation_ == gen);
    d.applyPower(false);
    d.applyPower(true); // another wake source, no new pulse
    assert(d.pins_.count == 1 && d.generation_ == gen);

    for (int missing = 0; missing < 4; ++missing) {
        PianoFingerprint cold;
        cold.applyPower(true);
        cold.sleepWake_ = missing != 0;
        if (missing == 1) cold.owner_ = nullptr;
        if (missing == 2) cold.qtee_.ready = false;
        if (missing == 3) cold.sensorReady_ = false;
        cold.applyPower(false);
        assert(!cold.sleepArmed_ && !cold.powered_ && !cold.railVoted_);
        assert(cold.qtee_.invalidations == 1 && cold.generation_ == gen + 1);
        if (cold.sleepWake_) assert(!(cold.io_.irq[2] & kCfgRawStatus));
    }
}
