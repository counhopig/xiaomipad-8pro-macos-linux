// SPDX-License-Identifier: BSD-2-Clause-Patent
// PMIC GLINK client for the Qualcomm OPLUS battery manager, UCSI PPM, and USBC_PAN port notifications.
// The ADSP service owns the DSP, transport, and charger-domain discovery.
#include "PianoPowerBoard.h"
#include "PowerSource.h"
#include "PowerHidSensor.h"
#include "Sm8750AdspContract.h"
#include <Sm8750BoardTemps.h>
#include <Sm8750UsbcContract.h>
#include "UsbcObservation.h"
#include "PortEvents.h"
#include "UsbcPan.h"
#include "ChargeModel.h"
#include "ChargeControls.h"
#include "AppleSMCBridge.h"
#include "SmcChargeLimit.h"
#include "Sm8750PowerState.h"
#include "PumpLink.h"
#include "PenLink.h"
#include "WakeLink.h"
#include "UsbcWake.h"
#if PIANO_POWER_USE_BQ27Z561
#include "Bq27z561Gauge.h"
#include "McaControl.h"
#include "McaUsbCProbe.h"
#include "Sm8750PowerContract.h"
#include "pump/Sc8541Probe.h"
#include <libkern/c++/OSString.h>
#include <Sm8750TlmmPins.h>
#include "McaPump.h"
#endif
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>

namespace pianopower {
using sm8750usbc::UsbcPresence;
using sm8750usbc::UsbcRole;
using sm8750power::ChargeConfigStore;
using sm8750power::ChargeRequestSnapshot;
using sm8750power::LifecycleController;
using sm8750power::PowerLifecycle;
using sm8750power::StopPlan;
#if PIANO_POWER_USE_BQ27Z561
using sm8750power::McaProfile;
using sm8750power::McaUsbCProbe;
#endif
constexpr uint32_t pdUp = 0x1fffffff;
constexpr unsigned slots = 32;
struct Frame {
#if PIANO_POWER_USE_BQ27Z561
    uint64_t at;
    uint32_t drops;
#endif
    uint32_t epoch, pd, size;
    uint8_t bytes[SM8750_CONTRACT_REQUEST_MAX];
};
struct Runtime {
    IOService *service;
    Sm8750AdspChannel *channel;
    IOLock *lock;
    LifecycleController lifecycle;
    uint8_t workerExitWait;
    bool registered, up, wake;
    uint32_t epoch, head, count, dropped;
    Frame inbox[slots];
#if PIANO_POWER_USE_BQ27Z561
    // All accesses under lock, including from the DSP and PM callbacks.
    McaUsbCProbe::NormalGet normalGet;
    McaUsbCProbe::Reply probeReply;
    McaTicket ticket;
    uint32_t events, controls, permitEpoch, permitPd, unsentRaise;
    bool joined, running, supervised, pumpBusy;
    bool shutdownPending, verifyVbus, rollbackOnly;
    uint64_t releasedAt;
    bool sleepHandover, sleepAllowCharge, wakeReset;
    uint32_t sleepIclMa, sleepFccMa, sleepEvent;
    uint64_t resumeAt;
#endif
};
static Runtime runtime;
static bool portEvents;
#if PIANO_POWER_USE_BQ27Z561
static McaMode mode;
static bool cpBootOn;
static McaPump mcaPump;
static McaReadings lastMcaReadings;
static McaThermalHistory thermalHistory;
static bool hasLastMcaReadings;
static uint32_t lastMcaReadingsGeneration, lastMcaReadingsEvent;
static uint64_t lastMcaReadingsAt;
static McaProtection lastHealth;
static bool hasLastHealth;
static uint64_t lastHealthAt;
static void clearLastMcaReadings() {
    hasLastMcaReadings = false;
    lastMcaReadingsGeneration = lastMcaReadingsEvent = 0;
    lastMcaReadingsAt = 0;
}
#endif
// Single owner for charge limit, CHLS byte 1, manual bypass, input suspend, pdStop,
// and refresh requests; serialized under runtime.lock with a lock-free SMC mirror.
static ChargeConfigStore chargeConfig;
static uint64_t asleep;            // s2idle time; the charge model runs on awake time
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR || PIANO_POWER_USE_BQ27Z561
static IOPMDriverAssertionID awake; // held while the AP supervises a charge
#endif
static uint64_t relinkAt, relinkMs; // UCSI quarantine recovery
static uint32_t relinks;
// Published copy of runtime.lock for cross-driver readers (Sm8750UsbcObservation,
// PumpLink, PenLink, AppleSMCBridge). Cleared on stop() so new callers return early;
// runtime.lock itself is NEVER freed once exposed so in-flight readers and ADSP
// callbacks (which have no close/unregister API) cannot hit a freed lock.
static IOLock *snapshotLock;
static Sm8750UsbcObservation observation;
static uint32_t observationGeneration;
static uint32_t observationPD;
// The charge pump driver's side (PumpLink.h). The wake-up is set without a lock, so the pump can attach before this
// driver starts; the rest is under runtime.lock.
struct PumpLinkState {
    sm8750power::WakeLinkState wakeLink;
    PumpStatus status;             // the session's last report: Facts::pump
    bool recheck;                  // a report changed or asked for a model run
    PumpFeed feed;                 // what the pump gets back
    uint64_t gaugeAt;              // when the oldest of the feed's gauge values was read
    PumpPower power;
};
static PumpLinkState pumpLink;
// The pen charger driver's side (PenLink.h). Wake callback uses lock-free atomics like pumpLink;
// bridge state lives under runtime.lock and is driven solely by worker().
struct PenLinkState {
    sm8750power::WakeLinkState wakeLink;
    PenHboostBridge bridge;
};
static PenLinkState penLink;
static sm8750usbc::UsbcWakeSlot usbcWake;
static sm8750usbc::UsbcWakeTracker usbcWakeTracker;
static uint32_t gI2c5Busy = 0;

// Serializes shared i2c5 (GPIO 52/53) accesses between Pack A BQ27Z561 and SC8541 probe on piano.
extern "C" void piano_power_i2c5_lock(void) {
    while (__atomic_exchange_n(&gI2c5Busy, 1u, __ATOMIC_ACQUIRE) != 0u) IOSleep(1);
}
extern "C" void piano_power_i2c5_unlock(void) {
    __atomic_store_n(&gI2c5Busy, 0u, __ATOMIC_RELEASE);
}
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR || PIANO_POWER_USE_BQ27Z561
// While a pump session is wanted or closing the battery manager is read this often: the session takes the gauge
// on its 250 ms tick (sc8547a's attach work) and counts a reading older than 1 s as failed.
constexpr uint64_t pumpPeriodMs = 250;
#endif

extern "C" void sm8750_usbc_observation(Sm8750UsbcObservation *out) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    *out = {};
    if (!lock) return;
    uint32_t pd;
    if (sm8750_qrtr_charger_pd(&pd) != pdUp) return;
    IOLockLock(lock);
    if (runtime.lifecycle.acceptsRequests() && runtime.up && pd == observationPD) *out = observation;
    IOLockUnlock(lock);
}

// Every field, so a change of any reaches the other side: a field added to ChargePump.h is added here too.
static void wakePump() {
    pumpLink.wakeLink.notify();
}
extern "C" bool piano_power_pump_attach(void (*wake)(void *), void *ctx) {
    return pumpLink.wakeLink.attach(wake, ctx);
}
extern "C" void piano_power_pump_detach(void) {
    if (!pumpLink.wakeLink.detachBounded([](uint32_t us) { IODelay(us); },
                                         [](uint32_t ms) { IOSleep(ms); })) {
        IOLog("PianoPower: pump wake detach timed out after %u ms with %u call(s) in flight\n",
              sm8750power::kWakeDetachTimeoutMs,
              __atomic_load_n(&pumpLink.wakeLink.calls, __ATOMIC_SEQ_CST));
    }
}
static void wakePen() {
    penLink.wakeLink.notify();
}
extern "C" bool piano_power_pen_attach(void (*wake)(void *), void *ctx) {
    return penLink.wakeLink.attach(wake, ctx);
}
extern "C" void piano_power_pen_detach(void) {
    if (!penLink.wakeLink.detachBounded([](uint32_t us) { IODelay(us); },
                                        [](uint32_t ms) { IOSleep(ms); })) {
        IOLog("PianoPower: pen wake detach timed out after %u ms with %u call(s) in flight\n",
              sm8750power::kWakeDetachTimeoutMs,
              __atomic_load_n(&penLink.wakeLink.calls, __ATOMIC_SEQ_CST));
    }
}
extern "C" bool sm8750_usbc_wake_attach(void (*wake)(void *), void *ctx) {
    return usbcWake.attach(wake, ctx);
}

static uint64_t uptimeMs() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
static void signal() {
    runtime.wake = true;
    IOLockWakeup(runtime.lock, &runtime.wake, true);
}
static IOLock *loadRuntimeLock() {
    return __atomic_load_n(&runtime.lock, __ATOMIC_ACQUIRE);
}
static IOLock *acquireRuntimeLock() {
    IOLock *lock = loadRuntimeLock();
    if (lock) return lock;
    IOLock *fresh = IOLockAlloc();
    if (!fresh) return nullptr;
    IOLock *expected = nullptr;
    if (__atomic_compare_exchange_n(&runtime.lock, &expected, fresh, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return fresh;
    }
    IOLockFree(fresh);
    return expected;
}
static ChargeRequestSnapshot readChargeRequest() {
    IOLock *lock = loadRuntimeLock();
    if (!lock) return chargeConfig.snapshot();
    IOLockLock(lock);
    const ChargeRequestSnapshot snap = chargeConfig.snapshot();
    IOLockUnlock(lock);
    return snap;
}
static bool setSmcChargeLimit(unsigned percent, uint8_t flags) {
    if (!sm8750power::validSmcChargeLimit(percent)) return false;
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    if (!lock) return false;
    IOLockLock(lock);
    if (!runtime.lifecycle.acceptsRequests()) {
        IOLockUnlock(lock);
        return false;
    }
    const bool ok = chargeConfig.setSmcLimit(percent, flags);
    if (ok) signal();
    IOLockUnlock(lock);
    return ok;
}
static unsigned chargeLimitNow() {
    return sm8750power::unpackSmcChargeState(chargeConfig.smcChargeStateAtomic()).limit;
}
static void applyControls(const ControlRequest &r) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    if (!runtime.lifecycle.acceptsRequests()) {
        IOLockUnlock(lock);
        return;
    }
    const bool withdraw = chargeConfig.applyControlUpdate(
        r.limit, unsigned(r.limitValue),
        r.bypass, r.bypassValue != 0,
        r.suspend, r.suspendValue != 0);
#if PIANO_POWER_USE_BQ27Z561
    // Only inputSuspend requires immediate control withdrawal; limit/bypass take effect
    // seamlessly on the next poll without dropping an active 9 V / ICL session.
    if (withdraw) { ++runtime.events; ++runtime.controls; }
#else
    (void)withdraw;
#endif
    signal();
    IOLockUnlock(lock);
}
extern "C" void piano_power_pump_sync(const PumpStatus *status, bool recheck, PumpFeed *out) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    *out = {};
    out->gaugeAgeMs = UINT32_MAX;
    if (!lock) return;
    const uint64_t now = uptimeMs();
    IOLockLock(lock);
    if (!runtime.lifecycle.acceptsRequests()) {
        IOLockUnlock(lock);
        return;
    }
    // A changed report or the session's request runs the model at once (a refresh cycle, then a decision).
    if (recheck || *status != pumpLink.status) {
        pumpLink.recheck = true;
        signal();
    }
    pumpLink.status = *status;
    *out = pumpLink.feed;
    if (out->gaugeKnown)
        out->gaugeAgeMs = now - pumpLink.gaugeAt < UINT32_MAX ? uint32_t(now - pumpLink.gaugeAt) : UINT32_MAX;
    IOLockUnlock(lock);
}
extern "C" void piano_power_pump_power(const PumpPower *power) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    if (runtime.lifecycle.acceptsRequests()) pumpLink.power = *power;
    IOLockUnlock(lock);
}
extern "C" uint32_t piano_power_pen_hboost_request(uint8_t code) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    if (!lock) return 0;
    IOLockLock(lock);
    if (!runtime.lifecycle.acceptsRequests()) {
        IOLockUnlock(lock);
        return 0;
    }
    const uint32_t seq = penLink.bridge.submit(code);
    signal();
    IOLockUnlock(lock);
    return seq;
}
extern "C" void piano_power_pen_hboost_state(PenHboostState *out) {
    IOLock *lock = __atomic_load_n(&snapshotLock, __ATOMIC_ACQUIRE);
    *out = {};
    if (!lock) return;
    IOLockLock(lock);
    if (runtime.lifecycle.acceptsRequests()) *out = penLink.bridge.snapshot();
    IOLockUnlock(lock);
}
static void link(void *, int up) {
    IOLock *lock = loadRuntimeLock();
    if (!lock) return;
    IOLockLock(lock);
    if (!runtime.lifecycle.acceptsCallbacks()) {
        IOLockUnlock(lock);
        return;
    }
    if (runtime.up != bool(up)) {
        runtime.up = up; ++runtime.epoch;
#if PIANO_POWER_USE_BQ27Z561
        ++runtime.events;
#endif
    }
    signal();
    IOLockUnlock(lock);
}
static void receive(void *, const uint8_t *bytes, uint32_t size) {
    IOLock *lock = loadRuntimeLock();
    if (!bytes || size < 12 || size > sizeof(Frame::bytes) || !lock) return;
    uint32_t owner = pbat_le32(bytes), generation;
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    const bool wanted = (owner == PBM_OWNER || owner == SM8750_CONTRACT_OWNER ||
                         (portEvents && owner == USBC_PAN_OWNER) || owner == kPenHboostOwner);
#else
    // The shared 0x800a owner carries MCA replies and independent port changes.
    bool wanted = owner == SM8750_CONTRACT_OWNER || (portEvents && owner == USBC_PAN_OWNER);
#if PIANO_POWER_USE_BQ27Z561
    wanted = wanted || McaInput::accepts(bytes, size, mode != McaMode::Off) || McaInput::notified(bytes, size) ||
             (mode == McaMode::Active && McaControl::answer(bytes, size));
#endif
#endif
#if PIANO_POWER_USE_BQ27Z561 && !PIANO_POWER_ALLOW_OPLUS_BATTMGR
    const bool get = owner == PBM_OWNER && pbat_le32(bytes+8) == 1;
    if (!wanted && !get) return;
#else
    if (!wanted) return;
#endif
    if (sm8750_qrtr_charger_pd(&generation) != pdUp) return;
    IOLockLock(lock);
    if (!runtime.lifecycle.acceptsCallbacks()) {
        IOLockUnlock(lock);
        return;
    }
#if PIANO_POWER_USE_BQ27Z561
#if !PIANO_POWER_ALLOW_OPLUS_BATTMGR
    const auto route = get ? runtime.probeReply.route(runtime.normalGet,runtime.epoch,generation,bytes,size,uptimeMs())
                           : McaUsbCProbe::Reply::Inbox;
    if (route != McaUsbCProbe::Reply::Inbox) {
        if (runtime.up && route == McaUsbCProbe::Reply::Captured) signal();
        IOLockUnlock(lock);
        return;
    }
    if (!wanted) { IOLockUnlock(lock); return; }
#endif
    // Invalidate before enqueue. The worker removes an event from the ring
    // before dispatching it, and a full ring may never dispatch it at all.
    if (mode == McaMode::Active && (!runtime.up || runtime.count == slots || owner == USBC_PAN_OWNER ||
        McaInput::notified(bytes,size) || (owner == SM8750_CONTRACT_OWNER &&
        pbat_le32(bytes+8) == SM8750_CONTRACT_NOTIFY))) ++runtime.events;
#endif
    if (runtime.up && runtime.count < slots) {
        Frame &f = runtime.inbox[(runtime.head + runtime.count++) % slots];
#if PIANO_POWER_USE_BQ27Z561
        f.at = uptimeMs();
        f.drops = runtime.dropped;
#endif
        f.epoch = runtime.epoch; f.pd = generation; f.size = size;
        memcpy(f.bytes, bytes, size);
    } else ++runtime.dropped;
    signal();
    IOLockUnlock(runtime.lock);
}

