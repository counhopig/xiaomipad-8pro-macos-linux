// SPDX-License-Identifier: BSD-2-Clause-Patent
// End-to-end host integration test combining the driver's real receive(), fillProbe(),
// serviceProbe(), reviewing(), keepAwake(), and full McaWorker.inc against QcomGlink,
// McaControl, McaPolicy, McaProfile, McaUsbCProbe, and McaPump.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "PianoPowerBoard.h"
#include "McaControl.h"
#include "McaUsbCProbe.h"
#include "Sm8750PowerState.h"
#include "Sm8750AdspContract.h"
#include "PianoCharging/PianoPower/ChargePump.h"

static bool i2cLocked;
extern "C" void piano_power_i2c5_lock() { assert(!i2cLocked); i2cLocked = true; }
extern "C" void piano_power_i2c5_unlock() { assert(i2cLocked); i2cLocked = false; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *out) { *out = ns; }
static void read_random(void *buf, unsigned len) {
    auto *p = static_cast<unsigned char *>(buf);
    for (unsigned i = 0; i < len; ++i) p[i] = static_cast<unsigned char>(0x5au ^ i);
}

namespace sm8750i2c {
constexpr unsigned kStandardModeNs = 10000;
struct I2cTiming { uint64_t busFree, stretch; };
}
namespace sm8750tlmm {
static sm8750i2c::I2cTiming i2cTiming(unsigned) { return {}; }
struct I2cBus {
    static inline uint8_t reg[256];
    bool attempted = false;
    bool map(uint64_t, const unsigned *) { assert(i2cLocked && !attempted); attempted = true; return true; }
    void take(sm8750i2c::I2cTiming) { assert(i2cLocked && attempted); }
    void close() { assert(i2cLocked && attempted); attempted = false; }
    int read(unsigned address, unsigned first, uint8_t *out, unsigned n) {
        assert(i2cLocked && address == PIANO_CP_ADDRESS && first + n <= sizeof(reg));
        memcpy(out, reg + first, n);
        return 0;
    }
    int write(unsigned address, const uint8_t *data, unsigned n) {
        assert(i2cLocked && n == 2 && address == PIANO_CP_ADDRESS);
        reg[data[0]] = data[1];
        return 0;
    }
    static void adc(unsigned channel, unsigned raw) {
        reg[PIANO_CP_REG_ADC_BASE + 2 * channel] = raw >> 8;
        reg[PIANO_CP_REG_ADC_BASE + 2 * channel + 1] = raw;
    }
};
}
#include "McaPump.h"
using IOLock = bool;
static IOLock mutex;
static IOLock clientLock;
static void IOLockLock(IOLock *m) { assert(!*m); *m = true; }
static void IOLockUnlock(IOLock *m) { assert(*m); *m = false; }
#include "AdspIdleSend.h"

using namespace pianopower;
using sm8750power::ChargeConfigStore;
using sm8750power::ChargeRequestSnapshot;
using sm8750power::McaProfile;
using sm8750power::McaUsbCProbe;
using Bus = sm8750tlmm::I2cBus;

extern "C" void sm8750_adsp_health(Sm8750AdspHealth *h) {
    *h = {};
    h->version = SM8750_ADSP_HEALTH_VERSION;
    h->dsp_up = h->charger_generation = 1;
    h->charger_pd = 0x1fffffff;
}

static constexpr unsigned slots = 4, pdUp = 0x1fffffff;
static constexpr bool portEvents = false;
static constexpr auto mode = McaMode::Active;
static bool active() { return true; }
static uint64_t nowMs = 100;
static uint64_t uptimeMs() { return nowMs; }
static const uint8_t kGlobalOs4[32] = {
    0xfa,0xe1,0xae,0x0d,0x68,0x09,0x1f,0xc3,0x6a,0x43,0xc7,0xc0,0xa3,0xcc,0xe9,0x2e,
    0x8d,0xfc,0xd2,0x9e,0x0f,0xa9,0x36,0x63,0x94,0x08,0xa3,0x37,0x44,0xed,0x08,0xd8
};
static const uint8_t *activeDigest = kGlobalOs4;
const uint8_t *sm8750_adsp_metadata_sha256(void) { return activeDigest; }

struct Frame {
    uint32_t epoch, pd, drops, size;
    uint64_t at;
    uint8_t bytes[1024];
};
static struct Service {
    char probeText[640]{};
    bool handoverUnconfirmed = false;
    void setProperty(const char *k, const char *s) {
        if (!strcmp(k, "McaUsbCProbe")) snprintf(probeText, sizeof probeText, "%s", s);
    }
    void setProperty(const char *k, int v) {
        if (!strcmp(k, "McaHandoverUnconfirmed") && v) handoverUnconfirmed = true;
    }
} service;
static struct Runtime {
    Service *service = &::service;
    Sm8750AdspChannel *channel = nullptr;
    IOLock *lock = &mutex;
    struct { bool acceptsCallbacks() { return true; } } lifecycle;
    uint32_t epoch = 1, count = 0, head = 0, events = 7, controls = 0, dropped = 0;
    uint32_t permitEpoch = 0, permitPd = 0, unsentRaise = 0;
    uint32_t sleepIclMa = 0, sleepFccMa = 0, sleepEvent = 0;
    bool up = true, joined = true, running = true, supervised = false, pumpBusy = false;
    bool shutdownPending = false, verifyVbus = false, rollbackOnly = false;
    bool sleepHandover = false, sleepAllowCharge = false, wakeReset = false;
    uint64_t releasedAt = 0;
    McaUsbCProbe::NormalGet normalGet{};
    McaUsbCProbe::Reply probeReply{};
    McaTicket ticket{};
    Frame inbox[slots]{};
} runtime;
static struct {
    uint32_t epoch = 1, pd = 1;
    uint64_t contractRefresh = 0;
    Sm8750ChargeContract contract{};
} session;

