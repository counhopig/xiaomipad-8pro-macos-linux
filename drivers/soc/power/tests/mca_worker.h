// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by mca_pump.cpp to reuse its pump and I2C fixtures. Exercise
// the actual worker and checked write callback with a simulated transport.
#pragma once
#include "Sm8750PowerState.h"
#include "McaUsbCProbe.h"
#include "../../../common/include/Sm8750AdspContract.h"

extern "C" void sm8750_adsp_health(Sm8750AdspHealth *h) {
    *h = {};
    h->version = SM8750_ADSP_HEALTH_VERSION;
    h->dsp_up = h->charger_generation = 1;
    h->charger_pd = 0x1fffffff;
}

namespace worker {
using sm8750power::ChargeRequestSnapshot;
static sm8750power::ChargeConfigStore chargeConfig;
static constexpr unsigned pdUp = 0x1fffffff;
static struct Runtime {
    struct Service { template<class T> void setProperty(const char *, T) {} } *service = nullptr;
    sm8750power::McaUsbCProbe::NormalGet normalGet{};
    McaTicket ticket{};
    bool shutdownPending = false, verifyVbus = false, rollbackOnly = false;
    uint64_t releasedAt = 0;
    bool up = true, joined = true, running = true, pumpBusy = false, supervised = false;
    bool sleepHandover = false, sleepAllowCharge = false, wakeReset = false;
    unsigned lock = 0, channel = 0, count = 0, events = 7, epoch = 1, controls = 0, dropped = 0;
    unsigned permitEpoch = 0, permitPd = 0, unsentRaise = 0, sleepIclMa = 0, sleepFccMa = 0, sleepEvent = 0;
} runtime;
static struct Link {
    Sm8750ChargeContract contract{};
    unsigned epoch = 1, pd = 1;
    uint64_t contractRefresh = 0;
} session;
static McaInput busInput;
static McaPolicy policy;
static McaDecision decision{};
static McaControl control;
static McaPump mcaPump;
static McaProtection lastHealth;
static McaReadings lastMcaReadings;
static bool hasLastMcaReadings, hasLastHealth, controlChanged, cpBootOn;
static uint32_t lastMcaReadingsEvent, reviewedEvent, seenControls, floorEvent, reviewedGeneration, reviewedDrops;
static uint64_t raiseUntil, floorUntil, directGaugeRefresh, reviewedAt, lastHealthAt, lastMcaReadingsAt, nowMs;

static bool active() { return true; }
static bool reviewing() { return true; }
static uint64_t uptimeMs() { return nowMs; }
static constexpr unsigned kIOPMDriverAssertionCPUBit = 1, kIOPMDriverAssertionPreventSystemIdleSleepBit = 2;
static constexpr unsigned kIOPMDriverAssertionLevelOn = 255;
static uint64_t awake;
static struct IOPMrootDomain {
    uint64_t id = 0, serial = 100;
    unsigned attempts = 0, releases = 0, mask = 0;
    bool fail = false;
    uint64_t createPMAssertion(unsigned bits, unsigned level, Runtime::Service *owner, const char *name) {
        assert(bits == 0x03);
        assert(!locked && !id && level == kIOPMDriverAssertionLevelOn);
        assert(owner == runtime.service && !strcmp(name, "org.piano.driver.PianoPower.charging"));
        ++attempts;
        if (fail) return 0;
        mask = bits;
        return id = ++serial;
    }
    void releasePMAssertion(uint64_t held) {
        assert(!locked && held && held == id);
        ++releases;
        id = mask = 0;
    }
} domain;
struct IOService { static IOPMrootDomain *getPMRootDomain() { return &domain; } };
#include "KeepAwake.inc"
static void clearLastMcaReadings() { hasLastMcaReadings = false; }
static void reportPolicy(McaDecision d) { decision = d; if (!d.safe) policy.invalidate(); }
static void inspectGuardLocked(McaInput::GuardRead, unsigned) {}
static int sm8750_thermal_connector(const char *, int32_t *mc, uint64_t *at) {
    *mc = 25000; *at = nowMs; return 0;
}
static void IOLockLock(unsigned) { assert(!locked); locked = true; }
static void IOLockUnlock(unsigned) { assert(locked); locked = false; }
static void IOLockWakeup(unsigned, bool *, bool) {}
static void IOLog(const char *, ...) {}
static void signal() {}
static constexpr int kMillisecondScale = 1, THREAD_UNINT = 0, THREAD_TIMED_OUT = 1, kOSBooleanTrue = 1;
static unsigned waitBudget;
static void clock_interval_to_deadline(unsigned ms, int, uint64_t *deadline) { *deadline = waitBudget = ms; }
static void (*onWait)();
static int IOLockSleepDeadline(unsigned lock, bool *, uint64_t deadline, int) {
    if (!onWait) return THREAD_TIMED_OUT;
    assert(deadline == 10000);
    IOLockUnlock(lock);
    onWait();
    onWait = nullptr;
    IOLockLock(lock);
    return 0;
}

static uint8_t packet[276];
static bool deferCheck;
static int sm8750_adsp_send(unsigned, const uint8_t *p, unsigned n) {
    assert(n == sizeof packet && !pbat_le32(packet));
    memcpy(packet, p, n);
    return 0;
}
static int sm8750_adsp_send_checked(unsigned channel, const uint8_t *p, unsigned n,
                                    int (*check)(const uint8_t *, uint32_t, int)) {
    if (!deferCheck) assert(check(p, n, 0));
    return sm8750_adsp_send(channel, p, n);
}
#include "McaWorker.inc"

static void submit(unsigned prop, unsigned value, bool read = false) {
    assert(serviceControl(nowMs, true));
    assert(pbat_le32(packet + 8) == (read ? 1u : 2u) && pbat_le32(packet + 12) == prop);
    assert(read || pbat_le32(packet + 20) == value);
}

static void respond(unsigned value, bool reject = false) {
    uint8_t reply[280]{};
    memcpy(reply, packet, 16);
    pbat_put32(reply + 16, reject);
    pbat_put32(reply + 20, pbat_le32(packet + 16));
    pbat_put32(reply + 24, value);
    assert(receiveControlLocked(reply, sizeof reply, ++nowMs));
    memset(packet, 0, sizeof packet);
    runtime.ticket = {};
    controlChanged = true;
}

static void exchange(unsigned prop, unsigned value, bool reject = false, bool read = false) {
    submit(prop, value, read);
    respond(value, reject);
}

static void reset() {
    keepAwake(false);
    controlChanged = false;
    runtime = {};
    session = {};
    seenControls = 0;
    busInput = {};
    control = {};
    policy = {};
    decision = {};
    mcaPump.init(false);
    auto &c = session.contract;
    c.initialized = c.linked = c.status_valid = c.connected = c.sink = 1;
    reviewedGeneration = c.generation = 1;
    lastMcaReadingsEvent = reviewedEvent = runtime.events;
    lastHealthAt = lastMcaReadingsAt = reviewedAt = c.updated_ms = nowMs = 100;
    raiseUntil = nowMs + 1000;
    hasLastHealth = hasLastMcaReadings = true;
    lastMcaReadings = {5000000, 99000, 100, 100, PIANO_CHG_T_DCP, 0, 0, 0, 2, 1, 0, 0, 30, 0, 4520};
    lastHealth.pumpOff = true;
    for (unsigned i : {0, 1}) {
        lastHealth.alertsClear[i] = lastHealth.connectorCool[i] = lastHealth.pack[i].ok = true;
        lastHealth.pack[i].voltageMv = 4031;
        lastHealth.pack[i].tempDeciC = 300;
    }
}

static void assertionLifetime() {
    reset();
    Runtime::Service service;
    runtime.service = &service;
    keepAwake(true);
    const auto held = awake;
    keepAwake(true);
    assert(held && awake == held && domain.attempts == 1 && domain.mask == 3);
    workerExit();
    keepAwake(false);
    assert(!awake && !domain.mask && domain.releases == 1);

    decision = {"step", 500, 500, true};
    domain.fail = true;
    assert(!serviceControl(nowMs, true) && !awake && !control.busy() && !pbat_le32(packet));
    assert(domain.attempts == 2 && !domain.mask && domain.releases == 1);
    domain.fail = false;

    // No control change when a requested FCC cannot be raised at the 100 mA floor.
    decision = {"fcc", 500, 0, true};
    decision.fcc = 1000;
    assert(!serviceControl(nowMs, true) && !control.dirty());
    assert(domain.attempts == 3 && !awake && !domain.mask && domain.releases == 2);

    lastMcaReadings.type = PIANO_CHG_T_SDP;
    for (auto &pack : lastHealth.pack) pack.currentMa = -200;
    decision = {"step", 500, 500, true};
    exchange(kPropIcl, 500);
    const auto sdp = awake;
    assert(sdp && domain.mask == 3 && control.dirty());
    session.contract.connected = session.contract.sink = 0;
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    assert(awake == sdp);
    exchange(kPropIcl, 100, false, true);
    assert(!serviceControl(nowMs, true) && !runtime.supervised && !awake && !domain.mask);
    runtime.service = nullptr;

    reset();
    assert(control.startPumpOp(kPropIcl, 100, true));
    submit(kPropIcl, 100);
    assert(control.pumpUnresolved() && !control.dirty() && awake && domain.mask == 3);
    respond(100);
    assert(!serviceControl(nowMs, true) && !control.pumpUnresolved() && !awake);
}

static void offlineBoardWriteTimeout() {
    reset();
    mcaPump.init(false, true); // Board setup without pump gauge publication.
    submit(kPropCpState, 1);
    assert(runtime.ticket.possible && runtime.supervised && awake && domain.mask == 3);
    const auto releases = domain.releases;
    memset(packet, 0, sizeof packet); // Link lost without an ACK.
    runtime.up = false;
    nowMs += 3100;
    assert(serviceControl(nowMs, false) && control.pumpUnresolved());
    assert(runtime.supervised && awake && domain.mask == 3);
    // The next pass consumes the timed-out write, even while offline.
    assert(!serviceControl(nowMs, false) && !control.pumpUnresolved());
    assert(!runtime.supervised && !awake && !domain.mask);
    for (unsigned i = 0; i < 1000; ++i) assert(!serviceControl(++nowMs, false));
    assert(!runtime.supervised && !awake && !domain.mask && domain.releases == releases + 1);
}

static void enterSleep() {
    IOLockLock(runtime.lock);
    beginQuiesceLocked(false);
    IOLockUnlock(runtime.lock);
}

static void notifySource() {
    uint8_t notify[24]{};
    pbat_put32(notify, SM8750_CONTRACT_OWNER);
    pbat_put32(notify + 4, 2);
    pbat_put32(notify + 8, SM8750_CONTRACT_NOTIFY);
    ++runtime.events;
    assert(sm8750_contract_receive(&session.contract, nowMs, notify, sizeof notify) == 1);
    assert(session.contract.notify_pending);
}

static void requestWake() {
    runtime.sleepHandover = false;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    runtime.running = runtime.wakeReset = true;
    ++runtime.events;
    ++runtime.controls;
}

static void wake() {
    requestWake();
    serviceControl(nowMs, true);
}

static void sleepSample(bool thermal) {
    reset();
    lastHealth.pack[1].voltageMv = 4000;
    auto &c = session.contract;
    if (!thermal) {
        lastMcaReadings.fv = 5200;
        c.pd = c.valid = c.pdos = 1;
        c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
        c.source_pdo[0] = ((5000u / 50u) << 10) | (3000u / 10u);
    }
}

static void retainedSample(bool thermal, unsigned aiclOn = 0) {
    sleepSample(thermal);
    auto &c = session.contract;
    lastMcaReadings.icl = thermal ? 500 : 1500;
    lastMcaReadings.aiclOn = aiclOn;
    decision = policy.evaluate(c, {}, lastMcaReadings, lastHealth, nowMs, control.expected(), 100, false);
    assert(!strcmp(decision.reason, "limit") && decision.floorMismatch == (aiclOn <= 1));
    // Without the pending floor, both fixtures would increase sleep ICL.
    auto plan = computeSleepHandover(c, &lastMcaReadings, &lastHealth, extractFixed5vMa(c, nullptr),
                                     true, false, false, false, false, false, false, false, false);
    assert(!plan.faultWithdraw && plan.allowCharge != thermal && plan.iclMa == (thermal ? 1500u : 3000u));
}

static void retainedFloor(bool thermal) {
    retainedSample(thermal);
    exchange(kPropIcl, lastMcaReadings.icl, false, true);
    assert(control.syncingFloor() && control.writing() && control.target() == 100);
    enterSleep();
}

static void sleepCachedLimits() {
    for (bool thermal : {true, false}) {
        for (bool rejected : {false, true}) {
            retainedSample(thermal, rejected ? 0 : 2);
            if (rejected) {
                exchange(kPropIcl, lastMcaReadings.icl, false, true);
                exchange(kPropIcl, 100, true);
                // An incomplete SMC refresh replaces the verdict but keeps
                // the last complete sample, including its retained ICL.
                reportPolicy({"readings"});
            }
            assert(hasLastMcaReadings && !decision.floorMismatch && !control.syncingFloor());
            enterSleep();
            assert(!serviceControl(nowMs, true) && !pbat_le32(packet));
            assert(control.sleepPlan().faultWithdraw && !control.sleepHandedOver());
            assert(!runtime.supervised && !runtime.sleepHandover && !control.dirty());
            wake();
            assert(!control.busy() && !control.isBypassOwned() && !runtime.supervised);
            if (rejected) assert(!control.syncFloor(nowMs + 1999)); // Sleep must not reset the refusal cooldown.
        }
    }
    // Even a matching ICL cannot substitute for a valid AICL status or sample.
    for (bool missing : {false, true}) {
        reset();
        if (missing) clearLastMcaReadings();
        else lastMcaReadings.aiclOn = 2;
        enterSleep();
        assert(!serviceControl(nowMs, true) && !pbat_le32(packet));
        assert(control.sleepPlan().faultWithdraw && !control.sleepHandedOver() && !runtime.supervised);
    }
}

static void sleepFloorReplies() {
    for (bool thermal : {true, false}) {
        for (bool confirm : {false, true}) {
            retainedSample(thermal);
            const unsigned retained = lastMcaReadings.icl;
            if (confirm) {
                exchange(kPropIcl, retained, false, true);
                exchange(kPropIcl, 100);
            }
            submit(kPropIcl, 0, true);
            enterSleep();
            respond(retained); // The awake reply arrives before the first sleep pass.
            assert(control.syncingFloor() && !control.sleepHandedOver());
            exchange(kPropIcl, retained, false, true);
            assert(runtime.supervised && runtime.sleepHandover && !control.dirty());
            exchange(kPropIcl, 100);
            assert(runtime.supervised && !control.sleepHandedOver());
            exchange(kPropIcl, 100, false, true);
            assert(!serviceControl(nowMs, true) && !runtime.supervised && !runtime.sleepHandover);
            assert(!control.busy() && !control.dirty() && !control.syncingFloor());
        }
    }

    // Ignore even a pre-quiesce 100 mA result. A real source change,
    // however, revokes the floor attempt instead of transferring its grant.
    for (bool notify : {false, true}) {
        retainedSample(true);
        submit(kPropIcl, 0, true);
        enterSleep();
        if (notify) notifySource();
        respond(100);
        assert(control.syncingFloor() == !notify);
        if (!notify) exchange(kPropIcl, 100, false, true);
        assert(!serviceControl(nowMs, true) && !pbat_le32(packet));
        assert(!control.sleepHandedOver() && !runtime.supervised && !control.busy());
    }
}

static void sleepDuringFloorSync() {
    for (bool thermal : {true, false}) {
        retainedFloor(thermal);
        // Quiesce revoked the awake Inspect. Reinspect under the sleep event.
        exchange(kPropIcl, lastMcaReadings.icl, false, true);
        assert(runtime.supervised && runtime.sleepHandover && control.sleepPlan().faultWithdraw);
        assert(!runtime.sleepIclMa && !runtime.sleepFccMa && !control.dirty());
        exchange(kPropIcl, 100);
        assert(runtime.supervised && runtime.sleepHandover);
        exchange(kPropIcl, 100, false, true);
        assert(!serviceControl(nowMs, true) && !runtime.supervised && !runtime.sleepHandover);
        // No FCC or charger-enable writes, so the original 500/1 stay intact.
        assert(!control.busy() && !control.dirty() && !control.isBypassOwned());
        assert(control.expected() == 100 && !control.syncingFloor() && !control.sleepFaulted());
        wake();
        assert(!runtime.supervised && !control.dirty() && !pbat_le32(packet));
    }

    // An already-applied floor needs no second write. A notification
    // between the new Inspect and Lower must invalidate that read.
    for (bool notify : {false, true}) {
        retainedFloor(true);
        exchange(kPropIcl, notify ? 500 : 100, false, true);
        if (notify) notifySource();
        assert(!serviceControl(nowMs, true) && !pbat_le32(packet));
        assert(!runtime.supervised && !runtime.sleepHandover && !control.busy());
    }

    // A rejected floor still yields the bus with the normal 2 s cooldown.
    retainedFloor(false);
    exchange(kPropIcl, 1500, false, true);
    exchange(kPropIcl, 100, true);
    assert(!serviceControl(nowMs, true) && !runtime.supervised && !runtime.sleepHandover);
    wake();
    assert(!control.syncFloor(nowMs + 1999) && control.syncFloor(nowMs + 2000));

    // If the PM wait ends while Lower is in flight, its only possible
    // effect is 100 mA. There is no FCC or bypass ownership to strand.
    retainedFloor(true);
    exchange(kPropIcl, 500, false, true);
    submit(kPropIcl, 100);
    assert(runtime.ticket.possible && runtime.supervised);
    memset(packet, 0, sizeof packet);
    nowMs += 2500;
    wake();
    nowMs += 500;
    assert(!serviceControl(nowMs, true) && !runtime.supervised && !control.dirty());
    assert(!control.busy() && !control.sleepFaulted() && !control.isBypassOwned());
}

static void vetoQueuedRaise() {
    reset();
    lastMcaReadings.fv = 5200;
    decision = {"step", 3000, 500, true};
    deferCheck = true;
    submit(kPropIcl, 500);
    deferCheck = false;
    enterSleep();
    notifySource();
    assert(!checkWrite(packet, sizeof packet, 0) && !runtime.ticket.possible);
    memset(packet, 0, sizeof packet); // GLINK drops the vetoed request without an ACK.
    serviceControl(nowMs, true);
    assert(!control.unanswered() && !control.dirty() && !runtime.supervised);
    assert(control.sleepPlan().faultWithdraw && !control.sleepFaulted() && !awake);
    assert(!runtime.sleepHandover && !control.busy() && !pbat_le32(packet));
    wake();
    assert(!control.unanswered() && !control.blocked() && !runtime.supervised);
}

static void lateSleepAck(unsigned prop, unsigned value) {
    submit(prop, value);
    const auto sent = nowMs;
    nowMs += 2500;
    wake();
    assert(!control.isSleepHandover() && control.waiting() && runtime.ticket.possible);
    respond(value);
    assert(nowMs == sent + 2501 && !control.waiting() && !control.sleepFaulted());
}

static void rollbackIcl(unsigned delivered) {
    exchange(kPropIcl, delivered, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
}

static void checkRetiredSleep() {
    assert(!control.busy() && !control.dirty() && control.expected() == 100);
    assert(!serviceControl(nowMs, true) && !runtime.supervised && !awake && !pbat_le32(packet));
}

static void lateSleepReplies() {
    // The 500 mA thermal FCC is a permitted floor write even when awake.
    // A retired SleepFcc must not keep taking the bus from gauge polls.
    for (unsigned initial : {100u, 500u}) {
        reset();
        lastHealth.pack[1].voltageMv = 4000;
        if (initial > 100) control.syncAfterPump(initial);
        lastMcaReadings.icl = initial;
        enterSleep();
        lateSleepAck(kPropFcc, 500);
        assert(control.fccCurrent() == 500 && !control.isBypassOwned());
        if (initial > 100) rollbackIcl(initial);
        checkRetiredSleep();
        for (unsigned i = 0; i < 128; ++i) assert(!serviceControl(++nowMs, true));
    }

    for (bool thermal : {false, true}) {
        for (bool icl : {false, true}) {
            reset();
            if (!thermal) lastMcaReadings.fv = 5200;
            enterSleep();
            if (thermal) exchange(kPropFcc, 500);
            if (icl) {
                const unsigned delivered = thermal ? 1500 : 2000;
                exchange(thermal ? kPropChgEnable : kPropFcc, thermal ? 0 : 2000);
                lateSleepAck(kPropIcl, delivered);
                assert(control.expected() == delivered && control.dirty());
                rollbackIcl(delivered);
            } else {
                lateSleepAck(thermal ? kPropChgEnable : kPropFcc, thermal ? 0 : 2000);
            }
            assert(control.dirty());
            assert(thermal ? control.isBypassOwned() : control.fccCurrent() == 2000);
            submit(thermal ? kPropChgEnable : kPropFcc, thermal ? 1 : 500);
            assert(runtime.supervised && awake);
            respond(thermal ? 1 : 500);
            checkRetiredSleep();
        }
    }
}

// Both steps can be issued before ICL is lowered during sleep handover.
static void repeatSleepRecovery(bool hv) {
    sleepSample(false);
    lastMcaReadings.icl = 500;
    control.syncAfterPump(500);
    if (hv) {
        decision = {"pps-ask", 2500, 0, true};
        decision.askHvKind = HvKind::Pps;
        decision.ppsWord = encodePpsWord(9000, 2150);
        exchange(kPropPps, decision.ppsWord);
        control.confirmHv(nowMs);
        assert(control.isHvOwned() && control.hvVoltage() == 9000);
    } else {
        decision = {"thermal", 1500, 0, true};
        decision.wantBypass = true;
        decision.bypassReason = "thermal";
        exchange(kPropChgEnable, 0);
        assert(control.isBypassOwned());
    }
    const auto held = awake;
    assert(held && domain.mask == 3);
    const auto start = nowMs;
    enterSleep();
    submit(hv ? kPropPdFixed : kPropChgEnable, hv ? 5000 : 1);
    const auto id = control.request();
    nowMs += 2500;
    wake();
    assert(control.waiting() && runtime.ticket.possible && runtime.supervised);
    nowMs += 100;
    enterSleep();
    assert(serviceControl(nowMs, true) && control.request() == id && control.sleepFaulted());
    respond(hv ? 5000 : 1);
    assert(nowMs == start + 2601 && !control.isHvOwned() && !control.isBypassOwned());
    assert(control.due(nowMs) && !control.writing() && control.expected() == 500);
    assert(runtime.supervised && control.dirty() && control.sleepFaulted());
    assert(awake == held);
    rollbackIcl(500);
    checkRetiredSleep();
    assert(!runtime.sleepHandover && !control.sleepFaulted() && !control.sleepHandedOver());
}

// A second quiesce can precede the 3 s wire deadline of the first sleep.
// Its missing-sample plan must not discard the old ticket or its value.
static void repeatSleep(unsigned initial, bool thermal, bool icl, bool timeout) {
    sleepSample(thermal);
    lastMcaReadings.icl = initial;
    if (initial > 100) control.syncAfterPump(initial);
    const auto start = nowMs;
    enterSleep();
    if (thermal) exchange(kPropFcc, 500);
    if (icl) {
        exchange(thermal ? kPropChgEnable : kPropFcc, thermal ? 0 : 3000);
        nowMs = start + 2200;
    }
    const unsigned value = thermal ? (icl ? 1500 : 0) : 3000;
    const auto sent = nowMs;
    submit(icl ? kPropIcl : thermal ? kPropChgEnable : kPropFcc, value);
    const auto id = control.request();
    nowMs = start + 2500;
    wake();
    assert(runtime.supervised && control.waiting() && runtime.ticket.possible);
    nowMs += icl ? 2000 : 100;
    enterSleep();
    assert(serviceControl(nowMs, true) && control.request() == id && runtime.ticket.id == id);
    assert(control.sleepFaulted() && runtime.supervised && !runtime.sleepIclMa && !runtime.sleepFccMa);
    if (timeout) {
        memset(packet, 0, sizeof packet);
        nowMs = sent + 3000;
    } else {
        respond(value);
        if (icl) assert(control.expected() == value);
        else if (thermal) assert(control.isBypassOwned());
        else assert(control.fccCurrent() == value);
    }
    if (icl || initial > 100) rollbackIcl(icl ? value : initial);
    submit(thermal ? kPropChgEnable : kPropFcc, thermal ? 1 : 500);
    assert(runtime.supervised && control.sleepFaulted() && control.dirty());
    respond(thermal ? 1 : 500);
    checkRetiredSleep();
    assert(!runtime.sleepHandover && !control.sleepFaulted() && !control.sleepHandedOver());
}

static void wakeBeforeTimeout() {
    reset();
    lastMcaReadings.fv = 5200;
    enterSleep();
    exchange(kPropFcc, 2000);
    submit(kPropIcl, 2000);
    assert(runtime.ticket.possible);
    memset(packet, 0, sizeof packet);
    nowMs += 2500;
    wake();
    assert(control.waiting() && !control.isSleepHandover());
    nowMs += 500;
    exchange(kPropIcl, 2000, false, true);
    assert(runtime.supervised && control.dirty() && !control.sleepFaulted());
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    exchange(kPropFcc, 500);
    assert(!serviceControl(nowMs, true) && !runtime.supervised && !control.dirty());

    auto &c = session.contract;
    c.connected = 0;
    assert(!serviceControl(nowMs, true));
    c.connected = 1;
    ++c.generation;
    for (unsigned i = 0; i < 4; ++i) {
        nowMs += 2000;
        lastMcaReadings.icl = 1500;
        hasLastMcaReadings = true;
        lastMcaReadingsEvent = reviewedEvent = runtime.events;
        reviewedGeneration = c.generation;
        reviewedAt = lastMcaReadingsAt = c.updated_ms = nowMs;
        raiseUntil = nowMs + 1000;
        ++c.seq;
        decision = policy.evaluate(c, {}, lastMcaReadings, lastHealth, nowMs, control.expected(), 100, false);
        assert(decision.floorMismatch);
        exchange(kPropIcl, 1500, false, true);
        exchange(kPropIcl, 100);
        exchange(kPropIcl, 100, false, true);
        assert(!control.sleepFaulted() && !control.busy() && !control.dirty());
    }
}

static void sleepRaiseTimeout() {
    reset();
    lastMcaReadings.fv = 5200;
    auto &c = session.contract;
    c.pd = c.valid = c.pdos = 1;
    c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
    c.source_pdo[0] = ((5000u / 50u) << 10) | (3000u / 10u);
    decision = {"step", 3000, 500, true};
    submit(kPropIcl, 500);
    const auto held = awake;
    enterSleep();
    assert(serviceControl(nowMs, true) && control.isSleepHandover());
    respond(500);
    exchange(kPropFcc, 3000);
    submit(kPropIcl, 3000);
    assert(runtime.ticket.possible);
    memset(packet, 0, sizeof packet); // no ACK
    nowMs += 3000;
    exchange(kPropIcl, 500, false, true);
    assert(held && held == awake && domain.mask == 3);
    assert(runtime.supervised && control.dirty() && control.sleepFaulted());
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    exchange(kPropFcc, 500);
    assert(!serviceControl(nowMs, true) && !awake && !runtime.supervised && !control.dirty());
}

static void sleepSourceChanges() {
    reset();
    lastHealth.pack[1].voltageMv = 4000;
    enterSleep();
    exchange(kPropFcc, 500);
    submit(kPropChgEnable, 0);
    // Ingress advances the event before dispatch. CCI is still unresolved
    // when the charger-disable completion reaches the worker.
    notifySource();
    respond(0);
    assert(serviceControl(nowMs, true));
    assert(pbat_le32(packet + 12) != kPropIcl || pbat_le32(packet + 20) != 1500);
    assert(pbat_le32(packet + 12) == kPropChgEnable && pbat_le32(packet + 20) == 1);
    respond(1);
    assert(!serviceControl(nowMs, true) && !control.dirty());
    assert(control.sleepPlan().faultWithdraw && !control.sleepFaulted());
    assert(!runtime.supervised && !runtime.sleepHandover && control.expected() == 100);

    // Either condition alone must stop a new FCC vote, including a change
    // between the last completed review and the quiesce boundary.
    for (bool pending : {false, true}) {
        reset();
        lastMcaReadings.fv = 5200;
        if (pending) session.contract.notify_pending = 1;
        else ++runtime.events;
        enterSleep();
        assert(!serviceControl(nowMs, true) && !pbat_le32(packet));
        assert(control.sleepPlan().faultWithdraw && !runtime.supervised);

        reset();
        lastMcaReadings.fv = 5200;
        enterSleep();
        exchange(kPropFcc, 2000);
        if (pending) session.contract.notify_pending = 1;
        else ++runtime.events;
        exchange(kPropFcc, 500);
        assert(!serviceControl(nowMs, true) && !runtime.supervised);
        assert(control.sleepPlan().faultWithdraw && !control.sleepFaulted());
    }

    // A final completion after revocation must also preserve ownership.
    for (bool changed : {false, true}) {
        reset();
        lastMcaReadings.fv = 5200;
        enterSleep();
        floorEvent = 0;
        exchange(kPropFcc, 2000);
        submit(kPropIcl, 2000);
        assert(!floorEvent && runtime.ticket.event == runtime.sleepEvent);
        assert(awake && domain.mask == 3);
        if (changed) ++runtime.events;
        respond(2000);
        if (changed) {
            assert(control.sleepFaulted() && control.dirty());
            exchange(kPropIcl, 2000, false, true);
            exchange(kPropIcl, 100);
            exchange(kPropIcl, 100, false, true);
            exchange(kPropFcc, 500);
        } else assert(control.sleepHandedOver());
        assert(!serviceControl(nowMs, true) && !awake && !runtime.supervised && !control.dirty());
    }
}

static void busReview(unsigned delay, unsigned uv = 5020000, unsigned ua = 394000, bool manual = false) {
    nowMs += delay;
    auto &c = session.contract;
    ++c.seq;
    reviewedGeneration = c.generation;
    reviewedAt = lastMcaReadingsAt = c.updated_ms = nowMs;
    lastMcaReadingsEvent = reviewedEvent = runtime.events;
    raiseUntil = nowMs + 1000;
    hasLastMcaReadings = true;
    auto &m = lastMcaReadings;
    m.icl = m.aicl = control.expected();
    m.uv = uv;
    m.ua = ua;
    UsbcPanState pan{};
    pan.subscribed = 1;
    reportPolicy(policy.evaluate(c, pan, m, lastHealth, nowMs, m.icl, 0, false, nullptr,
                                 control.isHvOwned(), control.isHvFailed(), control.settlingHv(),
                                 control.activeHvKind(), control.isPpsFailed(), false, false, manual));
    control.recordBus(decision, m, c, nowMs, reviewedEvent);
    if (control.blocked()) decision.next = 0;
}

static void busSource() {
    auto &c = session.contract;
    c.initialized = c.status_valid = c.sink = c.connected = c.linked = 1;
    c.wanted = 0;
    c.valid = c.pd = 1;
    c.enabled = 0xd8050000;
    c.status_flags = 11u << 16;
    c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
    c.pdos = 7;
    c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
    c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 11000, 2150);
    c.rdo = 0x7301f42b;
    c.mv = 5000;
    c.ma = c.source_ma = 2150;
}

static void busSetup() {
    reset();
    busSource();
    lastMcaReadings.type = 11;
    lastMcaReadings.fv = 5200;
    for (auto &pack : lastHealth.pack) {
        pack.socPct = 42;
        pack.status = bq27z561::kStatusDsg;
    }
    control.syncAfterPump(500);
}

static void busTrip(unsigned uv = 5020000, unsigned ua = 0) {
    busReview(100, uv, ua);
    assert(decision.fault);
    if (control.busRecovery().attempted) assert(!decision.transientBus);
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    assert(control.blocked() && !control.dirty() && !control.busy());
}

static void busWait(unsigned delay, unsigned uv = 5020000, unsigned ua = 394000) {
    busReview(delay, uv, ua);
    assert(!serviceControl(nowMs, true) && control.blocked() && !pbat_le32(packet));
}

static void busRetry() {
    busWait(10000);
    assert(control.busRecovery().count == 1);
    for (unsigned i = 0; i < 8; ++i) assert(!serviceControl(nowMs, true));
    assert(control.busRecovery().count == 1);
    busWait(2000);
    busReview(2000);
    submit(kPropIcl, 500);
    assert(!control.blocked() && control.expected() == 100);
    respond(500);
    assert(control.busy() && control.expected() == 100);
    exchange(kPropIcl, 500, false, true);
    assert(!control.busy() && control.expected() == 500);
}

static void sleepFaultRace() {
    // Replies are drained before serviceControl. A matching probe reply
    // can therefore arrive after quiesce but before sleep starts rollback.
    for (bool resumed : {false, true}) for (bool verify : {true, false}) {
        busSetup();
        busTrip();
        busWait(10000);
        busWait(2000);
        busReview(2000);
        submit(kPropIcl, 500);
        if (verify) {
            respond(500);
            submit(kPropIcl, 500, true);
        }
        assert(control.probingBus());
        enterSleep();
        if (resumed) requestWake(); // Both boundaries precede reply dispatch.
        respond(500);
        const bool rejected = control.expected() == 100 && control.blocked() && control.recovering();
        rollbackIcl(500);
        checkRetiredSleep();
        if (!resumed) wake();
        busSource();
        busReview(2000);
        serviceControl(nowMs, true);
        busReview(2000);
        serviceControl(nowMs, true);
        assert(!pbat_le32(packet) && "second raise after quiesced probe reply");
        assert(rejected && control.blocked() && control.busRecovery().attempted);
        for (unsigned i = 0; i < 20; ++i) {
            busReview(2000, 5020000, 394000, i >= 10);
            assert(!serviceControl(nowMs, true) && control.blocked() && !pbat_le32(packet));
        }
        session.contract.connected = 0;
        serviceControl(nowMs, true);
        assert(!control.blocked() && !control.busRecovery().attempted);
    }

    // A failed probe is already rolling back when sleep arrives. Stale
    // Inspect and Confirm replies must be repeated under the new event.
    for (unsigned phase = 0; phase < 3; ++phase) {
        busSetup();
        busTrip();
        busWait(10000);
        busWait(2000);
        busReview(2000);
        exchange(kPropIcl, 500);
        exchange(kPropIcl, 100, false, true);
        assert(control.blocked() && !control.probingBus());
        if (phase > 0) exchange(kPropIcl, 500, false, true);
        if (phase > 1) exchange(kPropIcl, 100);
        submit(kPropIcl, phase ? 100 : 500, phase != 1);
        enterSleep();
        respond(phase ? 100 : 500);
        if (phase == 1) exchange(kPropIcl, 100, false, true);
        else rollbackIcl(phase ? 100 : 500);
        checkRetiredSleep();
        wake();
        assert(control.blocked() && control.busRecovery().attempted);
    }

    // Quiesce between pollDirectGauges and serviceControl. The first
    // withdrawal belongs to sleep, before any awake inhibit was set.
    for (unsigned fault = 0; fault < 3; ++fault) {
        busSetup();
        if (fault == 1) lastMcaReadings.wet = 1;
        busReview(100, fault ? 5020000 : 5500001, fault == 2 ? 0 : 394000);
        assert(decision.fault && !control.blocked());
        if (!fault) assert(decision.busFault == BusFault::OverVoltage);
        enterSleep();
        rollbackIcl(500);
        const bool latched = control.blocked();
        checkRetiredSleep();
        wake();
        busSource();
        lastMcaReadings.wet = 0;
        if (!fault) assert(control.busRecovery().fault);
        busReview(2000);
        serviceControl(nowMs, true);
        busReview(2000);
        serviceControl(nowMs, true);
        assert(!pbat_le32(packet) && "sleep lost first fault and allowed an ICL raise");
        assert(latched && control.blocked() && !control.busRecovery().candidate);
        for (unsigned i = 0; i < 20; ++i) {
            busReview(2000, 5020000, 394000, i >= 10);
            assert(!serviceControl(nowMs, true) && control.blocked() && !pbat_le32(packet));
        }
        session.contract.connected = 0;
        serviceControl(nowMs, true);
        assert(!control.blocked());
    }

    // Quiesce a probe with either its write or its verification outstanding.
    for (bool verifying : {false, true}) {
        busSetup();
        busTrip();
        busWait(10000);
        busWait(2000);
        busReview(2000);
        submit(kPropIcl, 500);
        if (verifying) {
            respond(500);
            submit(kPropIcl, 500, true);
        }
        uint8_t late[280]{};
        memcpy(late, packet, 16);
        pbat_put32(late + 20, pbat_le32(packet + 16));
        pbat_put32(late + 24, 500);
        memset(packet, 0, sizeof packet);
        enterSleep();
        submit(kPropIcl, 500, true);
        assert(control.blocked() && control.unanswered() == !verifying);
        // A late write ACK restarts inspection. An obsolete Verify reply
        // must never satisfy the new Inspect or promote the old vote.
        assert(receiveControlLocked(late, sizeof late, ++nowMs) == !verifying);
        if (!verifying) {
            memset(packet, 0, sizeof packet);
            submit(kPropIcl, 500, true);
        }
        respond(500);
        exchange(kPropIcl, 100);
        exchange(kPropIcl, 100, false, true);
        checkRetiredSleep();
        wake();
        busSource();
        assert(control.blocked() && control.busRecovery().attempted);
        for (unsigned i = 0; i < 10; ++i) busWait(2000);
    }

    // The sleep sequencer already owns the next write when a fault arrives.
    sleepSample(false);
    control.syncAfterPump(500);
    lastMcaReadings.icl = 500;
    enterSleep();
    exchange(kPropFcc, 3000);
    assert(control.isSleepHandover());
    reportPolicy(McaDecision::inhibit("connector"));
    rollbackIcl(500);
    exchange(kPropFcc, 500);
    checkRetiredSleep();
    wake();
    assert(control.blocked());
}

static void busRecovery() {
    sleepFaultRace();
    busSetup();
    busTrip();
    busRetry();
    busReview(2000);
    assert(!serviceControl(nowMs, true));
    busReview(2000);
    exchange(kPropPps, encodePpsWord(9000, 2150));

    // A known voltage transition may sag once. Keep the failed PPS history.
    busSetup();
    busReview(2000);
    busReview(2000);
    exchange(kPropPps, encodePpsWord(9000, 2150));
    busReview(100, 4499000);
    assert(decision.transientBus && decision.busFault == BusFault::UnderVoltage);
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    assert(control.blocked() && control.isPpsFailed());
    exchange(kPropPdFixed, 5000);
    busRetry();
    assert(control.isPpsFailed());

    // A fresh wake window can recover, wake itself cannot.
    busSetup();
    busTrip();
    enterSleep();
    serviceControl(nowMs, true);
    wake();
    assert(control.blocked());
    busSource();
    busRetry();

    // Manual bypass is admitted only after the 500 mA readback.
    busSetup();
    busTrip();
    busWait(10000);
    busWait(2000);
    busReview(2000, 5020000, 394000, true);
    assert(decision.wantBypass);
    exchange(kPropIcl, 500);
    assert(!decision.wantBypass && !decision.askHv() && !decision.next && !decision.fcc);
    exchange(kPropIcl, 500, false, true);
    busReview(2000, 5020000, 394000, true);
    exchange(kPropChgEnable, 0);
    assert(control.isBypassOwned());

    // A weak adapter recovers without load. A second trip consumes no new vote.
    busSetup();
    busTrip();
    const auto first = control.busRecovery();
    assert(!strcmp(first.fault, "zero-current") && first.uv == 5020000 && !first.ua &&
           first.expected == 500 && first.cap && first.seq && first.generation == 1);
    busRetry();
    busTrip(4499000, 394000);
    assert(control.busRecovery().attempted && control.busRecovery().seq == first.seq &&
           control.busRecovery().uv == first.uv);
    for (unsigned i = 0; i < 1440; ++i) busWait(2000);
    control.resetAttach();
    assert(control.blocked() && control.busRecovery().attempted);
    auto &c = session.contract;
    c.connected = c.status_valid = 0;
    serviceControl(nowMs, true);
    assert(control.blocked() && control.busRecovery().attempted);
    c.status_valid = 1;
    serviceControl(nowMs, true);
    assert(!control.blocked() && !control.busRecovery().attempted && !control.busRecovery().fault);
    c.connected = 1;
    ++c.generation;
    control.syncAfterPump(500);
    busTrip();
    busRetry();

    // Another zero-current sample at 500 mA must not re-arm the budget.
    busTrip();
    assert(control.busRecovery().attempted && !control.busRecovery().candidate);
    for (unsigned i = 0; i < 10; ++i) busWait(2000);

    // A stale or incomplete window never authorizes the probe.
    for (unsigned test = 0; test < 18; ++test) {
        busSetup();
        busTrip();
        busWait(test == 0 ? 5999 : 10000);
        if (test == 1) { busWait(4000); continue; }
        busWait(test == 2 ? 1999 : 2000);
        if (test == 3) --c.seq;
        if (test == 4) ++c.generation;
        if (test == 5) ++c.connector;
        if (test == 6) ++runtime.events;
        if (test == 7) {
            enterSleep();
            serviceControl(nowMs, true);
            assert(control.blocked() && !pbat_le32(packet));
            wake();
            assert(control.blocked() && !pbat_le32(packet));
        }
        busReview(test == 8 ? 5001 : 2000, test == 9 ? 4649999 : 5020000);
        if (test == 10) raiseUntil = nowMs;
        if (test == 11) runtime.ticket.id = 123;
        if (test == 12) runtime.pumpBusy = true;
        if (test == 13) runtime.sleepHandover = true;
        if (test == 14) lastMcaReadings.icl = 500;
        if (test == 15) lastMcaReadings.ua = 0;
        if (test == 16) lastMcaReadings.uv = 5500001;
        if (test == 17) decision.ceiling = 499;
        assert(!serviceControl(nowMs, true) && control.blocked() && !pbat_le32(packet));
        assert(!control.busReady());
    }

    busSetup();
    busTrip();
    mcaPump.tripGuard(false);
    busWait(10000);
    assert(!control.busRecovery().candidate);
    mcaPump.reviewGuard(lastMcaReadings);
    for (unsigned i = 0; i < 10; ++i) busWait(2000);

    // Reject a NACK during rollback even if a second floor write succeeds.
    busSetup();
    busReview(100, 5020000, 0);
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100, true);
    nowMs += 2000;
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    for (unsigned i = 0; i < 10; ++i) busWait(2000);