struct Session {
    uint32_t epoch, pd, completed, decided, decideAfter, setDone;
    // The slow fields are read once a minute; the last good value stands.
    bool cyclesKnown, authKnown;
    int32_t cycles, auth, hmac;
    bool ready, subscribe, awaitingSubscription, readingPdos, attemptedPdos, firstQuery;
    uint64_t deadline, refresh, slowRefresh, contractRefresh;
    uint64_t readAt[PbmFields];    // when each battery manager field was last answered
    PbmState battery;
    Sm8750ChargeContract contract;
    UsbcPanState port;
    ChargeModel model;  // Keep last. A charger reset clears only the preceding fields.
};
static Session session;
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
static bool usbDecided;            // the model has decided on the USB fields: its online stands for the source
#endif
#if PIANO_POWER_USE_BQ27Z561
static McaInput busInput;
static McaProfile mcaProfile;
#if !PIANO_POWER_ALLOW_OPLUS_BATTMGR
static McaUsbCProbe usbProbe;
#endif
static McaPolicy policy;
static McaControl control;
static uint32_t reviewedEvent, seenControls, floorEvent;
static uint64_t raiseUntil, floorUntil;
static bool controlChanged;
static bool receiveControlLocked(const uint8_t *p, unsigned n, uint64_t now);
static bool isFloorWrite(uint32_t prop, uint32_t val);
static bool needsRollbackLocked();
static bool active() { return mode == McaMode::Active; }
static McaDecision decision{};
static uint32_t reviewedGeneration, reviewedDrops;
static uint64_t reviewedAt;
static bool reviewing() { return mode != McaMode::Off && mcaProfile.isOs4(); }
static uint64_t directGaugeRefresh;
static bool publishedRating;
static bool polledOnline;
static constexpr uint64_t kDirectGaugePeriodMs = 5000;
#endif

static void flag(const char *key, bool value) {
    runtime.service->setProperty(key, value ? kOSBooleanTrue : kOSBooleanFalse);
}
static void number(const char *key, uint64_t value, unsigned bits = 32) {
    runtime.service->setProperty(key, value, bits);
}
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
static void clearMeasurements();
static Facts facts(uint64_t now);
#endif
static void connector(uint64_t now, Sm8750ChargeContract &c = session.contract);
#if PIANO_POWER_USE_BQ27Z561
// One registry object per result, so a reason never describes a different limit.
static void reportPolicy(McaDecision result, const McaReadings *m = nullptr,
                         const McaProtection *health = nullptr,
                         const ChargeRequestSnapshot *reqPtr = nullptr) {
    if (mode == McaMode::Off) return;
    const ChargeRequestSnapshot reqSnap = reqPtr ? *reqPtr : readChargeRequest();
    if (m && hasLastMcaReadings) thermalHistory.review(uptimeMs(), result);
    if (active() && m) control.recordBus(result, *m, session.contract, uptimeMs(), reviewedEvent);
    if (!m) policy.clearReport();
    if (!result.safe) policy.invalidate();
    if (active() && (control.blocked() || control.recovering())) result.next = 0;
    decision = result;
    static const char *inhibitedBy;
    if (!control.blocked()) inhibitedBy = nullptr;
    if (control.blocked() && !inhibitedBy)
        inhibitedBy = result.fault ? result.reason : "exchange";
    {
        static const char *lastReason, *lastState;
        static unsigned lastExp, lastTgt, lastReq;
        static char traceBuf[1024];
        static size_t traceLen;
        const char *st = active() ? control.state() : "observe";
        const unsigned curIcl = m ? m->icl : 0;
        if (result.reason != lastReason || st != lastState || control.expected() != lastExp ||
            control.target() != lastTgt || (m && curIcl != lastReq)) {
            lastReason = result.reason; lastState = st; lastExp = control.expected();
            lastTgt = control.target();
            if (m) lastReq = curIcl;
            char line[128];
            int n = m ? snprintf(line, sizeof(line), "%s/%s e=%u hv=%u t=%u pd=%u icl=%u mv=%u ma=%u; ",
                                 st, result.reason ? result.reason : "-", control.expected(), control.hvVoltage()/1000,
                                 m->type, unsigned(session.contract.pd),
                                 m->icl, m->uv/1000, m->ua/1000)
                      : snprintf(line, sizeof(line), "%s/%s* e=%u hv=%u pd=%u; ",
                                 st, result.reason ? result.reason : "-", control.expected(), control.hvVoltage()/1000,
                                 unsigned(session.contract.pd));
            if (n > 0) {
                size_t add = size_t(n) < sizeof(line) ? size_t(n) : sizeof(line) - 1;
                if (traceLen + add >= sizeof(traceBuf)) {
                    size_t drop = (traceLen + add + 1) - sizeof(traceBuf);
                    if (drop < traceLen) {
                        memmove(traceBuf, traceBuf + drop, traceLen - drop);
                        traceLen -= drop;
                    } else traceLen = 0;
                }
                memcpy(traceBuf + traceLen, line, add);
                traceLen += add;
                traceBuf[traceLen] = 0;
                runtime.service->setProperty("McaTrace", traceBuf);
                if ((session.contract.rdo && session.contract.rdo != 0x1304b12cu) ||
                    (session.contract.connected && session.contract.sink && !session.contract.pd)) {
                    static char extTrace[1024];
                    static size_t extLen;
                    if (extLen + add >= sizeof(extTrace)) {
                        size_t drop = (extLen + add + 1) - sizeof(extTrace);
                        if (drop < extLen) {
                            memmove(extTrace, extTrace + drop, extLen - drop);
                            extLen -= drop;
                        } else extLen = 0;
                    }
                    memcpy(extTrace + extLen, line, add);
                    extLen += add;
                    extTrace[extLen] = 0;
                    runtime.service->setProperty("McaExtTrace", extTrace);
                }
            }
        }
    }
    OSDictionary *d = OSDictionary::withCapacity(27);
    auto put = [&](const char *key, unsigned value) {
        OSNumber *n = OSNumber::withNumber(value, 32);
        if (n) { d->setObject(key,n); n->release(); }
    };
    if (d) {
        auto text = [&](const char *key, const char *value) {
            OSString *s = OSString::withCString(value);
            if (s) { d->setObject(key,s); s->release(); }
        };
        auto history = [&](const char *key, const McaThermalHistory::Source &s) {
            if (!s.sampled) return;
            char line[192];
            snprintf(line, sizeof(line), "pd=%u entries=%u exits=%u durationMs=%llu peakValid=%u "
                     "peakDeciC=%d enable=%u status=%u", unsigned(s.pd), s.entries, s.exits,
                     (unsigned long long)s.duration(uptimeMs()), unsigned(s.havePeak), s.peakDeciC,
                     s.enable, s.status);
            text(key, line);
        };
        history("ThermalBypass", thermalHistory.current);
        history("PreviousThermalBypass", thermalHistory.previous);
        text("Mode",active() ? "active" : "observe");
        text("ProfileSource",mcaProfile.sourceName());
        if (active()) {
            text("State",control.state());
            text("HvMode",hvKindName(control.activeHvKind()));
            put("ExpectedMa",control.expected());
            put("TargetMa",control.target());
            put("HvMv",control.hvVoltage());
            put("HvOwned",control.isHvOwned());
            put("HvFailed",control.isHvFailed());
            put("PpsFailed",control.isPpsFailed());
            put("FccMa",control.fccCurrent());
            put("BypassActive",control.isBypassOwned());
            put("BypassFailed",control.isBypassFailed());
            text("BypassReason",result.bypassReason ? result.bypassReason : "none");
            put("ChargeLimitPct",reqSnap.limitPct);
            put("ManualBypass",reqSnap.manualBypass);
            put("Supervised",control.dirty());
            put("Unanswered",control.unanswered());
            put("Inhibited",control.blocked());
            const auto &bus = control.busRecovery();
            if (bus.fault) {
                char line[224];
                snprintf(line, sizeof(line), "%s uv=%u ua=%u expectedMa=%u capMa=%u mode=%s "
                         "event=%u seq=%u gen=%u atMs=%llu", bus.fault, bus.uv, bus.ua, bus.expected,
                         bus.cap, hvKindName(bus.kind), bus.event, bus.seq, bus.generation, (unsigned long long)bus.at);
                text("FirstBusFault", line);
                put("BusRecoveryAttempted", bus.attempted);
            }
            put("BoardCfgDone",mcaPump.boardDone());
            put("BoardCfgTries",mcaPump.boardTries());
            if (control.blocked() && inhibitedBy) text("InhibitedBy",inhibitedBy);
        }
        text("Reason",result.reason);
        put("CeilingMa",result.ceiling);
        put("NextMa",result.next);
        if (m && result.safe && result.fixed9Object && !control.busy()) {
            put("Fixed9Object",result.fixed9Object);
            put("Fixed9Ma",result.fixed9Ma);
        }
        if (m) {
            if (health) health->reportGuards(*m,put);
            policy.reportModel(put);
            put("RequestedMa",m->icl); put("AiclRaw",m->aicl);
            put("BusMv",m->uv/1000); put("BusMa",m->ua/1000);
            if (result.demandMinMa) put("DemandMinMa",result.demandMinMa);
            put("Status",m->status); put("Enabled",m->enable);
            put("AiclEnabled",m->aiclOn); put("Suspended",m->suspend);
        }
    }
    if (!d || !runtime.service->setProperty("PianoChargePolicy",d))
        runtime.service->removeProperty("PianoChargePolicy");
    if (d) d->release();
}
#endif
static void reset(uint32_t epoch, uint32_t pd, bool ready) {
    // A new charger service generation cleared the firmware's own state; a
    // rebuilt channel only lost the replies in flight.
    if (pd != session.pd) session.model.firmwareReset();
    else session.model.transportReset();
#if PIANO_POWER_USE_BQ27Z561
    if (pd && pd != session.pd) mcaPump.setBoardGeneration(pd);
#endif
    bzero(&session, offsetof(Session, model));
    relinkAt = 0;
    session.epoch = epoch; session.pd = pd; session.ready = ready;
    piano_battery_init(&session.battery);
    sm8750_contract_init(&session.contract);
    sm8750_contract_allow_firmware_pdos(&session.contract, 1);
    sm8750_contract_link(&session.contract, ready);
    session.contract.connector = PIANO_UCSI_CONNECTOR;
    session.port.enable = ready && portEvents;
    ++observationGeneration;
    session.subscribe = ready; session.firstQuery = true;
    flag("ChargerServiceReady", ready);
    flag("TelemetryValid", false);
    flag("ConnectorStatusKnown", false); flag("AdapterContractKnown", false);
    number("ChannelGeneration", epoch); number("ChargerGeneration", pd);
    number("BatteryFieldsValid", 0, 64);
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    clearMeasurements();
#else
    sm8750power::updateBatteryHid(runtime.service, nullptr);
#endif
    connector(uptimeMs());
    flag("FirstQueryQueued", false); flag("FirstScalarReply", false);
    runtime.service->removeProperty("LastValidSampleUptimeMS");
#if PIANO_POWER_USE_BQ27Z561
    IOLockLock(runtime.lock);
#if !PIANO_POWER_ALLOW_OPLUS_BATTMGR
    runtime.normalGet = {};
    runtime.probeReply = {};
#endif
    mcaProfile.observeDigest(sm8750_adsp_metadata_sha256());
    IOLockUnlock(runtime.lock);
#if !PIANO_POWER_ALLOW_OPLUS_BATTMGR
    usbProbe.reset(runtime.service,ready,sm8750_adsp_metadata_sha256(),snprintf);
#endif
    busInput.source.revoke(session.contract);
    policy.resetLink();
    clearLastMcaReadings();
    reportPolicy({ready ? reviewing() ? "source" : "firmware" : "offline"});
    busInput.cancel(session.contract);
    directGaugeRefresh = 0;
    publishedRating = false;
    polledOnline = false;
#else
    invalidate();
#endif
    IOLockLock(runtime.lock);
    const bool penChanged = penLink.bridge.onReset(pd, ready);
    IOLockUnlock(runtime.lock);
    if (penChanged) wakePen();
}
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
static void field(const char *name, int f, bool isSigned = false) {
    const PbmState &b = session.battery;
    if (!pagani_bm_has(&b, f)) { runtime.service->removeProperty(name); return; }
    if (isSigned) number(name, (uint64_t)(int64_t)b.value[f], 64);
    else number(name, (uint32_t)b.value[f]);
}
static const struct { const char *name; int id; bool signedValue; } measurements[] = {
    {"PackCapacityHundredthPercent", PbmCapacity, false},
    {"PackVoltageUV", PbmVoltage, false},
    {"PackDischargeCurrentUA", PbmCurrent, true},
    {"PackChargeCounterUAH", PbmChargeCounter, false},
    {"PackTemperatureCentiC", PbmTemperature, true},
    {"BatteryStatus", PbmStatus, false},
    {"BatteryHealth", PbmHealth, false},
    {"ChargeType", PbmChargeType, false},
    {"ChargingEnabled", PbmChargeEnable, false},
    {"ExternalOnline", PbmUsbOnline, false},
    {"VBUSMicrovolts", PbmUsbVoltage, false},
    {"IBUSMicroamps", PbmUsbCurrent, true},
    {"USBCurrentMaxUA", PbmUsbCurrentMax, false},
    {"USBInputLimitRaw", PbmUsbInputLimit, false},
    {"USBType", PbmUsbType, false},
    {"USBAdapterType", PbmUsbAdapter, false},
    {"USBRealType", PbmUsbRealType, false},
    {"FirmwareChargeLimitUA", PbmChargeLimit, false},
    {"PPSStatusRaw", PbmUsbPpsStatus, false},
    {"PPSGrantMA", PbmUsbPpsMax, false},
};
static void clearMeasurements() {
    for (const auto &f : measurements) runtime.service->removeProperty(f.name);
    runtime.service->removeProperty("NetChargeCurrentUA");
    runtime.service->removeProperty("PPSSourceMV"); runtime.service->removeProperty("PPSSourceMA");
}
// USB property 33, the PPS source's status as PD reports it: output voltage in 20 mV (bits 15:0) and current in
// 50 mA (bits 23:16), all ones when the source does not report it.
static void ppsStatus(const PbmState &b) {
    const uint32_t raw = uint32_t(b.value[PbmUsbPpsStatus]);
    const bool known = pagani_bm_has(&b, PbmUsbPpsStatus) && raw;
    if (known && (raw & 0xffff) != 0xffff) number("PPSSourceMV", (raw & 0xffff) * 20);
    else runtime.service->removeProperty("PPSSourceMV");
    if (known && ((raw >> 16) & 0xff) != 0xff) number("PPSSourceMA", ((raw >> 16) & 0xff) * 50);
    else runtime.service->removeProperty("PPSSourceMA");
}
#endif
static void connector(uint64_t now, Sm8750ChargeContract &c) {
    bool status = sm8750_contract_status_fresh(&c, now);
    bool known = sm8750_contract_fresh(&c, now);
    flag("ConnectorStatusKnown", status); flag("AdapterContractKnown", known);
    number("SourcePDOOrigin", c.pdo_origin); number("UCSIStage", c.stage); number("UCSIError", (uint32_t)c.last_error);
    number("UCSITimeouts", c.timeouts); number("UCSIReadReplies", c.read_replies);
    number("UCSIStatusUptimeMS", c.updated_ms, 64);
    if (status) {
        flag("USBConnected", c.connected); flag("USBSink", c.connected && c.sink);
        number("USBPowerOperationMode", sm8750_contract_power_mode(&c));
        number("ActiveRDO", c.rdo);
    } else {
        const char *keys[] = {"USBConnected", "USBSink", "USBPowerOperationMode", "ActiveRDO"};
        for (const char *key : keys)
            runtime.service->removeProperty(key);
    }
    if (known) {
        number("ContractMillivolts", c.mv); number("ContractMilliamps", c.ma);
        number("ContractPDOPosition", c.object);
    } else {
        runtime.service->removeProperty("ContractMillivolts"); runtime.service->removeProperty("ContractMilliamps");
        runtime.service->removeProperty("ContractPDOPosition");
    }
    if (status && c.pdos)
        runtime.service->setProperty("SourcePDOs", c.source_pdo, c.pdos*sizeof(c.source_pdo[0]));
    else runtime.service->removeProperty("SourcePDOs");
}
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
static void sample(uint64_t now) {
    PbmState &b = session.battery;
    number("BatteryFieldsValid", b.valid, 64); number("RefreshCycles", b.cycles_done);
    number("BatteryReplies", b.responses); number("BatteryErrors", b.errors);
    number("BatteryTimeouts", b.timeouts); number("IgnoredBatteryMessages", b.ignored);
    flag("NotificationAcknowledged", b.enabled); number("Notifications", b.notifications);
    for (const auto &f : measurements) field(f.name, f.id, f.signedValue);
    if (pagani_bm_has(&b, PbmCurrent)) number("NetChargeCurrentUA", -(int64_t)b.value[PbmCurrent], 64);
    else runtime.service->removeProperty("NetChargeCurrentUA");
    ppsStatus(b);
    connector(now);
    const ChargeModel &m = session.model;
    const Levers::Applied &enable = m.levers.applied[ChgEn];
    const uint64_t clock = now - asleep;
    ChargeView view;
    // A source the model holds through its reset stays online until it has been without power for 3 s.
    view.modelKnown = usbDecided;
    view.online = m.online && !m.unpowered(clock);
    view.holding = m.holdSince && !m.unpowered(clock);
    view.limitHeld = m.held;
    static_assert(uint8_t(Supply::Base) == PathBase && uint8_t(Supply::Fixed9) == PathFixed9 &&
                  uint8_t(Supply::Pump) == PathPump && uint8_t(Supply::Pps) == PathPps &&
                  uint8_t(Supply::Qc9) == PathQc9, "ChargePath matches Supply::Path");
    view.path = m.online ? ChargePath(m.supply.path) : PathBase;
    view.svooc = m.online && m.supply.pump.evidence;
    view.pump = m.online && (m.supply.path == Supply::Pump || m.supply.path == Supply::Pps);
    if (view.pump) {
        IOLockLock(runtime.lock);
        view.pumpMv = pumpLink.power.vbusMv; view.pumpMa = pumpLink.power.ibusMa; view.pumpW = pumpLink.power.ratedW;
        IOLockUnlock(runtime.lock);
    }
    view.supervised = m.online && m.cell.phase != Cell::Off;
    view.full = m.full();
    view.enabled = enable.known ? enable.value == 1 : !pagani_bm_has(&b, PbmChargeEnable) || b.value[PbmChargeEnable];
    view.raised = m.raised(facts(now));
    view.mv = m.supply.raisedMv(m.fixedMv); view.ma = m.supply.lockedUA / 1000;
    bool valid = publish(runtime.service, b, session.contract, view, now);
    flag("TelemetryValid", valid);
    number("LastRefreshUptimeMS", now, 64);
    if (valid) {
        number("LastValidSampleUptimeMS", now, 64);
    }
}