static ChargeConfigStore chargeConfig;
static McaInput busInput;
static McaProfile mcaProfile;
static McaUsbCProbe usbProbe;
static McaPolicy policy;
static McaControl control;
static McaPump mcaPump;
static McaProtection lastHealth;
static McaReadings lastMcaReadings;
static McaDecision decision{"firmware"};
static bool hasLastMcaReadings, hasLastHealth, controlChanged, cpBootOn;
static uint32_t lastMcaReadingsEvent, reviewedEvent, seenControls, floorEvent, reviewedGeneration, reviewedDrops;
static uint64_t raiseUntil, floorUntil, directGaugeRefresh, reviewedAt, lastHealthAt, lastMcaReadingsAt;

static IOLock *loadRuntimeLock() { return &mutex; }
static void IOLockWakeup(IOLock *, bool *, bool) {}
static void signal() { assert(mutex); }
static void IOLog(const char *, ...) {}
static void clearLastMcaReadings() { hasLastMcaReadings = false; }
static void reportPolicy(McaDecision d) { decision = d; if (!d.safe) policy.invalidate(); }
static void inspectGuardLocked(McaInput::GuardRead, unsigned) {}
static int sm8750_thermal_connector(const char *, int32_t *mc, uint64_t *at) {
    *mc = 25000; *at = nowMs; return 0;
}
static constexpr unsigned kIOPMDriverAssertionCPUBit = 1, kIOPMDriverAssertionPreventSystemIdleSleepBit = 2;
static constexpr unsigned kIOPMDriverAssertionLevelOn = 255;
static uint64_t awake;
static struct IOPMrootDomain {
    uint64_t id = 0, serial = 100;
    uint64_t createPMAssertion(unsigned bits, unsigned level, Service *owner, const char *name) {
        assert(!mutex && !id && bits == 3 && level == kIOPMDriverAssertionLevelOn);
        assert(owner == runtime.service && !strcmp(name, "org.piano.driver.PianoPower.charging"));
        return id = ++serial;
    }
    void releasePMAssertion(uint64_t held) {
        assert(!mutex && held && held == id);
        id = 0;
    }
} domain;
struct IOService { static IOPMrootDomain *getPMRootDomain() { return &domain; } };
#include "KeepAwake.inc"

static constexpr int kMillisecondScale = 1, THREAD_UNINT = 0, THREAD_TIMED_OUT = 1, kOSBooleanTrue = 1;
static void clock_interval_to_deadline(unsigned ms, int, uint64_t *deadline) { *deadline = ms; }
static void (*onWait)();
static int IOLockSleepDeadline(IOLock *lock, bool *, uint64_t, int) {
    if (!onWait) return THREAD_TIMED_OUT;
    IOLockUnlock(lock);
    onWait();
    onWait = nullptr;
    IOLockLock(lock);
    return 0;
}

static sm8750power::AdspIdleSend idle;
static unsigned queued;
static uint8_t packet[276];
static bool deferCheck;
static QcomGlink g;
static QcomGlinkChannel gchan;
static uint8_t fifo[1024];
static uint32_t fhead, ftail;
static void resetTx() {
    fhead = ftail = 0;
    gchan.remote[0] = {1, 512, 1, 0};
}
uint32_t sm8750_qrtr_charger_pd(uint32_t *pd) { *pd = session.pd; return pdUp; }
int sm8750_adsp_send_idle(Sm8750AdspChannel *, Sm8750AdspFill fn, uint32_t token, uint32_t n) {
    assert(!mutex);
    return idle.offer(queued, fn, token, n) ? 0 : -1;
}
static int sm8750_adsp_send(Sm8750AdspChannel *, const uint8_t *p, uint32_t n) {
    if (n == sizeof packet) {
        assert(!pbat_le32(packet));
        memcpy(packet, p, n);
    }
    return 0;
}
static int sm8750_adsp_send_checked(Sm8750AdspChannel *ch, const uint8_t *p, uint32_t n,
                                    int (*check)(const uint8_t *, uint32_t, int)) {
    if (!deferCheck) assert(check(p, n, 0));
    return sm8750_adsp_send(ch, p, n);
}

#include "Reviewing.inc"
#include "McaWorker.inc"
#include "ProbeWorkerRevoke.inc"