    // A hard veto after rollback must stick even when already clean and idle.
    for (unsigned test = 0; test < 10; ++test) {
        busSetup();
        if (test == 0) busTrip(5500001, 394000);
        else if (test == 1) busTrip(4499999, 394000);
        else if (test == 2) busTrip(5020000, 850001);
        else {
            busTrip();
            busWait(10000);
            if (test == 3) lastHealth.pumpOff = false;
            if (test == 4) lastHealth.connectorCool[0] = false;
            if (test == 5) lastMcaReadings.tbat = 52;
            if (test == 6) lastMcaReadings.wet = 1;
            if (test == 7) lastHealth.pack[1].tempDeciC = 450;
            busWait(2000, test == 8 ? 5500001 : 5020000, test == 9 ? 0 : 394000);
            lastHealth.pumpOff = lastHealth.connectorCool[0] = true;
            lastMcaReadings.tbat = 30;
            lastMcaReadings.wet = 0;
            lastHealth.pack[1].tempDeciC = 300;
        }
        assert(!control.busRecovery().candidate);
        for (unsigned i = 0; i < 10; ++i) busWait(2000);
    }

    for (unsigned test = 0; test < 3; ++test) {
        busSetup();
        busTrip();
        busWait(10000, 4650000, 500000);
        busWait(2000, 5500000);
        busReview(2000);
        submit(kPropIcl, 500);
        if (test == 0) respond(0, true); // NACK
        if (test == 1) {
            nowMs += 3000;
            control.expire(nowMs, true);
            assert(control.unanswered());
            control.noteDetach();
            assert(control.blocked() && control.busRecovery().attempted);
            respond(500); // Late delivery must still be inspected and restored.
        }
        if (test == 2) {
            respond(500);
            exchange(kPropIcl, 100, false, true); // Bad readback
        }
        assert(control.blocked() && control.busRecovery().attempted);
        if (control.dirty()) {
            exchange(kPropIcl, 500, false, true);
            exchange(kPropIcl, 100);
            exchange(kPropIcl, 100, false, true);
        }
        if (test == 1) assert(!control.blocked() && !control.busRecovery().attempted);
        else for (unsigned i = 0; i < 10; ++i) busWait(2000);
    }
}

