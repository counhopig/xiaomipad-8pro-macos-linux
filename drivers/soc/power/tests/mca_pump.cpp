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
static void read_random(void *, unsigned) { std::abort(); }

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

    Session() {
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
        tick();
    }
    bool in(const char *state) const { return strcmp(pump.stateName(), state) == 0; }
    void drain() {
        for (int i = 0; i < 12; ++i) {
            uint32_t prop, value;
            bool write;
            uint8_t blob[16]{}, size = 0;
            if (!pump.nextMcaOp(now, prop, value, write, blob, size)) return;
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
    void tick(unsigned ms = 250) {
        now += ms;
        if (!source.notify_pending) {
            ++source.seq;
            source.updated_ms = now;
        }
        const uint32_t rows[7][3] = {{5000, 11000, 5000}};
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
    s.tick();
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

int main() {
    missedSleep();
    firstPps();
    beforeStart();
    Session start;
    Bus::failMap = Bus::maps + 1;
    start.tick(PIANO_CPS_MCA_WAKE_SETTLE_MS);
    assert(start.in("idle") && !start.requests && !start.latch && Bus::maps == Bus::closes);
    start.reach("cc");
    start.tick();
    start.tick();
    assert(start.requests >= 3 && start.icl > 0 && start.fcc > 500 && Bus::on());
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