static const McaPump kZeroPump{};
static void resetState(bool enablePump = false) {
    keepAwake(false);
    service = {};
    runtime = {};
    session = {};
    chargeConfig.reset(0, 0);
    busInput = {};
    mcaProfile = {};
    usbProbe = {};
    policy = {};
    control = {};
    cpBootOn = enablePump;
    mcaPump = kZeroPump;
    mcaPump.init(enablePump);
    if (enablePump) mcaPump.setBoardGeneration(session.pd);
    decision = {"firmware"};
    lastMcaReadingsEvent = reviewedEvent = seenControls = 0;
    controlChanged = false;
    deferCheck = false;
    memset(packet, 0, sizeof packet);
    idle = {};
    queued = 0;
    resetTx();
    nowMs = 100;
    activeDigest = kGlobalOs4;
    assert(mcaProfile.observeDigest(kGlobalOs4) == McaProfile::Event::None && !reviewing());

    auto &c = session.contract;
    sm8750_contract_init(&c);
    sm8750_contract_allow_firmware_pdos(&c, 1);
    sm8750_contract_link(&c, 1);
    c.initialized = c.status_valid = c.connected = c.sink = c.pd = c.valid = c.pdos = 1;
    c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
    c.source_pdo[0] = ((5000u / 50u) << 10) | (3000u / 10u);
    c.rdo = 0x1304b12cu;
    c.status_flags = 3u << 16;
    c.generation = reviewedGeneration = 1;
    c.updated_ms = reviewedAt = lastHealthAt = lastMcaReadingsAt = nowMs;
    raiseUntil = nowMs + 1000;
    lastMcaReadingsEvent = reviewedEvent = runtime.events;
    hasLastHealth = hasLastMcaReadings = true;
    lastMcaReadings = {5000000, 99000, 100, 100, PIANO_CHG_T_PD_VERIFY, 0, 0, 0, 2, 1, 0, 0, 30, 0, 4520};
    lastHealth = {};
    lastHealth.pumpOff = true;
    for (unsigned i : {0, 1}) {
        lastHealth.alertsClear[i] = lastHealth.connectorCool[i] = lastHealth.pack[i].ok = true;
        lastHealth.pack[i].voltageMv = 4031;
        lastHealth.pack[i].tempDeciC = 300;
        lastHealth.pack[i].socPct = 50;
        lastHealth.deciC[i] = 300;
        lastHealth.thermistor[i] = true;
    }
    memset(Bus::reg, 0, sizeof Bus::reg);
    Bus::reg[PIANO_CP_REG_DEVICE] = PIANO_CP_DEVICE_ID;
    Bus::reg[PIANO_CP_REG_USBOVP] = PIANO_CP_USBOVP_STOCK;
    Bus::adc(PIANO_CP_ADC_VBAT, 3120);
    Bus::adc(PIANO_CP_ADC_VOUT, 3120);
    Bus::adc(PIANO_CP_ADC_TDIE, 120);
    Bus::adc(PIANO_CP_ADC_IBUS, 400);
    Bus::adc(PIANO_CP_ADC_VBUS, 2240);
}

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

static void probeSlot(unsigned slot, const uint32_t vals[4], const uint32_t pdos[5] = nullptr) {
    constexpr unsigned props[] = {0x2100c, 0x2100d, 0x2100e, 0x21011};
    serviceProbe(false);
    assert(idle.take(queued).attempt(&g, &gchan, &clientLock, queued));
    const auto *get = fifo + 16;
    assert(pbat_le32(get + 12) == props[slot % 4]);
    uint8_t frame[280]{};
    memcpy(frame, get, 16);
    pbat_put32(frame + 20, pbat_le32(get + 16));
    pbat_put32(frame + 24, vals[slot % 4]);
    if (pdos && slot % 4 == 3)
        for (unsigned j = 0; j < 5; ++j) pbat_put32(frame + 28 + 4 * j, pdos[j]);
    resetTx();
    receive(nullptr, frame, sizeof frame);
    serviceProbe(true);
}

static void startFreshProbe() {
    ++session.contract.generation;
    session.contract.updated_ms = nowMs += 100;
    serviceProbe(false);
    nowMs += 8000;
    session.contract.updated_ms = nowMs;
}

static void promoteGlobalOs4() {
    const uint32_t os4Vals[4] = {0, 1, 2, 0};
    for (unsigned i = 0; i < 8; ++i) probeSlot(i, os4Vals);
    assert(mcaProfile.source() == McaProfile::Source::ProbeOs4 && reviewing());
}

static void sendRawCheckWrite(uint32_t prop, uint32_t val, int expect) {
    uint8_t req[276]{};
    pbat_put32(req, PBM_OWNER);
    pbat_put32(req + 4, PBM_TYPE_REQUEST);
    pbat_put32(req + 8, 2);
    pbat_put32(req + 12, prop);
    pbat_put32(req + 16, 0x1234u);
    pbat_put32(req + 20, val);
    const auto savedTicket = runtime.ticket;
    const auto savedEpoch = runtime.permitEpoch;
    const auto savedPd = runtime.permitPd;
    runtime.permitEpoch = runtime.epoch;
    runtime.permitPd = session.pd;
    runtime.ticket.arm(0x1234u, prop, val, runtime.events, nowMs + 1000, false);
    assert(checkWrite(req, sizeof req, 0) == expect);
    runtime.ticket = savedTicket;
    runtime.permitEpoch = savedEpoch;
    runtime.permitPd = savedPd;
}

static void enterSleep() {
    IOLockLock(runtime.lock);
    beginQuiesceLocked(false);
    IOLockUnlock(runtime.lock);
}

static void requestWake() {
    runtime.sleepHandover = false;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    runtime.running = runtime.wakeReset = true;
    ++runtime.events;
    ++runtime.controls;
}

static void refreshReview() {
    reviewedGeneration = session.contract.generation;
    reviewedAt = lastHealthAt = lastMcaReadingsAt = session.contract.updated_ms = nowMs;
    lastMcaReadingsEvent = reviewedEvent = runtime.events;
    raiseUntil = nowMs + 1000;
}