static void dispatchPen(const Frame &f) {
    uint32_t retCode = 0;
    if (!decodePenHboostResp(f.bytes, f.size, &retCode)) return;
    IOLockLock(runtime.lock);
    const bool notify = penLink.bridge.onReply(retCode);
    IOLockUnlock(runtime.lock);
    if (notify) wakePen();
}
#endif

#if PIANO_POWER_USE_BQ27Z561
static bool inspectGuardLocked(const McaInput::GuardRead &, unsigned, const Frame *priorUcsi = nullptr);
static uint32_t checkBusSource(uint64_t now, const Frame *priorUcsi = nullptr) {
    IOLockLock(runtime.lock);
    const uint32_t lost = runtime.dropped;
    // Loss can advance the source generation. Honor replies queued before
    // that loss, accounting for an earlier UCSI frame already off the ring.
    const auto read = busInput.guardRead();
    if (read.drops != lost) inspectGuardLocked(read,runtime.count,priorUcsi);
    busInput.source.check(session.contract,now,lost);
    IOLockUnlock(runtime.lock);
    return lost;
}
#endif

#if PIANO_POWER_USE_BQ27Z561 && !PIANO_POWER_ALLOW_OPLUS_BATTMGR
// DSP thread. Revalidate the offer immediately before GLINK submission.
static int fillProbe(uint32_t token, uint8_t *out, uint32_t n) {
    uint32_t pd;
    auto *lock = loadRuntimeLock();
    if (!lock || sm8750_qrtr_charger_pd(&pd) != pdUp) return 0;
    IOLockLock(lock);
    if (!out) {
        auto &r = runtime.probeReply;
        if (r.id == token && !r.size) r.busy = true;
        IOLockUnlock(lock);
        return 0;
    }
    const bool valid = runtime.lifecycle.acceptsCallbacks() && runtime.up && !runtime.count &&
                       !runtime.sleepHandover && !runtime.pumpBusy && (!active() || runtime.running) &&
                       runtime.probeReply.fill(runtime.epoch,pd,token,out,n,uptimeMs());
    IOLockUnlock(lock);
    return valid;
}

// Worker thread, after control, source and telemetry.
static void serviceProbe(bool exclusive) {
    auto *lock = runtime.lock;
    auto &r = runtime.probeReply;
    IOLockLock(lock);
    bool changed = usbProbe.resume(r);
    const auto now = uptimeMs();
    // Retire replies from a previous contract before collecting, even when exclusive.
    changed |= usbProbe.observe(r,session.contract,now);
    changed |= usbProbe.collect(r,now);
    const bool linkClean = runtime.up && runtime.epoch == session.epoch && !runtime.count;
    const bool idle = linkClean && (!active() || runtime.running) && !runtime.sleepHandover && !runtime.pumpBusy;
    const auto profileEvent = mcaProfile.observeProbe(sm8750_adsp_metadata_sha256(),usbProbe,
                                                      session.contract,now,idle);
    if (profileEvent != McaProfile::Event::None && mode != McaMode::Off) {
        if (profileEvent == McaProfile::Event::Contradicted) {
            if (runtime.ticket.id &&
                (!isFloorWrite(runtime.ticket.prop, runtime.ticket.val) ||
                 (!control.recovering() && !control.isPumpOp()) || control.isSleepHandover()))
                runtime.ticket.until = 0;
            if (needsRollbackLocked()) runtime.rollbackOnly = true;
        }
        busInput.source.revoke(session.contract);
        busInput.cancel(session.contract);
        if (profileEvent == McaProfile::Event::PromotedOs4) {
            sm8750_contract_refresh(&session.contract);
            session.contractRefresh = 0;
            directGaugeRefresh = 0;
        }
        signal();
    }
    IOLockUnlock(lock);
    if (profileEvent != McaProfile::Event::None && mode != McaMode::Off) {
        if (profileEvent == McaProfile::Event::PromotedOs4) {
            IOLog("PianoPower: promoted MCA profile probe-os4\n");
            reportPolicy({"source"});
        } else {
            IOLog("PianoPower: revoked MCA profile after contradictory USB-C probe\n");
            reportPolicy(control.dirty() || control.busy() || control.sleepHandedOver()
                         ? McaDecision::inhibit("firmware") : McaDecision{"firmware"});
        }
    }
    if (idle && !exclusive && !control.busy() && !mcaPump.active() && !mcaPump.mippsBusy()) {
        const uint64_t started = uptimeMs();
        changed |= usbProbe.poll(busInput,started,[&](const uint8_t *p, unsigned n) {
            IOLockLock(lock);
            if (r.waking) { IOLockUnlock(lock); return -1; }
            r.arm(session.epoch,session.pd,p,started);
            const uint32_t token = r.id;
            IOLockUnlock(lock);
            int rc = sm8750_adsp_send_idle(runtime.channel,fillProbe,token,n);
            if (rc) {
                IOLockLock(lock);
                if (r.id == token) r = {};
                IOLockUnlock(lock);
            }
            return rc;
        });
    }
    if (changed) usbProbe.publish(runtime.service,snprintf);
}

// Publish rejected tuples separately. They must never populate SourcePDOs.
static void sourceTrace(uint64_t now, bool committed) {
    if (mode == McaMode::Off) return;
    static bool visible;
    const auto &source = busInput.source;
    if (visible && (committed || !source.current(session.contract,now))) {
        runtime.service->removeProperty("McaSourceTrace");
        visible = false;
    }
    if (committed) {
        char text[512];
        if (source.trace(session.contract,now,text,snprintf)) {
            visible = runtime.service->setProperty("McaSourceTrace",text);
            if (session.contract.rdo && session.contract.rdo != 0x1304b12cu)
                runtime.service->setProperty("McaExtSourceTrace",text);
        }
    }
}
#endif

