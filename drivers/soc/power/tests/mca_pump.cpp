// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real Piano pump and session, with an in-memory I2C device and synchronous MCA completions.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "PianoPowerBoard.h"
#include "McaControl.h"
#include "PianoCharging/PianoPower/ChargePump.h"

static bool locked;
extern "C" void piano_power_i2c5_lock() { assert(!locked); locked = true; }
extern "C" void piano_power_i2c5_unlock() { assert(locked); locked = false; }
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
    static inline unsigned maps, closes, failMap, disables;
    static inline bool failOcp;
    bool attempted = false;
    bool map(uint64_t, const unsigned *) {
        assert(locked && !attempted);
        attempted = true;    // SDA opened, SCL may still fail
        return ++maps != failMap;
    }
    void take(sm8750i2c::I2cTiming) { assert(locked && attempted); }
    void close() { assert(locked && attempted); attempted = false; ++closes; }
    int read(unsigned address, unsigned first, uint8_t *out, unsigned n) {
        assert(locked && address == PIANO_CP_ADDRESS && first + n <= sizeof(reg));
        if (first == PIANO_CP_REG_BUSOCP && failOcp) return -1;
        memcpy(out, reg + first, n);
        return 0;
    }
    int write(unsigned address, const uint8_t *data, unsigned n) {
        assert(locked && n == 2 && address == PIANO_CP_ADDRESS);
        if (data[0] == PIANO_CP_REG_CTRL2 && !(data[1] & PIANO_CP_CHG_EN)) ++disables;
        reg[data[0]] = data[1];
        return 0;
    }
    static void adc(unsigned channel, unsigned raw) {
        reg[PIANO_CP_REG_ADC_BASE + 2 * channel] = raw >> 8;
        reg[PIANO_CP_REG_ADC_BASE + 2 * channel + 1] = raw;
    }
    static bool on() { return reg[PIANO_CP_REG_CTRL2] & PIANO_CP_CHG_EN; }
};
}

#include "McaPump.h"
using namespace pianopower;
using Bus = sm8750tlmm::I2cBus;

struct Session {
    McaPump pump{};
    McaProtection packs{};
    Sm8750ChargeContract source{};
    McaReadings sample{};
    uint64_t now = (1ull << 32) + 9000;
    unsigned requests = 0, returns = 0, rises = 0, icl = 500, fcc = 500, adc = 0, latch = 0;

    unsigned reads = 0, service = 1;
    bool failedRead = false, pauseReads = false;

    explicit Session(bool initialTick = true) {
        memset(Bus::reg, 0, sizeof(Bus::reg));
        Bus::maps = Bus::closes = Bus::disables = Bus::failMap = 0;
        Bus::failOcp = false;
        Bus::reg[PIANO_CP_REG_DEVICE] = PIANO_CP_DEVICE_ID;
        Bus::reg[PIANO_CP_REG_USBOVP] = PIANO_CP_USBOVP_STOCK;
        Bus::adc(PIANO_CP_ADC_VBAT, 3120);
        Bus::adc(PIANO_CP_ADC_VOUT, 3120);
        Bus::adc(PIANO_CP_ADC_TDIE, 120);
        Bus::adc(PIANO_CP_ADC_IBUS, 400);
        Bus::adc(PIANO_CP_ADC_VBUS, 2240);
        for (unsigned i = 0; i < 2; ++i) {
            auto &p = packs.pack[i];
            p.ok = true;
            p.voltageMv = 3900;
            p.currentMa = 600;
            p.socPct = 50;
            p.tempDeciC = 310;
            packs.deciC[i] = 300;
            packs.alertsClear[i] = packs.thermistor[i] = packs.connectorCool[i] = true;
        }
        packs.pumpOff = true;
        source.unmapped = source.status_valid = source.linked = source.connected = source.sink = source.pd = 1;
        source.rdo = 0x6303843cu;
        source.last_error = SM8750_CONTRACT_RDO;
        source.generation = 7;
        sample.uv = 5000000;
        sample.ua = 491000;
        sample.type = PIANO_CHG_T_PPS;
        pump.init(true);
        pump.setBoardGeneration(1);
        pump.syncBuckFromControl(icl, fcc);
        drain();
        if (initialTick) tick();
    }
    bool in(const char *state) const { return strcmp(pump.stateName(), state) == 0; }
    enum Readback { Match, TrueZero, Missing, StuckIcl, Invalid, Excess, Stale, ChangedIcl, Pending,
                    NoIclAck, NoFccAck, Service, Contract };
    Readback readback = Missing;
    unsigned iclReads = 0, currentReads = 0;
    McaInput input{};
    void readLimit(uint32_t prop) {
        assert(!icl && fcc == 500 && in("cc"));
        if (prop == kPropIcl) ++iclReads;
        else {
            assert(prop == 0x20004u); // OS4 never needs an FCC read.
            ++currentReads;
            assert(currentReads == iclReads);
            if (readback == Pending) return; // No reply before the session deadline.
        }
        McaControl ctl{};
        assert(ctl.startPumpOp(prop, 0, false));
        uint8_t reply[280]{};
        ctl.send(input, now, [&](const uint8_t *p, unsigned n) {
            assert(n == 276 && pbat_le32(p+8) == 1 && pbat_le32(p+12) == prop);
            memcpy(reply, p, 16);
            pbat_put32(reply+20, pbat_le32(p+16));
            return 0;
        });
        // Simulate ADSP telemetry independently of the acknowledged writes.
        pbat_put32(reply+16, prop == 0x20004u && readback == Missing);
        const uint32_t ua = readback == Invalid ? 0xffffffffu : readback == Excess ? 5000000u :
                            readback == Match ? 122000u : 0u;
        pbat_put32(reply+24, prop == kPropIcl ? (readback == StuckIcl ? 500 : 0) : ua);
        assert(McaInput::accepts(reply, sizeof reply, true) || McaControl::answer(reply, sizeof reply));
        assert(ctl.receive(reply, sizeof reply, now, true));
        uint32_t got, value;
        bool write, ok;
        uint64_t at;
        assert(ctl.takePumpOpDone(got, value, write, ok, at) && got == prop && !write);
        pump.onMcaOpDone(got, value, write, ok, at);
    }
    void drain() {
        for (int i = 0; i < 12; ++i) {
            uint32_t prop, value;
            bool write;
            uint8_t blob[16]{}, size = 0;
            if (!pump.nextMcaOp(now, prop, value, write, blob, size)) return;
            if (!write && (prop == kPropIcl || prop == kPropFcc || prop == 0x20004u)) {
                readLimit(prop);
                continue;
            }
            if (write && in("cc") && ((prop == kPropIcl && !value && readback == NoIclAck) ||
                          (prop == kPropFcc && value == 500 && readback == NoFccAck))) {
                pump.onMcaOpDone(prop, value, true, false, now);
                continue;
            }
            if (write && prop == kPropIcl) { rises += value > icl; icl = value; }
            if (write && prop == kPropFcc) { rises += value > fcc; fcc = value; }
            if (write && prop == kPropPps) {
                ++requests;
                sample.uv = (value >> 16) * 20000;
                Bus::adc(PIANO_CP_ADC_VBUS, sample.uv / 3750);
            }
            if (write && prop == kPropPdFixed) {
                assert(value == 5000 && !Bus::on());
                sample.uv = 5000000;
                ++returns;
            }
            if (!write && prop == kPropVbus) {
                ++reads;
                value = sample.uv;
            }
            pump.onMcaOpDone(prop, value, write, write || (prop == kPropVbus && !failedRead), now);
        }
        assert(false);
    }
    uint32_t rows[7][3] = {{5000, 11000, 5000}};
    void tick(unsigned ms = 250, bool refresh = true) {
        now += ms;
        if (refresh && !source.notify_pending) {
            ++source.seq;
            source.updated_ms = now;
        }
        pump.observeLink(now, service, source, &sample);
        pump.measure(now, service, source, sample.ua ? &sample : nullptr, now);
        pump.step(now, service, source, &sample, packs, rows, now, 100, false, true, false, true, true,
                  McaPumpStamp{1, 1, 0, 1, true}, [this]() { return pump.guardStop(); });
        pump.report([&](const char *key, unsigned value) {
            if (!strcmp(key, "AdcValid")) adc = value;
            if (!strcmp(key, "HwFaultLatched")) latch = value;
        }, [](const char *, const char *) {});
        assert(!locked);
        if (!pauseReads) drain();
    }
    void reach(const char *state) {
        for (unsigned i = 0; i < 60 && !in(state); ++i) tick();
        assert(in(state));
    }
};

// No stale guard from the first session may qualify a second raised source.
static void twoStops(bool missStart) {
    Session s;
    s.reach("cc");
    assert(Bus::on());
    s.sample.wet = 1;
    s.tick();
    s.tick(PIANO_CP_GUARD_MS);
    assert(s.returns == 1 && !Bus::on());
    const unsigned writes = Bus::disables, requests = s.requests;
    s.sample.wet = 0;
    s.reach("set-start");
    s.tick();
    assert(s.requests > requests);
    if (missStart) {
        s.reach("enabling");
        Bus::failMap = Bus::maps + 2;
        s.tick();
        assert(Bus::maps == Bus::failMap && !Bus::on());
    }
    s.sample.wet = 1;
    Bus::failMap = Bus::maps + 2;
    s.tick();
    assert(Bus::maps == Bus::failMap && s.in("stopping") && Bus::disables == writes);
    s.tick(PIANO_CP_GUARD_MS);
    assert(Bus::disables == writes + 1 && s.returns == 1 && s.in("stopping"));
    s.tick(PIANO_CP_GUARD_MS - 1);
    assert(s.returns == 1);
    s.tick(1);
    s.tick();
    assert(s.returns == 2 && !s.latch && Bus::closes == Bus::maps);
}

static void missedPoll(const char *state) {
    Session s;
    s.reach(state);
    unsigned requests = s.requests, rises = s.rises;
    Bus::failMap = Bus::maps + 1;
    s.tick();
    assert(!s.adc && !s.latch && !Bus::on() && !s.returns && s.requests == requests);
    // Before any voltage request, aborting the initial hold restores the 100 mA idle vote.
    if (!strcmp(state, "buck-hold")) {
        assert(s.in("idle") && !s.requests && s.icl == 100 && s.fcc == 500 && s.rises == rises + 1);
    } else {
        assert(s.rises == rises);
    }
    assert(Bus::maps == Bus::closes);
}

static void actionError(bool missingMap) {
    Session s;
    s.reach("cc");
    const unsigned requests = s.requests, rises = s.rises;
    assert(s.adc && Bus::on());
    if (missingMap) Bus::failMap = Bus::maps + 2;
    else Bus::failOcp = true;
    s.tick();
    assert(Bus::maps == Bus::closes && !s.returns && s.requests == requests && s.rises == rises);
    assert(!missingMap || (Bus::maps == Bus::failMap && !s.adc));
    Bus::failOcp = false;
    s.tick();
    assert(s.in("stopping") && !Bus::on() && !s.latch);
    s.tick(PIANO_CP_GUARD_MS);
    assert(s.returns == 1);
}

// At ICL zero a compatible RDO change can remove the only voltage proof.
static void beforeStart() {
    enum Case { Normal, Refresh, Pending, Missing, Low, Cci, Replug, Suspend, Service, Late };
    for (Case mode : { Normal, Refresh, Pending, Missing, Low, Cci, Replug, Suspend, Service, Late }) {
        Session s;
        s.reach("enabling");
        assert(!Bus::on() && s.icl == 0 && s.requests);
        unsigned reads = s.reads, writes = s.requests;
        s.sample.ua = 0;
        if (mode != Normal && mode != Pending) s.source.rdo = 0x6301f43cu;
        if (mode == Pending) s.source.notify_pending = 1;
        if (mode == Missing) s.failedRead = true;
        if (mode == Low) s.sample.uv = 5000000;
        s.pauseReads = mode >= Cci;
        s.tick();
        if (mode == Normal) {
            assert(Bus::on() && s.reads == reads);
            continue;
        }
        assert(!Bus::on() && s.requests == writes);
        if (mode == Pending) {
            assert(s.reads == reads && s.in("enabling"));
            s.source.notify_pending = 0;
            s.source.rdo = 0x6301f43cu;
            s.tick();
            assert(!Bus::on());
        }
        if (s.pauseReads) {
            assert(s.reads == reads);
            if (mode == Cci) s.source.notify_pending = 1;
            if (mode == Replug) {
                auto detached = s.source;
                detached.connected = 0;
                s.pump.observeSource(detached);
                ++s.source.generation;
            }
            if (mode == Suspend) s.sample.suspend = 1;
            if (mode == Service) ++s.service;
            s.pump.measure(s.now, s.service, s.source, nullptr, 0);
            uint32_t prop = 0, val = 0;
            uint8_t blob[16]{}, size = 0;
            bool write = false;
            assert(s.pump.nextMcaOp(s.now, prop, val, write, blob, size));
            assert(!write && prop == kPropVbus);
            if (mode == Late) {
                ++s.source.generation;
                s.pump.measure(s.now, s.service, s.source, nullptr, 0);
            }
            s.pump.onMcaOpDone(prop, s.sample.uv, false, true, s.now);
            s.pauseReads = false;
            s.tick();
            assert(!Bus::on() && s.requests == writes);
            if (mode == Late) {
                assert(s.reads == reads + 1);
                s.tick();
                assert(Bus::on());
            }
            continue;
        }
        assert(s.reads == reads + 1);
        if (mode == Missing || mode == Low) {
            for (unsigned i = 0; i < 14 && s.in("enabling"); ++i) {
                s.tick();
                assert(!Bus::on() && s.requests == writes);
            }
            assert(s.in("stopping") || s.returns);
        } else {
            s.tick();
            assert(Bus::on() && s.requests == writes);
        }
    }
}

static void firstPps() {
    auto ask = [] {
        McaDecision d{"pps-ask"};
        d.safe = true;
        d.askHvKind = HvKind::Pps;
        d.ppsWord = (450u << 16) | 60u;
        d.fcc = 1500;
        return d;
    };
    Session s;
    s.tick(2999);
    McaDecision d = ask();
    s.pump.deferBuckPps(d, 500);
    assert(!d.askHv() && !d.ppsWord && d.fcc == 1500 && d.safe && !s.requests);
    for (auto change : {
            +[](McaDecision &x){x.safe = false;}, +[](McaDecision &x){x.hvActive = true;},
            +[](McaDecision &x){x.buckOffered = true;}, +[](McaDecision &x){x.wantBypass = true;},
            +[](McaDecision &x){x.fault = true;}, +[](McaDecision &x){x.askHvKind = HvKind::FixedPd;},
            +[](McaDecision &x){x.askHvKind = HvKind::Qc;}}) {
        d = ask();
        change(d);
        s.pump.deferBuckPps(d, 500);
        assert(d.askHv());
    }
    d = ask();
    s.pump.deferBuckPps(d, 1000);
    assert(d.askHv());
    s.tick(1);
    s.pump.deferBuckPps(d, 500);
    assert(s.pump.ownsVolt() && d.askHv());
    Session missing;
    Bus::failMap = Bus::maps + 1;
    missing.tick();
    missing.pump.deferBuckPps(d, 500);
    assert(d.askHv());
    Session stale;
    stale.source.notify_pending = 1;
    stale.tick();
    stale.pump.deferBuckPps(d, 500);
    assert(d.askHv());
}

static void missedSleep() {
    for (unsigned skipped : {0u, 2100u}) {
        Session s;
        const auto wake = s.now + 8000;
        s.now = wake + skipped;
        s.pump.noteResume(wake);
        assert(!s.pump.mayStart());
        s.tick(PIANO_CPS_MCA_WAKE_SETTLE_MS - skipped - 1);
        assert(s.in("idle") && !s.pump.ownsVolt() && !s.requests);
        s.tick(1);
        assert(s.in("buck-hold") && s.pump.ownsVolt());
        s.reach("cc");
        assert(Bus::on());
    }
}

static void encodePdoList(uint8_t payload[84], const uint32_t list[7][3]) {
    memset(payload, 0, 84);
    for (unsigned i = 0; i < 7; ++i)
        for (unsigned j = 0; j < 3; ++j)
            pbat_put32(payload + 12 * i + 4 * j, list[i][j]);
}