static void revokeWithNonBool() {
    const uint32_t badVals[4] = {0, 1, 2, 2};
    startFreshProbe();
    for (unsigned i = 0; i < 8; ++i) probeSlot(i, badVals);
    assert(mcaProfile.source() == McaProfile::Source::None && !reviewing());
    assert(!strcmp(decision.reason, "firmware") && decision.fault);
}

static void scenarioFullDirtyRevoke() {
    resetState();
    promoteGlobalOs4();
    control.syncAfterPump(500, 3000);
    refreshReview();
    decision = {"hv-ask", 2500, 0, true};
    decision.askHvKind = HvKind::FixedPd;
    exchange(kPropPdFixed, 9000);
    control.confirmHv(nowMs);
    decision = {"thermal", 1500, 0, true};
    decision.wantBypass = true;
    decision.bypassReason = "thermal";
    exchange(kPropChgEnable, 0);
    assert(control.isHvOwned() && control.hvVoltage() == 9000 && control.isBypassOwned());
    assert(control.expected() == 500 && control.fccCurrent() == 3000 && control.dirty());
    assert(!serviceControl(nowMs, true) && runtime.supervised && awake);

    // Contradiction fires while HV + bypass + FCC + ICL are all owned.
    revokeWithNonBool();
    assert(runtime.rollbackOnly);
    // Raises are blocked while rollbackOnly permits floor writes.
    sendRawCheckWrite(kPropPdFixed, 9000, 0);
    sendRawCheckWrite(kPropIcl, 500, 0);
    sendRawCheckWrite(kPropFcc, 3000, 0);
    sendRawCheckWrite(kPropChgEnable, 0, 0);

    // Complete floor rollback through production serviceControl/sendControl/checkWrite.
    exchange(kPropIcl, 500, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    exchange(kPropFcc, 500);
    exchange(kPropChgEnable, 1);
    exchange(kPropPdFixed, 5000);
    assert(!serviceControl(nowMs, true));
    assert(!control.dirty() && !control.busy() && !control.isHvOwned() && !control.isBypassOwned());
    assert(control.hvVoltage() == 5000 && control.expected() == 100);
    assert(!runtime.supervised && !awake && !runtime.rollbackOnly);
    assert(!strcmp(control.state(), "inhibited") && !strcmp(decision.reason, "firmware"));
    // Once rollback completes, even floor writes are blocked again.
    sendRawCheckWrite(kPropPdFixed, 5000, 0);

    // Unplug clears inhibit -> State=idle, Reason=firmware, Supervised=0, sleep succeeds.
    session.contract.connected = session.contract.sink = session.contract.pd = 0;
    session.contract.updated_ms = nowMs;
    assert(!serviceControl(nowMs, true));
    assert(!control.blocked() && !strcmp(control.state(), "idle"));
    assert(!runtime.supervised && !strcmp(decision.reason, "firmware"));
    assert(mcaProfile.source() == McaProfile::Source::None);
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep) && !service.handoverUnconfirmed);
    puts("PASS dirty hvOwned/bypassOwned/fccOwned contradiction rollback, unplug and sleep");
}

static void scenarioQueuedRaiseAndUnplugSleep() {
    resetState();
    promoteGlobalOs4();
    control.syncAfterPump(500);
    // Arm slot 8 while idle, then queue a non-floor 9 V write before slot 8 arrives.
    const uint32_t os3Vals[4] = {1, 2, 0, 5000};
    const uint32_t os3Pdos[5] = {5000, 3000, 9000, 9000, 3000};
    startFreshProbe();
    for (unsigned i = 0; i < 7; ++i) probeSlot(i, os3Vals, os3Pdos);
    serviceProbe(false);
    assert(idle.take(queued).attempt(&g, &gchan, &clientLock, queued));
    uint8_t slot8[280]{};
    memcpy(slot8, fifo + 16, 16);
    pbat_put32(slot8 + 20, pbat_le32(fifo + 32));
    pbat_put32(slot8 + 24, os3Vals[3]);
    for (unsigned j = 0; j < 5; ++j) pbat_put32(slot8 + 28 + 4 * j, os3Pdos[j]);
    resetTx();

    refreshReview();
    decision = {"hv-ask", 2500, 0, true};
    decision.askHvKind = HvKind::FixedPd;
    // Queue a non-floor 9 V write whose GLINK check hasn't run yet.
    deferCheck = true;
    submit(kPropPdFixed, 9000);
    deferCheck = false;
    assert(runtime.ticket.id && runtime.ticket.until > nowMs);
    uint8_t queuedRaise[276];
    memcpy(queuedRaise, packet, sizeof queuedRaise);
    memset(packet, 0, sizeof packet);

    // Contradiction via os3-candidate zeroes the queued non-floor ticket immediately.
    receive(nullptr, slot8, sizeof slot8);
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly && runtime.ticket.until == 0);
    assert(checkWrite(queuedRaise, sizeof queuedRaise, 0) == 0);

    // Unplug before rollback completes and enter quiesceMca(Quiesce::Sleep).
    session.contract.connected = session.contract.sink = session.contract.pd = 0;
    session.contract.updated_ms = nowMs;
    onWait = [] {
        exchange(kPropIcl, 500, false, true);
        exchange(kPropIcl, 100);
        exchange(kPropIcl, 100, false, true);
        // The vetoed 9 V write had possible=false, so no LowerHv(5000) is needed.
        assert(!serviceControl(nowMs, true));
    };
    assert(quiesceMca(Quiesce::Sleep) && !service.handoverUnconfirmed);
    assert(!control.dirty() && !control.isHvOwned() && control.hvVoltage() == 5000);
    assert(!control.blocked() && !strcmp(control.state(), "idle"));
    assert(!runtime.supervised && !runtime.rollbackOnly && !strcmp(decision.reason, "firmware"));
    puts("PASS queued raise ticket invalidated and unplug rollback completes quiesceMca(Sleep)");
}