static void dispatch(const Frame &f, uint64_t now) {
    if (f.epoch != session.epoch || f.pd != session.pd || !session.ready) return;
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    if (pbat_le32(f.bytes) == kPenHboostOwner) {
        dispatchPen(f);
        return;
    }
#endif
    Sm8750ChargeContract &c = session.contract;
#if PIANO_POWER_USE_BQ27Z561 && !PIANO_POWER_ALLOW_OPLUS_BATTMGR
    if (pbat_le32(f.bytes) == PBM_OWNER) {
        if (McaInput::notified(f.bytes, f.size)) {
            busInput.source.notifyRefresh(c);
            busInput.cancel(c);
            return;
        }
        if (active() && control.busy()) {
            IOLockLock(runtime.lock);
            const bool consumed = receiveControlLocked(f.bytes,f.size,now);
            // Stop may precede the first I2C tick. A reply received after
            // withdrawal cannot schedule a new voltage observation.
            if (consumed && runtime.ticket.pump && (!runtime.running || !runtime.joined ||
                !runtime.ticket.until || runtime.ticket.event != runtime.events ||
                chargeConfig.snapshot().stopRequested()))
                mcaPump.suppressReadback();
            if (consumed && runtime.ticket.id != control.request()) runtime.ticket = {};
            IOLockUnlock(runtime.lock);
            if (consumed) { controlChanged = true; return; }
        }
        busInput.receive(f.bytes, f.size, now);
        return;
    }
#endif
    if (pbat_le32(f.bytes) == USBC_PAN_OWNER) {
        if (usbc_pan_receive(&session.port, f.bytes, f.size) == UsbcPanNotified) {
#if PIANO_POWER_USE_BQ27Z561
            busInput.source.changed(c);
            busInput.cancel(c);
#endif
            sm8750_contract_refresh(&c);
            sm8750_port_publish(f.bytes, f.size);
        }
        return;
    }
    if (pbat_le32(f.bytes) == SM8750_CONTRACT_OWNER) {
#if PIANO_POWER_USE_BQ27Z561
        const auto prior = c.seq;
        checkBusSource(now,&f);
#endif
        int change = sm8750_contract_receive(&c, now, f.bytes, f.size);
#if PIANO_POWER_USE_BQ27Z561
        if (prior != c.seq) thermalHistory.observe(now, c);
        mcaPump.observeSource(c);
        if (prior != c.seq) sourceTrace(now,true);
        if (change < 0 || c.notify_pending) busInput.cancel(c);
        if (change == 2 && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE) publishedRating = true;
#endif
        if (change == 2 || change < 0) connector(now);
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    } else if (pbat_le32(f.bytes+8) == PIANO_READ_PDOS) {
        if (session.readingPdos) {
            session.readingPdos = false;
            if (c.stage == Sm8750ContractVerify && !c.wire)
                c.stage_pdos = piano_source_pdos(f.bytes, f.size, c.stage_pdo);
        }
    } else {
        PbmState &b = session.battery;
        uint32_t responses = b.responses;
        const unsigned asked = b.in_flight ? b.cursor : PbmFields;
        int result = piano_battery_receive(&b, f.bytes, f.size);
        if (asked < PbmFields && (result == PbmAnswer || result == PbmCycleDone) && pagani_bm_has(&b, asked))
            session.readAt[asked] = now;
        if (result == PbmEnabled) session.awaitingSubscription = false;
        // A sink on the port wants VBUS, or it is gone (qcom_battmgr notification 0x50/0x51).
        if (result == PbmNotified && (b.last_notification == PBM_NOTIFY_OTG_ENABLE || b.last_notification == PBM_NOTIFY_OTG_DISABLE))
            session.model.otgRequest = b.last_notification == PBM_NOTIFY_OTG_ENABLE;
        if (!responses && b.responses) {
            flag("FirstScalarReply", true); number("FirstReplyUptimeMS", now, 64);
            number("FirstReplyProperty", pbat_le32(f.bytes+12)); number("FirstReplyResult", pbat_le32(f.bytes+20));
        }
#endif
    }
}

#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
static Facts facts(uint64_t now) {
    const PbmState &b = session.battery;
    const Sm8750ChargeContract &c = session.contract;
    const int32_t *v = b.value;
    auto has = [&](int field) { return pagani_bm_has(&b, field) != 0; };
    Facts f;
    Session &s = session;
    if (has(PbmCycles) && v[PbmCycles] >= 0) { s.cycles = v[PbmCycles]; s.cyclesKnown = true; }
    if (has(PbmAuth) && has(PbmHmac)) { s.auth = v[PbmAuth]; s.hmac = v[PbmHmac]; s.authKnown = true; }
    // qcom_battmgr_buck_read: no voltage, an impossible capacity or the
    // firmware's invalid current is no sample.
    f.battery.known = has(PbmVoltage) && has(PbmCurrent) && has(PbmTemperature) && has(PbmCapacity) &&
        s.cyclesKnown && s.authKnown &&
        v[PbmVoltage] > 0 && v[PbmCapacity] >= 0 && v[PbmCapacity] <= 10000 && v[PbmCurrent] != INT32_MIN;
    f.battery.mv = v[PbmVoltage] / 1000;
    f.battery.ma = -v[PbmCurrent] / 1000;            // the firmware reports discharge positive
    f.battery.temp = v[PbmTemperature] / 10;         // 0.01 C
    f.battery.capacity = uint32_t(v[PbmCapacity]);
    f.battery.cycles = s.cycles;
    f.battery.qualified = s.auth == 1 && s.hmac == 1;
    f.battery.enableKnown = has(PbmChargeEnable); f.battery.enable = uint32_t(v[PbmChargeEnable]);
    f.battery.fccKnown = has(PbmChargeLimit); f.battery.fccUA = uint32_t(v[PbmChargeLimit]);
    f.battery.fccMaxKnown = has(PbmChargeLimitMax) && v[PbmChargeLimitMax] > 0;
    f.battery.fccMaxUA = uint32_t(v[PbmChargeLimitMax]);
    f.usb.known = has(PbmUsbOnline) && has(PbmUsbVoltage) && has(PbmUsbAdapter) && has(PbmUsbInputLimit);
    f.usb.online = v[PbmUsbOnline] != 0;
    f.usb.vbusUV = uint32_t(v[PbmUsbVoltage]);
    f.usb.adapterType = uint32_t(v[PbmUsbAdapter]);
    f.usb.iclUA = uint32_t(v[PbmUsbInputLimit]);
    f.usb.ibusKnown = has(PbmUsbCurrent); f.usb.ibusUA = v[PbmUsbCurrent];
    f.usb.realKnown = has(PbmUsbRealType); f.usb.realType = uint32_t(v[PbmUsbRealType]);
    f.usb.cidKnown = has(PbmUsbCid); f.usb.cid = uint32_t(v[PbmUsbCid]);
    f.usb.maxKnown = has(PbmUsbCurrentMax) && v[PbmUsbCurrentMax] > 0; f.usb.maxUA = uint32_t(v[PbmUsbCurrentMax]);
    f.usb.ppsMaxKnown = has(PbmUsbPpsMax);
    f.usb.ppsMaxMa = v[PbmUsbPpsMax] > 0 ? uint32_t(v[PbmUsbPpsMax]) : 0;
    IOLockLock(runtime.lock);
    f.pump = pumpLink.status;
    IOLockUnlock(runtime.lock);
    f.port.known = sm8750_contract_status_fresh(&c, now);
    if (f.port.known) {
        f.port.connected = c.connected; f.port.sink = c.sink; f.port.pd = c.pd;
        f.port.pdos = c.pdos < 7 ? c.pdos : 7;
        for (unsigned i = 0; i < f.port.pdos; ++i) f.port.pdo[i] = c.source_pdo[i];
    }
    const ChargeRequestSnapshot req = readChargeRequest();
    f.limit = req.limitPct;
    f.stop = req.pdStop;
    f.inputSuspend = req.inputSuspend;
    return f;
}

static void applied(OSDictionary *d, const char *key, Lever lever) {
    const Levers::Applied &a = session.model.levers.applied[lever];
    if (!a.known) return;
    if (OSNumber *n = OSNumber::withNumber(a.value, 32)) { d->setObject(key, n); n->release(); }
}
static void telemetry(uint64_t clock) {
    const ChargeModel &m = session.model;
    OSDictionary *d = OSDictionary::withCapacity(32);
    if (!d) return;
    auto put = [&](const char *key, uint64_t value) {
        if (OSNumber *n = OSNumber::withNumber(value, 64)) { d->setObject(key, n); n->release(); }
    };
    const ChargeRequestSnapshot req = readChargeRequest();
    put("Path", m.supply.path);
    put("PathReason", m.supply.reason);
    put("CellPhase", m.cell.phase);
    put("ChargeLimit", req.limitPct);
    d->setObject("Held", m.held ? kOSBooleanTrue : kOSBooleanFalse);
    applied(d, "ChargeEnable", ChgEn); applied(d, "FloatMV", Fv); applied(d, "ChargeUA", Fcc);
    applied(d, "FullPara", FullPara); applied(d, "SetFull", SetFull);
    applied(d, "InputLimitUA", Icl); applied(d, "PDOMV", Pdo); applied(d, "QCMV", Qc);
    applied(d, "PPSEnable", PpsEn); applied(d, "PPSMV", PpsMv); applied(d, "PPSMA", PpsMa);
    applied(d, "FastchgAllow", FastAllow); applied(d, "PPSModeInit", CpInit); applied(d, "PPSBypass", Mos);
    const PumpWant &want = m.pumpWant;
    put("PumpKind", want.kind);
    if (want.ppsLimitMa) {
        put("PPSMinMV", want.ppsMinMv); put("PPSMaxMV", want.ppsMaxMv); put("PPSLimitMA", want.ppsLimitMa);
    }
    put("BackoffMS", m.supply.backoffUntil > clock ? m.supply.backoffUntil - clock : 0);
    put("Rearms", m.cell.rearms);
    put("PumpOpenTimeouts", m.pumpOpenTimeouts);
    put("PumpCloseTimeouts", m.pumpCloseTimeouts);
    put("PPSRevertRefusals", m.ppsRevertRefusals);
    put("LastWriteOpcode", leverAddress[m.last.lever].opcode);
    put("LastWriteProperty", leverAddress[m.last.lever].property);
    put("LastWriteValue", m.last.value);
    put("LastWriteResult", uint32_t(m.lastResult));
    put("UCSITimeouts", session.contract.timeouts);
    put("UCSIRelinks", relinks);
    d->setObject("UCSIQuarantined", session.contract.quarantined ? kOSBooleanTrue : kOSBooleanFalse);
    d->setObject("OTGRequest", m.otgRequest ? kOSBooleanTrue : kOSBooleanFalse);
    d->setObject("OTGVbus", m.otgVbus ? kOSBooleanTrue : kOSBooleanFalse);
    d->setObject("OTGSourceDetection", m.otgReady ? kOSBooleanTrue : kOSBooleanFalse);
    d->setObject("InputSuspendRequested", req.inputSuspend ? kOSBooleanTrue : kOSBooleanFalse);
    d->setObject("InputSuspended", m.supply.suspended ? kOSBooleanTrue : kOSBooleanFalse);
    runtime.service->setProperty("ChargeModel", d);
    d->release();
}

#endif
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR || PIANO_POWER_USE_BQ27Z561
/* Legacy charging excludes computer ports. MCA can supervise even a 500 mA
 * port. CPU alone vetoes suspend after IOPMrootDomain can already enter
 * DarkWake (0xf -> 0x9) on idle, stranding the panel off. Clamp system idle
 * too, leaving display sleep and demand/lid requests intact. Drop both
 * together once detach cleanup or charge supervision completes. */
static void keepAwake(bool want) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    if (!root || want == (awake != 0)) return;
    if (want) awake = root->createPMAssertion(kIOPMDriverAssertionCPUBit |
                                              kIOPMDriverAssertionPreventSystemIdleSleepBit,
                                              kIOPMDriverAssertionLevelOn,
                                              runtime.service, "org.piano.driver.PianoPower.charging");
    else { root->releasePMAssertion(awake); awake = 0; }
}

#endif
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
/* One decision per finished battery manager cycle, never with a write in
 * flight, and only on a cycle that started after the last write ended. */
static void charge(uint64_t now) {
    Session &s = session;
    PbmState &b = s.battery;
    ChargeModel &m = s.model;
    const uint64_t clock = now - asleep;
    if (b.last_set_done != s.setDone) {
        s.setDone = b.last_set_done;
        const PbmSet &w = b.last_set;
        const LeverAddress &a = leverAddress[m.levers.pending.lever];
        const bool ours = m.levers.inFlight && w.tag == m.levers.pending.lever + 1 &&
            w.opcode == a.opcode && w.property == a.property && w.value == m.levers.pending.value;
        if (ours) m.ack(b.last_set_result, clock);
        s.decideAfter = b.cycles_done + (b.refresh_wanted ? 2 : 1);
    }
    if (m.levers.inFlight || b.queued || b.set_in_flight || s.readingPdos ||
        b.cycles_done == s.decided || b.cycles_done < s.decideAfter) return;
    s.decided = b.cycles_done;
    const Facts f = facts(now);
    const Write w = m.decide(f, clock);
    if (f.usb.known) usbDecided = true;
    if (w.valid) {
        const LeverAddress &a = leverAddress[w.lever];
        if (pagani_bm_set(&b, a.opcode, a.property, w.value, w.lever + 1u)) m.ack(-1, clock);
    }
    keepAwake(!f.stop && !f.inputSuspend && m.online && !m.unpowered(clock) && !m.computerPort(f) && !m.full() && !m.held);
    telemetry(clock);
}
#endif

#if PIANO_POWER_USE_BQ27Z561
#include "McaWorker.inc"