static void raisePps() {
    reset();
    control.syncAfterPump(500);
    decision = {"pps-ask", 2500, 0, true};
    decision.askHvKind = HvKind::Pps;
    decision.ppsWord = encodePpsWord(9000, 2150);
    exchange(kPropPps, decision.ppsWord);
    control.confirmHv(nowMs);
}

enum class Release { Voltage, Disconnect, Source, Timeout };
template<Release outcome> static void pendingLowerAck() {
    // LowerHv is already in flight when shutdown starts. Dispatch its ACK
    // before the first worker pass that sees pdStop.
    raisePps();
    decision.fault = true;
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    submit(kPropPdFixed, 5000);
    assert(control.isHvOwned() && !runtime.pumpBusy);
    Runtime::Service service;
    runtime.service = &service;
    onWait = [] {
        respond(5000);
        assert(!control.isHvOwned() && !serviceControl(nowMs, true));
        assert(runtime.shutdownPending && runtime.verifyVbus && runtime.releasedAt == nowMs);
        shutdownVoltageLocked(nowMs, 5000000);
        shutdownVoltageLocked(nowMs + 1, 9000000);
        assert(runtime.shutdownPending);
        if (outcome == Release::Voltage) {
            shutdownVoltageLocked(nowMs + 2, 5000000);
        } else if (outcome != Release::Timeout) {
            auto &c = session.contract;
            c.connected = outcome == Release::Source;
            c.sink = 0;
            c.notify_pending = 1;
            assert(!serviceControl(nowMs, true) && runtime.shutdownPending);
            c.notify_pending = 0;
            c.updated_ms = ++nowMs;
            assert(!serviceControl(nowMs, true) && !runtime.shutdownPending);
        }
    };
    assert(quiesceMca(Quiesce::Shutdown) == (outcome != Release::Timeout));
    assert(!onWait && !runtime.shutdownPending);
    chargeConfig.setPdStop(false);
}