static void fillGroupedSource(McaSource &src, Sm8750ChargeContract &c, uint64_t now,
                              uint32_t rdo, uint32_t gen, uint32_t seq, const uint32_t list[7][3]) {
    sm8750_contract_init(&c);
    c.linked = c.initialized = c.pdo_fallback = 1;
    c.enabled = 0xd8050000u;
    c.stage = Sm8750ContractStatus;
    c.in_flight = SM8750_CONTRACT_WRITE;
    c.generation = gen;
    c.seq = seq;
    src.begin(c, now, 0, true);
    c.stage = Sm8750ContractVerify;
    c.in_flight = c.wire = 0;
    c.stage_pd = c.stage_connected = c.stage_sink = 1;
    c.stage_rdo = rdo;
    c.stage_flags = (3u << 16) | (1u << 19);
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t prop = 0, id = 0;
        assert(src.poll(c, now + i, [&](uint32_t p, uint32_t &outId) { prop = p; id = outId = 200 + i; return true; }));
        uint8_t payload[84]{};
        if (prop == 0x2100eu) pbat_put32(payload, 2);
        else encodePdoList(payload, list);
        src.receive(prop, id, 0, payload);
    }
    assert(!src.poll(c, now + 4, [](uint32_t, uint32_t &) { return false; }));
    assert(c.stage_pdos == 0 && c.stage_unmapped == 1);
    sm8750_contract_publish(&c, now + 5);
    assert(!c.valid && c.unmapped && c.last_error == SM8750_CONTRACT_RDO);
}

// CUKTECH 10 mini: APDO before Fixed PDOs -> grouped-list (c.unmapped=1, c.valid=0).
// A running PPS session must bridge same-source refreshes without dropping offer_ or
// weakening permitUntil(), and fail closed on every invalid/detached/expired state.
static void bridgeOffer() {
    static const uint32_t kCuktech[7][3] = {
        {5000, 11000, 5000}, {5000, 5000, 3000}, {9000, 9000, 3000},
    };
    static const uint32_t kDowngraded[7][3] = {
        {5000, 11000, 1500}, {5000, 5000, 3000}, {9000, 9000, 3000},
    };
    auto setupSetStart = [](Session &s, McaSource &src, uint32_t &ppsProp, uint32_t &ppsVal) {
        s.source = {};
        s.sample.uv = 4849000;
        s.sample.ua = 500000;
        s.sample.type = PIANO_CHG_T_PPS;
        for (unsigned i = 0; i < 2; ++i) {
            s.packs.pack[i].voltageMv = i ? 3606 : 3590;
            s.packs.pack[i].currentMa = i ? -939 : -856;
            s.packs.pack[i].socPct = 3 - i;
            s.packs.pack[i].tempDeciC = 242;
        }
        s.pump.init(true, true);
        s.pump.setBoardGeneration(s.service);
        s.pump.syncBuckFromControl(500, 500);
        s.drain();
        fillGroupedSource(src, s.source, s.now, 0x130280a0u, 8, 67, kCuktech);
        s.now += 10;
        auto noop = []() { return false; };
        auto stepSrc = [&]() {
            uint64_t at = 0;
            auto raw = src.unmapped(s.source, s.now, &at);
            s.pump.observeLink(s.now, s.service, s.source, &s.sample);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at,
                        100, false, true, false, true, true, McaPumpStamp{1, 1, 0, 1, true}, noop);
        };
        stepSrc();
        s.now += PIANO_CPS_MCA_WAKE_SETTLE_MS + 100;
        fillGroupedSource(src, s.source, s.now, 0x130280a0u, 8, s.source.seq - 1, kCuktech);
        s.now += 10;
        stepSrc();
        assert(s.in("buck-hold"));
        s.drain();
        s.now += 100;
        stepSrc();
        assert(s.in("set-start"));
        stepSrc();
        bool w = false; uint8_t b[16]{}, l = 0;
        for (int tries = 0; tries < 3; ++tries) {
            assert(s.pump.nextMcaOp(s.now, ppsProp, ppsVal, w, b, l));
            if (w && ppsProp == kPropPps) break;
            s.pump.onMcaOpDone(ppsProp, ppsVal, w, true, s.now);
            stepSrc();
        }
        assert(w && ppsProp == kPropPps);
    };
    auto stepRaw = [](Session &s, McaSource &src) {
        uint64_t at = 0;
        auto raw = src.unmapped(s.source, s.now, &at);
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at,
                    100, false, true, false, true, true, McaPumpStamp{1, 1, 0, 1, true}, []() { return false; });
    };
    auto noOp = [](Session &s) {
        uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, l = 0;
        return !s.pump.nextMcaOp(s.now, p, v, w, b, l);
    };

    // Case A: PBM_OWNER notify -> McaSource::changed(c) after 0x21018 ACK bridges until 4-read republish.
    // Note (Case C boundary): McaPump itself does not misclassify an in-flight notify as ex=contract;
    // real McaWorker.inc keeps fail-closed ex=safety via revokeRaises() if a notify arrives in-flight
    // or in the same inbox drain.
    {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += 50;
        src.changed(s.source);
        s.pump.observeSource(s.source);
        assert(s.pump.permitUntil(s.now, s.service, s.source, src, McaPumpStamp{1, 1, 0, 1, true}, kPropPps, pv) == 0);
        stepRaw(s, src);
        assert(s.in("set-start") && noOp(s)); // bridged, y.mca_blocked=1, no wasted kPropVbus
        // Complete 4-read republish with new gen=9, rdo=0x6303843c -> permit returns, kPropVbus fires once.
        s.now += 50;
        fillGroupedSource(src, s.source, s.now, 0x6303843cu, 9, s.source.seq, kCuktech);
        s.now += 10;
        stepRaw(s, src);
        assert(s.in("set-start"));
        uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, l = 0;
        assert(s.pump.nextMcaOp(s.now, p, v, w, b, l) && !w && p == kPropVbus);
    }

    // Case B: UCSI Verify mid-transition (status_valid=0, stage=Verify, stage_rdo=0x6303843c).
    {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += 50;
        s.source.status_valid = 0;
        s.source.unmapped = 0;
        s.source.stage = Sm8750ContractVerify;
        s.source.stage_connected = s.source.stage_sink = s.source.stage_pd = 1;
        s.source.stage_rdo = 0x6303843cu;
        assert(s.pump.permitUntil(s.now, s.service, s.source, src, McaPumpStamp{1, 1, 0, 1, true}, kPropPps, pv) == 0);
        stepRaw(s, src);
        assert(s.in("set-start") && noOp(s));
        s.now += 50;
        fillGroupedSource(src, s.source, s.now, 0x6303843cu, 9, s.source.seq, kCuktech);
        s.now += 10;
        stepRaw(s, src);
        assert(s.in("set-start"));
    }

    // Negative 1: sm8750_contract_fail(CHANGED) without observeSource() must clear offer_ and exit.
    {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += 50;
        sm8750_contract_fail(&s.source, SM8750_CONTRACT_CHANGED, 0);
        assert(!s.source.status_valid && s.source.stage == Sm8750ContractIdle && !s.source.quarantined);
        stepRaw(s, src);
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
    }

    // Negative 2: Status->Ack detach / role-flip without observeSource() must clear offer_ and exit.
    for (int flip = 0; flip < 3; ++flip) {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += 50;
        s.source.status_valid = 0;
        s.source.unmapped = 0;
        s.source.stage = Sm8750ContractAck;
        s.source.stage_connected = (flip != 0);
        s.source.stage_sink = (flip != 1);
        s.source.stage_pd = (flip != 2);
        s.source.stage_rdo = 0x6303843cu;
        stepRaw(s, src);
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
    }

    // Negative 3: Probe / Reset / Capability stages (both status_valid=0 and 1) must clear offer_ and exit.
    for (uint8_t stg : {Sm8750ContractProbe, Sm8750ContractReset, Sm8750ContractCapability}) {
        for (uint8_t sv : {0, 1}) {
            Session s; McaSource src; uint32_t pp = 0, pv = 0;
            setupSetStart(s, src, pp, pv);
            s.pump.onMcaOpDone(pp, pv, true, true, s.now);
            s.now += 50;
            s.source.status_valid = sv;
            s.source.stage = stg;
            s.source.stage_connected = s.source.stage_sink = s.source.stage_pd = 1;
            s.source.stage_rdo = 0x6303843cu;
            stepRaw(s, src);
            assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
        }
    }

    // Negative 4: notify_pending=1 dual cases (standard PD + unmapped grouped PD).
    {
        // (a) Standard PD with notify_pending=1 preserves offer_, blocks writes, emits zero kPropVbus reads.
        Session s;
        s.reach("set-start");
        s.source.valid = 1; s.source.unmapped = 0;
        s.source.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
        s.source.pdos = 2;
        s.source.source_pdo[0] = (100u << 10) | 300u;
        s.source.source_pdo[1] = (12u << 28) | (110u << 17) | (50u << 8) | 100u;
        s.source.notify_pending = 1;
        unsigned reads = s.reads;
        s.tick();
        assert(s.in("set-start") && s.reads == reads);

        // (b) Unmapped grouped PD with notify_pending=1 preserves offer_ with permitUntil()==0,
        // and clears immediately when status_valid=0 and stage=Idle.
        Session u; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(u, src, pp, pv);
        u.pump.onMcaOpDone(pp, pv, true, true, u.now);
        u.now += 50;
        u.source.notify_pending = 1;
        assert(u.pump.permitUntil(u.now, u.service, u.source, src, McaPumpStamp{1, 1, 0, 1, true}, kPropPps, pv) == 0);
        stepRaw(u, src);
        assert(u.in("set-start") && noOp(u));
        u.source.status_valid = 0;
        u.source.stage = Sm8750ContractIdle;
        u.now += 50;
        stepRaw(u, src);
        assert(u.in("stopping") && !strcmp(u.pump.exitName(), "contract"));
    }

    // Negative 5: Periodic c.wanted=1 (offer_.same()==true, source.unmapped()==nullptr) blocks writes/reads;
    // finished McaSource failure (Idle, !wanted, !wire, !in_flight, !notify_pending, !valid, !unmapped) exits.
    {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += 50;
        s.source.wanted = 1;
        assert(!src.unmapped(s.source, s.now));
        stepRaw(s, src);
        assert(s.in("set-start") && noOp(s)); // offerLive=false -> y.mca_blocked=1
        // Completed failure with nothing refreshing must clear immediately.
        s.source.wanted = 0;
        s.source.unmapped = 0;
        s.now += 50;
        stepRaw(s, src);
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
    }

    // Negative 6: Bridge age expiry (> SM8750_CONTRACT_FRESH_MS for grouped) and APDO downgrade (2000 mA < 5000 mA).
    {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += SM8750_CONTRACT_FRESH_MS + 1;
        src.changed(s.source);
        stepRaw(s, src);
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
    }
    {
        Session s; McaSource src; uint32_t pp = 0, pv = 0;
        setupSetStart(s, src, pp, pv);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
        s.now += 50;
        fillGroupedSource(src, s.source, s.now, 0x6303843cu, 9, s.source.seq, kDowngraded);
        s.now += 10;
        stepRaw(s, src);
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
    }

    // Edge: CC/CV at ICL=0 after a same-source refresh clears bus_.voltageAt -> exactly ONE post-refresh
    // kPropVbus read fires when y.mca_ready && !y.mca_blocked, advancing pps_confirmed_ms past 8000 ms.
    for (const char *phase : {"cc", "cv"}) {
        Session s;
        s.reach("cc");
        if (!strcmp(phase, "cv")) {
            s.packs.pack[0].voltageMv = s.packs.pack[1].voltageMv = 4470;
            Bus::adc(PIANO_CP_ADC_VBAT, 3576);
            Bus::adc(PIANO_CP_ADC_VOUT, 3576);
            for (unsigned i = 0; i < 20 && !s.in("cv"); ++i) s.tick();
            assert(s.in("cv"));
            s.drain(); // settle buck back to ICL=0/FCC=500 in CV
        }
        s.sample.ua = 0;
        s.pauseReads = true;
        if (!strcmp(phase, "cc")) {
            s.packs.pack[0].voltageMv = s.packs.pack[1].voltageMv = 3950;
            Bus::adc(PIANO_CP_ADC_VBAT, 3160);
            Bus::adc(PIANO_CP_ADC_VOUT, 3160);
        } else {
            s.packs.pack[0].voltageMv = s.packs.pack[1].voltageMv = 4510;
            Bus::adc(PIANO_CP_ADC_VBAT, 3608);
            Bus::adc(PIANO_CP_ADC_VOUT, 3608);
        }
        bool gotPps = false;
        for (int i = 0; i < 20 && !gotPps; ++i) {
            s.tick();
            uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, l = 0;
            if (s.pump.nextMcaOp(s.now, p, v, w, b, l)) {
                if (w && p == kPropPps) {
                    s.sample.uv = (v >> 16) * 20000;
                    s.pump.onMcaOpDone(p, v, true, true, s.now);
                    gotPps = true;
                } else {
                    s.pump.onMcaOpDone(p, w ? v : s.sample.uv, w, true, s.now);
                }
            }
        }
        // Trigger a new PPS step in CC/CV and confirm post-refresh single kPropVbus re-arm crosses 8000 ms.
        assert(gotPps);
        const unsigned readsBefore = s.reads;
        ++s.source.generation;
        ++s.source.seq;
        s.source.updated_ms = s.now;
        s.tick(); // bus_.observe resets voltageAt=0 -> rearmBus schedules ONE kPropVbus read
        uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, l = 0;
        assert(s.pump.nextMcaOp(s.now, p, v, w, b, l) && !w && p == kPropVbus);
        s.pump.onMcaOpDone(p, s.sample.uv, false, true, s.now);
        ++s.reads;
        // Subsequent tick at busAt >= ppsAckMs_ must NOT loop kPropVbus reads.
        s.tick();
        {
            uint32_t np = 0, nv = 0; bool nw = false; uint8_t nb[16]{}, nl = 0;
            const bool hasOp = s.pump.nextMcaOp(s.now, np, nv, nw, nb, nl);
            assert(!(hasOp && !nw && np == kPropVbus));
            assert(s.reads == readsBefore + 1);
            if (hasOp) s.pump.onMcaOpDone(np, nw ? nv : s.sample.uv, nw, true, s.now);
        }
        // Cross 8000 ms PIANO_CPS_PPS_EXPIRE_MS without ex=contract!
        s.now += PIANO_CPS_PPS_EXPIRE_MS + 100;
        s.source.updated_ms = s.now;
        s.tick();
        assert(strcmp(s.pump.exitName(), "contract") != 0);
    }
}