static bq27z561::GaugeReading readPackBus(const unsigned pins[2], bool lockI2c5, McaProtection *checks) {
    bq27z561::GaugeReading g;
    sm8750tlmm::I2cBus bus;
    if (lockI2c5) piano_power_i2c5_lock();
    if (bus.map(PIANO_POWER_TLMM, pins)) {
        sm8750i2c::I2cTiming timing = sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs);
        nanoseconds_to_absolutetime(100000ULL, &timing.busFree);
        nanoseconds_to_absolutetime(50000000ULL, &timing.stretch);
        bus.take(timing);
        g = bq27z561::readGauge([&](uint8_t cmd, uint16_t *out) -> int {
            uint8_t buf[2] = {};
            const int rc = bus.read(PIANO_POWER_GAUGE_ADDR, cmd, buf, 2);
            if (rc == 0) *out = uint16_t(buf[0] | (uint16_t(buf[1]) << 8));
            return rc;
        });
        if (checks) {
            checks->checkAlerts(bus, lockI2c5 ? 0 : 1, PIANO_POWER_GAUGE_ADDR);
            if (lockI2c5) {
                const auto cp = pianopump::sc8541::probeReadOnly([&](uint8_t reg, uint8_t *out) {
                    return bus.read(PIANO_MCA_PUMP_ADDRESS, reg, out, 1);
                });
                checks->pumpOff = cp.present && !cp.lastError && !cp.switching && !cp.bypass;
            }
        }
    } else {
        g.lastError = -12;
    }
    bus.close();
    if (lockI2c5) piano_power_i2c5_unlock();
    return g;
}

static void publishGaugeDiag(const char *key, const bq27z561::GaugeReading &g) {
    OSDictionary *d = OSDictionary::withCapacity(10);
    if (!d) return;
    auto putU = [&](const char *k, uint64_t v) {
        if (OSNumber *n = OSNumber::withNumber(v, 32)) { d->setObject(k, n); n->release(); }
    };
    auto putS = [&](const char *k, int64_t v) {
        if (OSNumber *n = OSNumber::withNumber(uint64_t(v), 64)) { d->setObject(k, n); n->release(); }
    };
    d->setObject("Ok", g.ok ? kOSBooleanTrue : kOSBooleanFalse);
    putS("LastError", g.lastError);
    putU("VoltageMV", uint32_t(g.voltageMv));
    putS("CurrentMA", g.currentMa);
    putS("AverageMA", g.averageMa);
    putU("SOC", uint32_t(g.socPct));
    putU("RemainingMAH", uint32_t(g.remainingMah));
    putU("FullMAH", uint32_t(g.fullMah));
    putU("DesignMAH", uint32_t(g.designMah));
    putS("TempDeciC", g.tempDeciC);
    runtime.service->setProperty(key, d);
    d->release();
}

static void publishPumpDiag() {
    if (!cpBootOn || !runtime.service) return;
    OSDictionary *d = OSDictionary::withCapacity(48);
    if (!d) return;
    auto put = [&](const char *k, auto v) {
        if (OSNumber *n = OSNumber::withNumber(v, sizeof(v) > 4 ? 64 : 32)) { d->setObject(k, n); n->release(); }
    };
    auto text = [&](const char *k, const char *v) {
        if (OSString *s = OSString::withCString(v)) { d->setObject(k, s); s->release(); }
    };
    mcaPump.report(put, text);
    runtime.service->setProperty("PianoChargePump", d);
    d->release();
    if (mcaPump.traceText()[0]) runtime.service->setProperty("McaPumpTrace", mcaPump.traceText());
    if (mcaPump.ucsiTraceText()[0]) runtime.service->setProperty("McaUcsiTrace", mcaPump.ucsiTraceText());
    if (mcaPump.mippsTraceText()[0]) runtime.service->setProperty("McaMippsTrace", mcaPump.mippsTraceText());
}

// Worker only. Consume evidence before the last dequeue can expose an
// empty ring to checkWrite, or before a gauge take discards the train.
static bool inspectGuardLocked(const McaInput::GuardRead &read, unsigned count, const Frame *priorUcsi) {
    if (!count || !read.prop || !cpBootOn || !active() || !session.ready ||
        !runtime.up || runtime.epoch != session.epoch) return false;
    // During I2C, project earlier port replies on copies. A canceled
    // request can veto this transfer but cannot tag a new source.
    auto port = session.port;
    auto c = session.contract;
    auto cancels = [&](const Frame &f) {
        return sm8750_contract_receive(&c,f.at,f.bytes,f.size) < 0 || c.notify_pending ||
               c.connector_event || c.seq != read.seq || c.generation != read.generation;
    };
    bool canceled = priorUcsi && cancels(*priorUcsi);
    for (unsigned i = 0; i < count; ++i) {
        const auto &f = runtime.inbox[(runtime.head+i) % slots];
        if (f.epoch != session.epoch || f.pd != session.pd) continue;
        const auto owner = pbat_le32(f.bytes);
        if (owner == SM8750_CONTRACT_OWNER) {
            canceled |= cancels(f);
        } else if (owner == USBC_PAN_OWNER) {
            canceled |= usbc_pan_receive(&port,f.bytes,f.size) == UsbcPanNotified;
        } else if (McaInput::notified(f.bytes,f.size)) canceled = true;
        const auto result = read.check(f,session.contract);
        if (result == McaInput::GuardRead::Other) continue;
        if (result == McaInput::GuardRead::Terminal) return false;
        if (canceled) return true;
        mcaPump.tripGuard(result == McaInput::GuardRead::Source);
        auto &t = runtime.ticket;
        if (t.pump && (mcaPump.guardOtg() || !isFloorWrite(t.prop,t.val))) t.until = 0;
        return true;
    }
    return false;
}

// A port change may arrive while reading the two I2C buses. Only scalar
// replies and successful UCSI transport ACKs carry no connector event.
static const McaReadings *takeBusInput(PbmState &b, InputStatus &input, Sm8750ChargeContract &sample, uint64_t now,
                         McaProtection &health) {
    raiseUntil = sample.updated_ms + 1000;
    if (busInput.reviewDue() && reviewing()) {
        constexpr const char *names[2] = {PIANO_MCA_CONNECTORS};
        for (unsigned i = 0; i < 2; ++i) {
            int32_t mc = 0;
            uint64_t at = 0;
            int rc = sm8750_thermal_connector(names[i], &mc, &at);
            health.connector(i, rc, mc, at, uptimeMs());
            if (at+3000 < raiseUntil) raiseUntil = at+3000;
        }
        now = uptimeMs();
    }
    uint32_t pd;
    const bool samePd = sm8750_qrtr_charger_pd(&pd) == pdUp && pd == session.pd;
    IOLockLock(runtime.lock);
    now = uptimeMs();
    const bool sameService = samePd && runtime.up && runtime.epoch == session.epoch;
    inspectGuardLocked(busInput.guardRead(), runtime.count);
    const bool stable = sameService && McaInput::onlyReplies(runtime.inbox, runtime.head, runtime.count, &busInput);
    busInput.source.check(session.contract, now, runtime.dropped);
    sample = session.contract;
    // A pending event might only be a completion. Withhold the rating
    // from this publication and leave the command for dispatch to resolve.
    if (!sameService) {
        // The session copy predates the gauge reads. Never publish the old service's input.
        sm8750_contract_invalidate(&sample, SM8750_CONTRACT_CHANGED, 0);
        clearLastMcaReadings();
    } else if (!stable && sample.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE)
        sm8750_contract_clear_source(&sample);
    McaReadings m{};
    reviewedEvent = runtime.events;
    const bool attemptedReview = busInput.inReview();
    uint64_t issued;
    bool complete = busInput.take(b, input, sample, now, runtime.dropped, stable, &m, &issued);
    if (complete && runtime.shutdownPending && !sample.notify_pending && !sample.connector_event &&
        !sample.quarantined && sm8750_contract_status_fresh(&sample, now))
        shutdownVoltageLocked(issued, m.uv);
    const uint32_t lost = runtime.dropped;
    IOLockUnlock(runtime.lock);
    const bool allowed = reviewing();
    if (cpBootOn) mcaPump.measure(now, session.pd, sample, complete && allowed ? &m : nullptr, issued);
    if (!allowed) return nullptr;
    if (!complete) {
        // Withdraw to 100 mA cleanly without permanently latching inhibit when a
        // mid-review UCSI/PAN notification or PD contract upgrade interrupts the read.
        reportPolicy(McaDecision{attemptedReview || sample.valid ? "readings" : "source"});
        return nullptr;
    }
    if (cpBootOn && stable && sample.linked && sample.status_valid && sample.connected && sample.sink &&
        !sample.notify_pending && !sample.connector_event && !sample.quarantined)
        mcaPump.reviewGuard(m);
    reviewedAt = sample.updated_ms;
    reviewedGeneration = sample.generation;
    reviewedDrops = lost;
    control.observeQc(m.type);
    if (stable && sample.linked && sample.status_valid && sample.connected && sample.sink &&
        !sample.notify_pending && !sample.connector_event && !sample.quarantined &&
        sm8750_contract_status_fresh(&sample, now)) {
        thermalHistory.sample(now, sample, m, health);
        lastMcaReadings = m;
        hasLastMcaReadings = true;
        lastMcaReadingsGeneration = sample.generation;
        lastMcaReadingsEvent = reviewedEvent;
        lastMcaReadingsAt = now;
    } else {
        clearLastMcaReadings();
    }
    mcaPump.observeLink(now, session.pd, sample, &m);
    const ChargeRequestSnapshot req = readChargeRequest();
    const unsigned limit = req.limitPct;
    const bool bypass = req.manualBypass;
    const bool stop = req.stopRequested();
    // Observe never advances the expectation. Active advances it by readback alone.
    now = uptimeMs();
    auto raw = mode != McaMode::Off ? busInput.source.unmapped(sample,now) : nullptr;
    if (!mcaPump.ownsVolt()) {
        const bool allowFixed12 = !(cpBootOn && (mcaPump.switching() || mcaPump.ownsVolt() || mcaPump.mayStart()));
        reportPolicy(policy.evaluate(sample, session.port, m, health, now, control.expected(), limit, stop, raw,
                                     control.isHvOwned(), control.isHvFailed(), control.settlingHv(),
                                     control.activeHvKind(), control.isPpsFailed(),
                                     control.isBypassOwned(), control.isBypassFailed(), bypass,
                                     control.settlingBypass() || control.bypassGrace(now),
                                     control.isHv12Failed(), allowFixed12), &m, &health, &req);
    }
    return &lastMcaReadings;
}