static void shutdownSession() {
    pendingLowerAck<Release::Voltage>();
    pendingLowerAck<Release::Disconnect>();
    pendingLowerAck<Release::Source>();
    pendingLowerAck<Release::Timeout>();

    raisePps();
    chargeConfig.setPdStop(true);
    runtime.shutdownPending = true;
    beginQuiesceLocked(true);
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    exchange(kPropPdFixed, 5000);
    assert(!serviceControl(nowMs, true) && !runtime.supervised && !control.dirty());
    assert(runtime.shutdownPending && runtime.releasedAt == nowMs);
    shutdownVoltageLocked(nowMs, 5000000);
    shutdownVoltageLocked(nowMs + 1, 9000000);
    shutdownVoltageLocked(nowMs + 2, 0);
    assert(runtime.shutdownPending);
    shutdownVoltageLocked(nowMs + 3, 5000000);
    assert(!runtime.shutdownPending);
    assert(!serviceControl(nowMs + 1000, true) && !pbat_le32(packet));
    chargeConfig.setPdStop(false);

    // A stale unsupervised snapshot cannot satisfy a new shutdown request.
    reset();
    Runtime::Service service;
    runtime.service = &service;
    assert(!quiesceMca(Quiesce::Shutdown));
    assert(waitBudget == 10000 && chargeConfig.snapshot().pdStop && !runtime.shutdownPending);
    assert(!runtime.running && !runtime.sleepHandover);
    chargeConfig.setPdStop(false);
}