static void statusAdvanceAndRetry() {
    // End-to-end McaSource::check() + McaPump check on clean rdo!=rdo (0x130280a0 -> 0x6303843c),
    // verifying zero ex=contract, permitUntil()==0 during transition, single STOPPING-entry
    // ex=contract diagnostic format, and CCI[7:1]=1 ex=safety without handback-5v-ok.
    auto makeFrame = [](uint8_t out[64], uint32_t cci, const uint8_t *msg, unsigned msgLen) {
        memset(out, 0, 64);
        pbat_put32(out, SM8750_CONTRACT_OWNER); pbat_put32(out + 4, 1); pbat_put32(out + 8, SM8750_CONTRACT_READ);
        out[12] = 0x20; out[13] = 0x01; pbat_put32(out + 16, cci);
        if (msg && msgLen) memcpy(out + 28, msg, msgLen);
    };
    auto drive = [&](McaPump &pump, McaSource &src, Sm8750ChargeContract &c, uint64_t &now,
                     uint32_t rdo, bool allowPermitCheck, uint32_t pv, uint32_t svc, const McaPumpStamp &stamp,
                     McaInput *mismatch = nullptr) {
        uint8_t req[SM8750_CONTRACT_REQUEST_MAX]{}, rep[64]{}, msg[9]{};
        const uint32_t flags = (3u << 16) | (1u << 19);
        pbat_put32(msg, flags); pbat_put32(msg + 4, rdo);
        uint32_t serial = 500, reads = 0;
        for (int iter = 0; iter < 40 && (c.stage != Sm8750ContractIdle || c.wanted || c.in_flight || c.notify_pending); ++iter) {
            src.check(c, now, 0);
            uint32_t prop = 0, id = 0; bool issued = false;
            if (src.poll(c, now, [&](uint32_t p, uint32_t &rid) { prop = p; rid = id = ++serial; issued = true; ++reads; return true; })) {
                if (issued) {
                    uint8_t payload[84]{};
                    if (prop == 0x2100eu) pbat_put32(payload, 2);
                    else {
                        const uint32_t rows[3][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}, {9000, 9000, 3000}};
                        for (unsigned i = 0; i < 3; ++i)
                            for (unsigned j = 0; j < 3; ++j)
                                pbat_put32(payload + 12 * i + 4 * j, rows[i][j]);
                    }
                    src.receive(prop, id, 0, payload);
                }
                if (allowPermitCheck) assert(!pump.permitUntil(now, svc, c, src, stamp, kPropPps, pv));
                ++now; continue;
            }
            unsigned n = sm8750_contract_next(&c, now, req);
            if (!n) { ++now; continue; }
            if (c.stage == Sm8750ContractStatus && c.in_flight == SM8750_CONTRACT_WRITE) src.begin(c, now, 0, true);
            if (c.in_flight == SM8750_CONTRACT_WRITE) {
                memset(rep, 0, 16); pbat_put32(rep, SM8750_CONTRACT_OWNER); pbat_put32(rep + 4, 1); pbat_put32(rep + 8, SM8750_CONTRACT_WRITE);
                src.check(c, now, 0); sm8750_contract_receive(&c, now, rep, 16); pump.observeSource(c);
                uint8_t ntf[24]{}; pbat_put32(ntf, SM8750_CONTRACT_OWNER); pbat_put32(ntf + 4, 1); pbat_put32(ntf + 8, SM8750_CONTRACT_NOTIFY);
                src.check(c, now, 0); sm8750_contract_receive(&c, now, ntf, 24); pump.observeSource(c);
            } else {
                uint32_t cci = c.stage == Sm8750ContractAck ? (1u << 29) :
                    (c.stage == Sm8750ContractStatus || c.stage == Sm8750ContractVerify) ? ((1u << 31) | (9u << 8)) : (1u << 31);
                makeFrame(rep, cci, (c.stage == Sm8750ContractStatus || c.stage == Sm8750ContractVerify) ? msg : nullptr, 9);
                if (c.stage == Sm8750ContractCapability) {
                    uint8_t caps[16]{};
                    caps[4] = 1;
                    makeFrame(rep, (1u << 31) | (16u << 8), caps, sizeof caps);
                }
                if (mismatch && c.stage == Sm8750ContractVerify) pbat_put32(rep + 32, rdo ^ 1);
                src.check(c, now, 0);
                const int change = sm8750_contract_receive(&c, now, rep, 64);
                pump.observeSource(c);
                if (mismatch && (change < 0 || c.notify_pending)) mismatch->cancel(c);
            }
            if (allowPermitCheck) assert(!pump.permitUntil(now, svc, c, src, stamp, kPropPps, pv));
            ++now;
        }
        return reads;
    };
    const McaPumpStamp stamp{1, 1, 0, 1, true};
    auto setup = [&](Session &s, McaSource &src, uint32_t &pv) {
        s.pump.init(true);
        s.pump.setBoardGeneration(s.service);
        s.drain();
        s.packs.pumpOff = true;
        for (unsigned i = 0; i < 2; ++i) {
            s.packs.pack[i].voltageMv = i ? 3816 : 3790;
            s.packs.pack[i].currentMa = i ? -1470 : -908;
            s.packs.pack[i].socPct = i ? 42 : 41;
            s.packs.pack[i].tempDeciC = i ? 358 : 393;
        }
        sm8750_contract_init(&s.source);
        s.source.linked = s.source.initialized = s.source.pdo_fallback = 1;
        s.source.enabled = 0xd8050000u; s.source.version = 0x0120; s.source.generation = 8; s.source.seq = 83;
        sm8750_contract_refresh(&s.source);
        assert(drive(s.pump, src, s.source, s.now, 0x130280a0u, false, 0, s.service, stamp) == 4);
        assert(s.source.unmapped && !s.source.valid);
        uint64_t at = 0; auto raw = src.unmapped(s.source, s.now, &at);
        s.sample = {};
        s.sample.uv = 4848000u; s.sample.ua = 500000u; s.sample.icl = 500;
        s.sample.type = PIANO_CHG_T_PPS; s.sample.enable = 1; s.sample.status = 1; s.sample.tbat = 38; s.sample.fv = 5200;
        s.pump.syncBuckFromControl(500, 500);
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at, 100, false, true, false, true, true, stamp, []() { return false; });
        s.now += PIANO_CPS_MCA_WAKE_SETTLE_MS + 100;
        sm8750_contract_refresh(&s.source);
        assert(drive(s.pump, src, s.source, s.now, 0x130280a0u, false, 0, s.service, stamp) == 4);
        raw = src.unmapped(s.source, s.now, &at);
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at, 100, false, true, false, true, true, stamp, []() { return false; });
        assert(s.in("buck-hold"));
        for (int i = 0; i < 2; ++i) { uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, l = 0; if (s.pump.nextMcaOp(s.now, p, v, w, b, l)) s.pump.onMcaOpDone(p, v, w, true, s.now); }
        s.now += 100;
        s.packs.pack[0].voltageMv = 3780; s.packs.pack[1].voltageMv = 3799;
        s.packs.pack[0].currentMa = -1715; s.packs.pack[1].currentMa = -1854;
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at, 100, false, true, false, true, true, stamp, []() { return false; });
        assert(s.in("set-start"));
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at, 100, false, true, false, true, true, stamp, []() { return false; });
        uint32_t pp = 0; bool w = false; uint8_t b[16]{}, l = 0;
        for (int t = 0; t < 3; ++t) {
            assert(s.pump.nextMcaOp(s.now, pp, pv, w, b, l));
            if (w && pp == kPropPps) break;
            s.pump.onMcaOpDone(pp, pv, w, true, s.now);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at, 100, false, true, false, true, true, stamp, []() { return false; });
        }
        assert(w && pp == kPropPps);
        s.pump.onMcaOpDone(pp, pv, true, true, s.now);
    };
    {   // Clean rdo!=rdo succeeds on first UCSI cycle with zero ex=contract.
        Session s; McaSource src; uint32_t pv = 0;
        setup(s, src, pv);
        sm8750_contract_refresh(&s.source);
        assert(drive(s.pump, src, s.source, s.now, 0x6303843cu, true, pv, s.service, stamp) == 4);
        assert(s.source.unmapped && s.source.rdo == 0x6303843cu && !s.source.wanted);
        uint64_t at = 0; auto raw = src.unmapped(s.source, s.now, &at);
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, raw, at, 100, false, true, false, true, true, stamp, []() { return false; });
        assert(s.in("set-start") && !strcmp(s.pump.exitName(), "none"));
    }
    // PianoPower::pump keeps contractRefresh outside the wire state.
    // Replay both OS4 deadlines with no exclusive control or other wakeup.
    // A CHANGED clears wanted, but the next periodic poll still issues a
    // Probe. The unrelated MCA retry clock starts only after stop completes.
    for (unsigned period : {500u, 2000u}) {
        Session s;
        McaInput input;
        uint32_t pv = 0;
        auto &c = s.source;
        setup(s, input.source, pv);
        const auto gen = c.generation, seq = c.seq;
        const auto start = s.now, due = start + period;
        sm8750_contract_refresh(&c);
        drive(s.pump, input.source, c, s.now, 0x6303843cu, true, pv, s.service, stamp, &input);
        assert(c.last_error == SM8750_CONTRACT_CHANGED && !c.status_valid && !c.quarantined);
        assert(c.generation == gen + 2 && c.seq == seq && c.stage == Sm8750ContractIdle);
        assert(!c.wanted && !c.in_flight && !c.wire && s.now < due);
        const auto failed = s.now;
        auto step = [&] {
            uint64_t at = 0;
            const auto raw = input.source.unmapped(c, s.now, &at);
            s.pump.step(s.now, s.service, c, &s.sample, s.packs, raw, at, 100, false, true, false,
                        true, true, stamp, [] { return false; });
        };
        step();
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "safety"));
        auto progress = [&] {
            uint32_t prop = 0, value = 0;
            bool write = false;
            uint8_t blob[16]{}, length = 0;
            if (s.pump.nextMcaOp(s.now, prop, value, write, blob, length)) {
                const bool ok = !write || s.pump.permitUntil(s.now, s.service, c, input.source, stamp, prop, value);
                assert(!write || prop != kPropPps || !ok);
                s.pump.onMcaOpDone(prop, value, write, ok, s.now);
            }
            s.now += 50;
            step();
        };
        while (!s.in("idle") && s.now + 50 < due) progress();
        uint64_t stopped = s.in("idle") ? s.now : 0;
        uint8_t req[SM8750_CONTRACT_REQUEST_MAX]{};
        assert(!sm8750_contract_next(&c, due - 1, req));
        s.now = due;
        sm8750_contract_refresh(&c);
        assert(sm8750_contract_next(&c, s.now, req) && c.stage == Sm8750ContractProbe);
        assert(!sm8750_contract_next(&c, s.now, req));
        uint8_t rep[64]{};
        makeFrame(rep, 0, nullptr, 0);
        assert(sm8750_contract_receive(&c, ++s.now, rep, sizeof rep) > 0);
        s.pump.observeSource(c);
        drive(s.pump, input.source, c, s.now, 0x6303843cu, true, pv, s.service, stamp);
        assert(c.status_valid && c.seq > seq && !c.wanted && c.stage == Sm8750ContractIdle);
        assert(!s.pump.permitUntil(s.now, s.service, c, input.source, stamp, kPropPps, pv));
        const auto recovered = s.now;
        for (unsigned i = 0; i < 80 && !s.in("idle"); ++i) progress();
        assert(s.in("idle"));
        if (!stopped) stopped = s.now;
        printf("OS4 service=%u generation=%u seq=%u CHANGED=+%u safety idle=+%u probe=+%u valid=+%u ms\n",
               s.service, c.generation, c.seq, unsigned(failed - start), unsigned(stopped - start),
               period, unsigned(recovered - start));
    }
    {
        Session s;
        McaSource src;
        uint32_t pv = 0;
        setup(s, src, pv);
        auto &c = s.source;
        uint8_t req[SM8750_CONTRACT_REQUEST_MAX]{};
        sm8750_contract_refresh(&c);
        assert(sm8750_contract_next(&c, s.now, req));
        assert(!sm8750_contract_next(&c, s.now + 1500, req) && c.quarantined);
        s.pump.observeSource(c);
        sm8750_contract_refresh(&c);
        assert(!sm8750_contract_next(&c, s.now + 5000, req));
        assert(!s.pump.permitUntil(s.now + 5000, s.service, c, src, stamp, kPropPps, pv));
        sm8750_contract_link(&c, true);
        assert(sm8750_contract_next(&c, s.now + 31500, req) && c.stage == Sm8750ContractProbe);
    }
    {   // ex=contract diagnostic trace logs ce/sv/unm/stg/w/n/unc/g/q once on entering stopping.
        Session s; McaSource src; uint32_t pv = 0;
        setup(s, src, pv);
        s.source.unmapped = 0; s.source.valid = 0; s.source.wanted = 0; s.source.stage = Sm8750ContractIdle;
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, nullptr, 0, 100, false, true, false, true, true, stamp, []() { return false; });
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
        for (int i = 0; i < 6 && !s.in("idle"); ++i) {
            s.now += PIANO_CP_GUARD_MS;
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, nullptr, 0, 100, false, true, false, true, true, stamp, []() { return false; });
        }
        assert(s.in("idle"));
        const char *tr = s.pump.traceText();
        const char *hit = strstr(tr, "set-start->stopping ");
        assert(hit && strstr(hit, "ce=0 sv=1 unm=0 stg=0 w=0 n=0 unc=0 g=8 q="));
        assert(!strstr(hit, " st="));
        const char *idleLine = strstr(tr, "stopping->idle ");
        assert(idleLine && !strstr(idleLine, "stg="));
    }
    {   // CCI[7:1]=1 remains ex=safety without handback-5v-ok.
        Session s; McaSource src; uint32_t pv = 0;
        setup(s, src, pv);
        uint8_t ntf[24]{}, rep[64]{}, req[SM8750_CONTRACT_REQUEST_MAX]{};
        pbat_put32(ntf, SM8750_CONTRACT_OWNER); pbat_put32(ntf + 4, 1); pbat_put32(ntf + 8, SM8750_CONTRACT_NOTIFY);
        sm8750_contract_receive(&s.source, ++s.now, ntf, 24);
        s.pump.observeSource(s.source);
        assert(sm8750_contract_next(&s.source, ++s.now, req) > 0);
        makeFrame(rep, 1u << 1, nullptr, 0);
        sm8750_contract_receive(&s.source, ++s.now, rep, 64);
        s.pump.observeSource(s.source);
        assert(!s.pump.permitUntil(s.now, s.service, s.source, src, stamp, kPropPps, pv));
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, nullptr, 0, 100, false, true, false, true, true, stamp, []() { return false; });
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "safety"));
        for (int i = 0; i < 12; ++i) {
            uint32_t p = 0, v = 0; bool w = false; uint8_t b[16]{}, l = 0;
            if (s.pump.nextMcaOp(s.now, p, v, w, b, l)) {
                const bool permitted = s.pump.permitUntil(s.now, s.service, s.source, src, stamp, p, v) != 0;
                if (w && p == kPropPdFixed) assert(!permitted);
                s.pump.onMcaOpDone(p, v, w, permitted, s.now);
            }
            s.now += PIANO_CP_GUARD_MS;
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, nullptr, 0, 100, false, true, false, true, true, stamp, []() { return false; });
            if (s.in("idle") && !s.pump.active()) break;
        }
        assert(s.in("idle") && !strstr(s.pump.traceText(), "handback-5v-ok"));
    }
}