static void scenarioDuringSleepHandover() {
    static const uint8_t kOtherUnknown[32] = {0xaa, 0xbb, 0xcc};
    resetState();
    promoteGlobalOs4();
    refreshReview();
    lastMcaReadings.fv = 5200;
    enterSleep();
    exchange(kPropFcc, 3000);
    assert(control.isSleepHandover() && !control.waiting() && control.fccCurrent() == 3000);
    // Revoke via real serviceProbe() while SleepFcc->SleepIcl is paused with !waiting().
    activeDigest = kOtherUnknown;
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly);
    // Next serviceControl aborts sleep handover (even with !waiting()) and rolls back FCC to 500 mA.
    exchange(kPropFcc, 500);
    assert(!serviceControl(nowMs, true));
    assert(!control.isSleepHandover() && !control.dirty() && !runtime.supervised && !runtime.rollbackOnly);
    assert(!runtime.sleepHandover && !strcmp(decision.reason, "firmware"));
    puts("PASS contradiction during active sleep handover aborts and rolls back FCC");
}

static void scenarioAfterSleepWake() {
    static const uint8_t kOtherUnknown[32] = {0xaa, 0xbb, 0xcc};
    resetState();
    promoteGlobalOs4();
    refreshReview();
    lastMcaReadings.fv = 5200;
    enterSleep();
    exchange(kPropFcc, 3000);
    exchange(kPropIcl, 3000);
    assert(!serviceControl(nowMs, true) && control.sleepHandedOver() && !control.dirty());
    // Revoke via real serviceProbe() while sleepHandedOver=1 and dirty=0.
    activeDigest = kOtherUnknown;
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly);

    // Wake restores dirty=1 via noteWake() (without cpBootOn, initial Lower skips Inspect and backs off 2 s).
    requestWake();
    serviceControl(nowMs, true);
    assert(control.dirty() && runtime.rollbackOnly);
    nowMs += 2000;
    exchange(kPropIcl, 3000, false, true);
    exchange(kPropIcl, 100);
    exchange(kPropIcl, 100, false, true);
    exchange(kPropFcc, 500);
    assert(!serviceControl(nowMs, true));
    assert(!control.dirty() && !runtime.supervised && !runtime.rollbackOnly);
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep));
    puts("PASS contradiction while sleepHandedOver rolls back cleanly after noteWake");
}

static void scenarioPumpActiveSlot8() {
    resetState(true);
    promoteGlobalOs4();
    // Complete board config and run the first pump attach tick before arming slot 8.
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, len = 0;
        assert(mcaPump.nextMcaOp(nowMs, p, v, w, b, len));
        mcaPump.onMcaOpDone(p, v, w, true, nowMs);
    }
    auto &c = session.contract;
    c.pdos = 7;
    c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
    c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 11000, 2150);
    c.rdo = 0x7301f42bu;
    c.mv = 5000;
    c.ma = c.source_ma = 2150;
    c.status_flags = 11u << 16;
    for (unsigned i : {0, 1}) {
        lastHealth.pack[i].voltageMv = 3900;
        lastHealth.pack[i].currentMa = 600;
        lastHealth.pack[i].tempDeciC = 310;
    }
    lastMcaReadings.type = PIANO_CHG_T_PPS;
    lastMcaReadings.icl = 500;
    lastMcaReadings.uv = 5000000;
    lastMcaReadings.ua = 491000;
    control.syncAfterPump(500, 500);
    mcaPump.syncBuckFromControl(500, 500);
    auto checkGuard = [] { return false; };
    const uint32_t badVals[4] = {0, 1, 2, 2};
    startFreshProbe();
    refreshReview();
    mcaPump.step(nowMs, session.pd, c, &lastMcaReadings, lastHealth, nullptr, 0,
                 0, false, true, false, true, true, pumpStamp(), checkGuard, nullptr, false);
    assert(!mcaPump.ownsVolt());
    nowMs += 3000;
    refreshReview();
    for (unsigned i = 0; i < 7; ++i) probeSlot(i, badVals);
    serviceProbe(false);
    assert(idle.take(queued).attempt(&g, &gchan, &clientLock, queued));
    uint8_t slot8[280]{};
    memcpy(slot8, fifo + 16, 16);
    pbat_put32(slot8 + 20, pbat_le32(fifo + 32));
    pbat_put32(slot8 + 24, 2u);
    resetTx();

    // Now let mcaPump take voltage ownership while slot 8 is in flight (within 1 s timeout).
    refreshReview();
    mcaPump.step(nowMs, session.pd, c, &lastMcaReadings, lastHealth, nullptr, 0,
                 0, false, true, false, true, true, pumpStamp(), checkGuard, nullptr, false);
    assert(mcaPump.ownsVolt() && mcaPump.active());
    IOLockLock(runtime.lock);
    runtime.pumpBusy = true;
    IOLockUnlock(runtime.lock);

    // Slot 8 contradiction reply arrives while mcaPump owns voltage.
    receive(nullptr, slot8, sizeof slot8);
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly);
    // Worker polls pump with pOnline=false (because liveDomain requires reviewing()).
    mcaPump.step(nowMs += 250, session.pd, c, &lastMcaReadings, lastHealth, nullptr, 0,
                 0, false, true, false, false, true, pumpStamp(), checkGuard, nullptr, false);
    // Drive teardown ops through real serviceControl + sendControl + checkWrite.
    unsigned floorWrites = 0;
    for (unsigned step = 0; step < 16 && (mcaPump.active() || !mcaPump.sleepReady() || control.busy()); ++step) {
        if (serviceControl(nowMs, true)) {
            const uint32_t prop = pbat_le32(packet + 12);
            const bool write = pbat_le32(packet + 8) == 2;
            const uint32_t val = write ? pbat_le32(packet + 20) : 5000000u;
            if (write) {
                assert(isFloorWrite(prop, val));
                ++floorWrites;
            }
            respond(val);
        }
        mcaPump.step(nowMs += 250, session.pd, c, &lastMcaReadings, lastHealth, nullptr, 0,
                     0, false, true, false, false, true, pumpStamp(), checkGuard, nullptr, false);
    }
    assert(!mcaPump.active() && mcaPump.sleepReady() && floorWrites > 0);
    serviceControl(nowMs, true);
    assert(!runtime.pumpBusy && !runtime.rollbackOnly && !runtime.supervised);
    c.connected = c.sink = c.pd = 0;
    c.updated_ms = nowMs;
    serviceControl(nowMs, true);
    assert(!control.blocked() && !strcmp(control.state(), "idle"));
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep));
    puts("PASS contradiction with active mcaPump executes floor-only teardown to sleepReady");
}