static void bypassFailures() {
    // The actual worker consumes the review before the wire ACK. Neither
    // that review nor an expired replacement can authorize 0x2003=1.
    for (unsigned expiry : {0u, 1u, 2u}) {
        reset();
        control.syncAfterPump(500, 4000);
        lastMcaReadings.icl = 500;
        decision = {"thermal", 1500, 0, true};
        decision.wantBypass = true;
        decision.bypassReason = "thermal";
        exchange(kPropChgEnable, 0);
        McaDecision resume{"warm", 1500, 0, true};
        resume.fcc = 1500;
        decision = resume;
        exchange(kPropFcc, 1500);
        assert(decision.buckOffered && !decision.fcc && control.fccCurrent() == 1500);
        assert(!serviceControl(nowMs, true) && control.isBypassOwned());
        decision = resume;
        if (expiry == 1) {
            raiseUntil = nowMs;
            assert(!serviceControl(nowMs, true) && control.isBypassOwned());
            assert(!decision.safe && !strcmp(decision.reason, "expired"));
        } else if (expiry == 2) {
            raiseUntil = nowMs + 10;
            deferCheck = true;
            submit(kPropChgEnable, 1);
            nowMs = raiseUntil;
            assert(!checkWrite(packet, sizeof(packet), 0) && control.isBypassOwned());
            deferCheck = false;
            memset(packet, 0, sizeof packet);
        } else {
            exchange(kPropChgEnable, 1);
            assert(!control.isBypassOwned());
        }
    }

    // Replay the stale mixed grants seen at the floor and immediately after
    // PPS settles. A NACK must consume the grant even inside transition grace.
    for (bool high : {false, true}) {
        reset();
        if (high) {
            control.syncAfterPump(500);
            decision = {"pps-ask", 2500, 0, true};
            decision.askHvKind = HvKind::Pps;
            decision.ppsWord = encodePpsWord(9000, 2150);
            exchange(kPropPps, decision.ppsWord);
            control.confirmHv(nowMs);
        }
        decision = {"step", 2500, high ? 1000u : 500u, true};
        decision.wantBypass = true;
        decision.bypassReason = "thermal";
        decision.fcc = high ? 4000 : 0;
        exchange(kPropChgEnable, 0, true);
        assert(!decision.next && !decision.fcc && !decision.askHv());
        if (high) {
            exchange(kPropIcl, 500, false, true);
            assert(runtime.supervised && !decision.safe);
            exchange(kPropIcl, 100);
            exchange(kPropIcl, 100, false, true);
            exchange(kPropPdFixed, 5000);
        }
        assert(!serviceControl(nowMs, true) && !runtime.supervised && !control.dirty());
        assert(!decision.safe && !decision.wantBypass && !strcmp(decision.reason, "temperature"));
    }
    for (bool rejectBypass : {true, false}) {
        reset();
        enterSleep();
        exchange(kPropFcc, 500);
        exchange(kPropChgEnable, 0, rejectBypass);
        if (!rejectBypass) {
            exchange(kPropIcl, 1500, true);
            assert(runtime.supervised && runtime.sleepHandover && control.dirty());
            exchange(kPropChgEnable, 1);
            assert(runtime.supervised && runtime.sleepHandover);
        }
        assert(!serviceControl(nowMs, true) && !runtime.sleepHandover && !runtime.supervised);
        assert(control.sleepPlan().faultWithdraw && !control.sleepFaulted());
        assert(!control.dirty() && control.expected() == 100);
        assert(quiesceMca(Quiesce::Remove));
    }
}