static bool pollDirectGauges(uint64_t now) {
    IOLockLock(runtime.lock);
    const ChargeRequestSnapshot reqStart = chargeConfig.consumeRefresh();
    const bool forced = reqStart.refreshPending;
    const bool sleepWant = runtime.sleepHandover;
    IOLockUnlock(runtime.lock);
    if (forced && !busInput.inReview() && session.contract.stage == Sm8750ContractIdle) session.contractRefresh = 0;
    const bool pumpLive = active() && cpBootOn && mcaPump.active();
    bool due = busInput.reviewDue() && reviewing();
    if (!forced && !due && now < directGaugeRefresh) return false;
    IOLockLock(runtime.lock);
    const auto stamp = pumpStamp();
    const auto pendingGuard = busInput.guardRead();
    runtime.ticket.pausePump();
    IOLockUnlock(runtime.lock);
    directGaugeRefresh = now + (pumpLive ? pumpPeriodMs : kDirectGaugePeriodMs);

    const unsigned pinsA[2] = {PIANO_POWER_GAUGE_A_SDA, PIANO_POWER_GAUGE_A_SCL};
    const unsigned pinsB[2] = {PIANO_POWER_GAUGE_B_SDA, PIANO_POWER_GAUGE_B_SCL};
    static uint32_t gaugeAlarms; // Only this worker samples the two packs.
    McaProtection health{};
    auto &packs = health.pack;
    const bool needHealth = due || (active() && cpBootOn) ||
        (active() && sleepWant && (!hasLastHealth || now - lastHealthAt > 5000u));
    packs[0] = readPackBus(pinsA, true, needHealth ? &health : nullptr);
    packs[1] = readPackBus(pinsB, false, needHealth ? &health : nullptr);
    if (needHealth) health.finishAlerts(gaugeAlarms);
    const unsigned curLimit = chargeLimitNow();
    if (mode != McaMode::Off) policy.recordSoc(health, curLimit);
    publishGaugeDiag("GaugePackA", packs[0]);
    publishGaugeDiag("GaugePackB", packs[1]);

    const bq27z561::CombinedPack combined = bq27z561::combinePacks(packs, 2);
    Sm8750ChargeContract c = session.contract;
    now = uptimeMs();
    const bool externalOnline = directGaugeExternalOnline(c, now);
    polledOnline = externalOnline; // A failed pack read must not retrigger the same transition.
    if (!externalOnline) clearLastMcaReadings();

    PbmState &b = session.battery;
    bool valid = false;
    ChargeView view;
    const McaReadings *review = nullptr;
    if (bq27z561::populatePbmState(b, combined, externalOnline, view)) {
        review = takeBusInput(b, view.input, c, now, health);
        const unsigned activeLimit = chargeLimitNow();
        view.limitHeld = active() && reviewing() &&
            activeLimit >= ChargeModel::kLimitMin && activeLimit < ChargeModel::kLimitMax &&
            policy.isLimitHeld();
        if (externalOnline && c.status_valid && cpBootOn && mcaPump.switching() && mcaPump.adcValid() &&
            mcaPump.adcVbusMv() >= 4000 && mcaPump.adcIbusMa() > 0) {
            const int32_t buckUa = mcaPump.buckUa(uptimeMs());
            b.value[PbmUsbVoltage] = mcaPump.adcVbusMv() * 1000;
            const int32_t pumpUa = mcaPump.adcIbusMa() * 1000;
            b.value[PbmUsbCurrent] = buckUa <= INT32_MAX - pumpUa ? buckUa + pumpUa : pumpUa;
            b.valid |= pagani_bm_bit(PbmUsbVoltage) | pagani_bm_bit(PbmUsbCurrent);
        }
        const int gaugeFields[4] = {PbmCapacity, PbmVoltage, PbmCurrent, PbmTemperature};
        for (int g : gaugeFields)
            session.readAt[g] = now;
        valid = publish(runtime.service, b, c, view, now);
    }
    sm8750power::updateBatteryHid(runtime.service, valid ? &b : nullptr);
    if (needHealth) {
        if (!health.thermistor[0] || !health.thermistor[1]) {
            constexpr const char *names[2] = {PIANO_MCA_CONNECTORS};
            for (unsigned i = 0; i < 2; ++i) {
                int32_t mc = 0; uint64_t at = 0;
                const int rc = sm8750_thermal_connector(names[i], &mc, &at);
                health.connector(i, rc, mc, at, uptimeMs());
            }
        }
        lastHealth = health; hasLastHealth = true; lastHealthAt = uptimeMs();
    }
    if (active() && cpBootOn) {
        if (!due) {
            constexpr const char *names[2] = {PIANO_MCA_CONNECTORS};
            for (unsigned i = 0; i < 2; ++i) {
                int32_t mc = 0;
                uint64_t at = 0;
                int rc = sm8750_thermal_connector(names[i], &mc, &at);
                health.connector(i, rc, mc, at, uptimeMs());
            }
        }
        Sm8750AdspHealth ah{};
        sm8750_adsp_health(&ah);
        IOLockLock(runtime.lock);
        const bool pRunning = runtime.joined && runtime.running;
        if (pRunning && runtime.resumeAt) {
            mcaPump.noteResume(runtime.resumeAt);
            runtime.resumeAt = 0;
        }
        const ChargeRequestSnapshot pReq = chargeConfig.snapshot();
        const bool pOnline = session.ready && runtime.up && runtime.epoch == session.epoch && liveDomain(ah, session.pd);
        IOLockUnlock(runtime.lock);
        const bool pStop = pReq.stopRequested();
        const unsigned pLimit = pReq.limitPct;
        const bool pHealthy = canIncrease(ah);
        now = uptimeMs();
        uint64_t sourceAt;
        auto raw = busInput.source.unmapped(session.contract, now, &sourceAt);
        // Always observe link/unplug/wake transitions even while Buck owns 9 V/12 V or bypass.
        mcaPump.observeLink(now, session.pd, session.contract, hasLastMcaReadings ? &lastMcaReadings : nullptr);
        mcaPump.setHostHvMv(control.hvVoltage());
        const char *skip = mcaPump.active() ? nullptr : control.pumpStartBlock(decision.wantBypass);
        // Only a later full review can borrow the buck's confirmed QC supply.
        const bool trial = review && !mcaPump.active() && pOnline && pRunning && !pStop && pHealthy &&
            mcaPump.boardDone() == McaBoardConfig::kAllDone && !mcaPump.mippsBusy() && !mcaPump.hwFaultLatched() && !mcaPump.guardStop() &&
            control.canYieldQc(stamp, session.pd, session.contract, *review, decision);
        if (trial) skip = nullptr;
        auto checkQc = +[](const McaPumpStamp &before, unsigned limit) -> uint64_t {
            Sm8750AdspHealth ah{};
            sm8750_adsp_health(&ah);
            uint32_t pd;
            const bool ok = reviewing() && canIncrease(ah) && liveDomain(ah, session.pd) &&
                            sm8750_qrtr_charger_pd(&pd) == pdUp && pd == session.pd;
            IOLockLock(runtime.lock);
            const auto now = uptimeMs();
            const auto &link = session.contract;
            const ChargeRequestSnapshot qReq = chargeConfig.snapshot();
            const bool grant = ok && !mcaPump.guardStop() && before.same(pumpStamp()) && runtime.running && runtime.joined &&
                !runtime.ticket.id && runtime.events == reviewedEvent && runtime.dropped == reviewedDrops &&
                !qReq.stopRequested() && !qReq.manualBypass && qReq.limitPct == limit &&
                !link.notify_pending && !link.pd && now < raiseUntil && McaInput::timely(link, now) &&
                policy.reviewCurrent(link, reviewedGeneration, reviewedAt, now);
            IOLockUnlock(runtime.lock);
            return grant ? now : 0;
        };
        mcaPump.syncBuckFromControl(control.expected(), control.fccCurrent());
        if (!skip) {
            auto checkGuard = [&]() {
                IOLockLock(runtime.lock);
                const bool stop = inspectGuardLocked(pendingGuard, runtime.count) || mcaPump.guardStop() ||
                                  runtime.dropped != stamp.drops || !runtime.up || runtime.epoch != stamp.epoch;
                IOLockUnlock(runtime.lock);
                return stop;
            };
            const bool pumpManualBypass = pReq.manualBypass && !policy.isManualBypassLow();
            const bool pumpHealthHold = policy.isLimitHeld() || pumpManualBypass;
            mcaPump.step(now, session.pd, session.contract,
                         mcaPump.active() && hasLastMcaReadings ? &lastMcaReadings : review,
                         health, raw, sourceAt, pLimit, pStop, awake != 0 || pRunning, !pRunning, pOnline, pHealthy, stamp, checkGuard,
                         trial ? checkQc : nullptr, pumpHealthHold);
            if (trial) {
                if (mcaPump.tookQc()) control.yieldQc();
                else mcaPump.deferQcRise(decision);
            } else if (review) mcaPump.deferBuckPps(decision, control.expected());
        }
        mcaPump.noteAdmission(skip, now, c, review, health);
        if (mcaPump.active() && directGaugeRefresh > now + pumpPeriodMs)
            directGaugeRefresh = now + pumpPeriodMs;
        IOLockLock(runtime.lock);
        // A guard can also arrive during STOP, after the last raise check.
        // Preserve an OTG indication before considering any 5 V handback.
        inspectGuardLocked(pendingGuard, runtime.count);
        runtime.pumpBusy = mcaPump.switching() || mcaPump.ownsVolt();
        const bool supervised = needsSupervisionLocked();
        runtime.supervised = supervised;
        if (!runtime.supervised) IOLockWakeup(runtime.lock, &runtime.supervised, false);
        IOLockUnlock(runtime.lock);
        keepAwake(supervised);
        publishPumpDiag();
    }
    if (!valid) {
        IOLockLock(runtime.lock);
        inspectGuardLocked(busInput.guardRead(),runtime.count);
        busInput.cancel(c);
        IOLockUnlock(runtime.lock);
        reportPolicy(McaDecision::inhibit("pack"));
        sm8750_contract_clear_source(&c);
        invalidate();
    }
    publishedRating = valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE && sm8750_contract_fresh(&c, now);
    connector(now, c);
    number("BatteryFieldsValid", b.valid, 64);
    flag("TelemetryValid", valid);
    number("LastRefreshUptimeMS", now, 64);
    if (valid) number("LastValidSampleUptimeMS", now, 64);
    return true;
}
#endif

static void pump(uint64_t now) {
    Session &s = session;
    Sm8750ChargeContract &c = s.contract;
    uint8_t bytes[SM8750_CONTRACT_REQUEST_MAX];
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    PbmState &b = s.battery;
    IOLockLock(runtime.lock);
    const ChargeRequestSnapshot pumpReq = chargeConfig.consumeRefresh();
    const bool recheck = pumpLink.recheck || pumpReq.refreshPending;
    const bool pumping = s.model.pumpWant.session || pumpLink.status.end == PumpStatus::Running;
    pumpLink.recheck = false;
    IOLockUnlock(runtime.lock);
    if (recheck) s.refresh = 0;
#endif
    if (portEvents) {
        uint8_t pending = s.port.pending;
        uint8_t enable = s.port.enable;
        unsigned n = usbc_pan_next(&s.port, bytes);
        if (n && sm8750_adsp_send(runtime.channel, bytes, n)) {
            s.port.in_flight = 0;
            s.port.pending = pending;
            s.port.enable = enable;
        }
    }
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    if (s.subscribe) {
        unsigned size = pagani_bm_enable_request(bytes);
        if (sm8750_adsp_send(runtime.channel, bytes, size)) return;
        s.subscribe = false; s.awaitingSubscription = true; s.deadline = now + 1000;
    }
    if (s.awaitingSubscription) {
        if (now < s.deadline) return;
        s.awaitingSubscription = false;
    }
    if (now >= s.refresh || !pagani_bm_has(&b, PbmDesign) || !pagani_bm_has(&b, PbmFull)) {
        bool slow = now >= s.slowRefresh || !pagani_bm_has(&b, PbmDesign) || !pagani_bm_has(&b, PbmFull) || !s.cyclesKnown;
        pagani_bm_refresh(&b, slow);
        // Online, the cell supervisor counts in the vendor's COUNT_TIMELIMIT.
        const bool online = pagani_bm_has(&b, PbmUsbOnline) && b.value[PbmUsbOnline];
        // Waiting for VBUS after the 9 V request, look every second.
        s.refresh = now + (pumping ? pumpPeriodMs : s.model.rising(facts(now)) ? 1000 : online ? cellPeriodMs : 5000);
        if (slow) s.slowRefresh = now + 60000;
    }
#endif
    if (now >= s.contractRefresh) {
        sm8750_contract_refresh(&c);
        s.contractRefresh = now + 5000;
#if PIANO_POWER_USE_BQ27Z561
        // Poll at 500 ms while negotiating protocol or ramping ICL; settle back to 2 s at steady state.
        if (reviewing()) {
            const char *r = decision.reason;
            const bool rampReason = r && (
                !__builtin_strcmp(r, "sample") || !__builtin_strcmp(r, "settling") ||
                !__builtin_strcmp(r, "hv-settle") || !__builtin_strcmp(r, "hv-ready") ||
                !__builtin_strcmp(r, "step") || !__builtin_strcmp(r, "pps-ask") ||
                !__builtin_strcmp(r, "hv-ask") || !__builtin_strcmp(r, "qc-ask"));
            const bool initReason = !r || !__builtin_strcmp(r, "source") || !__builtin_strcmp(r, "expired");
            const bool ramping = active() && c.connected && c.sink && !control.blocked() &&
                (control.settlingHv() || control.settlingBypass() || control.bypassGrace(now) ||
                 (decision.safe && (decision.next || decision.askHv() || rampReason)) ||
                 (!control.dirty() && initReason));
            s.contractRefresh = now + (ramping ? 500 : 2000);
        }
#endif
    }
    /* One UCSI transport timeout quarantines the contract until the link is
     * rebuilt. Rebuild it 30 s later, then at doubling intervals up to 8 min
     * while it keeps failing. */
    if (c.quarantined) {
        if (!relinkAt) {
            relinkMs = relinkMs ? (relinkMs * 2 < 480000 ? relinkMs * 2 : 480000) : 30000;
            relinkAt = now + relinkMs;
        }
        if (now >= relinkAt) {
            sm8750_contract_link(&c, true);
            c.connector = PIANO_UCSI_CONNECTOR;
            ++relinks; relinkAt = 0;
        }
    } else if (sm8750_contract_status_fresh(&c, now)) relinkMs = 0;
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
    if (now >= s.deadline) {
        if (s.readingPdos) s.readingPdos = false;
        else if (pagani_bm_busy(&b)) pagani_bm_timeout(&b);
    }
    // Decide first, so what is published is what was decided on this cycle.
    const bool completed = b.cycles_done != s.completed;
    s.completed = b.cycles_done;
    charge(now);
    if (completed) sample(now);
    /* If UCSI lacks GET_PDOS, read the board's source objects between two
     * agreeing connector-status replies. Keep the battery owner serialized. */
    bool verify = c.stage == Sm8750ContractVerify && !c.wire && !c.in_flight && !(c.features & 16u);
    if (!verify) s.attemptedPdos = false;
    if (verify && !s.attemptedPdos && !pagani_bm_busy(&b)) {
        pbat_put32(bytes, PBM_OWNER); pbat_put32(bytes+4, PBM_TYPE_REQUEST);
        pbat_put32(bytes+8, PIANO_READ_PDOS); pbat_put32(bytes+12, 512);
        s.attemptedPdos = true;
        if (!sm8750_adsp_send(runtime.channel, bytes, 16)) {
            s.readingPdos = true; s.deadline = now + 1000;
        }
    }
    if (!s.readingPdos && (!verify || s.attemptedPdos)) {
        unsigned n = sm8750_contract_next(&c, now, bytes);
        if (n && sm8750_adsp_send(runtime.channel, bytes, n)) sm8750_contract_timeout(&c, now);
    }
    if (!s.readingPdos && (!verify || s.attemptedPdos)) {
        unsigned n = pagani_bm_next(&b, bytes);
        if (n) {
            if (sm8750_adsp_send(runtime.channel, bytes, n)) pagani_bm_timeout(&b);
            else {
                // The vendor kernel waits 2.5 s for the answer to a write.
                s.deadline = now + (b.set_in_flight ? 2500 : 1000);
                if (s.firstQuery) { s.firstQuery = false; flag("FirstQueryQueued", true); }
            }
        }
    }
#else
#if PIANO_POWER_USE_BQ27Z561
    const uint32_t lost = checkBusSource(now);
    if (busInput.readSource(c, now, sendMcaGet)) return;
    // next() can expire a contract. Serialize that decision, not GLINK.
    IOLockLock(runtime.lock);
    inspectGuardLocked(busInput.guardRead(),runtime.count);
#endif
    unsigned n = sm8750_contract_next(&c, now, bytes);
#if PIANO_POWER_USE_BQ27Z561
    IOLockUnlock(runtime.lock);
    if (n && c.stage == Sm8750ContractStatus && c.in_flight == SM8750_CONTRACT_WRITE)
        busInput.source.begin(c, now, lost, mcaProfile.isOs4());
#endif
    if (n && sm8750_adsp_send(runtime.channel, bytes, n)) {
#if PIANO_POWER_USE_BQ27Z561
        IOLockLock(runtime.lock);
        inspectGuardLocked(busInput.guardRead(),runtime.count);
#endif
        sm8750_contract_timeout(&c, now);
#if PIANO_POWER_USE_BQ27Z561
        IOLockUnlock(runtime.lock);
#endif
    }
#endif
}