static void setupMippsPump(unsigned initialIclMa, uint8_t slot8Out[280]) {
    resetState(true);
    promoteGlobalOs4();
    PianoMippsKeys keys{};
    keys.count = 1;
    memset(keys.k[0].seed, 0x11, sizeof keys.k[0].seed);
    memset(keys.k[0].key, 0x22, sizeof keys.k[0].key);
    mcaPump.setMippsKeys(keys);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, len = 0;
        assert(mcaPump.nextMcaOp(nowMs, p, v, w, b, len));
        mcaPump.onMcaOpDone(p, v, w, true, nowMs);
    }
    auto &c = session.contract;
    c.pdos = 7;
    c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
    c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 11000, 2150);
    c.rdo = 0x7301f42bu;
    c.mv = 5000;
    c.ma = c.source_ma = 2150;
    c.status_flags = 11u << 16;
    for (unsigned i : {0, 1}) {
        lastHealth.pack[i].voltageMv = 3900;
        lastHealth.pack[i].currentMa = 600;
        lastHealth.pack[i].tempDeciC = 310;
    }
    lastMcaReadings.type = PIANO_CHG_T_PD_VERIFY;
    lastMcaReadings.icl = initialIclMa;
    lastMcaReadings.uv = 5000000;
    lastMcaReadings.ua = 491000;
    control.syncAfterPump(initialIclMa, 500);
    mcaPump.syncBuckFromControl(initialIclMa, 500);

    const uint32_t badVals[4] = {0, 1, 2, 2};
    startFreshProbe();
    refreshReview();
    for (unsigned i = 0; i < 7; ++i) probeSlot(i, badVals);
    serviceProbe(false);
    assert(idle.take(queued).attempt(&g, &gchan, &clientLock, queued));
    memcpy(slot8Out, fifo + 16, 16);
    pbat_put32(slot8Out + 20, pbat_le32(fifo + 32));
    pbat_put32(slot8Out + 24, badVals[3]);
    resetTx();

    auto checkGuard = [] { return false; };
    refreshReview();
    decision = {"buck", 500, 0, true};
    mcaPump.step(nowMs, session.pd, c, &lastMcaReadings, lastHealth, nullptr, 0,
                 0, false, true, false, true, true, pumpStamp(), checkGuard, nullptr, false);
    assert(mcaPump.mippsBusy() && !mcaPump.ownsVolt() && !runtime.pumpBusy);
}

static void scenarioMippsRevokeIcl100() {
    uint8_t slot8[280]{};
    setupMippsPump(100, slot8);
    receive(nullptr, slot8, sizeof slot8);
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly && mcaPump.mippsBusy() && !mcaPump.sleepReady());

    bool sawClear = false;
    for (unsigned step = 0; step < 12 && (mcaPump.mippsBusy() || !mcaPump.sleepReady() || runtime.rollbackOnly); ++step) {
        if (serviceControl(nowMs, true) && pbat_le32(packet)) {
            const uint32_t prop = pbat_le32(packet + 12);
            const bool write = pbat_le32(packet + 8) == 2;
            const uint32_t val = write ? pbat_le32(packet + 20) : 0u;
            if (write) {
                assert(isFloorWrite(prop, val));
                assert(prop != 0x21009u);
                if (prop == 0x21002u && val == 0u) sawClear = true;
            }
            respond(val);
        }
        nowMs += 10;
    }
    assert(sawClear && !mcaPump.mippsBusy() && mcaPump.sleepReady());
    assert(!runtime.rollbackOnly && !runtime.supervised && !awake);
    session.contract.connected = session.contract.sink = session.contract.pd = 0;
    session.contract.updated_ms = nowMs;
    assert(!serviceControl(nowMs, true));
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep) && !service.handoverUnconfirmed);
    puts("PASS contradiction with active MiPPS (setIcl=100) aborts cleanly to sleepReady");
}