static void xiaomi45wAndDetachBackoff() {
    auto stepRows = [](Session &s, const uint32_t rows[7][3], unsigned ms = 250) {
        s.now += ms;
        if (!s.source.notify_pending) {
            ++s.source.seq;
            s.source.updated_ms = s.now;
        }
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.measure(s.now, s.service, s.source, s.sample.ua ? &s.sample : nullptr, s.now);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                    McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
        s.drain();
    };
    auto reportPair = [](const McaPump &p, const char *k) -> uint32_t {
        uint32_t val = 0;
        p.report([&](const char *key, uint32_t v) { if (!strcmp(key, k)) val = v; },
                 [](const char *, const char *) {});
        return val;
    };

    // 1. Xiaomi 45W C2C (3600/11000/4100 + 5000/5000/3000 + 9000/9000/3000, MiPpsKeys=0, unmapped):
    // McaPump must skip the unauthenticated private 3600 mV APDO on the first tick, leaving
    // McaPolicy free to negotiate standard PD 9V/3A with zero detach resets.
    {
        Session s;
        const uint32_t mi45[7][3] = {
            {3600, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        s.source.rdo = 0x3301f452u;
        s.sample.uv = 4980000;
        s.sample.type = PIANO_CHG_T_PPS;
        for (int i = 0; i < 20; ++i) stepRows(s, mi45);
        assert(s.in("idle") && !s.requests && !s.pump.ownsVolt() && !s.pump.mayStart());
        McaDecision d{"pps-ask"};
        d.safe = true;
        d.askHvKind = HvKind::Pps;
        d.ppsWord = encodePpsWord(9000u, 3000u);
        s.pump.deferBuckPps(d, 500u);
        assert(d.askHvKind == HvKind::Pps && d.ppsWord == encodePpsWord(9000u, 3000u));
    }

    // 2. Generic set-start -> detach loop breaker: 2 rapid pre-switching detaches on the same
    // fingerprint (3300/11000/4100) suppress 2:1 pump and let McaPolicy take 9V/3A; a different
    // fingerprint (Cuktech 10 mini 5000/11000/5000) is unaffected, and a >=5s unplug clears backoff.
    {
        Session s;
        const uint32_t quirky[7][3] = {
            {3300, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        const uint32_t cuktech[7][3] = {
            {5000, 11000, 5000},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        auto hitSetStartThenDetach = [&]() {
            s.sample.uv = 5000000;
            s.source.connected = s.source.sink = 1;
            stepRows(s, quirky, PIANO_CPS_MCA_WAKE_SETTLE_MS);
            for (int i = 0; i < 10 && !s.in("set-start"); ++i) stepRows(s, quirky);
            assert(s.in("set-start"));
            // Send first PPS request so lastReqMv_/lastReqMa_ are populated, then drop the link.
            stepRows(s, quirky);
            s.source.connected = s.source.sink = 0;
            stepRows(s, quirky, 200);
            for (int i = 0; i < 6 && !s.in("idle"); ++i) stepRows(s, quirky, PIANO_CP_GUARD_MS);
            assert(s.in("idle"));
        };

        hitSetStartThenDetach();
        assert(reportPair(s.pump, "StartDetachFails") == 1u);
        assert(!strstr(s.pump.traceText(), "v=0 i=0 ex=detach"));

        // Rapid reconnect (<5s): 2nd set-start -> detach triggers backoff.
        s.source.connected = s.source.sink = 1;
        stepRows(s, quirky, 1200);
        hitSetStartThenDetach();
        assert(reportPair(s.pump, "StartDetachFails") == 2u);
        assert(strstr(s.pump.traceText(), "set-start-detach-backoff") != nullptr);

        // Rapid reconnect again: pump must stay suppressed and yield to McaPolicy.
        s.source.connected = s.source.sink = 1;
        stepRows(s, quirky, 1200);
        stepRows(s, quirky, PIANO_CPS_MCA_WAKE_SETTLE_MS);
        assert(s.in("idle") && !s.pump.mayStart() && reportPair(s.pump, "StartDetachSuppressed") == 1u);
        McaDecision d{"pps-ask"};
        d.safe = true;
        d.askHvKind = HvKind::Pps;
        d.ppsWord = encodePpsWord(9000u, 3000u);
        s.pump.deferBuckPps(d, 500u);
        assert(d.askHvKind == HvKind::Pps && d.ppsWord != 0);

        // Different charger fingerprint (Cuktech 10 mini 5000/11000/5000) is never blocked.
        s.source.connected = s.source.sink = 0;
        stepRows(s, cuktech, 500);
        s.source.connected = s.source.sink = 1;
        stepRows(s, cuktech, 500);
        stepRows(s, cuktech, PIANO_CPS_MCA_WAKE_SETTLE_MS);
        for (int i = 0; i < 6 && s.in("idle"); ++i) stepRows(s, cuktech);
        assert((s.in("buck-hold") || s.in("set-start")) && reportPair(s.pump, "StartDetachSuppressed") == 0u);
        s.source.connected = s.source.sink = 0;
        stepRows(s, cuktech, 200);
        for (int i = 0; i < 6 && !s.in("idle"); ++i) stepRows(s, cuktech, PIANO_CP_GUARD_MS);

        // True long unplug (>=5s) clears backoff so quirky fingerprint may retry.
        Session s2;
        s2.sample.uv = 5000000;
        for (int attempt = 0; attempt < 2; ++attempt) {
            s2.source.connected = s2.source.sink = 1;
            stepRows(s2, quirky, PIANO_CPS_MCA_WAKE_SETTLE_MS);
            for (int i = 0; i < 10 && !s2.in("set-start"); ++i) stepRows(s2, quirky);
            assert(s2.in("set-start"));
            s2.source.connected = s2.source.sink = 0;
            stepRows(s2, quirky, 200);
            for (int i = 0; i < 6 && !s2.in("idle"); ++i) stepRows(s2, quirky, PIANO_CP_GUARD_MS);
        }
        assert(reportPair(s2.pump, "StartDetachFails") == 2u);
        s2.source.connected = s2.source.sink = 0;
        stepRows(s2, quirky, 6000);
        s2.source.connected = s2.source.sink = 1;
        stepRows(s2, quirky, 250);
        assert(reportPair(s2.pump, "StartDetachFails") == 0u);
    }

    // 3. Cuktech 10 mini (5000/11000/5000, MiPpsKeys=0) retains full 2:1 charge pump operation.
    {
        Session c;
        c.reach("cc");
        assert(c.in("cc") && Bus::on());
    }
}

static void ucsiTraceAndMippsGoneReasons() {
    // 1. McaUcsiTrace records state changes with bounded <=512B ring and deduplicates unchanged polls.
    Session s;
    s.source.status_flags = (3u << 16); // op_mode = 3 (PD)
    s.source.rdo = 0x3301f452u;
    s.sample.uv = 5020000;
    s.pump.observeLink(1000, s.service, s.source, &s.sample);
    const size_t firstLen = strlen(s.pump.ucsiTraceText());
    assert(firstLen > 0 && firstLen < 512);
    assert(strstr(s.pump.ucsiTraceText(), "ms=1000") != nullptr);
    assert(strstr(s.pump.ucsiTraceText(), "op=3") != nullptr);
    assert(strstr(s.pump.ucsiTraceText(), "rdo=3301f452") != nullptr);
    assert(strstr(s.pump.ucsiTraceText(), "mv=5020") != nullptr);
    // Identical poll must not append a duplicate entry.
    s.pump.observeLink(1250, s.service, s.source, &s.sample);
    assert(strlen(s.pump.ucsiTraceText()) == firstLen);
    // connector_event + op_mode transition must append a new entry.
    s.source.seq += 1;
    s.source.connector_event = 1;
    s.source.status_flags = 0;
    s.sample.uv = 4980000;
    s.pump.observeLink(1369, s.service, s.source, &s.sample);
    assert(strstr(s.pump.ucsiTraceText(), "ms=1369") != nullptr);
    assert(strstr(s.pump.ucsiTraceText(), "ce=1") != nullptr);
    assert(strstr(s.pump.ucsiTraceText(), "op=0") != nullptr);
    assert(strstr(s.pump.ucsiTraceText(), "mv=4980") != nullptr);
    // Heavy churn stays strictly bounded under 512 bytes.
    for (unsigned i = 0; i < 40; ++i) {
        s.source.seq += 1;
        s.source.last_error = static_cast<int32_t>(i & 3u);
        s.pump.observeLink(2000 + i * 10u, s.service, s.source, &s.sample);
        assert(strlen(s.pump.ucsiTraceText()) < 512);
    }

    // 2. MiPPS E_GONE records distinct diagnostic sub-reasons without changing error code.
    PianoMippsKeys keys{};
    keys.count = 1;
    uint8_t chal[16] = {};
    for (unsigned i = 0; i < 16; ++i) chal[i] = static_cast<uint8_t>(i);
    PianoMipps m{};
    PianoMippsRequest req{};
    assert(piano_mipps_start(&m, &keys, 0, chal, 100) == PIANO_MIPPS_OK);
    piano_mipps_next(&m, 100, 0 /* attach gone */, 1, &req);
    assert(m.error == PIANO_MIPPS_E_GONE && m.gone_reason == PIANO_MIPPS_GONE_ATTACH);
    assert(m.gone_step == 1u && strcmp(piano_mipps_gone_name(m.gone_reason), "attach") == 0);

    PianoMipps m2{};
    assert(piano_mipps_start(&m2, &keys, 0, chal, 200) == PIANO_MIPPS_OK);
    piano_mipps_next(&m2, 200, 1, 0 /* service gone */, &req);
    assert(m2.error == PIANO_MIPPS_E_GONE && m2.gone_reason == PIANO_MIPPS_GONE_SERVICE);
    assert(strcmp(piano_mipps_gone_name(m2.gone_reason), "service") == 0);

    // Advance into P_VDM1 and simulate a VBUS drop (<4 V) reply.
    PianoMipps m3{};
    assert(piano_mipps_start(&m3, &keys, 0, chal, 300) == PIANO_MIPPS_OK);
    for (int i = 0; i < 20; ++i) {
        piano_mipps_next(&m3, 300 + i * 50u, 1, 1, &req);
        if (req.kind == PIANO_MIPPS_REQ_NONE) break;
        uint8_t reply[16] = {};
        if (req.prop == PIANO_MIPPS_PROP_VERSION) {
            reply[0] = 1;
            piano_mipps_reply(&m3, 300 + i * 50u, 0, reply, 4);
        } else if (req.prop == PIANO_MIPPS_PROP_VBUS) {
            // 3200 mV (3200000 uV) < 4 V threshold
            const uint32_t lowUv = 3200000u;
            memcpy(reply, &lowUv, 4);
            piano_mipps_reply(&m3, 300 + i * 50u, 0, reply, 4);
            break;
        } else {
            piano_mipps_reply(&m3, 300 + i * 50u, 0, reply, 4);
        }
    }
    assert(m3.error == PIANO_MIPPS_E_GONE && m3.gone_reason == PIANO_MIPPS_GONE_VBUS_LOW);
    assert(m3.gone_vbus_uv == 3200000u && m3.last_cmd == 1u);
    assert(strcmp(piano_mipps_gone_name(m3.gone_reason), "vbus-low") == 0);
}

struct InitialPd : Session {
    PianoMippsKeys keys{};
    InitialPd() : Session(false) {
        keys.count = 1;
        pump.setMippsKeys(keys);
        rows[0][0] = rows[0][1] = rows[0][2] = 0;
        sample = {5000000, 491000, 500, 500, PIANO_CHG_T_PD, 0, 1, 0, 2, 1, 0, 0, 37, 0, 5200};
        source.initialized = 1;
        source.enabled = 0xd8050000;
        source.stage_flags = 11u << 16;
        source.stage_connected = source.stage_sink = source.stage_pd = 1;
        source.stage_rdo = 0x1304b12cu;
        source.stage_pdos = 2;
        source.stage_pdo[0] = (100u << 10) | 300u;
        source.stage_pdo[1] = (180u << 10) | 300u;
        sm8750_contract_publish(&source, now);
        assert(source.valid && source.object == 1 && source.mv == 5000);
        pauseReads = true;
    }
    unsigned field(const char *name) {
        unsigned result = ~0u;
        pump.report([&](const char *k, unsigned v) { if (!strcmp(k, name)) result = v; },
                    [](const char *, const char *) {});
        return result;
    }
    enum Reply { Success, Refuse, Timeout, Gone };
    void probe(Reply mode) {
        tick();
        assert(pump.mippsBusy() && !pump.ownsVolt() && !field("MiPpsVerified"));
        unsigned cmd = 0, starts = 0, stops = 0;
        uint8_t msg[20]{};
        for (int i = 0; i < 500 && pump.mippsBusy(); ++i) {
            now += 20;
            uint32_t prop, val;
            bool write;
            uint8_t blob[16]{}, size = 0;
            if (!pump.nextMcaOp(now, prop, val, write, blob, size)) continue;
            if (write && prop == PIANO_MIPPS_PROP_VERIFY_PROCESS) {
                if (val) ++starts;
                else ++stops;
            }
            if (write && prop >= PIANO_MIPPS_PROP_VDM_BASE && prop < PIANO_MIPPS_PROP_VDM_BASE + 8)
                cmd = prop - PIANO_MIPPS_PROP_VDM_BASE + 1;
            if (write && prop == PIANO_MIPPS_PROP_AUTH && size == 16)
                for (unsigned j = 0; j < 16; ++j) msg[j] = blob[j ^ 3];
            uint8_t reply[16]{};
            if (!write) {
                if (prop == PIANO_MIPPS_PROP_VERSION) val = 1;
                if (prop == PIANO_MIPPS_PROP_VBUS) val = mode == Gone ? 0 : 5000000;
                if (prop == PIANO_MIPPS_PROP_UVDM_STATE) val = mode == Timeout ? 0 : cmd;
                if (prop == PIANO_MIPPS_PROP_ADAPTER_ID) val = 0x1234;
                if (prop == PIANO_MIPPS_PROP_AUTH) {
                    uint8_t digest[32];
                    msg[18] = 0x12;
                    msg[19] = 0x34;
                    piano_mipps_hmac_sha256(keys.k[0].key, sizeof(keys.k[0].key), msg, sizeof(msg), digest);
                    for (unsigned j = 0; j < 16; ++j) reply[j] = digest[j ^ 3];
                }
            }
            const bool ok = mode != Refuse || write || prop != PIANO_MIPPS_PROP_VERSION;
            pump.onMcaOpDone(prop, val, write, ok, now, reply, !write && prop == PIANO_MIPPS_PROP_AUTH ? 16 : 4, false);
        }
        assert(!pump.mippsBusy() && starts == 1 && stops == 1);
        if (mode == Timeout) assert(strstr(pump.traceText(), "err=command not answered"));
        if (mode == Refuse) assert(strstr(pump.traceText(), "err=firmware transport failed"));
        assert(field("MiPpsVerified") == (mode == Success));
        assert(pump.takePdoRefresh() == (mode == Success) && !pump.takePdoRefresh());
        assert(!requests && !Bus::on());
    }
    void reconnect(unsigned delay) {
        source.connected = source.sink = 0;
        tick();
        drain();
        assert(!field("MiPpsVerified") && !pump.mippsBusy());
        now += delay;
        sm8750_contract_publish(&source, now);
    }
};

static void initialFixedMiPps() {
    auto ucsi9V = [](unsigned ma, bool probe) {
        InitialPd s;
        s.source.features = 16;
        s.source.stage_pdo[1] = (180u << 10) | (ma / 10u);
        sm8750_contract_publish(&s.source, s.now);
        assert(s.source.valid && s.source.object == 1 && s.source.pdo_origin == SM8750_CONTRACT_PDO_UCSI);
        s.tick();
        assert(s.pump.mippsBusy() == probe && !s.field("MiPpsVerified") && !s.requests);
    };
    ucsi9V(10, false);
    ucsi9V(90, false);
    ucsi9V(100, true);
    ucsi9V(5000, true);
    ucsi9V(5010, false);
    ucsi9V(10230, false);

    auto excluded = [](auto change) {
        InitialPd s;
        change(s.source);
        s.tick();
        assert(!s.pump.mippsBusy() && !s.field("MiPpsVerified") && !s.requests);
    };
    excluded([](auto &c) { c.pdos = 1; }); // stale 9 V slot beyond count
    excluded([](auto &c) { c.pdos = 8; });
    excluded([](auto &c) { c.source_pdo[1] = c.source_pdo[0]; });
    excluded([](auto &c) { c.source_pdo[1] = 180u << 10; });
    excluded([](auto &c) { c.source_pdo[1] |= 1u << 30; });
    excluded([](auto &c) { c.source_pdo[0] = 100u << 10; });
    excluded([](auto &c) { c.source_pdo[0] = c.source_pdo[1]; c.mv = 9000; });
    excluded([](auto &c) { c.object = 2; });
    excluded([](auto &c) { c.generation = 0; });
    excluded([](auto &c) { ++c.generation; c.valid = 0; c.unmapped = 1; });
    excluded([](auto &c) { c.pdo_origin = SM8750_CONTRACT_PDO_NONE; });
    excluded([](auto &c) { c.stage = Sm8750ContractVerify; });
    excluded([](auto &c) { c.notify_pending = 1; });
    excluded([](auto &c) { c.connector_event = 1; });
    excluded([](auto &c) { c.pd = 0; });
    {
        InitialPd s;
        s.pump.init(false);
        s.pump.setMippsKeys(s.keys);
        s.tick();
        assert(!s.pump.mippsBusy() && !strstr(s.pump.traceText(), "mipps-start"));
    }
    {
        InitialPd s;
        s.source.features = 16;
        sm8750_contract_publish(&s.source, s.now);
        s.now += SM8750_CONTRACT_FRESH_MS + 1;
        s.tick(0, false);
        assert(!s.pump.mippsBusy());
        s.probe(InitialPd::Success);
        s.source.features = 0;
        s.source.stage_pdos = 3;
        s.source.stage_pdo[2] = (12u << 28) | (110u << 17) | (36u << 8) | 82u;
        sm8750_contract_publish(&s.source, s.now);
        s.sample.type = PIANO_CHG_T_PPS;
        s.pauseReads = false;
        s.reach("cc");
        assert(s.requests && Bus::on() && s.field("MiPpsVerified"));
    }
    for (auto mode : {InitialPd::Refuse, InitialPd::Timeout}) {
        InitialPd s;
        s.probe(mode);
        McaPolicy policy{};
        UsbcPanState pan{};
        pan.subscribed = 1;
        McaDecision decision{};
        for (unsigned i = 0; i < 12; ++i) {
            s.tick(1000);
            assert(!s.pump.mippsBusy() && !s.pump.mayStart() && !s.pump.ownsVolt());
            decision = policy.evaluate(s.source, pan, s.sample, s.packs, s.now, 500, 0, false,
                                       nullptr, false, false, false, HvKind::None, false);
        }
        assert(decision.safe && decision.askHvKind == HvKind::FixedPd && decision.fixed9Object == 2);
        s.reconnect(500);
        s.probe(mode);
    }
    {
        InitialPd s;
        s.probe(InitialPd::Gone);
        s.reconnect(500);
        s.probe(InitialPd::Gone);
        s.reconnect(500);
        s.tick();
        assert(s.field("StartDetachSuppressed") == 1 && !s.pump.mippsBusy() && !s.pump.mayStart());
        s.reconnect(6000);
        s.probe(InitialPd::Success);
        s.reconnect(500);
        s.probe(InitialPd::Refuse);
    }
}

static void mippsGoneBackoffAndBootArg() {
    assert(mippsBootEnabled("piano-power-policy=1 piano-power-cp=1"));
    assert(mippsBootEnabled("piano-power-mipps=1"));
    assert(!mippsBootEnabled("piano-power-policy=1 piano-power-mipps=0"));

    // Simulate 2 rapid MiPPS E_GONE (vbus-low at P_VDM1) drops on Xiaomi 45W C2C (3600/11000/4100):
    // must record polls=1 & dur=, trigger StartDetachGuard backoff on the 2nd drop, block the 3rd
    // MiPPS attempt, yield immediately to McaPolicy (9V/3A), and clear after a >5s unplug.
    const uint32_t mi45[7][3] = {
        {3600, 11000, 4100},
        {5000, 5000, 3000},
        {9000, 9000, 3000},
    };
    const uint32_t cuktech[7][3] = {
        {5000, 11000, 5000},
        {5000, 5000, 3000},
        {9000, 9000, 3000},
    };
    Session s;
    PianoMippsKeys keys{};
    keys.count = 1;
    s.pump.setMippsKeys(keys);
    s.source.rdo = 0x3301f452u;
    s.sample.type = PIANO_CHG_T_PPS;
    s.sample.uv = 4980000;

    auto reportPair = [](const McaPump &p, const char *k) -> uint32_t {
        uint32_t val = 0;
        p.report([&](const char *key, uint32_t v) { if (!strcmp(key, k)) val = v; },
                 [](const char *, const char *) {});
        return val;
    };
    auto stepRows = [&](const uint32_t rows[7][3], uint64_t dt = 50) {
        s.now += dt;
        ++s.source.seq;
        s.source.updated_ms = s.now;
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                    McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
    };
    auto runMippsOp = [&](const uint32_t rows[7][3], bool dropVbus) -> bool {
        uint32_t prop = 0, val = 0; bool wr = false; uint8_t blob[16] = {}; uint8_t len = 0;
        if (!s.pump.nextMcaOp(s.now, prop, val, wr, blob, len)) return false;
        uint8_t reply[16] = {};
        if (!wr && prop == PIANO_MIPPS_PROP_VBUS) {
            const uint32_t uv = dropVbus ? 0u : 5000000u;
            memcpy(reply, &uv, 4);
            s.pump.onMcaOpDone(prop, uv, false, true, s.now, reply, 4, false);
        } else if (!wr && prop == PIANO_MIPPS_PROP_VERSION) {
            reply[0] = 1;
            s.pump.onMcaOpDone(prop, 1, false, true, s.now, reply, 4, false);
        } else {
            s.pump.onMcaOpDone(prop, val, wr, true, s.now, reply, 4, false);
        }
        (void)rows;
        return true;
    };
    auto detachAndRestore = [&](const uint32_t rows[7][3], uint64_t dt) {
        s.source.connected = s.source.sink = 0;
        stepRows(rows, dt);
        s.drain();
    };
    auto hitMippsVbusDrop = [&]() {
        s.source.connected = s.source.sink = 1;
        stepRows(mi45, 100);
        assert(s.pump.mippsBusy());
        for (int i = 0; i < 40 && s.pump.mippsBusy(); ++i) {
            s.now += 15;
            s.source.updated_ms = s.now;
            if (!runMippsOp(mi45, true)) s.now += 15;
        }
        assert(!s.pump.mippsBusy());
    };

    hitMippsVbusDrop();
    assert(reportPair(s.pump, "StartDetachFails") == 1u);
    assert(strstr(s.pump.traceText(), "mipps-start ki=0") != nullptr);
    assert(strstr(s.pump.traceText(), "ki=0 cmd=1 gcmd=1") != nullptr);
    assert(strstr(s.pump.traceText(), "polls=1 dur=") != nullptr);
    assert(strstr(s.pump.traceText(), "why=vbus-low uv=0") != nullptr);
    assert(strlen(s.pump.mippsTraceText()) > 0 && strlen(s.pump.mippsTraceText()) < 512);
    assert(strstr(s.pump.mippsTraceText(), "ack") != nullptr);
    assert(strstr(s.pump.mippsTraceText(), "vbus=0") != nullptr);

    // Short (<5s) VBUS drop / reconnect: 2nd MiPPS E_GONE triggers backoff.
    detachAndRestore(mi45, 1000);
    hitMippsVbusDrop();
    assert(reportPair(s.pump, "StartDetachFails") == 2u);
    assert(strstr(s.pump.traceText(), "mipps-gone-backoff") != nullptr);

    // 3rd short reconnect: both MiPPS and 2:1 pump must stay suppressed; McaPolicy is unblocked.
    detachAndRestore(mi45, 1000);
    s.source.connected = s.source.sink = 1;
    stepRows(mi45, 200);
    assert(!s.pump.mippsBusy() && !s.pump.mayStart() && reportPair(s.pump, "StartDetachSuppressed") == 1u);
    McaDecision d{"pps-ask"};
    d.safe = true;
    d.askHvKind = HvKind::Pps;
    d.ppsWord = encodePpsWord(9000u, 3000u);
    s.pump.deferBuckPps(d, 500u);
    assert(d.askHvKind == HvKind::Pps && d.ppsWord == encodePpsWord(9000u, 3000u));

    // Different charger fingerprint (Cuktech 10 mini 5000/11000/5000) is unaffected.
    detachAndRestore(cuktech, 500);
    s.source.connected = s.source.sink = 1;
    stepRows(cuktech, 500);
    assert(reportPair(s.pump, "StartDetachSuppressed") == 0u);

    // Genuine >5s unplug clears backoff completely.
    detachAndRestore(mi45, 500);
    s.source.connected = s.source.sink = 0;
    stepRows(mi45, 6000);
    s.source.connected = s.source.sink = 1;
    stepRows(mi45, 200);
    assert(reportPair(s.pump, "StartDetachFails") == 0u);
    assert(reportPair(s.pump, "StartDetachSuppressed") == 0u);
    assert(s.pump.mippsBusy());

    // piano-power-mipps=0 disables MiPPS even when keys are loaded.
    Session off;
    off.pump.init(true, true, false);
    off.pump.setMippsKeys(keys);
    assert(reportPair(off.pump, "MiPpsKeys") == 0u);
}

static void mippsSettleAndTrace() {
    PianoMippsKeys keys{};
    keys.count = 1;
    // Distinct sentinel bytes to verify McaMippsTrace never leaks seed/challenge/key material.
    for (unsigned i = 0; i < 16; ++i) keys.k[0].seed[i] = static_cast<uint8_t>(0xA0u + i);
    for (unsigned i = 0; i < 32; ++i) keys.k[0].key[i] = static_cast<uint8_t>(0xC0u + i);
    uint8_t chal[16] = {};
    for (unsigned i = 0; i < 16; ++i) chal[i] = static_cast<uint8_t>(0xB0u + i);

    // 1. Verify write-ACK settle delay: cmd 1/2/3/6/7 = 10 ms, cmd 4/5 = 500 ms (+ vdm_timeout_ms).
    auto runCmdUntil = [&](PianoMipps &m, uint64_t &t, bool dropOnCmd4) {
        static const uint32_t kVdmTimeout[] = {0, 500, 500, 1000, 1500, 2500, 500 /* flag=1 */, 1000};
        unsigned seenCmdMask = 0;
        for (int iter = 0; iter < 200; ++iter) {
            PianoMippsRequest req{};
            piano_mipps_next(&m, t, 1, 1, &req);
            if (m.state == PIANO_MIPPS_DONE) break;
            if (req.kind == PIANO_MIPPS_REQ_NONE) {
                t = req.wait_until_ms;
                continue;
            }
            const bool isVdmWrite = (req.kind == PIANO_MIPPS_REQ_WRITE &&
                                     req.prop >= PIANO_MIPPS_PROP_VDM_BASE &&
                                     req.prop < PIANO_MIPPS_PROP_VDM_BASE + 8u &&
                                     m.sub == 0 /* V_WRITE */);
            const uint32_t cmd = m.cmd;
            uint8_t reply[16] = {};
            uint32_t rlen = 4;
            if (req.kind == PIANO_MIPPS_REQ_READ) {
                if (req.prop == PIANO_MIPPS_PROP_VERSION) {
                    const uint32_t v = 1u;
                    memcpy(reply, &v, 4);
                } else if (req.prop == PIANO_MIPPS_PROP_VBUS) {
                    const uint32_t uv = (dropOnCmd4 && cmd == 4u) ? 3100000u : 5000000u;
                    memcpy(reply, &uv, 4);
                } else if (req.prop == PIANO_MIPPS_PROP_UVDM_STATE) {
                    memcpy(reply, &cmd, 4);
                } else if (req.prop == PIANO_MIPPS_PROP_ADAPTER_ID) {
                    const uint32_t id = 0x1234u;
                    memcpy(reply, &id, 4);
                } else if (req.prop == PIANO_MIPPS_PROP_AUTH) {
                    uint8_t msg[20], digest[32];
                    memcpy(msg, chal, 16);
                    msg[16] = 0; msg[17] = 0; msg[18] = 0x12; msg[19] = 0x34;
                    piano_mipps_hmac_sha256(keys.k[0].key, sizeof(keys.k[0].key), msg, sizeof(msg), digest);
                    memcpy(reply, digest, 16);
                    for (unsigned g = 0; g < 4; ++g) {
                        uint8_t tmp[4] = {reply[4 * g + 3], reply[4 * g + 2], reply[4 * g + 1], reply[4 * g]};
                        memcpy(reply + 4 * g, tmp, 4);
                    }
                    rlen = 16;
                }
            }
            piano_mipps_reply(&m, t, 0, reply, rlen);
            if (isVdmWrite && m.state == PIANO_MIPPS_RUNNING) {
                const uint32_t expectedSettle = (cmd == 4u || cmd == 5u) ? 500u : PIANO_MIPPS_POLL_MS;
                assert(m.wait_until_ms == t + expectedSettle);
                assert(m.deadline_ms == t + expectedSettle + kVdmTimeout[cmd]);
                seenCmdMask |= (1u << cmd);
            }
            t += 1;
        }
        return seenCmdMask;
    };

    {
        PianoMipps m{};
        uint64_t t = 1000;
        assert(piano_mipps_start(&m, &keys, 0, chal, t) == PIANO_MIPPS_OK);
        const unsigned seen = runCmdUntil(m, t, false);
        assert(m.state == PIANO_MIPPS_DONE && m.verified == 1u && m.error == PIANO_MIPPS_OK);
        for (unsigned cmd = 1; cmd <= 7; ++cmd) assert(seen & (1u << cmd));
    }

    // 2. cmd 4 hitting vbus-low preserves gone_cmd == 4 even after F_VDM7_FAIL sets last_cmd == 7.
    {
        PianoMipps m{};
        uint64_t t = 2000;
        assert(piano_mipps_start(&m, &keys, 0, chal, t) == PIANO_MIPPS_OK);
        (void)runCmdUntil(m, t, true);
        assert(m.state == PIANO_MIPPS_DONE && m.error == PIANO_MIPPS_E_GONE);
        assert(m.gone_reason == PIANO_MIPPS_GONE_VBUS_LOW);
        assert(m.gone_cmd == 4u);
        assert(m.last_cmd == 7u);
        assert(m.gone_vbus_uv == 3100000u);
    }

    // 3. McaMippsTrace records step/cmd/ack/vbus/st with zero key/seed/challenge leakage and <=512B bound.
    {
        const uint32_t mi45[7][3] = {
            {3600, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        Session s;
        s.pump.setMippsKeys(keys);
        s.source.rdo = 0x3301f452u;
        s.sample.type = PIANO_CHG_T_PPS;
        s.sample.uv = 4980000;
        s.source.connected = s.source.sink = 1;
        s.now += 100;
        ++s.source.seq;
        s.source.updated_ms = s.now;
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, mi45, s.now, 100, false, true, false, true, true,
                    McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
        assert(s.pump.mippsBusy());

        uint32_t lastCmdSeen = 0;
        for (int i = 0; i < 400 && s.pump.mippsBusy(); ++i) {
            uint32_t prop = 0, val = 0; bool wr = false; uint8_t blob[16] = {}; uint8_t len = 0;
            if (!s.pump.nextMcaOp(s.now, prop, val, wr, blob, len)) {
                s.now += 20;
                continue;
            }
            if (wr && prop >= PIANO_MIPPS_PROP_VDM_BASE && prop < PIANO_MIPPS_PROP_VDM_BASE + 8u)
                lastCmdSeen = prop - PIANO_MIPPS_PROP_VDM_BASE + 1u;
            uint8_t reply[16] = {};
            uint8_t rlen = 4;
            uint32_t rval = val;
            if (!wr && prop == PIANO_MIPPS_PROP_VERSION) {
                rval = 1u;
                memcpy(reply, &rval, 4);
            } else if (!wr && prop == PIANO_MIPPS_PROP_VBUS) {
                rval = (lastCmdSeen == 4u) ? 3500000u : 5000000u;
                memcpy(reply, &rval, 4);
            } else if (!wr && prop == PIANO_MIPPS_PROP_UVDM_STATE) {
                rval = lastCmdSeen;
                memcpy(reply, &rval, 4);
            }
            s.pump.onMcaOpDone(prop, rval, wr, true, s.now, reply, rlen, false);
            s.now += 15;
        }
        const char *mt = s.pump.mippsTraceText();
        assert(strlen(mt) > 0 && strlen(mt) < 512);
        assert(strstr(mt, "ack") != nullptr);
        assert(strstr(mt, "vbus=3500") != nullptr);
        assert(strstr(mt, "st=3") != nullptr);
        assert(strstr(mt, "a0a1a2") == nullptr);
        assert(strstr(mt, "b0b1b2") == nullptr);
        assert(strstr(mt, "c0c1c2") == nullptr);
        assert(strstr(s.pump.traceText(), "ki=0 cmd=7 gcmd=4") != nullptr);
    }

    // 4. Wave-5D: McaMippsTrace extracts replyWord from data[0..3] even when dataLen == 16 (McaControl.h:794).
    {
        const uint32_t mi45[7][3] = {
            {3600, 10000, 4100},
            {3600, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        Session s;
        s.pump.setMippsKeys(keys);
        s.source.rdo = 0x3301f452u;
        s.sample.type = PIANO_CHG_T_PPS;
        s.sample.uv = 4980000;
        s.source.connected = s.source.sink = 1;
        s.now += 100;
        ++s.source.seq;
        s.source.updated_ms = s.now;
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, mi45, s.now, 100, false, true, false, true, true,
                    McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
        assert(s.pump.mippsBusy());

        uint32_t lastCmdSeen = 0;
        bool seenVbus4980 = false, seenSt1 = false, seenIdAa87 = false;
        for (int i = 0; i < 400 && s.pump.mippsBusy(); ++i) {
            uint32_t prop = 0, val = 0; bool wr = false; uint8_t blob[16] = {}; uint8_t len = 0;
            if (!s.pump.nextMcaOp(s.now, prop, val, wr, blob, len)) {
                s.now += 20;
                continue;
            }
            if (wr && prop >= PIANO_MIPPS_PROP_VDM_BASE && prop < PIANO_MIPPS_PROP_VDM_BASE + 8u)
                lastCmdSeen = prop - PIANO_MIPPS_PROP_VDM_BASE + 1u;
            uint8_t reply[16] = {};
            if (!wr && prop == PIANO_MIPPS_PROP_VERSION) {
                const uint32_t v = 1u;
                memcpy(reply, &v, 4);
            } else if (!wr && prop == PIANO_MIPPS_PROP_VBUS) {
                const uint32_t uv = 4980000u;
                memcpy(reply, &uv, 4);
            } else if (!wr && prop == PIANO_MIPPS_PROP_UVDM_STATE) {
                memcpy(reply, &lastCmdSeen, 4);
            } else if (!wr && prop == PIANO_MIPPS_PROP_ADAPTER_ID) {
                const uint32_t id = 0x0000aa87u;
                memcpy(reply, &id, 4);
            } else if (!wr && prop == PIANO_MIPPS_PROP_AUTH) {
                for (unsigned j = 0; j < 16; ++j) reply[j] = static_cast<uint8_t>(0xD0u + j);
            }
            // Deliberately pass val=0 and dataLen=16 to match McaControl.h:793-795.
            s.pump.onMcaOpDone(prop, wr ? val : 0u, wr, true, s.now, reply, wr ? 0u : 16u, false);
            const char *cur = s.pump.mippsTraceText();
            if (strstr(cur, "vbus=4980")) seenVbus4980 = true;
            if (strstr(cur, "st=1")) seenSt1 = true;
            if (strstr(cur, "id=aa87")) seenIdAa87 = true;
            s.now += 15;
        }
        const char *mt = s.pump.mippsTraceText();
        assert(seenVbus4980 && seenSt1 && seenIdAa87);
        assert(strlen(mt) > 0 && strlen(mt) < 512);
        assert(strstr(mt, "id=aa87") != nullptr);
        assert(strstr(mt, "d0d1d2") == nullptr);
        assert(strstr(mt, "vbus=0;") == nullptr);
        assert(strstr(mt, "id=0;") == nullptr);
    }

    // 5. Wave-5D: bestApdo() prefers higher maxMv (3600/11000/4100 over 3600/10000/4100) on equal current,
    //    and pdVerified_ does NOT clear StartDetachGuard so 2 rapid enabling->detach drops trigger 5m backoff.
    {
        auto reportPair = [](const McaPump &p, const char *k) -> uint32_t {
            uint32_t val = 0;
            p.report([&](const char *key, uint32_t v) { if (!strcmp(key, k)) val = v; },
                     [](const char *, const char *) {});
            return val;
        };
        const uint32_t preAuth[7][3] = {
            {3600, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        const uint32_t postAuth[7][3] = {
            {3600, 10000, 4100},
            {3600, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
        };
        Session s;
        s.pump.setMippsKeys(keys);
        s.source.rdo = 0x3301f452u;
        s.sample.type = PIANO_CHG_T_PPS;
        s.sample.uv = 4980000;
        auto swapGroups = [](uint8_t out[16], const uint8_t in[16]) {
            for (unsigned g = 0; g < 4; ++g)
                for (unsigned b = 0; b < 4; ++b) out[4 * g + b] = in[4 * g + 3 - b];
        };
        auto stepRows = [&](const uint32_t rows[7][3], uint64_t dt = 50) {
            s.now += dt;
            ++s.source.seq;
            s.source.updated_ms = s.now;
            s.pump.observeLink(s.now, s.service, s.source, &s.sample);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
        };
        auto runVerifiedMippsAuth = [&](const uint32_t rows[7][3]) {
            s.source.connected = s.source.sink = 1;
            stepRows(rows, 100);
            assert(s.pump.mippsBusy());
            uint32_t lastCmd = 0;
            uint8_t chal[16] = {};
            for (int i = 0; i < 400 && s.pump.mippsBusy(); ++i) {
                uint32_t prop = 0, val = 0; bool wr = false; uint8_t blob[16] = {}; uint8_t len = 0;
                if (!s.pump.nextMcaOp(s.now, prop, val, wr, blob, len)) { s.now += 20; continue; }
                if (wr && prop >= PIANO_MIPPS_PROP_VDM_BASE && prop < PIANO_MIPPS_PROP_VDM_BASE + 8u) {
                    lastCmd = prop - PIANO_MIPPS_PROP_VDM_BASE + 1u;
                    if (lastCmd == 5u && len == 16) swapGroups(chal, blob);
                }
                uint8_t reply[16] = {};
                if (!wr && prop == PIANO_MIPPS_PROP_VERSION) { const uint32_t v = 1u; memcpy(reply, &v, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_VBUS) { const uint32_t uv = 4980000u; memcpy(reply, &uv, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_UVDM_STATE) { memcpy(reply, &lastCmd, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_ADAPTER_ID) { const uint32_t id = 0x1234u; memcpy(reply, &id, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_AUTH) {
                    uint8_t msg[20], digest[32];
                    memcpy(msg, chal, 16);
                    msg[16] = 0; msg[17] = 0; msg[18] = 0x12; msg[19] = 0x34;
                    piano_mipps_hmac_sha256(keys.k[0].key, sizeof(keys.k[0].key), msg, sizeof(msg), digest);
                    swapGroups(reply, digest);
                }
                s.pump.onMcaOpDone(prop, wr ? val : 0u, wr, true, s.now, reply, wr ? 0u : 16u, false);
                s.now += 15;
            }
            assert(!s.pump.mippsBusy() && reportPair(s.pump, "MiPpsVerified") == 1u);
        };
        auto hitVerifiedEnablingDetach = [&](const uint32_t rows[7][3]) {
            for (int i = 0; i < 12 && !s.in("enabling"); ++i) {
                stepRows(rows, 100);
                s.drain();
            }
            assert(s.in("enabling") || s.in("set-start"));
            s.source.connected = s.source.sink = 0;
            stepRows(rows, 200);
            for (int i = 0; i < 6 && !s.in("idle"); ++i) stepRows(rows, PIANO_CP_GUARD_MS);
            assert(s.in("idle"));
            s.drain();
        };
        // Crash #1 after real MiPPS verification: must select 11000 mV and record StartDetachFails == 1.
        runVerifiedMippsAuth(preAuth);
        stepRows(postAuth, PIANO_CPS_MCA_WAKE_SETTLE_MS);
        assert(reportPair(s.pump, "ApdoMaxMv") == 11000u && reportPair(s.pump, "ApdoMa") == 4100u);
        hitVerifiedEnablingDetach(postAuth);
        assert(reportPair(s.pump, "StartDetachFails") == 1u);
        // Short (<5s) reboot -> MiPPS verifies AGAIN: pdVerified_ must NOT clear StartDetachFails!
        s.now += 1000;
        runVerifiedMippsAuth(preAuth);
        assert(reportPair(s.pump, "StartDetachFails") == 1u);
        // Crash #2 triggers 5m backoff and suppresses the 3rd attempt (even if maxMv drops to 10000).
        stepRows(postAuth, PIANO_CPS_MCA_WAKE_SETTLE_MS);
        hitVerifiedEnablingDetach(postAuth);
        assert(reportPair(s.pump, "StartDetachFails") == 2u);
        assert(strstr(s.pump.traceText(), "set-start-detach-backoff") != nullptr);
        const uint32_t only10[7][3] = {{3600, 10000, 4100}, {5000, 5000, 3000}};
        s.source.connected = s.source.sink = 1;
        stepRows(only10, 1000);
        assert(s.in("idle") && !s.pump.mippsBusy() && reportPair(s.pump, "StartDetachSuppressed") == 1u);
        McaDecision d{"pps-ask"};
        d.safe = true;
        d.askHvKind = HvKind::Pps;
        d.ppsWord = encodePpsWord(9000u, 3000u);
        s.pump.deferBuckPps(d, 500u);
        assert(d.askHvKind == HvKind::Pps && d.ppsWord != 0);
    }

    // 6. Wave-5G: non-fault CONTRACT retry cooldown holds deferBuckPps/retryHold so McaPolicy cannot steal 9 V;
    //    hw-fault-latched immediately releases McaPolicy.
    {
        Session s;
        s.reach("cc");
        // Drop APDO offer while staying connected -> clean non-fault ex=contract -> 5 s retry cooldown.
        s.source.rdo = 0;
        s.tick();
        assert(s.in("stopping") && !strcmp(s.pump.exitName(), "contract"));
        assert(strstr(s.pump.traceText(), "l=") != nullptr && strstr(s.pump.traceText(), "bm=") != nullptr);
        s.tick(PIANO_CP_GUARD_MS);
        if (!s.in("idle")) s.tick();
        const auto stopped = s.now;
        assert(s.in("idle"));
        // Restore live APDO offer while still inside the 5 s non-fault retry window.
        s.source.rdo = 0x6303843cu;
        s.tick(500);
        assert(s.in("idle") && s.pump.retryHold());
        McaDecision d{"pps-ask"};
        d.safe = true;
        d.askHvKind = HvKind::Pps;
        d.ppsWord = encodePpsWord(9000u, 3000u);
        s.pump.deferBuckPps(d, 500u);
        assert(!d.askHv() && d.ppsWord == 0);
        while (s.now + 250 < stopped + 5000) s.tick();
        s.tick(unsigned(stopped + 4999 - s.now));
        assert(s.in("idle") && s.pump.retryHold());
        s.tick(1);
        assert(!s.pump.retryHold() && !s.in("idle"));
    }
    {
        // On hw-fault-latched, retryHold() is false and deferBuckPps() releases McaPolicy 9 V immediately.
        Session s;
        s.reach("cc");
        Bus::reg[PIANO_CP_REG_STAT_FIRST] = 0x80; // BAT_OVP latched -> PIANO_CP_FAULT_HW
        s.tick();
        Bus::reg[PIANO_CP_REG_STAT_FIRST] = 0;
        assert(s.pump.hwFaultLatched() && !s.pump.retryHold());
        McaDecision d{"pps-ask"};
        d.safe = true;
        d.askHvKind = HvKind::Pps;
        d.ppsWord = encodePpsWord(9000u, 3000u);
        s.pump.deferBuckPps(d, 500u);
        assert(d.askHvKind == HvKind::Pps && d.ppsWord != 0);
    }
}

static void hotUnplugSingleFlag() {
    auto writeStat = [](const uint8_t st[10]) {
        memcpy(&Bus::reg[PIANO_CP_REG_STAT_FIRST], st, 10);
    };
    auto clearStat = []() {
        memset(&Bus::reg[PIANO_CP_REG_STAT_FIRST], 0, 10);
    };

    // Online BUSOCP + VBUS_ERRORHI and each individual flag. Preserve the
    // preceding switching poll, never the stopped converter's 5 mA ADC.
    for (unsigned flags : {3u, 1u, 2u, 6u}) {
        Session s;
        s.reach("cc");
        s.tick();
        s.tick();
        char before[320]{};
        uint64_t faultMs = 0;
        auto check = [&]() {
            bool seen = false, stat = false, flag = false;
            uint64_t ms = ~0ull, ma = ~0ull, faults = ~0ull;
            uint64_t latched = ~0ull;
            s.pump.report([&](const char *key, uint64_t value) {
                if (!strcmp(key, "FaultMs")) ms = value;
                if (!strcmp(key, "HwFaultLatched")) latched = value;
                if (!strcmp(key, "FaultIbusMa")) ma = value;
                if (!strcmp(key, "Faults")) faults = value;
            }, [&](const char *key, const char *value) {
                if (!strcmp(key, "LastHealthySwitching")) {
                    seen = true;
                    if (!*before) snprintf(before, sizeof(before), "%s", value);
                    else assert(!strcmp(before, value));
                }
                if (!strcmp(key, "FaultStat")) stat = !strcmp(value, flags == 6 ? "00003e2010" : "00003e2000");
                if (!strcmp(key, "FaultFlag"))
                    flag = !strcmp(value, flags == 3 ? "0080000010" : flags == 1 ? "0080000000" : "0000000010");
            });
            assert(latched == unsigned(s.latch));
            assert(ms == faultMs && ma == (faultMs ? 5u : 0u));
            if (s.latch) assert(faults == PIANO_CP_FAULT_HW);
            assert(seen && (Bus::on() || (stat && flag)));
        };
        check();
        char prefix[64];
        snprintf(prefix, sizeof(prefix), "ms=%llu ibatTargetMa=", (unsigned long long)s.now);
        assert(!strncmp(before, prefix, strlen(prefix)));
        assert(strstr(before, "ibatTargetMa=9600 ibusTargetMa=4800 reqMv=8200 reqMa=4000 ocpMa=6750"));
        assert(strstr(before, "buckIclMa=0 buckFccMa=500 buckIbusMa=-1 vbusMv=8197") && strstr(before, "ibusMa=1000 voutMv=3900 vbatMv=3900"));
        assert(strstr(before, "gaugeMv=3900/3900 gaugeMa=600/600"));
        uint8_t fault[10] = {0, 0, 0x3e, 0x20};
        if (flags & 1) fault[6] = 0x80;
        if (flags & 2) fault[9] = 0x10;
        if (flags == 6) fault[4] = 0x10;
        writeStat(fault);
        Bus::adc(PIANO_CP_ADC_IBUS, 2);
        Bus::adc(PIANO_CP_ADC_VBUS, flags == 6 ? 2765 : 2609);
        Bus::adc(PIANO_CP_ADC_VOUT, 3368);
        Bus::adc(PIANO_CP_ADC_VBAT, 3362);
        s.packs.pack[0].voltageMv = 4242;
        s.packs.pack[0].currentMa = 5125;
        s.packs.pack[1].currentMa = 5169;
        s.tick();
        faultMs = s.now;
        assert(s.latch && !Bus::on() && !s.pump.retryHold());
        check();
        clearStat();
        s.tick(PIANO_CP_GUARD_MS);
        assert(s.returns == 1 && s.latch && strstr(s.pump.traceText(), "handback-5v-ok"));
        check();
        assert(!s.pump.ownsVolt() && s.icl == 100 && s.fcc == 500);
        s.source.connected = s.source.sink = 0;
        s.sample.uv = s.sample.ua = 0;
        s.tick();
        s.tick(3000);
        assert(!s.latch);
        check();
    }

    // 1. Cuktech 47 W hot unplug (st=0000222000, fl=0000000008, VBUS=165 mV):
    //    VBUS_ERRORLO alone must be ignored as hw-detach-ignored so replug starts a 2nd session.
    {
        Session s;
        s.reach("cc");
        const uint8_t cuktechUnplug[10] = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08};
        writeStat(cuktechUnplug);
        Bus::reg[PIANO_CP_REG_CTRL2] &= ~PIANO_CP_CHG_EN;
        Bus::adc(PIANO_CP_ADC_VBUS, 44); // 44 * 3.75 mV = 165 mV
        s.tick();
        assert(strstr(s.pump.traceText(), "hw-detach-ignored bus=165 st=0000222000 fl=0000000008") != nullptr);
        assert(!s.pump.hwFaultLatched() && !s.latch);
        clearStat();
        // Finish detach, then replug Xiaomi 45 W C2C and confirm a 2nd 2:1 session starts cleanly.
        s.source.connected = 0;
        s.source.rdo = 0;
        s.sample.uv = 0;
        s.sample.ua = 0;
        s.tick(PIANO_CP_GUARD_MS);
        s.tick(500);
        assert(s.in("idle") && !s.pump.hwFaultLatched());
        s.source.connected = 1;
        s.source.rdo = 0x6303843cu;
        s.sample.uv = 5000000;
        s.sample.ua = 491000;
        s.sample.type = PIANO_CHG_T_PPS;
        Bus::adc(PIANO_CP_ADC_VBUS, 2240);
        s.reach("cc");
        assert(Bus::on() && !s.pump.hwFaultLatched());
    }

    // 2. Online VBUS_PRESENT=1 (st=00003e2000, fl=0020000008, VBUS=7961 mV) MUST latch.
    {
        Session s;
        s.reach("cc");
        const uint8_t onlineFault[10] = {0x00, 0x00, 0x3e, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x08};
        writeStat(onlineFault);
        Bus::reg[PIANO_CP_REG_CTRL2] &= ~PIANO_CP_CHG_EN;
        Bus::adc(PIANO_CP_ADC_VBUS, 2123); // 2123 * 3.75 mV = 7961 mV
        s.tick();
        clearStat();
        assert(s.pump.hwFaultLatched() && s.latch);
        assert(strstr(s.pump.traceText(), "hw-fault-latched") != nullptr);
    }

    // 3. Single VBUS_ERRORLO paired with any extra protection bit (even at VBUS=165 mV) MUST latch.
    for (unsigned extra = 0; extra < 2; ++extra) {
        Session s;
        s.reach("cc");
        uint8_t fault[10] = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08};
        if (extra == 0) fault[6] |= 0x80; // BUS_OCP flag
        else fault[0] |= 0x80;            // BAT_OVP stat
        writeStat(fault);
        Bus::reg[PIANO_CP_REG_CTRL2] &= ~PIANO_CP_CHG_EN;
        Bus::adc(PIANO_CP_ADC_VBUS, 44);
        s.tick();
        clearStat();
        assert(s.pump.hwFaultLatched() && s.latch);
    }

    // 4. Empty protection flags (fl=0000000000) even with offline st=0000222000 & VBUS=165 mV MUST latch.
    {
        Session s;
        s.reach("cc");
        const uint8_t emptyFlags[10] = {0x00, 0x00, 0x22, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        writeStat(emptyFlags);
        Bus::reg[PIANO_CP_REG_CTRL2] &= ~PIANO_CP_CHG_EN;
        Bus::adc(PIANO_CP_ADC_VBUS, 44);
        s.tick();
        clearStat();
        assert(s.pump.hwFaultLatched() && s.latch);
    }
}

static void sleepHandoverRestoresWdAndSkips100mA() {
    struct SleepSession : Session {
        bool pRunning = true;
        uint32_t iclWrites[16] = {};
        unsigned nIclWrites = 0;
        unsigned handbacks5v = 0;
        void drainTracked() {
            for (int i = 0; i < 12; ++i) {
                uint32_t prop, value;
                bool write;
                uint8_t blob[16]{}, size = 0;
                if (!pump.nextMcaOp(now, prop, value, write, blob, size)) return;
                if (write && prop == kPropIcl) {
                    if (nIclWrites < 16) iclWrites[nIclWrites++] = value;
                    icl = value;
                }
                if (write && prop == kPropFcc) fcc = value;
                if (write && prop == kPropPps) {
                    ++requests;
                    sample.uv = (value >> 16) * 20000;
                    Bus::adc(PIANO_CP_ADC_VBUS, sample.uv / 3750);
                }
                if (write && prop == kPropPdFixed) {
                    assert(value == 5000 && !Bus::on());
                    sample.uv = 5000000;
                    ++returns;
                    ++handbacks5v;
                }
                if (!write && prop == kPropVbus) value = sample.uv;
                pump.onMcaOpDone(prop, value, write, true, now);
            }
            assert(false);
        }
        void stepSleep(unsigned ms = 250) {
            now += ms;
            ++source.seq;
            source.updated_ms = now;
            const uint32_t rows[7][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}};
            pump.observeLink(now, service, source, &sample);
            pump.measure(now, service, source, &sample, now);
            pump.step(now, service, source, &sample, packs, rows, now, 100, false, true, !pRunning, true, true,
                      McaPumpStamp{1, 1, 0, 1, true}, [this]() { return pump.guardStop(); });
            drainTracked();
        }
    };

    SleepSession s;
    s.reach("cc");
    assert(Bus::on() && s.pump.wdOwned());
    assert((Bus::reg[PIANO_CP_REG_CTRL3] & PIANO_CP_WD_MASK) == PIANO_CP_WD_ACTIVE);

    // Enter sleep handover while 2:1 pump is switching.
    s.nIclWrites = 0;
    s.handbacks5v = 0;
    s.pRunning = false;
    s.pump.setSleepHandover(true);
    for (unsigned i = 0; i < 8 && !s.pump.sleepReady(); ++i) s.stepSleep(250);
    assert(s.pump.sleepReady());
    assert(!strcmp(s.pump.exitName(), "sleep"));
    assert(!Bus::on());
    assert(!s.pump.wdOwned());
    assert((Bus::reg[PIANO_CP_REG_CTRL3] & PIANO_CP_WD_MASK) == 0);
    assert(s.handbacks5v == 1);
    assert(!s.pump.hwFaultLatched());
    for (unsigned i = 0; i < s.nIclWrites; ++i) assert(s.iclWrites[i] != 100u);

    // McaControl hands off straight to autonomous 5 V / 3 A Buck charging (never 0 mA / 100 mA).
    McaControl ctl;
    McaInput in;
    ctl.syncAfterPump(s.pump.setIclMa(), s.pump.setFccMa());
    ctl.beginSleepHandover({true, false, 3000u, 3000u, "sleep-pd-5v"}, s.now, true);
    uint32_t sentProp = 0, sentVal = 0;
    auto sendOp = [&](const uint8_t *p, unsigned) {
        sentProp = pbat_le32(p + 12);
        sentVal = pbat_le32(p + 20);
        return 0;
    };
    auto replyOp = [&](uint32_t prop, uint32_t val) {
        uint8_t r[280] = {};
        pbat_put32(r, PBM_OWNER); pbat_put32(r + 4, PBM_TYPE_REQUEST);
        pbat_put32(r + 8, 2); pbat_put32(r + 12, prop);
        pbat_put32(r + 20, ctl.request()); pbat_put32(r + 24, val);
        assert(ctl.receive(r, sizeof(r), s.now, true));
    };
    ctl.send(in, s.now, sendOp);
    assert(sentProp == kPropFcc && sentVal == 3000u);
    replyOp(kPropFcc, 3000u);
    ctl.send(in, s.now, sendOp);
    assert(sentProp == kPropIcl && sentVal == 3000u);
    replyOp(kPropIcl, 3000u);
    assert(ctl.sleepHandedOver() && !ctl.dirty());
    assert(ctl.expected() == 3000u && ctl.fccCurrent() == 3000u);

    // Wake up: clear handover state, wait WAKE_SETTLE_MS, verify 2nd 2:1 pump session enters cc cleanly.
    s.pRunning = true;
    s.pump.setSleepHandover(false);
    s.pump.noteResume(s.now);
    ctl.noteWake(false);
    s.pump.syncBuckFromControl(ctl.expected(), ctl.fccCurrent());
    for (unsigned i = 0; i < 60 && !s.in("cc"); ++i) s.stepSleep(250);
    assert(s.in("cc") && Bus::on() && !s.pump.hwFaultLatched());
}

static void wave5jAuditFixes() {
    // 1. P0-2: CHLS 80% / manualBypass (healthHold=true) stops an active 2:1 CC session
    //    cleanly with ex=health, hands back 5 V, does not latch, and does not hold retryHold().
    {
        struct HoldSession : Session {
            bool hold = false;
            void stepHold(unsigned ms = 250) {
                now += ms;
                ++source.seq;
                source.updated_ms = now;
                const uint32_t rows[7][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}};
                pump.observeLink(now, service, source, &sample);
                pump.measure(now, service, source, &sample, now);
                pump.step(now, service, source, &sample, packs, rows, now, 80, false, true, false, true, true,
                          McaPumpStamp{1, 1, 0, 1, true}, [this]() { return pump.guardStop(); }, nullptr, hold);
                drain();
            }
        };
        HoldSession s;
        s.reach("cc");
        assert(Bus::on());
        s.hold = true;
        for (unsigned i = 0; i < 8 && !s.in("idle"); ++i) s.stepHold(250);
        assert(s.in("idle") && !Bus::on());
        assert(!strcmp(s.pump.exitName(), "health"));
        assert(!s.pump.hwFaultLatched() && !s.latch);
        assert(s.returns == 1 && !s.pump.retryHold());
        // Does not restart while healthHold remains true.
        for (unsigned i = 0; i < 30; ++i) s.stepHold(250);
        assert(s.in("idle") && !Bus::on());
    }

    // 2. P0-3: Grouped unmapped offer stays alive past 5 s up to SM8750_CONTRACT_FRESH_MS (15 s).
    {
        Session s;
        s.reach("cc");
        const uint64_t t0 = s.now;
        const uint32_t rows[7][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}};
        // Advance 6 s using the same grouped sourceAt (t0): previously died at 5 s with ex=contract.
        for (unsigned i = 0; i < 12; ++i) {
            s.now += 500;
            s.source.updated_ms = s.now;
            s.pump.observeLink(s.now, s.service, s.source, &s.sample);
            s.pump.measure(s.now, s.service, s.source, &s.sample, s.now);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, t0, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
            s.drain();
        }
        assert(s.now - t0 >= 6000u && s.in("cc") && Bus::on());
        // Step forward in 500 ms ticks so the SC8541 watchdog stays kicked:
        // stays in cc through SM8750_CONTRACT_FRESH_MS (15 s), then exits with ex=contract past 15 s.
        while (s.now + 500 <= t0 + SM8750_CONTRACT_FRESH_MS) {
            s.now += 500;
            s.source.updated_ms = s.now;
            s.pump.observeLink(s.now, s.service, s.source, &s.sample);
            s.pump.measure(s.now, s.service, s.source, &s.sample, s.now);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, t0, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
            s.drain();
        }
        assert(s.in("cc") && Bus::on());
        s.now = t0 + SM8750_CONTRACT_FRESH_MS + 1;
        s.source.updated_ms = s.now;
        s.pump.observeLink(s.now, s.service, s.source, &s.sample);
        s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, t0, 100, false, true, false, true, true,
                    McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
        s.drain();
        assert(!strcmp(s.pump.exitName(), "contract"));
    }

    // 3. P0-4: retryHold() is capped after 2 consecutive CONTRACT exits (never holds 9 V forever).
    {
        Session s;
        const uint32_t rows[7][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}};
        auto causeContractExit = [&]() {
            s.now += 5000;
            s.source.updated_ms = s.now;
            ++s.source.seq;
            s.source.rdo = 0x6303843cu;
            s.source.pd = 1; s.source.connected = 1; s.source.sink = 1; s.source.unmapped = 1;
            s.source.last_error = SM8750_CONTRACT_RDO;
            s.sample.uv = 5000000; s.sample.ua = 500000; s.sample.type = PIANO_CHG_T_PPS;
            for (unsigned i = 0; i < 20 && !s.in("buck-hold"); ++i) {
                s.now += 250; s.source.updated_ms = s.now;
                s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                            McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
                s.drain();
            }
            assert(s.in("buck-hold"));
            // Force exit with CONTRACT before EV_OPENED/CC by clearing unmapped offer.
            s.source.unmapped = 0;
            s.source.rdo = 0;
            s.sample.type = PIANO_CHG_T_PD;
            s.now += 250; s.source.updated_ms = s.now;
            s.pump.observeLink(s.now, s.service, s.source, &s.sample);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
            s.drain();
            for (unsigned i = 0; i < 6 && !s.in("idle"); ++i) {
                s.now += 250; s.source.updated_ms = s.now;
                s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                            McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
                s.drain();
            }
            // Restore live APDO so retryHold() can evaluate retry cooldown.
            s.source.unmapped = 1; s.source.rdo = 0x6303843cu;
            s.sample.type = PIANO_CHG_T_PPS;
            s.now += 100; s.source.updated_ms = s.now;
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&]() { return s.pump.guardStop(); });
        };
        causeContractExit();
        assert(!strcmp(s.pump.exitName(), "contract") && s.pump.retryHold()); // 1st retry: held
        causeContractExit();
        assert(!strcmp(s.pump.exitName(), "contract") && s.pump.retryHold()); // 2nd retry: held
        causeContractExit();
        assert(!strcmp(s.pump.exitName(), "contract") && !s.pump.retryHold()); // 3rd: released to McaPolicy!
    }

    // 4. P1-1: ChargeMipps F_CLEAR stops retrying after PIANO_MIPPS_CLEAR_MAX_TRIES (5) failures.
    {
        PianoMippsKeys keys{};
        keys.count = 1;
        memset(keys.k[0].seed, 0x11, 16);
        memset(keys.k[0].key, 0x22, 32);
        uint8_t chal[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
        PianoMipps m{};
        uint64_t t = 1000;
        assert(piano_mipps_start(&m, &keys, 0, chal, t) == PIANO_MIPPS_OK);
        PianoMippsRequest req{};
        // Fail P_VERIFY1 immediately so engine enters cleanup -> F_CLEAR.
        piano_mipps_next(&m, t, 1, 1, &req);
        assert(req.kind == PIANO_MIPPS_REQ_WRITE && req.prop == PIANO_MIPPS_PROP_VERIFY_PROCESS);
        piano_mipps_reply(&m, t, -1, nullptr, 0);
        unsigned clearAttempts = 0;
        for (unsigned i = 0; i < 10 && piano_mipps_cleanup_pending(&m); ++i) {
            piano_mipps_next(&m, t, 1, 1, &req);
            if (req.kind == PIANO_MIPPS_REQ_WRITE && req.prop == PIANO_MIPPS_PROP_VERIFY_PROCESS) {
                ++clearAttempts;
                piano_mipps_reply(&m, t, -1, nullptr, 0);
                t += 1000;
            } else {
                t = req.wait_until_ms;
            }
        }
        assert(!piano_mipps_cleanup_pending(&m));
        assert(m.state == PIANO_MIPPS_DONE && !m.cleared && clearAttempts == PIANO_MIPPS_CLEAR_MAX_TRIES);
    }

    // 5. P1-2: lo=5000 / hi=20000 / ma=6000 Xiaomi APDO is blocked unauthenticated (MiPpsKeys=0),
    //    Cuktech 5000/11000/5000 and std 5000/20000/5000 stay admitted, and authenticated 5-20V/6A
    //    is admitted while clamped <= 11000 mV.
    {
        Session s;
        s.source.valid = 0; s.source.unmapped = 1; s.source.last_error = SM8750_CONTRACT_RDO;
        s.source.rdo = 0x6303843cu;
        uint32_t lo = 0, hi = 0, ma = 0;
        const uint32_t mi90w[7][3] = {{5000, 20000, 6000}, {5000, 5000, 3000}};
        const uint32_t cuktech[7][3] = {{5000, 11000, 5000}, {5000, 5000, 3000}};
        const uint32_t std100w[7][3] = {{5000, 20000, 5000}, {5000, 5000, 3000}};
        assert(!McaPump::bestApdoForTest(s.source, mi90w, lo, hi, ma, false));
        assert(McaPump::bestApdoForTest(s.source, mi90w, lo, hi, ma, true) && lo == 5000 && hi == 20000 && ma == 6000);
        assert(McaPump::bestApdoForTest(s.source, cuktech, lo, hi, ma, false) && hi == 11000 && ma == 5000);
        assert(McaPump::bestApdoForTest(s.source, std100w, lo, hi, ma, false) && hi == 20000 && ma == 5000);
        // Firmware-PDO symmetry check (5-20V / 6A).
        Sm8750ChargeContract fw{};
        fw.valid = 1; fw.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE; fw.pdos = 2;
        fw.source_pdo[0] = ((5000u / 50u) << 10) | (3000u / 10u);
        fw.source_pdo[1] = (12u << 28) | ((20000u / 100u) << 17) | ((5000u / 100u) << 8) | (6000u / 50u);
        assert(!McaPump::bestApdoForTest(fw, nullptr, lo, hi, ma, false));
        assert(McaPump::bestApdoForTest(fw, nullptr, lo, hi, ma, true) && hi == 20000 && ma == 6000);
    }

    // 6. P1-3: StartDetachGuard distinguishes different maxMv values.
    {
        assert(McaPump::detachGuardDistinctTest());
    }
}

static void mippsZeroReportedId(bool match) {
    // Xiaomi 45 W C2C. Only VDM settling advances the simulated worker clock.
    const uint32_t rows[7][3] = {{3600, 11000, 4100}, {5000, 5000, 3000}, {9000, 9000, 3000}};
    Session s;
    PianoMippsKeys keys{};
    keys.count = 1;
    memset(keys.k[0].key, 0x44, sizeof keys.k[0].key);
    s.pump.setMippsKeys(keys);
    s.source.rdo = 0x3301f452u;
    s.source.updated_ms = s.now;
    ++s.source.seq;
    s.pump.observeLink(s.now, s.service, s.source, &s.sample);
    s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, rows, s.now, 100, false, true, false, true, true,
                McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
    assert(s.pump.mippsBusy());

    uint8_t blob[16]{}, len = 0, msg[20]{};
    uint32_t prop = 0, val = 0;
    bool wr = false;
    auto next = [&]() { return s.pump.nextMcaOp(s.now, prop, val, wr, blob, len); };
    auto op = [&](uint32_t expected, bool write, uint32_t word) {
        assert(next() && prop == expected && wr == write);
        uint8_t reply[16]{};
        if (wr && prop == PIANO_MIPPS_PROP_AUTH) {
            assert(len == 16);
            for (unsigned i = 0; i < 16; ++i) msg[i] = blob[i ^ 3];
        } else if (wr) {
            assert((len == 0 && val == word) || (prop == PIANO_MIPPS_PROP_VDM_BASE + 3 && len == 16));
        } else if (prop == PIANO_MIPPS_PROP_AUTH) {
            uint8_t digest[32];
            msg[18] = 0xaa;
            msg[19] = 0x87;
            piano_mipps_hmac_sha256(keys.k[0].key, sizeof keys.k[0].key, msg, sizeof msg, digest);
            for (unsigned i = 0; i < 16; ++i) reply[i] = digest[i ^ 3];
            if (!match) reply[15] ^= 1;
        } else pbat_put32(reply, word);
        s.pump.onMcaOpDone(prop, wr ? val : 0, wr, true, s.now, reply, wr ? 0 : 16);
    };
    auto vdm = [&](uint32_t cmd, uint32_t flag) {
        op(PIANO_MIPPS_PROP_VDM_BASE + cmd - 1, true, flag);
        assert(!next());
        s.now += (cmd == 4 || cmd == 5) ? 500 : PIANO_MIPPS_POLL_MS;
        op(PIANO_MIPPS_PROP_VBUS, false, 4980000);
        op(PIANO_MIPPS_PROP_UVDM_STATE, false, cmd);
    };
    op(PIANO_MIPPS_PROP_VERIFY_PROCESS, true, 1);
    vdm(1, 0);
    op(PIANO_MIPPS_PROP_VERSION, false, 1);
    op(PIANO_MIPPS_PROP_PD_VERIFIED, true, 0);
    for (unsigned cmd = 2; cmd <= 5; ++cmd) vdm(cmd, 0);
    op(PIANO_MIPPS_PROP_AUTH, false, 0);
    op(PIANO_MIPPS_PROP_ADAPTER_ID, false, 0);
    // The very next call must issue command 7 or start rejection cleanup.
    if (match) {
        vdm(7, 1);
        vdm(6, 1);
        op(PIANO_MIPPS_PROP_VBUS, false, 4980000);
        op(PIANO_MIPPS_PROP_PD_VERIFIED, true, 1);
    } else {
        op(PIANO_MIPPS_PROP_PD_VERIFIED, true, 0);
        vdm(7, 0);
    }
    op(PIANO_MIPPS_PROP_VERIFY_PROCESS, true, 0);
    assert(!next() && !s.pump.mippsBusy());
    assert(strstr(s.pump.traceText(), match ? "mipps-done v=1 id=0000aa87" : "err=answer matches no adapter ID"));
}

static void mippsActiveRdoRefreshStaysVerified() {
    auto reportVal = [](const McaPump &p, const char *k) -> uint32_t {
        uint32_t val = 0;
        p.report([&](const char *key, uint32_t v) { if (!strcmp(key, k)) val = v; },
                 [](const char *, const char *) {});
        return val;
    };
    auto countOccurrences = [](const char *hay, const char *needle) -> unsigned {
        unsigned n = 0;
        const size_t len = strlen(needle);
        for (const char *p = hay; p && (p = strstr(p, needle)) != nullptr; p += len) ++n;
        return n;
    };
    auto swapGroups = [](uint8_t out[16], const uint8_t in[16]) {
        for (unsigned g = 0; g < 4; ++g)
            for (unsigned b = 0; b < 4; ++b) out[4 * g + b] = in[4 * g + 3 - b];
    };
    PianoMippsKeys keys{};
    keys.count = 1;
    memset(keys.k[0].seed, 0x33, 16);
    memset(keys.k[0].key, 0x44, 32);

    struct Case {
        uint32_t rdoBefore, rdoAfter;
        uint32_t adapterId;
        uint32_t rows[7][3];
    } const cases[] = {
        {0x3301f452u, 0x4301f452u, 0x0000aa87u, {{3600, 11000, 4100}, {5000, 5000, 3000}, {9000, 9000, 3000}}},
        {0x7301f464u, 0x7301f478u, 0x0000a819u, {{5000, 11000, 5000}, {5000, 5000, 3000}, {9000, 9000, 3000}}},
    };
    for (const auto &tc : cases) {
        Session s;
        s.pump.setMippsKeys(keys);
        s.source.rdo = tc.rdoBefore;
        s.source.generation = 8;
        s.sample.type = PIANO_CHG_T_PPS;
        s.sample.uv = 4980000;
        auto stepRows = [&](uint64_t dt = 50) {
            s.now += dt;
            ++s.source.seq;
            s.source.updated_ms = s.now;
            s.pump.observeLink(s.now, s.service, s.source, &s.sample);
            s.pump.step(s.now, s.service, s.source, &s.sample, s.packs, tc.rows, s.now, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&s]() { return s.pump.guardStop(); });
        };
        auto finishMipps = [&]() {
            uint32_t lastCmd = 0;
            uint8_t chal[16] = {};
            for (int i = 0; i < 400 && s.pump.mippsBusy(); ++i) {
                uint32_t prop = 0, val = 0; bool wr = false; uint8_t blob[16] = {}; uint8_t len = 0;
                if (!s.pump.nextMcaOp(s.now, prop, val, wr, blob, len)) { s.now += 20; continue; }
                if (wr && prop >= PIANO_MIPPS_PROP_VDM_BASE && prop < PIANO_MIPPS_PROP_VDM_BASE + 8u) {
                    lastCmd = prop - PIANO_MIPPS_PROP_VDM_BASE + 1u;
                    if (lastCmd == 5u && len == 16) swapGroups(chal, blob);
                }
                uint8_t reply[16] = {};
                if (!wr && prop == PIANO_MIPPS_PROP_VERSION) { const uint32_t v = 1u; memcpy(reply, &v, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_VBUS) { const uint32_t uv = 4980000u; memcpy(reply, &uv, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_UVDM_STATE) { memcpy(reply, &lastCmd, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_ADAPTER_ID) { memcpy(reply, &tc.adapterId, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_AUTH) {
                    uint8_t msg[20], digest[32];
                    memcpy(msg, chal, 16);
                    msg[16] = uint8_t(tc.adapterId >> 24);
                    msg[17] = uint8_t(tc.adapterId >> 16);
                    msg[18] = uint8_t(tc.adapterId >> 8);
                    msg[19] = uint8_t(tc.adapterId);
                    piano_mipps_hmac_sha256(keys.k[0].key, sizeof(keys.k[0].key), msg, sizeof(msg), digest);
                    swapGroups(reply, digest);
                }
                s.pump.onMcaOpDone(prop, wr ? val : 0u, wr, true, s.now, reply, wr ? 0u : 16u, false);
                s.now += 15;
            }
        };

        // 1. Run first MiPPS auth on initial ActiveRDO.
        stepRows(100);
        assert(s.pump.mippsBusy());
        finishMipps();
        assert(!s.pump.mippsBusy() && reportVal(s.pump, "MiPpsVerified") == 1u);
        assert(countOccurrences(s.pump.traceText(), "mipps-start") == 1u);

        // 2. Simulate ADSP ActiveRDO + generation update right after auth unlocks new APDOs
        //    (no detach, connector_event == 0). Must stay verified, never re-run MiPPS, and enter set-start.
        s.source.rdo = tc.rdoAfter;
        s.source.generation++;
        s.source.connected = 1;
        s.source.sink = 1;
        s.source.connector_event = 0;
        bool sawBuckHold = false, sawSetStart = false;
        for (unsigned i = 0; i < 20 && !sawSetStart; ++i) {
            stepRows(250);
            assert(reportVal(s.pump, "MiPpsVerified") == 1u);
            assert(countOccurrences(s.pump.traceText(), "mipps-start") == 1u);
            if (s.in("buck-hold")) sawBuckHold = true;
            if (s.in("set-start")) sawSetStart = true;
            s.drain();
        }
        assert(sawBuckHold && sawSetStart);

        // 3. Genuine detach (!connected) or connector_event MUST clear MiPpsVerified and allow re-auth.
        for (unsigned kind = 0; kind < 2; ++kind) {
            Session r;
            r.pump.setMippsKeys(keys);
            r.source.rdo = tc.rdoBefore;
            r.sample.type = PIANO_CHG_T_PPS;
            r.sample.uv = 4980000;
            r.now += 100; ++r.source.seq; r.source.updated_ms = r.now;
            r.pump.observeLink(r.now, r.service, r.source, &r.sample);
            r.pump.step(r.now, r.service, r.source, &r.sample, r.packs, tc.rows, r.now, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&r]() { return r.pump.guardStop(); });
            uint32_t lastCmd = 0; uint8_t chal[16] = {};
            for (int i = 0; i < 400 && r.pump.mippsBusy(); ++i) {
                uint32_t prop = 0, val = 0; bool wr = false; uint8_t blob[16] = {}; uint8_t len = 0;
                if (!r.pump.nextMcaOp(r.now, prop, val, wr, blob, len)) { r.now += 20; continue; }
                if (wr && prop >= PIANO_MIPPS_PROP_VDM_BASE && prop < PIANO_MIPPS_PROP_VDM_BASE + 8u) {
                    lastCmd = prop - PIANO_MIPPS_PROP_VDM_BASE + 1u;
                    if (lastCmd == 5u && len == 16) swapGroups(chal, blob);
                }
                uint8_t reply[16] = {};
                if (!wr && prop == PIANO_MIPPS_PROP_VERSION) { const uint32_t v = 1u; memcpy(reply, &v, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_VBUS) { const uint32_t uv = 4980000u; memcpy(reply, &uv, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_UVDM_STATE) { memcpy(reply, &lastCmd, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_ADAPTER_ID) { memcpy(reply, &tc.adapterId, 4); }
                else if (!wr && prop == PIANO_MIPPS_PROP_AUTH) {
                    uint8_t msg[20], digest[32];
                    memcpy(msg, chal, 16);
                    msg[16] = uint8_t(tc.adapterId >> 24);
                    msg[17] = uint8_t(tc.adapterId >> 16);
                    msg[18] = uint8_t(tc.adapterId >> 8);
                    msg[19] = uint8_t(tc.adapterId);
                    piano_mipps_hmac_sha256(keys.k[0].key, sizeof(keys.k[0].key), msg, sizeof(msg), digest);
                    swapGroups(reply, digest);
                }
                r.pump.onMcaOpDone(prop, wr ? val : 0u, wr, true, r.now, reply, wr ? 0u : 16u, false);
                r.now += 15;
            }
            assert(reportVal(r.pump, "MiPpsVerified") == 1u);
            if (kind == 0) r.source.connected = 0;
            else r.source.connector_event = 1;
            r.now += 50; ++r.source.seq; r.source.updated_ms = r.now;
            r.pump.observeLink(r.now, r.service, r.source, &r.sample);
            assert(reportVal(r.pump, "MiPpsVerified") == 0u);
            r.source.connected = 1; r.source.connector_event = 0;
            r.now += 50; ++r.source.seq; r.source.updated_ms = r.now;
            r.pump.step(r.now, r.service, r.source, &r.sample, r.packs, tc.rows, r.now, 100, false, true, false, true, true,
                        McaPumpStamp{1, 1, 0, 1, true}, [&r]() { return r.pump.guardStop(); });
            assert(r.pump.mippsBusy() && countOccurrences(r.pump.traceText(), "mipps-start") == 2u);
        }
    }
}

#include "mca_worker.h"

static void testCtrl2Glitches() {
    struct NoisyBus : Bus {
        unsigned reads = 0, writes = 0, glitches = 0;
        int read(unsigned address, unsigned first, uint8_t *out, unsigned n) {
            int result = Bus::read(address, first, out, n);
            if (first == PIANO_CP_REG_CTRL2 && n == 1 && (glitches & (1u << reads++)))
                *out ^= writes ? PIANO_CP_EN_BYPASS : 1u;
            return result;
        }
        int write(unsigned address, const uint8_t *data, unsigned n) {
            if (data[0] == PIANO_CP_REG_CTRL2) {
                ++writes;
                assert((data[1] & ~PIANO_CP_CHG_EN) == 0x20);
            }
            return Bus::write(address, data, n);
        }
    };
    // Bit N corrupts read N, counting from zero. Reads 0/1 precede the masked write.
    for (unsigned glitches : {1u, 2u, 4u, 10u, 12u}) {
        Session seed;
        NoisyBus bus;
        bus.glitches = glitches;
        bus.reg[PIANO_CP_REG_CTRL2] = 0x20;
        Sc8541Hw hw;
        piano_power_i2c5_lock();
        assert(hw.probe(bus));
        const bool started = hw.start(bus, 0, 1000, [] { return false; });
        piano_power_i2c5_unlock();
        const bool persistent = glitches == 10 || glitches == 12;
        assert(started == !persistent && Bus::on() == started);
        if (persistent) {
            assert(hw.lost() && hw.faults() == PIANO_CP_FAULT_READBACK);
            assert(hw.failReg() == PIANO_CP_REG_CTRL2);
            const bool beforeWrite = glitches == 10;
            assert(hw.failExp() == (beforeWrite ? 0x20 : 0));
            assert(hw.failGot() == (beforeWrite ? 0x21 : 0x28));
            assert(bus.reads == 6 && bus.writes == (beforeWrite ? 1u : 2u)); // Includes safe stop.
        } else {
            assert(!hw.lost() && !hw.faults() && bus.writes == 2); // Clear bypass, then enable.
            assert(bus.reads == (glitches == 4 ? 6u : 7u));
        }
    }
}

static void stagedCv(Session::Readback mode) {
    InitialPd s;
    s.probe(InitialPd::Success);
    s.source.stage_pdos = 3;
    s.source.stage_pdo[2] = (12u << 28) | (110u << 17) | (50u << 8) | 120u;
    sm8750_contract_publish(&s.source, s.now);
    s.sample.type = PIANO_CHG_T_PPS;
    s.pauseReads = false;
    auto pack = [&](unsigned mv) {
        for (auto &p : s.packs.pack) p.voltageMv = mv;
        Bus::adc(PIANO_CP_ADC_VBAT, mv * 4 / 5);
        Bus::adc(PIANO_CP_ADC_VOUT, mv * 4 / 5);
    };
    pack(4250);
    s.reach("cc");
    Bus::adc(PIANO_CP_ADC_IBUS, 1280);
    s.sample.ua = 122000;
    for (int i = 0; i < 10; ++i) s.tick();
    pack(4350);
    for (int i = 0; i < 8; ++i) s.tick();
    assert(s.in("cc") && s.icl == 2000 && s.fcc == 3000 && !s.iclReads);
    pack(4433);
    s.readback = mode;
    const uint64_t deadline = s.now + 250 + PIANO_CPS_PPS_REFRESH_MS;
    for (unsigned next : {1500u, 500u, 0u}) {
        const unsigned mv = s.field("ReqMv"), before = s.icl;
        s.tick();
        assert(s.in("cc") && s.icl == before && s.field("ReqMv") == mv - 20);
        s.tick();
        assert(s.in("cc") && s.icl == (!next && mode == Session::NoIclAck ? 500 : next) && s.field("ReqMv") == mv - 20);
    }
    if (mode == Session::NoIclAck || mode == Session::NoFccAck) assert(!s.iclReads);
    else assert(s.fcc == 500 && s.iclReads == 1);
    s.sample.ua = 0; // No later full review to substitute for the independent current read.
    s.sample.icl = 0;
    if (mode == Session::Match || mode == Session::TrueZero) {
        s.tick();
        assert(s.currentReads == 1 && s.in("cv") && Bus::on() && s.now < deadline);
        return;
    }
    if (mode == Session::Service || mode == Session::Contract) {
        if (mode == Session::Service) s.pump.setBoardGeneration(s.service + 1);
        else ++s.source.generation;
        s.tick();
        assert(!s.in("cv") && s.iclReads == 1);
        return;
    }
    if (mode == Session::Missing || mode == Session::Invalid || mode == Session::Excess)
        assert(s.currentReads == 1);
    if (mode == Session::StuckIcl) assert(!s.currentReads);
    if (mode == Session::Stale) {
        s.readback = Session::Missing;
        s.tick(1000);
    }
    if (mode == Session::ChangedIcl) {
        s.sample.ua = 122000;
        s.sample.icl = 500;
        s.readback = Session::Missing;
    }
    while (s.now < deadline) {
        assert(s.in("cc") && Bus::on());
        s.tick();
    }
    assert(s.now == deadline && s.in("stopping") && !strcmp(s.pump.exitName(), "safety"));
    if (mode == Session::Pending) s.pump.onMcaOpDone(0x20004u, 0, false, true, s.now);
    s.tick(PIANO_CP_GUARD_MS);
    assert(!Bus::on() && s.returns == 1);
}

int main() {
    for (auto mode : {Session::Match, Session::Missing, Session::StuckIcl, Session::TrueZero,
                      Session::Invalid, Session::Excess, Session::NoIclAck, Session::NoFccAck, Session::Service, Session::Contract,
                      Session::Stale, Session::ChangedIcl, Session::Pending})
        stagedCv(mode);
    testCtrl2Glitches();
    worker::assertionLifetime();
    worker::busRecovery();
    worker::offlineBoardWriteTimeout();
    worker::shutdownSession();
    worker::bypassFailures();
    worker::sleepCachedLimits();
    worker::sleepFloorReplies();
    worker::sleepDuringFloorSync();
    worker::vetoQueuedRaise();
    for (bool hv : {true, false}) worker::repeatSleepRecovery(hv);
    worker::lateSleepReplies();
    for (unsigned initial : {100u, 500u})
        for (bool thermal : {false, true})
            for (bool icl : {false, true})
                for (bool timeout : {false, true})
                    worker::repeatSleep(initial, thermal, icl, timeout);
    worker::wakeBeforeTimeout();
    worker::sleepRaiseTimeout();
    worker::sleepSourceChanges();
    worker::contractWakeTimeline();
    bridgeOffer();
    statusAdvanceAndRetry();
    missedSleep();
    firstPps();
    beforeStart();
    xiaomi45wAndDetachBackoff();
    ucsiTraceAndMippsGoneReasons();
    initialFixedMiPps();
    mippsGoneBackoffAndBootArg();
    mippsSettleAndTrace();
    mippsZeroReportedId(true);
    mippsZeroReportedId(false);
    hotUnplugSingleFlag();
    sleepHandoverRestoresWdAndSkips100mA();
    wave5jAuditFixes();
    mippsActiveRdoRefreshStaysVerified();
    Session start;
    Bus::failMap = Bus::maps + 1;
    start.tick(PIANO_CPS_MCA_WAKE_SETTLE_MS);
    assert(start.in("idle") && !start.requests && !start.latch && Bus::maps == Bus::closes);
    start.reach("cc");
    start.tick();
    start.tick();
    assert(start.requests >= 2 && start.icl == 0 && start.fcc == 500 && Bus::on());
    start.tick(500);
    assert(start.requests >= 3 && start.icl == 0 && start.fcc == 500 && Bus::on());
    start.sample.wet = 1;
    start.tick();
    assert(!Bus::on() && start.in("stopping"));
    Bus::failMap = Bus::maps + 1;
    start.tick(PIANO_CP_GUARD_MS);
    assert(!start.returns && start.in("stopping"));
    start.tick();
    assert(start.returns == 1 && Bus::maps == Bus::closes);
    for (auto state : {"buck-hold", "set-start", "enabling", "opening", "cc"}) missedPoll(state);
    for (bool miss : {false, true}) {
        actionError(miss);
        twoStops(miss);
    }
}