static void contractWakeTimeline() {
    enum Scenario { Continuous, Restart, Swap };
    for (auto scenario : {Continuous, Restart, Swap}) {
        reset();
        auto &c = session.contract;
        c.version = 0x120;
        c.pd = c.connector = 1;
        c.rdo = 0x130280a0;
        const auto service = session.epoch, generation = c.generation;
        enterSleep();
        nowMs += 100;
        if (scenario == Restart) {
            session.epoch = ++runtime.epoch;
            sm8750_contract_link(&c, true);
        } else if (scenario == Swap) {
            notifySource();
            uint8_t req[SM8750_CONTRACT_REQUEST_MAX]{}, rep[64]{};
            assert(sm8750_contract_next(&c, nowMs, req));
            pbat_put32(rep, SM8750_CONTRACT_OWNER);
            pbat_put32(rep + 4, 1);
            pbat_put32(rep + 8, SM8750_CONTRACT_READ);
            rep[12] = 0x20;
            rep[13] = 1;
            pbat_put32(rep + 16, 1u << 1);
            assert(sm8750_contract_receive(&c, ++nowMs, rep, sizeof rep) == 2);
            mcaPump.observeSource(c);
            assert(c.connector_event);
        }
        session.contractRefresh = nowMs + 2000;
        wake();
        assert(!runtime.wakeReset && !session.contractRefresh && runtime.events != reviewedEvent);
        assert((session.epoch != service) == (scenario == Restart));
        assert((c.generation != generation) == (scenario != Continuous));
        assert(bool(c.status_valid) == (scenario == Continuous));
        assert(!c.status_valid || c.rdo == 0x130280a0);
        sm8750_contract_refresh(&c);
        uint8_t req[SM8750_CONTRACT_REQUEST_MAX]{};
        assert(sm8750_contract_next(&c, nowMs, req));
        assert(c.stage == (scenario == Restart ? Sm8750ContractProbe : Sm8750ContractStatus));
        assert(!sm8750_contract_next(&c, nowMs, req));
    }
}
}