/* The pump's side of each pass: the model's want and the gauge as the
 * Linux pump driver reads it through qcom_battmgr (capacity truncated to a
 * percent, the temperature rounded to 0.1 C; no voltage, an impossible
 * capacity or the firmware's invalid current is no reading). A changed want
 * wakes the pump thread, outside the lock. */
static void feedPump(uint64_t now) {
    const PbmState &b = session.battery;
    const int32_t *v = b.value;
    auto has = [&](int field) { return pagani_bm_has(&b, field) != 0; };
    PumpFeed feed = {};
    feed.want = session.model.pumpWant;
    feed.gaugeKnown = session.ready && has(PbmCapacity) && has(PbmVoltage) && has(PbmCurrent) &&
        has(PbmTemperature) && v[PbmVoltage] > 0 && v[PbmCapacity] >= 0 && v[PbmCapacity] <= 10000 &&
        v[PbmCurrent] != INT32_MIN;
    uint64_t at = now;
    if (feed.gaugeKnown) {
        const int32_t t = v[PbmTemperature];   // 0.01 C
        feed.soc = v[PbmCapacity] / 100;
        feed.temp = t >= 0 ? (t + 5) / 10 : (t - 5) / 10;
        feed.mv = v[PbmVoltage] / 1000;
        feed.ma = int32_t(-int64_t(v[PbmCurrent]) / 1000);   // the firmware reports discharge positive
        const int gauge[] = {PbmCapacity, PbmVoltage, PbmCurrent, PbmTemperature};
        for (int g : gauge) if (session.readAt[g] < at) at = session.readAt[g];
    }
    IOLockLock(runtime.lock);
    const bool changed = feed.want != pumpLink.feed.want;
    pumpLink.feed = feed;
    pumpLink.gaugeAt = at;
    IOLockUnlock(runtime.lock);
    if (changed) wakePump();
}

// The port for Sm8750Dwc3 (UsbcPresence), after each pass: a committed status stands until a failure, a link change or a change
// indication invalidates it, so a refresh or a repeated reply leaves the word as it is.
static void publishPresence() {
    static uint32_t *word;
    static uint32_t *roleWord;
    if (!word) {
        const uint32_t unknown = 0;
        OSData *d = OSData::withBytes(&unknown, sizeof unknown);
        if (!d) return;
        word = static_cast<uint32_t *>(const_cast<void *>(d->getBytesNoCopy()));
        IOService::publishResource(UsbcPresence::kResource, d);
        d->release();
    }
    if (!roleWord) {
        const uint32_t unknown = UsbcRole::kUnknown;
        OSData *d = OSData::withBytes(&unknown, sizeof unknown);
        if (d) {
            roleWord = static_cast<uint32_t *>(const_cast<void *>(d->getBytesNoCopy()));
            IOService::publishResource(UsbcRole::kResource, d);
            d->release();
        }
    }
    const Sm8750ChargeContract &c = session.contract;
    __atomic_store_n(word, UsbcPresence::next(*word, c.status_valid, c.connected), __ATOMIC_RELEASE);
    if (roleWord) {
        const uint64_t now = uptimeMs();
        const bool fresh = sm8750_contract_status_fresh(&c, now) != 0;
#if PIANO_POWER_USE_BQ27Z561
        const uint32_t chargerType = UsbcRole::freshChargerType(
            fresh, c.connected != 0, c.sink != 0, c.connector_event != 0, c.quarantined != 0,
            hasLastMcaReadings, lastMcaReadingsGeneration, c.generation,
            lastMcaReadingsAt, now, uint32_t(lastMcaReadings.type));
#else
        const uint32_t chargerType = 0u;
#endif
        const uint32_t role = UsbcRole::classify(
            fresh, c.connected != 0, c.sink != 0, c.pd != 0,
            sm8750_contract_power_mode(&c), (c.status_flags >> 29) & 7u, chargerType);
        __atomic_store_n(roleWord, role, __ATOMIC_RELEASE);
    }
}

static void pumpPen(bool ready, uint64_t now) {
    IOLockLock(runtime.lock);
    const PenHboostBridge::Action act = penLink.bridge.nextAction(ready, now);
    IOLockUnlock(runtime.lock);
    bool notify = act.notify;
    if (act.send) {
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR
        uint8_t bytes[kPenHboostMsgBytes];
        encodePenHboostReq(bytes, act.code);
        const int rc = sm8750_adsp_send(runtime.channel, bytes, sizeof bytes);
#else
        // OPLUS 0x8011 hboost protocol does not exist on Xiaomi MCA firmware.
        const int rc = -1;
#endif
        if (rc) {
            IOLockLock(runtime.lock);
            if (penLink.bridge.onSendResult(act.seq, act.code, rc)) notify = true;
            IOLockUnlock(runtime.lock);
        }
    }
    if (notify) wakePen();
}

static IOService *finalizeStoppedLocked() {
    if (runtime.lifecycle.workerStarted() && !runtime.lifecycle.workerExited())
        return nullptr;
    IOService *toRelease = runtime.lifecycle.takeRetained() ? runtime.service : nullptr;
    runtime.service = nullptr;
    runtime.lifecycle.finishStop();
    return toRelease;
}