static void scenarioMippsRevokeIcl500AndCancelRouting() {
    // Part A: direct cancelPendingOp() and matched-only MiPPS reply routing.
    uint8_t slot8[280]{};
    setupMippsPump(500, slot8);
    {
        uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, len = 0;
        assert(mcaPump.nextMcaOp(nowMs, p, v, w, b, len) && w && p == 0x21002u && v == 1u);
        mcaPump.cancelPendingOp(nowMs);
        // Unrelated completion must not impersonate a MiPPS ACK.
        mcaPump.onMcaOpDone(kPropIcl, 100u, true, true, nowMs);
        assert(!strstr(mcaPump.mippsTraceText(), "p=2008 ack"));
        assert(!strstr(mcaPump.mippsTraceText(), "p=21002 ack"));
        // Next MiPPS op is the cleanup floor write (0x21002=0), and a mismatched
        // completion while it is in flight must still be ignored by MiPPS.
        assert(mcaPump.nextMcaOp(nowMs, p, v, w, b, len) && w && p == 0x21002u && v == 0u);
        mcaPump.onMcaOpDone(kPropIcl, 100u, true, true, nowMs);
        assert(!strstr(mcaPump.mippsTraceText(), "p=2008 ack"));
        assert(!strstr(mcaPump.mippsTraceText(), "p=21002 ack"));
        assert(mcaPump.mippsBusy() && !mcaPump.sleepReady());
    }

    // Part B: queued non-floor P_VERIFY1 invalidated on slot-8 revocation, followed by unplug with setIcl=500.
    setupMippsPump(500, slot8);
    deferCheck = true;
    submit(0x21002u, 1u);
    deferCheck = false;
    uint8_t queuedVerify[276];
    memcpy(queuedVerify, packet, sizeof queuedVerify);
    memset(packet, 0, sizeof packet);

    receive(nullptr, slot8, sizeof slot8);
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly && runtime.ticket.until == 0);
    assert(checkWrite(queuedVerify, sizeof queuedVerify, 0) == 0);

    // Unplug triggers needRestoreIcl100_ (0x2008=100) alongside MiPPS cleanup.
    auto &c = session.contract;
    c.connected = c.sink = c.pd = 0;
    c.updated_ms = nowMs;
    auto checkGuard = [] { return false; };
    mcaPump.step(nowMs, session.pd, c, &lastMcaReadings, lastHealth, nullptr, 0,
                 0, false, true, false, false, true, pumpStamp(), checkGuard, nullptr, false);

    unsigned pumpIcl100Writes = 0;
    bool sawClear = false;
    for (unsigned step = 0; step < 20 && (mcaPump.mippsBusy() || !mcaPump.sleepReady() ||
                                           control.dirty() || control.busy() || runtime.rollbackOnly); ++step) {
        if (serviceControl(nowMs, true) && pbat_le32(packet)) {
            const uint32_t prop = pbat_le32(packet + 12);
            const bool write = pbat_le32(packet + 8) == 2;
            const uint32_t val = write ? pbat_le32(packet + 20) : 100u;
            if (write) {
                assert(isFloorWrite(prop, val));
                assert(prop != 0x21009u);
                if (control.isPumpOp() && prop == kPropIcl && val == 100u) ++pumpIcl100Writes;
                if (prop == 0x21002u && val == 0u) sawClear = true;
            }
            respond(val);
        }
        nowMs += 10;
    }
    assert(pumpIcl100Writes == 1u && sawClear);
    assert(!strstr(mcaPump.mippsTraceText(), "p=2008 ack"));
    assert(!strstr(mcaPump.mippsTraceText(), "s=1 c=0 p=21002 ack"));
    assert(!mcaPump.mippsBusy() && mcaPump.sleepReady() && !control.dirty() && !control.busy());
    assert(!runtime.rollbackOnly && !runtime.supervised && !awake);
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep) && !service.handoverUnconfirmed);
    puts("PASS contradiction with active MiPPS (setIcl=500) cancels cleanly without fake 0x2008 ACK");
}