static void worker(void *, wait_result_t) {
    IOLock *lock = loadRuntimeLock();
    IOLockLock(lock);
    while (!runtime.registered && !runtime.lifecycle.exitRequested())
        IOLockSleep(lock, &runtime.registered, THREAD_UNINT);
    bool registered = runtime.channel != nullptr && !runtime.lifecycle.exitRequested();
    if (!registered) {
        // Channel registration failed or start rolled back; keep runtime.lock allocated.
        // If the waiter already timed out, this exiting worker completes finalization.
        IOService *toRelease = runtime.lifecycle.finishWorkerExit() ? finalizeStoppedLocked() : nullptr;
        IOLockWakeup(lock, &runtime.workerExitWait, true);
        IOLockUnlock(lock);
        if (toRelease) toRelease->release();
        return;
    }
    IOLockUnlock(lock);
    for (;;) {
        Frame packet;
        IOLockLock(lock);
        if (runtime.lifecycle.exitRequested()) {
            IOLockUnlock(lock);
#if PIANO_POWER_ALLOW_OPLUS_BATTMGR || PIANO_POWER_USE_BQ27Z561
            keepAwake(false);
#endif
            IOLockLock(lock);
            IOService *toRelease = runtime.lifecycle.finishWorkerExit() ? finalizeStoppedLocked() : nullptr;
            IOLockWakeup(lock, &runtime.workerExitWait, true);
            IOLockUnlock(lock);
            if (toRelease) toRelease->release();
            return;
        }
        bool up = runtime.up;
        uint32_t epoch = runtime.epoch, dropped = runtime.dropped;
        IOLockUnlock(lock);
        uint32_t pd;
        bool ready = sm8750_qrtr_charger_pd(&pd) == pdUp && up;
        if (session.epoch != epoch || session.pd != pd || session.ready != ready) {
            reset(epoch, pd, ready); flag("PMICChannelUp", up);
        }
        // Drain every queued reply before running deadline/refresh logic so an answer
        // received during or right after s2idle is never spuriously timed out.
        for (;;) {
            IOLockLock(lock);
            if (!runtime.count || runtime.epoch != epoch || runtime.up != up) {
                IOLockUnlock(lock);
                break;
            }
            packet = runtime.inbox[runtime.head];
#if PIANO_POWER_USE_BQ27Z561
            if (pbat_le32(packet.bytes) == PBM_OWNER) inspectGuardLocked(busInput.guardRead(), 1);
            if (pbat_le32(packet.bytes) == SM8750_CONTRACT_OWNER) runtime.ticket.pausePump();
#endif
            runtime.head = (runtime.head + 1) % slots;
            --runtime.count;
            IOLockUnlock(lock);
            if (ready) dispatch(packet, uptimeMs());
        }
        uint64_t now = uptimeMs();
        bool exclusive = false;
#if PIANO_POWER_USE_BQ27Z561
        checkBusSource(now);
        const auto &c = session.contract;
        if (shouldRefreshDirectGauge(publishedRating, polledOnline, c, now)) directGaugeRefresh = 0;
        // A notification also signals command completion. Never raise
        // until CCI resolves it. An unresolved change withdraws the vote.
        if (decision.safe && !mcaPump.ownsVolt() && !control.settlingHv() && !control.hvGrace(now) &&
            (now-reviewedAt >= 5000 || !c.connected || !c.sink || (c.pd && !c.valid && !c.unmapped) || c.connector_event ||
            (c.notify_pending && (!active() || now-c.notify_ms >= 1000)) ||
            reviewedGeneration != c.generation || reviewedDrops != dropped || !reviewing()))
            reportPolicy({!reviewing() ? "firmware" : "expired"});
        exclusive = serviceControl(now,ready);
        // A pending pump reply reserves GLINK. I2C watchdog, protection and stop still run.
        const bool protect = (control.isPumpOp() || control.pumpUnresolved()) && mcaPump.active();
        // Drain replies that arrived during I2C before checking UCSI timeouts.
        if ((!exclusive || protect) && pollDirectGauges(now)) {
            publishPresence();
            continue;
        }
#endif
        if (ready && !exclusive) pump(now);
#if PIANO_POWER_USE_BQ27Z561 && !PIANO_POWER_ALLOW_OPLUS_BATTMGR
        if (ready && !exclusive) {
            const bool inspect = reviewing();
            IOLockLock(lock);
            inspectGuardLocked(busInput.guardRead(),runtime.count);
            busInput.preparePoll(session.contract,now,dropped,inspect,mode == McaMode::Observe);
            IOLockUnlock(lock);
            busInput.sendPoll(now, [](const uint8_t *p, unsigned n) {
                return sm8750_adsp_send(runtime.channel, p, n);
            });
        }
        // A blocked decision can still carry controls or a model budget.
        // Withdraw them when new requests or events replace the sample. Do not
        // revoke the independent, supervised ICL vote on a routine refresh.
        if (policy.hasReport()) {
            IOLockLock(lock);
            const bool current = runtime.events == reviewedEvent && runtime.dropped == reviewedDrops &&
                                 runtime.up && runtime.epoch == session.epoch;
            IOLockUnlock(lock);
            if (policy.retire(c,uptimeMs(),current && ready && reviewing())) {
                decision.next = 0;
                reportPolicy(decision);
            }
        }
#endif
        pumpPen(ready, now);
#if PIANO_POWER_USE_BQ27Z561 && !PIANO_POWER_ALLOW_OPLUS_BATTMGR
        sourceTrace(uptimeMs(),false);
        if (ready) serviceProbe(exclusive);
#endif
        feedPump(now);
        publishPresence();
        IOLockLock(lock);
        bool notifyUsbc = false;
        if (portEvents && runtime.epoch == session.epoch) {
            observation = sm8750_usbc_observe(&session.contract, true, ready, now);
            observation.generation = observationGeneration;
            observationPD = session.pd;
            sm8750usbc::UsbcWakeKey key = {
                observation.ready != 0,
                observation.valid != 0,
                session.pd,
                observation.generation,
                observation.ucsi_version,
                observation.connector,
                observation.status_bytes,
                {},
            };
            for (unsigned i = 0; i < 16; ++i) key.status[i] = observation.status[i];
            notifyUsbc = usbcWakeTracker.observe(key);
        }
        if (notifyUsbc) {
            IOLockUnlock(lock);
            usbcWake.notify();
            IOLockLock(lock);
        }
        bool woke = false;
        if (!runtime.count && !runtime.wake && !runtime.lifecycle.exitRequested()) {
            const bool sleepWantLoop = runtime.sleepHandover;
            uint64_t deadline;
            unsigned delay = !ready ? 1000 : session.contract.stage != Sm8750ContractIdle ? 100 : 1000;
#if PIANO_POWER_USE_BQ27Z561
            // Local supervision bound: reuse the worker's 250 ms cadence
            // to check health and both thermistors four times per second.
            // This does not run the pump or extend a 1 s write permit.
            if ((control.dirty() || mcaPump.active() || sleepWantLoop) && delay > pumpPeriodMs) delay = unsigned(pumpPeriodMs);
            if (ready && reviewing() && session.contractRefresh > now && session.contractRefresh - now < delay)
                delay = unsigned(session.contractRefresh - now);
            if ((mcaPump.mippsBusy() || !mcaPump.boardConfigured()) && delay > 10) delay = 10;
#endif
            const uint32_t penWait = penLink.bridge.remainingTimeoutMs(now);
            if (penWait && penWait < delay) delay = penWait;
            const bool pumping = ready && (session.model.pumpWant.session || pumpLink.status.end == PumpStatus::Running);
            // A pump session's refresh comes on time, without DarkWake timer coalescing (timer_call.c).
            if (pumping && session.refresh > now && session.refresh - now < delay)
                delay = unsigned(session.refresh - now);
            uint64_t sleepStart = uptimeMs();
            clock_interval_to_deadline(delay, kMillisecondScale, &deadline);
            if (pumping || penWait) {
                assert_wait_deadline_with_leeway(reinterpret_cast<event_t>(&runtime.wake), THREAD_UNINT,
                                                 TIMEOUT_URGENCY_SYS_CRITICAL, deadline, 0);
                IOLockUnlock(lock);
                thread_block(THREAD_CONTINUE_NULL);
                IOLockLock(lock);
            } else {
                IOLockSleepDeadline(lock, &runtime.wake, deadline, THREAD_UNINT);
            }
            uint64_t wokeAt = uptimeMs();
            if (wokeAt > sleepStart + delay + 1500) {
                // mach_absolute_time advances across s2idle retention; shift active
                // command timestamps by the suspended interval so neither UCSI nor
                // battery queries falsely time out or quarantine across sleep.
                uint64_t slept = wokeAt - sleepStart;
                if (session.deadline) session.deadline += slept;
                asleep += slept;
                session.model.wake();
                woke = true;
                Sm8750ChargeContract &c = session.contract;
                if (c.sent_ms) c.sent_ms += slept;
                if (c.command_ms) c.command_ms += slept;
                if (c.poll_ms) c.poll_ms += slept;
                if (c.notify_ms) c.notify_ms += slept;
                if (c.reset_ms) c.reset_ms += slept;
                if (ready && c.quarantined) {
                    sm8750_contract_link(&c, true);
                    c.connector = PIANO_UCSI_CONNECTOR;
                }
                session.refresh = 0;
                session.slowRefresh = 0;
                session.contractRefresh = 0;
#if PIANO_POWER_USE_BQ27Z561
                runtime.normalGet = {};
                runtime.probeReply.wake();
                mcaPump.noteSleepWake(slept);
                runtime.resumeAt = wokeAt;
                inspectGuardLocked(busInput.guardRead(),runtime.count);
                busInput.source.changed(c);
                busInput.reset(c);
                ++runtime.controls;
                ++runtime.events;
                directGaugeRefresh = 0;
#endif
            }
        }
        runtime.wake = false;
        IOLockUnlock(lock);
        if (woke) pianopower::wake();
        if (dropped) number("DroppedMessages", dropped);
    }
}
// Default 2000 ms matches the driver removal budget in McaWorker.inc.
static bool waitForWorkerExitLocked(IOLock *lock, unsigned timeoutMs = 2000) {
    uint64_t deadline;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
    while (!runtime.lifecycle.workerExited() &&
           runtime.lifecycle.state() == PowerLifecycle::Stopping) {
        if (IOLockSleepDeadline(lock, &runtime.workerExitWait, deadline, THREAD_UNINT) == THREAD_TIMED_OUT)
            return runtime.lifecycle.workerExited();
    }
    return runtime.lifecycle.workerExited();
}
static bool start(IOService *service) {
    IOLock *lock = acquireRuntimeLock();
    if (!lock) return false;
    IOLockLock(lock);
    if (!runtime.lifecycle.beginStart()) {
        IOLockUnlock(lock);
        return false;
    }
    runtime.service = service;
    runtime.channel = nullptr;
    runtime.registered = false;
    runtime.up = false;
    runtime.wake = false;
    runtime.head = runtime.count = runtime.dropped = 0;
#if PIANO_POWER_USE_BQ27Z561
    runtime.ticket = {};
    runtime.events = runtime.controls = runtime.permitEpoch = runtime.permitPd = runtime.unsentRaise = 0;
    runtime.joined = runtime.running = runtime.supervised = runtime.pumpBusy = false;
    runtime.shutdownPending = runtime.verifyVbus = runtime.rollbackOnly = false;
    runtime.releasedAt = 0;
    runtime.sleepHandover = runtime.sleepAllowCharge = runtime.wakeReset = false;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    runtime.resumeAt = 0;
#endif
    IOLockUnlock(lock);
    uint32_t events = 1;
    PE_parse_boot_argn("piano-port-events", &events, sizeof(events));
    portEvents = events != 0;
#if PIANO_POWER_USE_BQ27Z561
    mode = mcaMode(PE_boot_args());
    cpBootOn = cpBootEnabled(PE_boot_args());
    mcaPump.init(active() && cpBootOn, active(), mippsBootEnabled(PE_boot_args()));
#endif
    unsigned bootLimit = 0;
    PE_parse_boot_argn("piano-charge-limit", &bootLimit, sizeof(bootLimit));
    IOLockLock(lock);
    chargeConfig.reset(bootLimit, 0);
    IOLockUnlock(lock);
    session.model.fixedMv = PIANO_FIXED_PD_MV;
    session.model.maxInputUA = PIANO_PD_INPUT_MAX_UA;
    session.model.pumpSourceUA = PIANO_PUMP_SOURCE_5V_UA;
    session.model.otgBoostMa = PIANO_OTG_BOOST_MA;
    flag("ChargerServiceReady", false); flag("TelemetryValid", false); flag("PMICChannelUp", false);
    IOLockLock(lock);
    if (runtime.lifecycle.state() != PowerLifecycle::Starting) {
        IOService *toRelease = finalizeStoppedLocked();
        IOLockUnlock(lock);
        if (toRelease) toRelease->release();
        return false;
    }
    runtime.lifecycle.setWorkerStarted(true);
    IOLockUnlock(lock);
    thread_t th;
    if (kernel_thread_start(worker, nullptr, &th) != KERN_SUCCESS) {
        IOLockLock(lock);
        runtime.lifecycle.setWorkerStarted(false);
        IOService *toRelease = nullptr;
        if (runtime.lifecycle.state() == PowerLifecycle::Starting) {
            runtime.lifecycle.abortStartBeforeWorker();
            runtime.service = nullptr;
        } else {
            toRelease = finalizeStoppedLocked();
        }
        IOLockWakeup(lock, &runtime.workerExitWait, true);
        IOLockUnlock(lock);
        if (toRelease) toRelease->release();
        return false;
    }
    thread_deallocate(th);
    static const Sm8750AdspClient client = {link, receive};
    Sm8750AdspChannel *ch = sm8750_adsp_channel(PIANO_PMIC_CHANNEL, 1024, 8, 0, &client, nullptr);
    IOLockLock(lock);
    runtime.channel = ch;
    runtime.registered = true;
    if (!ch) {
        runtime.lifecycle.beginStartRollback();
        IOLockWakeup(lock, &runtime.registered, true);
        if (waitForWorkerExitLocked(lock))
            (void)finalizeStoppedLocked();
        else
            runtime.lifecycle.deferFinalize();
        IOLockUnlock(lock);
        return false;
    }
    runtime.lifecycle.markRunning();
    const bool becameRunning = runtime.lifecycle.acceptsRequests();
    if (!becameRunning) {
        // Concurrent stop() entered Stopping while sm8750_adsp_channel() ran.
        // Do not retain or republish; wait for worker exit or defer finalize to it.
        runtime.lifecycle.requestWorkerExit();
        IOLockWakeup(lock, &runtime.registered, true);
        signal();
        if (waitForWorkerExitLocked(lock))
            (void)finalizeStoppedLocked();
        else
            runtime.lifecycle.deferFinalize();
        IOLockUnlock(lock);
        return false;
    }
    service->retain();
    runtime.lifecycle.setRetained(true);
    __atomic_store_n(&snapshotLock, lock, __ATOMIC_RELEASE);
    IOLockWakeup(lock, &runtime.registered, true);
    IOLockUnlock(lock);
#if PIANO_POWER_USE_BQ27Z561
    if (active()) {
        IOLockLock(lock);
        const bool stillRunning = runtime.lifecycle.acceptsRequests();
        IOLockUnlock(lock);
        if (!stillRunning) return false;
        const bool joined = sm8750power::join(service) == kIOReturnSuccess;
        if (!joined) {
            service->PMstop();
        } else {
            bool undoJoin = false;
            IOLockLock(lock);
            if (runtime.lifecycle.acceptsRequests()) {
                runtime.joined = true;
                signal();
            } else {
                undoJoin = true;
            }
            IOLockUnlock(lock);
            if (undoJoin) {
                service->PMstop();
                return false;
            }
        }
    }
#endif
    IOLockLock(lock);
    const bool canPublish = runtime.lifecycle.acceptsRequests();
    IOLockUnlock(lock);
    if (!canPublish) return false;
    wakePump();   // a pump that attached before this start hands its report over now
    wakePen();    // a pen charger that attached before this start reads readiness now
    usbcWake.notify();
    service->registerService();
    if (!piano_smc_start(service))
        IOLog("PianoPower: AppleSMC endpoint did not start\n");
    return true;
}
static void stopRuntime() {
    IOLock *lock = loadRuntimeLock();
    if (!lock) return;
    IOLockLock(lock);
    const StopPlan plan = runtime.lifecycle.beginStop();
    if (plan.runQuiesce) {
        chargeConfig.setPdStop(true);
#if PIANO_POWER_USE_BQ27Z561
        ++runtime.events;
        ++runtime.controls;
#endif
    }
    if (plan.clearSnapshotLock)
        __atomic_store_n(&snapshotLock, nullptr, __ATOMIC_RELEASE);
    IOLockUnlock(lock);
#if PIANO_POWER_USE_BQ27Z561
    if (plan.runQuiesce) {
        quiesceMca(Quiesce::Remove);
        if (active()) {
            IOLockLock(lock);
            const bool joined = runtime.joined;
            runtime.joined = false;
            IOService *svc = runtime.service;
            IOLockUnlock(lock);
            if (joined && svc) svc->PMstop();
        }
    }
#endif
    if (!plan.waitWorker && !plan.finalizeNow) return;
    IOService *toRelease = nullptr;
    bool timedOut = false;
    IOLockLock(lock);
    if (runtime.lifecycle.state() == PowerLifecycle::Stopping &&
        runtime.lifecycle.workerStarted() &&
        !runtime.lifecycle.workerExited()) {
        runtime.lifecycle.requestWorkerExit();
        runtime.up = false;
        runtime.count = 0;
        IOLockWakeup(lock, &runtime.registered, true);
        signal();
        if (waitForWorkerExitLocked(lock)) {
            toRelease = finalizeStoppedLocked();
        } else if (runtime.lifecycle.state() == PowerLifecycle::Stopping) {
            // Defer finalization to the exiting worker (or a later stopRuntime() call)
            // so runtime.service stays valid until the worker actually exits.
            runtime.lifecycle.deferFinalize();
            timedOut = true;
        }
    } else if (runtime.lifecycle.canFinalizeStop()) {
        toRelease = finalizeStoppedLocked();
    }
    IOLockUnlock(lock);
    if (timedOut)
        IOLog("PianoPower: worker exit timed out; deferring finalize until worker exits\n");
    else if (toRelease)
        toRelease->release();
}
}
extern "C" uint64_t piano_power_charge_state(void) {
    return pianopower::chargeConfig.smcChargeStateAtomic();
}
extern "C" bool piano_power_set_smc_charge_limit(unsigned percent, uint8_t flags) {
    return pianopower::setSmcChargeLimit(percent, flags);
}

class PianoPower : public IOService {
    OSDeclareDefaultStructors(PianoPower)
public:
#if PIANO_POWER_USE_BQ27Z561
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (pianopower::active()) {
            if (state == sm8750power::kOff && !pianopower::quiesceMca(pianopower::Quiesce::Sleep))
                sm8750power::cancelSystemSleep("PianoPower","input limit restoration unconfirmed");
            if (state == sm8750power::kOn) {
                IOLock *lock = pianopower::loadRuntimeLock();
                if (lock) {
                    auto &r = pianopower::runtime;
                    IOLockLock(lock);
                    if (r.lifecycle.acceptsRequests()) {
                        r.sleepHandover = false;
                        r.normalGet = {};
                        r.probeReply.wake();
                        r.wakeReset = true;
                        r.sleepIclMa = r.sleepFccMa = 0;
                        ++r.events;
                        ++r.controls;
                        if (!r.running) r.resumeAt = pianopower::uptimeMs();
                        r.running = true;
                        pianopower::signal();
                    }
                    IOLockUnlock(lock);
                }
            }
        }
        return sm8750power::kAckNow;
    }
    void systemWillShutdown(IOOptionBits specifier) override {
        pianopower::quiesceMca(pianopower::Quiesce::Shutdown);
        IOService::systemWillShutdown(specifier);
    }
#endif
    void stop(IOService *provider) override {
        pianopower::stopRuntime();
        IOService::stop(provider);
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
        if (!dict) return kIOReturnBadArgument;
        OSObject *limitObj = dict->getObject("piano-charge-limit");
        OSObject *bypassObj = dict->getObject("piano-charge-bypass");
        OSObject *suspendObj = dict->getObject("piano-input-suspend");
        OSNumber *limit = OSDynamicCast(OSNumber, limitObj), *bypass = OSDynamicCast(OSNumber, bypassObj),
                 *suspend = OSDynamicCast(OSNumber, suspendObj);
        pianopower::ControlRequest r;
        r.limit = limitObj; r.limitNumber = limit; r.limitValue = limit ? limit->unsigned64BitValue() : 0;
        r.bypass = bypassObj; r.bypassNumber = bypass; r.bypassValue = bypass ? bypass->unsigned64BitValue() : 0;
        r.suspend = suspendObj; r.suspendNumber = suspend; r.suspendValue = suspend ? suspend->unsigned64BitValue() : 0;
        switch (pianopower::judgeControls(r, callerPrivilege(current_task()))) {
        case pianopower::ControlAnswer::NotPrivileged: return kIOReturnNotPrivileged;
        case pianopower::ControlAnswer::BadArgument: return kIOReturnBadArgument;
        case pianopower::ControlAnswer::Apply: break;
        }
        pianopower::applyControls(r);
        return kIOReturnSuccess;
    }
    bool start(IOService *provider) override {
        if (!IOService::start(provider) || !pianopower::start(this)) return false;
        sm8750_hid::publish<PowerHidService>(this, sm8750power::kBatteryHidSensors);
        return true;
    }
};
OSDefineMetaClassAndStructors(PianoPower, IOService)