static void scenarioMippsRevokeAfterDiscovered() {
    uint8_t slot8[280]{};
    setupMippsPump(100, slot8);
    // Advance MiPPS online past P_VERSION so m->discovered == 1:
    // P_VERIFY1 -> P_VDM1 -> VBUS -> UVDM_STATE -> P_VERSION.
    exchange(0x21002u, 1u);
    exchange(0x21003u, 0u);
    nowMs += 10;
    exchange(0x20002u, 5000000u, false, true);
    exchange(0x21013u, 1u, false, true);
    exchange(0x21003u, 0x00010001u, false, true);
    exchange(0x21011u, 0u);
    // Queue non-floor P_VDM2 (0x21004=0) with possible=false, then revoke via slot 8.
    deferCheck = true;
    submit(0x21004u, 0u);
    deferCheck = false;
    uint8_t queuedVdm2[276];
    memcpy(queuedVdm2, packet, sizeof queuedVdm2);
    memset(packet, 0, sizeof packet);

    receive(nullptr, slot8, sizeof slot8);
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly && runtime.ticket.until == 0);
    assert(checkWrite(queuedVdm2, sizeof queuedVdm2, 0) == 0);

    bool sawUnverify = false, sawClear = false;
    for (unsigned step = 0; step < 16 && (mcaPump.mippsBusy() || !mcaPump.sleepReady() ||
                                           control.busy() || runtime.rollbackOnly); ++step) {
        if (serviceControl(nowMs, true) && pbat_le32(packet)) {
            const uint32_t prop = pbat_le32(packet + 12);
            const bool write = pbat_le32(packet + 8) == 2;
            const uint32_t val = write ? pbat_le32(packet + 20) : 0u;
            if (write) {
                assert(isFloorWrite(prop, val));
                assert(prop != 0x21004u && prop != 0x21009u);
                if (prop == kPropPdVerified && val == 0u) sawUnverify = true;
                if (prop == 0x21002u && val == 0u) sawClear = true;
            }
            respond(val);
        }
        nowMs += 10;
    }
    assert(sawUnverify && sawClear && !mcaPump.mippsBusy() && mcaPump.sleepReady());
    assert(!control.busy() && !runtime.rollbackOnly && !runtime.supervised && !awake);
    session.contract.connected = session.contract.sink = session.contract.pd = 0;
    session.contract.updated_ms = nowMs;
    assert(!serviceControl(nowMs, true));
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep) && !service.handoverUnconfirmed);
    puts("PASS contradiction after P_VERSION (discovered=1) skips F_VDM7_FAIL via floor-only teardown");
}

static void scenarioMippsFloorRollbackStaysQueuedWhileBusy() {
    uint8_t slot8[280]{};
    setupMippsPump(100, slot8);
    receive(nullptr, slot8, sizeof slot8);
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly);

    ++session.contract.seq;
    session.contract.updated_ms = nowMs;
    busInput.poll(session.contract, nowMs, runtime.dropped, [](const uint8_t *, unsigned) { return 0; });
    for (unsigned i = 0; i < 6; ++i) {
        assert(!serviceControl(nowMs, true));
        assert(control.isPumpOp() && control.targetProp() == 0x21002u && control.target() == 0u);
        nowMs += 10;
    }
    busInput.reset(session.contract);
    exchange(0x21002u, 0u);
    assert(!serviceControl(nowMs, true));
    assert(!mcaPump.mippsBusy() && mcaPump.sleepReady() && !runtime.rollbackOnly && !runtime.supervised && !awake);
    puts("PASS queued floor MiPPS cleanup op survives transient busInput.pending during rollback");
}

static void scenarioSleepHandoverTimedOutRevoke() {
    static const uint8_t kOtherUnknown[32] = {0xaa, 0xbb, 0xcc};
    // Variant A: !waiting() after quiesceMca(Sleep) timeout cleared runtime.sleepHandover.
    resetState();
    promoteGlobalOs4();
    refreshReview();
    lastMcaReadings.fv = 5200;
    enterSleep();
    exchange(kPropFcc, 3000);
    assert(control.isSleepHandover() && !control.waiting() && control.fccCurrent() == 3000);
    runtime.sleepHandover = false;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    activeDigest = kOtherUnknown;
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly);
    exchange(kPropFcc, 500);
    assert(!serviceControl(nowMs, true));
    assert(!control.isSleepHandover() && !control.dirty() && !control.busy() && !control.sleepFaulted());
    assert(!runtime.supervised && !runtime.rollbackOnly && !awake);
    session.contract.connected = session.contract.sink = session.contract.pd = 0;
    session.contract.updated_ms = nowMs;
    assert(!serviceControl(nowMs, true));
    onWait = [] { assert(!serviceControl(nowMs, true)); };
    assert(quiesceMca(Quiesce::Sleep) && !service.handoverUnconfirmed);

    // Variant B: waiting() with possible=true after quiesceMca(Sleep) timeout.
    resetState();
    promoteGlobalOs4();
    refreshReview();
    lastMcaReadings.fv = 5200;
    enterSleep();
    submit(kPropFcc, 3000);
    assert(control.isSleepHandover() && control.waiting() && runtime.ticket.possible);
    memset(packet, 0, sizeof packet);
    runtime.sleepHandover = false;
    runtime.sleepIclMa = runtime.sleepFccMa = 0;
    activeDigest = kOtherUnknown;
    serviceProbe(true);
    assert(!reviewing() && runtime.rollbackOnly);
    exchange(kPropFcc, 500);
    assert(!serviceControl(nowMs, true));
    assert(!control.isSleepHandover() && !control.dirty() && !control.busy() && !control.sleepFaulted());
    assert(!runtime.supervised && !runtime.rollbackOnly && !awake);
    puts("PASS contradiction after sleep handover timeout aborts and rolls back FCC");
}

int main() {
    (void)shutdownVoltageLocked;
    g.tx = {&fhead, &ftail, fifo, sizeof fifo};
    gchan.up = 1;
    scenarioFullDirtyRevoke();
    scenarioQueuedRaiseAndUnplugSleep();
    scenarioDuringSleepHandover();
    scenarioAfterSleepWake();
    scenarioPumpActiveSlot8();
    scenarioMippsRevokeIcl100();
    scenarioMippsRevokeIcl500AndCancelRouting();
    scenarioMippsRevokeAfterDiscovered();
    scenarioMippsFloorRollbackStaysQueuedWhileBusy();
    scenarioSleepHandoverTimedOutRevoke();
    workerExit();
    puts("PASS all contradiction revocation integration scenarios");
}
