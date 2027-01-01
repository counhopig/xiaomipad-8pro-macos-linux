// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include "McaInput.h"
#include "McaPolicy.h"

using namespace pianopower;

struct Rig {
    McaPolicy policy;
    Sm8750ChargeContract c{};
    McaReadings data{};
    McaProtection health{};
    UsbcPanState pan{};
    uint64_t now = 100;
    unsigned expected = 100, limit = 0;
    bool stop = false, suspended = false, bypassOwned = false, bypassFailed = false, manualBypass = false, bypassGrace = false;
    Rig() {
        c.linked = c.initialized = c.valid = c.status_valid = c.pd = c.connected = c.sink = 1;
        c.generation = 1;
        c.enabled = 0xd8050000;
        c.status_flags = 11u << 16;
        c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
        c.pdos = 7;
        c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
        c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 11000, 2150);
        c.rdo = 0x7301f42b;
        c.mv = 5000; c.ma = c.source_ma = 2150;
        pan.subscribed = 1;
        data = {5048000, 394000, 100, 100, 11, 0, 1, 0, 2, 1, 0, 0, 37, 0, 5200};
        health.pumpOff = true;
        for (unsigned i : {0,1}) {
            auto &p = health.pack[i];
            p.ok = true; p.socPct = 42; p.status = bq27z561::kStatusDsg;
            p.voltageMv = 3770; p.tempDeciC = i ? 376 : 411;
            health.alertsClear[i] = health.connectorCool[i] = true;
        }
    }
    McaDecision step(unsigned delay = 2000, bool refresh = true) {
        now += delay;
        if (refresh) { c.updated_ms = now; ++c.seq; }
        return policy.evaluate(c, pan, data, health, now, expected, limit, stop || suspended,
                               nullptr, false, false, false, HvKind::None, false,
                               bypassOwned, bypassFailed, manualBypass, bypassGrace);
    }
    void follow(unsigned ma, int ua) {
        expected = ma; data.icl = data.aicl = ma; data.ua = ua;
    }
};
static void parser() {
    for (const char *bad : {"", "piano-power-policy", "piano-power-policy=1a",
                            "piano-power-policy=observe ", "piano-power-policy=observe=1",
                            "piano-power-policy=observe piano-power-policy",
                            "piano-power-policy=0 piano-power-policy=observe",
                            "piano-power-policy=observe\tpiano-power-policy=observe",
                            "other=piano-power-policy=observe"}) {
        const bool single = !strcmp(bad, "piano-power-policy=observe ");
        assert((mcaMode(bad) == McaMode::Observe) == single);
    }
    assert(mcaMode(nullptr) == McaMode::Off);
    assert(mcaMode("other=on\tpiano-power-policy=observe  x") == McaMode::Observe);
}
static void port() {
    UsbcPanState s{};
    uint8_t b[32]{};
    s.enable = 1;
    assert(usbc_pan_next(&s,b) == 24 && !s.subscribed);
    // NACK cannot count as an enabled port.
    usbc_pan_receive(&s,b,16);
    assert(!s.subscribed);
    s.enable = 1;
    assert(usbc_pan_next(&s,b) == 24);
    pbat_put32(b+12,0);
    usbc_pan_receive(&s,b,16);
    assert(s.subscribed && !s.in_flight);
    pbat_put32(b+8,0x16);
    for (unsigned invalid : {3,255}) {
        b[12] = invalid;
        assert(usbc_pan_receive(&s,b,13) == UsbcPanIgnored && !s.pending);
    }
    b[12] = 2;
    assert(usbc_pan_receive(&s,b,12) == UsbcPanIgnored && !s.pending);
    assert(usbc_pan_receive(&s,b,16) == UsbcPanNotified && s.pending);
    assert(usbc_pan_next(&s,b) == 24 && s.in_flight);
    pbat_put32(b+12,1);
    usbc_pan_receive(&s,b,16);
    assert(!s.subscribed);
    pbat_put32(b+12,0);
    usbc_pan_receive(&s,b,16);
    assert(!s.subscribed);
}
static void ramp() {
    for (unsigned ma : {500u,1000u}) {
        Rig t;
        t.c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 5900, 2150); // 5 V only (no 9 V PPS)
        const unsigned minimum = ma == 500 ? 375 : 750;
        t.follow(ma,minimum*1000-1);
        t.step(500);
        for (unsigned i=0; i<2; ++i) {
            auto s = t.step(500);
            assert(s.safe && !s.next && !strcmp(s.reason,"settling"));
        }
        auto d = t.step(500);
        assert(d.safe && !d.next && !strcmp(d.reason,"demand") && d.demandMinMa==minimum);
        if (ma == 500) {
            t.data.ua = 350000;
            d = t.step();
            assert(d.demandMinMa==375 && !d.next);
        }
        t.data.ua = minimum*1000;
        d = t.step();
        assert(d.next==ma+500 && !d.demandMinMa);
        t.data.wet = 1;
        assert(!t.step().demandMinMa);
    }
    Rig r;
    r.c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 5900, 2150); // 5 V only
    assert(!r.step().next);
    assert(!r.step(1,false).next);
    for (int i = 0; i < 80; ++i) {
        auto d = r.step();
        assert(d.safe && d.ceiling == 2150 && d.next == 500);
    }
    r.follow(500,480000);
    assert(!r.step(500).next);
    assert(!r.step(500).next && !r.step(500).next);
    assert(r.step(500).next == 1000);
    r.follow(1000,590000);
    for (int i=0; i<4; ++i) assert(!r.step(500).next);
    r.data.ua = 900000;
    assert(r.step(500).next == 1500);
    r.follow(1500,1450000);
    assert(!r.step(500).next && !r.step(500).next && !r.step(500).next);
    assert(r.step(500).next == 2000);
    r.c.source_pdo[0] = piano_contract_firmware_pdo_word(5000,5000,1400);
    assert(!r.step().safe);

    // 9 V PPS negotiation at the 500 mA barrier when a 9 V APDO is present
    Rig pps;
    pps.follow(500, 480000);
    assert(!pps.step().askHv());
    auto ask = pps.step();
    assert(ask.safe && ask.askHvKind == HvKind::Pps && ask.ppsWord != 0 && !strcmp(ask.reason, "pps-ask"));

    Rig f;
    f.c.rdo = 0x1304b12c;
    f.c.ma = f.c.source_ma = 3000;
    f.c.source_pdo[6] = piano_contract_firmware_pdo_word(3300,5900,600);
    assert(!f.step().next && f.step().ceiling == 600 && f.step().next == 500);
    f.follow(500,455000);
    for (int i=0; i<8; ++i) assert(!f.step().next);
    Rig low;
    low.c.rdo = 0x13000000 | (40 << 10) | 40;
    low.c.ma = 400; low.c.source_ma = 3000;
    assert(!low.step().next && !low.step().next);
}
static void faults() {
#define BLOCK(what) do { Rig r; r.step(); what; assert(!r.step().safe); } while(0)
    BLOCK(r.c.generation = 0);
    BLOCK(r.c.valid = 0); BLOCK(r.c.pdos = 6); BLOCK(r.c.pdos = 8);
    BLOCK(r.c.rdo |= 1u << 26); BLOCK(r.c.rdo |= 1u << 27);
    BLOCK(r.c.rdo += 1u << 9); BLOCK(r.c.source_pdo[6] = 0);
    BLOCK(r.c.pdo_origin = 0); BLOCK(r.c.notify_pending = 1); BLOCK(r.c.sink = 0);
    BLOCK(r.c.wanted = 1); BLOCK(r.c.enabled = 0x80010000);
    BLOCK(r.pan.subscribed = 0); BLOCK(r.pan.pending = 1); BLOCK(r.pan.in_flight = 1);
    BLOCK(r.data.type = 8); BLOCK(r.data.verify = 1); BLOCK(r.data.otg = 1);
    BLOCK(r.data.wet = 1); BLOCK(r.data.suspend = 1);
    BLOCK(r.data.enable = 0); BLOCK(r.data.aiclOn = 2);
    for (unsigned ma : {0, 500, 1500, 3000}) {
        Rig r;
        r.data.icl = ma;
        for (unsigned aicl : {0, 1, 2}) {
            r.data.aiclOn = aicl;
            auto d = r.step();
            assert(d.fault && !d.safe && !strcmp(d.reason, "limit") && d.floorMismatch == (aicl <= 1));
        }
        r.data.aiclOn = 0;
        r.expected = 1000;
        assert(!r.step().floorMismatch);
        r.expected = 100;
        r.data.wet = 1;
        assert(!r.step().floorMismatch);
    }
    BLOCK(r.data.uv = 4499999); BLOCK(r.data.uv = 5500001); BLOCK(r.data.ua = 0);
    BLOCK(r.data.ua = 3500001); BLOCK(r.data.tbat = 0); BLOCK(r.data.tbat = 52);
    BLOCK(r.health.pumpOff = false); BLOCK(r.stop = true); BLOCK(r.suspended = true);
    for (unsigned i : {0,1}) {
        BLOCK(r.health.pack[i].status |= bq27z561::kStatusInit); BLOCK(r.health.pack[i].status |= 1u<<14);
        BLOCK(r.health.pack[i].status |= bq27z561::kStatusFd); BLOCK(r.health.pack[i].ok = false);
        BLOCK(r.data.fv = 0xffffffffu); BLOCK(r.data.fv = 0);
        BLOCK(r.data.fv = 5361);
        BLOCK(r.health.pack[i].tempDeciC = 520); BLOCK(r.health.pack[i].tempDeciC = 0);
        BLOCK(r.bypassFailed = true; r.health.pack[i].tempDeciC = 450);
        BLOCK(r.bypassFailed = true; r.health.pack[i].tempDeciC = 149);
        BLOCK(r.health.alertsClear[i] = false); BLOCK(r.health.connectorCool[i] = false);
    }
    for (unsigned s : {0u,6u,7u,8u}) { Rig r; r.step(); r.data.status = s; auto d = r.step(); assert(!d.safe && !d.fault); }
    for (unsigned s : {9u,0xffffffffu}) { Rig r; r.step(); r.data.status = s; auto d = r.step(); assert(!d.safe && d.fault); }
    for (unsigned s : {1u,2u,3u,4u,5u}) { Rig r; r.data.status = s; assert(r.step().safe && r.step().next == 500); }
    // Bypass grace window tolerates transient 0x2003/0x2001/0mA states without latching inhibit("charger") or inhibit("bus").
    {
        Rig g; g.expected = 500; g.data.icl = 500; g.bypassGrace = true;
        g.data.enable = 0; g.data.status = 7; g.data.ua = 0;
        assert(g.step().safe);
    }
    // Bypass mode ramps up to 1500 mA headroom even when idle bus current is low, then obeys normal demand above 1500 mA.
    {
        Rig bh; bh.expected = 1000; bh.data.icl = 1000; bh.bypassOwned = true; bh.manualBypass = true;
        bh.data.enable = 0; bh.data.status = 7; bh.data.ua = 200000; // 200 mA < 750 mA normal demand floor
        bh.step();
        auto d = bh.step(2000);
        assert(d.safe && d.next == 1500);
        bh.expected = 1500; bh.data.icl = 1500;
        bh.step();
        d = bh.step(2000);
        assert(d.safe && !d.next && !strcmp(d.reason, "demand"));
    }
#undef BLOCK
    Rig sag;
    sag.data.uv = 4400000;
    assert(sag.step().fault);
    sag.data.uv = 5048000; sag.data.aiclOn = 2;
    assert(sag.step().fault);
    Rig charging;
    charging.health.pack[0].status = 0;
    assert(charging.step().safe && charging.step().next);
    Rig partial;
    partial.limit = 80;
    partial.health.pack[1].socPct = 80;
    partial.policy.recordSoc(partial.health, 80);
    partial.policy.invalidate();
    partial.health.pack[1].socPct = 79;
    { auto d = partial.step(); assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "limit")); }
    partial.health.pack[1].socPct = 75;
    partial.data.aiclOn = 2;
    assert(!partial.step().safe);
    partial.health.pack[1].socPct = 79;
    partial.data.aiclOn = 0;
    { auto d = partial.step(); assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "limit")); }
    partial.health.pack[1].socPct = 75;
    { auto d = partial.step(); assert(d.safe && !d.wantBypass && d.next); }
    Rig r;
    r.step();
    ++r.c.generation;
    assert(!r.step().next && r.step().next);
    r.policy.invalidate();
    assert(!r.step().next && r.step().next);
    assert(!r.step(5001).next && !r.step(1000,false).safe);
    for (unsigned limit : {0,70,95}) {
        Rig t;
        t.limit = limit;
        t.health.pack[1].socPct = limit == 0 ? 100 : limit;
        auto d = t.step();
        assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, limit == 0 ? "full" : "limit"));
        t.policy.invalidate();
        t.c.connected = 0;
        assert(!t.step().safe);
        t.c.connected = 1;
        --t.health.pack[1].socPct;
        d = t.step();
        assert(d.safe && d.wantBypass);
        t.health.pack[1].socPct -= 4;
        d = t.step();
        assert(d.safe && !d.wantBypass && d.next);
    }
}

// Clearing a user setting or reacquiring the contract must never erase
// a fault from a complete review while the worker owns a raised request.
static void faultPriority() {
    for (unsigned mode = 0; mode < 7; ++mode) {
        for (unsigned hazard = 0; hazard < 10; ++hazard) {
            Rig r;
            r.follow(500,490000);
            switch (mode) {
                case 0: r.stop = true; break;
                case 1: r.bypassFailed = true; r.limit = 55; r.health.pack[0].socPct = 55; break;
                case 2: r.data.type = 5; break;
                case 3: r.c.pdos = 0; break;
                case 4: r.pan.pending = 1; break;
                case 5: r.c.connected = 0; break;
                case 6: r.data.tbat = 52; break;
            }
            switch (hazard) {
                case 0: break;
                case 1: r.data.uv = 4400000; break;
                case 2: r.data.ua = 3500001; break;
                case 3: r.data.aiclOn = 2; break;
                case 4: r.data.icl = 0; break;
                case 5: r.data.wet = 1; break;
                case 6: r.data.suspend = 1; break;
                case 7: r.health.alertsClear[1] = false; break;
                case 8: r.health.pumpOff = false; break;
                case 9: r.health.connectorCool[0] = false; break;
            }
            const auto d = r.step();
            assert(!d.safe && !d.next && d.fault == (hazard != 0));
        }
    }
}

static void floatVoltage() {
    // The second sample would normally request 500 mA. Until bypass is
    // acknowledged, the only allowed action is disabling charging.
    Rig floor;
    assert(floor.step().safe);
    floor.data.fv = 4520;
    floor.health.pack[1].voltageMv = 4031;
    auto entry = floor.step();
    assert(entry.safe && entry.wantBypass && !entry.next && !entry.fcc && !entry.askHv());
    floor.bypassFailed = true;
    auto failed = floor.step();
    assert(!failed.safe && !failed.wantBypass && !failed.next && !failed.fcc && !failed.askHv());
    assert(!strcmp(failed.reason, "temperature"));
    for (unsigned i : {0, 1}) {
        for (unsigned fv : {5200, 5360}) {
            Rig r;
            r.follow(500, 480000);
            r.data.status = 4; // Taper on a mapped PD source, no bypass or grace.
            r.data.fv = fv;
            r.health.pack[i].socPct = 90;
            const int top = fv == 5200 ? 4420 : 4500;
            for (int mv = 4371; mv <= top; ++mv) {
                r.health.pack[i].voltageMv = mv;
                auto d = r.step();
                // The read-only ChargePolicy plan keeps charging at 1500 mA FCC.
                // A nonzero plan.writes would also veto this PD sample as "model".
                assert(d.safe && !d.fault && !d.wantBypass);
                unsigned charge = 0, fcc = 0;
                r.policy.reportModel([&](const char *key, unsigned value) {
                    if (!strcmp(key, "ModelCharge")) charge = value;
                    if (!strcmp(key, "ModelFccMa")) fcc = value;
                });
                assert(charge == 1 && fcc == 1500);
            }
            for (int mv : {top + 1, 4520}) {
                r.health.pack[i].voltageMv = mv;
                auto d = r.step();
                assert(d.fault && !d.safe && !strcmp(d.reason, "pack"));
            }
        }
        for (unsigned fv : {4520, 4400}) {
            Rig r;
            r.follow(500, 480000);
            r.data.fv = fv;
            auto &p = r.health.pack[i];
            p.voltageMv = fv == 4520 ? 4030 : 3970;
            auto d = r.step();
            assert(d.safe && !d.wantBypass);
            ++p.voltageMv;
            // The second sample would ask for PPS without the thermal hold.
            d = r.step();
            assert(d.safe && d.wantBypass && !d.askHv() && !strcmp(d.bypassReason, "thermal"));
            r.bypassFailed = true;
            d = r.step();
            assert(!d.safe && !d.fault && !strcmp(d.reason, "temperature"));
            r.bypassFailed = false;
            r.bypassOwned = true;
            r.data.enable = 0;
            p.voltageMv += 49;
            d = r.step();
            assert(d.safe && d.wantBypass && !d.askHv() && !strcmp(d.bypassReason, "thermal"));
            ++p.voltageMv;
            d = r.step();
            assert(d.fault && !strcmp(d.reason, "pack"));
        }
    }
    Rig r;
    auto &p = r.health.pack[0];
    p.voltageMv = 4395;
    p.socPct = 90;
    p.status |= bq27z561::kStatusFc;
    auto d = r.step();
    assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "full"));
    p.voltageMv = 4031;
    r.data.fv = 4520;
    d = r.step();
    assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "thermal"));
    r.data.fv = 5360;
    p.voltageMv = 4480;
    d = r.step();
    assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "full"));
    p.status = 0;
    r.limit = 80;
    d = r.step();
    assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "limit"));
}

static void thermalHysteresis() {
    for (bool unplug : {false, true}) {
        Rig r;
        McaThermalHistory history;
        r.follow(1500, 1450000);
        r.now += 1ull << 32;
        auto sample = [&](int temp) {
            r.health.pack[0].tempDeciC = temp;
            auto d = r.step(500);
            assert(d.safe);
            history.sample(r.now, r.c, r.data, r.health);
            history.review(r.now, d);
            r.bypassOwned = d.wantBypass;
            r.data.enable = !r.bypassOwned;
            r.data.status = r.bypassOwned ? 6 : 2;
        };
        sample(460);
        ++r.c.generation;
        sample(431);
        sample(430);
        sample(470);
        sample(450);
        assert(history.current.entries == 2 && history.current.exits == 1);
        if (unplug) {
            r.c.connected = 0;
            history.observe(r.now + 500, r.c);
            history.observe(r.now + 600, r.c);
            r.c.connected = 1;
        }
        r.c.pd = 0;
        r.data.enable = 1;
        r.data.status = 2;
        r.health.pack[0].tempDeciC = 310;
        history.sample(r.now + (unplug ? 800 : 500), r.c, r.data, r.health);
        const auto &prev = history.previous;
        assert(prev.entries == 2 && prev.exits == 1 && prev.duration(r.now + 9000) == 2000);
        assert(prev.peakDeciC == 470 && prev.enable == 0 && prev.status == 6);
        assert(!history.current.entries && history.current.peakDeciC == 376 && history.current.enable);
    }
    // A charger pause is tolerated during a transition. An emergency still requires handback.
    for (unsigned source : {0u, 1u, 2u}) {
        for (int temp : {0, 52}) {
            Rig r;
            r.data.status = 0;
            auto paused = r.step();
            assert(!strcmp(paused.reason, "charger") && !paused.mustWithdraw(true, false));
            if (!source) r.data.tbat = temp;
            else r.health.pack[source-1].tempDeciC = temp * 10;
            auto emergency = r.step();
            assert(!emergency.safe && !emergency.fault && !strcmp(emergency.reason, "temperature"));
            assert(emergency.mustWithdraw(true, false));
            r.data.wet = 1;
            assert(r.step().fault);
        }
    }
    // 42..44.9 C warm band keeps bus power active while tapering FCC to 1500 mA.
    Rig hot;
    hot.follow(1500, 1450000);
    hot.health.pack[0].tempDeciC = 425;
    hot.data.tbat = 42;
    auto d = hot.step(500);
    assert(d.safe && !d.fault && !d.wantBypass && d.fcc == 1500);
    // 45..51.9 C enters thermal bypass (0x2003=0) keeping external VSYS power, holds until <= 43.0 C.
    hot.health.pack[0].tempDeciC = 450;
    hot.data.tbat = 44;
    d = hot.step(500);
    assert(d.safe && !d.fault && d.wantBypass && !strcmp(d.bypassReason, "thermal"));
    // While bypassOwned=true, m.enable==0 and status 0..7 (OS4 6/7 = charge disabled) are valid.
    hot.bypassOwned = true;
    hot.data.enable = 0;
    hot.data.status = 6;
    hot.health.pack[0].tempDeciC = 435;
    hot.data.tbat = 43;
    d = hot.step(500);
    assert(d.safe && !d.fault && d.wantBypass && !strcmp(d.bypassReason, "thermal"));
    hot.data.status = 7;
    hot.health.pack[0].tempDeciC = 430;
    hot.data.tbat = 43;
    d = hot.step(500);
    assert(d.safe && !d.fault && !d.wantBypass);
    // >= 52 C emergency thermal stop withdraws ICL to 100 mA without latching permanent inhibit.
    hot.health.pack[0].tempDeciC = 520;
    d = hot.step(500);
    assert(!d.safe && !d.fault && !strcmp(d.reason, "temperature"));

    // Low-temperature bypass (< 15 C) holds until >= 17.0 C, then resumes.
    Rig cold;
    cold.health.pack[0].tempDeciC = 149;
    cold.health.pack[1].tempDeciC = 160;
    cold.data.tbat = 15;
    d = cold.step(500);
    assert(d.safe && !d.fault && d.wantBypass && !strcmp(d.bypassReason, "thermal"));
    cold.health.pack[0].tempDeciC = 165;
    cold.health.pack[1].tempDeciC = 170;
    cold.data.tbat = 17;
    d = cold.step(500);
    assert(d.safe && !d.fault && d.wantBypass);
    cold.health.pack[0].tempDeciC = 170;
    d = cold.step(500);
    assert(d.safe && !d.fault && !d.wantBypass);

    // Manual bypass holds current SOC when >= 20 %, auto-resumes below 20 % until 25 %.
    Rig man;
    man.manualBypass = true;
    man.health.pack[0].socPct = 55;
    man.health.pack[1].socPct = 55;
    d = man.step(500);
    assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "manual"));
    man.health.pack[0].socPct = 19;
    d = man.step(500);
    assert(d.safe && !d.wantBypass);
    man.health.pack[0].socPct = 24;
    d = man.step(500);
    assert(d.safe && !d.wantBypass);
    man.health.pack[0].socPct = 25;
    d = man.step(500);
    assert(d.safe && d.wantBypass && !strcmp(d.bypassReason, "manual"));

    // Full-charge flag (kStatusFc) triggers full bypass rather than an alarm fault.
    Rig full;
    full.health.pack[0].status |= bq27z561::kStatusFc;
    d = full.step(500);
    assert(d.safe && !d.fault && d.wantBypass && !strcmp(d.bypassReason, "full"));

    // PWR-1: thermalHold and already-owned bypass must not emit AskHv at 500 mA / >= 4.65 V.
    {
        Rig th;
        th.expected = 500;
        th.data.icl = 500;
        th.data.uv = 4700000;
        th.data.tbat = 46;
        th.health.pack[0].tempDeciC = 460;
        th.health.pack[1].tempDeciC = 460;
        th.step(500);
        auto td = th.step(500);
        assert(td.safe && td.wantBypass && !strcmp(td.bypassReason, "thermal") && td.askHvKind == HvKind::None);
    }
    {
        Rig bo;
        bo.expected = 500;
        bo.data.icl = 500;
        bo.data.uv = 4700000;
        bo.bypassOwned = true;
        bo.manualBypass = true;
        bo.data.enable = 0;
        bo.data.status = 7;
        bo.data.ua = 200000;
        bo.step(500);
        auto bd = bo.step(500);
        assert(bd.safe && bd.wantBypass && bd.askHvKind == HvKind::None);
    }

    // Intentional McaInput::reset() discards an in-flight review without flagging an interruption fault.
    Rig r;
    r.c.updated_ms = 100;
    r.c.seq = 1;
    McaInput in;
    in.poll(r.c, r.now, 0, [](const uint8_t *, unsigned) { return 0; }, true);
    assert(in.inReview());
    in.reset(r.c);
    assert(!in.inReview() && !in.takeInterruption());
}

static void readings() {
    const uint32_t props[] = {0x20002,0x20004,0x2008,0x2029,0x2000c,0x21002,0x20009,
                              0x2000a,0x2001,0x2003,0x2019,0x2012,0x202a,0x21021,0x2007};
    const uint32_t values[] = {5048000,394000,100,100,11,0,1,0,2,1,0,0,37,0,5200};
    constexpr unsigned count = sizeof(props)/sizeof(props[0]);
    // OS4 returned three tuples and a position-seven RDO. Only observe
    // may finish the guard reads. Even clean readings cannot grant a step.
    for (auto mode : {McaMode::Off, McaMode::Observe, McaMode::Active}) {
        Rig r;
        r.c.seq = 1; r.c.updated_ms = r.now;
        sm8750_contract_clear_source(&r.c);
        r.c.last_error = SM8750_CONTRACT_RDO;
        McaInput in;
        unsigned sent = 0;
        for (unsigned i=0; i<count; ++i) {
            uint8_t reply[280]{};
            in.poll(r.c,r.now,0,[&](const uint8_t *p, unsigned n) {
                assert(n == 276 && pbat_le32(p+8)==1 && pbat_le32(p+12)==props[i]);
                memcpy(reply,p,16);
                pbat_put32(reply+20,pbat_le32(p+16));
                pbat_put32(reply+24,values[i]);
                ++sent;
                return 0;
            },mode!=McaMode::Off,mode==McaMode::Observe);
            if (pbat_le32(reply)) in.receive(reply,sizeof reply,++r.now);
        }
        assert(sent == (mode!=McaMode::Off ? count : 4));
        PbmState b{};
        InputStatus basic{};
        bool ready = in.take(b,basic,r.c,r.now,0,true,&r.data);
        assert(ready == (mode!=McaMode::Off));
        if (!ready) continue;
        auto d = r.step();
        assert(!d.safe && !d.next && !strcmp(d.reason,"source"));
        for (unsigned enable : {0u,1u,0xffffffffu}) for (unsigned wet : {0u,1u,0x100u}) {
            r.data.lpd = enable; r.data.wet = wet;
            unsigned seen = 0;
            r.health.reportGuards(r.data,[&](const char *key,unsigned v) {
                if (!strcmp(key,"LpdEnableRaw")) { assert(v==enable); seen |= 1; }
                if (!strcmp(key,"LpdStatusRaw")) { assert(v==wet); seen |= 2; }
            });
            assert(seen==3 && r.step().fault == (wet!=0));
        }
    }
    // A zero detector enable on the pinned OS4 boards is distinct from
    // a liquid alarm. The two extra control words are observations only.
    for (bool mapped : {false,true}) {
        Rig r;
        McaInput in;
        PbmState b{};
        InputStatus basic{};
        if (!mapped) {
            sm8750_contract_clear_source(&r.c);
            r.c.last_error = SM8750_CONTRACT_RDO;
        }
        for (unsigned test=0; test<13; ++test) {
            ++r.c.seq; r.c.updated_ms = r.now;
            const bool observe = test!=7;
            const unsigned enable = test==8 ? 1 : 0, wet = test==9 ? 0x100 : 0;
            const unsigned base = count;
            const bool extra = observe && !enable && !wet;
            unsigned sent = 0;
            for (unsigned i=0; i<count+2; ++i) {
                uint8_t reply[280]{};
                in.poll(r.c,r.now,0,[&](const uint8_t *p, unsigned n) {
                    ++sent;
                    const uint32_t prop = i<count ? props[i] : i==count ? 0x2024 : 0x2025;
                    assert(n==276 && pbat_le32(p+8)==1 && pbat_le32(p+12)==prop);
                    if (test==5 && i==count) return -1;
                    memcpy(reply,p,16);
                    pbat_put32(reply+20,pbat_le32(p+16));
                    if ((test==1 && i==count) || (test==2 && i==count+1) || (test==3 && i>=count))
                        pbat_put32(reply+16,1);
                    const uint32_t value = i<count ? (i==6 ? enable : i==7 ? wet : values[i]) :
                        test==4 ? 0u : i==count ? 0x12000000u : 0x98000000u;
                    pbat_put32(reply+24,value);
                    return 0;
                },true,observe);
                if (!pbat_le32(reply)) continue;
                if (test==6 && i==count) {
                    pbat_put32(reply+20,pbat_le32(reply+20)-1);
                    pbat_put32(reply+16,1); // A refusal for a different request.
                    in.receive(reply,sizeof reply,r.now);
                    assert(!in.reviewDue());
                    pbat_put32(reply+16,0);
                    pbat_put32(reply+20,pbat_le32(reply+20)+1);
                }
                if (test==10 && i==count+1) in.cancel(r.c);
                if (test==11 && i==count+1) r.now += 1000;
                in.receive(reply,sizeof reply,++r.now);
            }
            assert(sent==base+2*extra);
            bool valid = in.take(b,basic,r.c,r.now,0,true,&r.data);
            assert(valid == (base==count && test!=10 && test!=11));
            if (!valid) continue;
            unsigned seen = 0;
            r.health.reportGuards(r.data,[&](const char *key,unsigned v) {
                if (!strcmp(key,"LpdControlRaw")) {assert(v==(test==4?0u:0x12000000u)); seen |= 1;}
                if (!strcmp(key,"LpdUartControlRaw")) {assert(v==(test==4?0u:0x98000000u)); seen |= 2;}
            });
            assert(seen==(!extra || test==3 ? 0u : test==1 || test==5 ? 2u : test==2 ? 1u : 3u));
            assert(r.data.fv==5200 && r.data.ua==394000 && r.data.lpd==enable && r.data.wet==wet);
            auto d = r.policy.evaluate(r.c,r.pan,r.data,r.health,r.now,100,0,false);
            if (wet) assert(!d.safe && !d.next && d.fault);
            if (!seen) continue;
            // A missing pack or a rejected RDO can leave controls but no
            // budget. In either case retire the published sample on change.
            if (mapped) {
                auto missing = r.health;
                missing.pack[0].ok = false;
                r.policy.evaluate(r.c,r.pan,r.data,missing,r.now,100,0,false);
            }
            r.policy.reportModel([](const char *, unsigned) { assert(false); });
            assert(!r.policy.retire(r.c,r.now,true));
            for (unsigned event=0; event!=5; ++event) {
                auto copy = r.policy;
                auto changed = r.c;
                if (event==0) ++changed.seq;
                if (event==1) ++changed.generation;
                if (event==2) changed.notify_pending = true;
                assert(copy.retire(changed,event==3 ? r.c.updated_ms+5000 : r.now,event!=4));
                assert(!copy.retire(changed,r.now,false));
            }
        }
    }
    for (unsigned bad=0; bad<=count+3; ++bad) {
        Rig r;
        r.c.updated_ms = 100;
        r.c.seq = 1;
        McaInput input;
        PbmState b{};
        InputStatus basic{};
        McaReadings data{};
        for (unsigned i=0; i<count; ++i) {
            uint8_t reply[280]{};
            input.poll(r.c, r.now, 0, [&](const uint8_t *p, unsigned n) {
                assert(n == 276 && pbat_le32(p+8)==1 && pbat_le32(p+12)==props[i]);
                memcpy(reply,p,16);
                pbat_put32(reply+20,pbat_le32(p+16));
                return 0;
            },true);
            if (!pbat_le32(reply)) { assert(bad < i && input.reviewDue()); break; }
            pbat_put32(reply+16,i==bad);
            uint32_t v = values[i];
            if (i==9 || i==10 || i==11 || i==13) v |= 0xabcd0000;
            pbat_put32(reply+24,v);
            input.receive(reply,sizeof(reply),++r.now);
            // A following notify in the same inbox drain cancels the data.
            // It cannot erase an interrupted guard review, even after reset.
            McaInput event = input;
            event.cancel(r.c);
            event.cancel(r.c);
            assert(!event.reviewDue() && event.takeInterruption() && !event.takeInterruption());
        }
        if (bad==count) r.now += 1000;
        const bool valid = input.take(b,basic,r.c,r.now,bad==count+1,bad!=count+2,&data);
        assert(valid == (bad==count+3) && !input.reviewDue());
        if (valid) assert(r.policy.evaluate(r.c,r.pan,data,r.health,r.now,100,0,false).safe);
        input.cancel(r.c);
        assert(!input.takeInterruption());
        if (bad>=2 && bad!=count+1 && bad!=count+2) assert(b.value[PbmUsbCurrent]==394000);
    }
    for (auto uv : {3900000u,4700000u,5500001u}) {
        Rig r;
        r.c.updated_ms = 100;
        r.c.seq = 1;
        McaInput in;
        uint8_t low[280]{};
        in.poll(r.c,r.now,0,[&](const uint8_t *p,unsigned) {
            memcpy(low,p,16);
            pbat_put32(low+20,pbat_le32(p+16));
            return 0;
        },true);
        pbat_put32(low+24,uv);
        in.receive(low,sizeof low,++r.now);
        in.cancel(r.c);
        assert(in.takeInterruption() && !in.takeInterruption());
    }
    struct Bus {
        uint8_t isc = 0, soa = 0;
        int fail = 0;
        int read(uint8_t a,uint8_t reg,uint8_t *v,unsigned n) {
            assert(a==0x55 && n==1);
            *v = reg==0x72 ? isc : soa;
            return fail==reg;
        }
    } bus;
    McaProtection h{};
    auto fresh = [&](unsigned i) {
        h = {};
        uint32_t faults = 0;
        h.checkAlerts(bus,i,0x55);
        h.finishAlerts(faults);
    };
    for (unsigned v=0; v<=255; ++v) {
        bus.isc = v;
        fresh(1);
        assert(h.alertsClear[1] == (v < 3) && h.alerts.active() == (v == 3));
    }
    for (int error : {0,0x70,0x72}) for (unsigned isc : {0,2,3,4,255}) for (unsigned soa : {0,1,255}) {
        bus.fail=error; bus.isc=isc; bus.soa=soa;
        fresh(0);
        assert(h.alerts.active() == ((error!=0x72 && isc==3) || (error!=0x70 && soa)));
        assert(h.alertsClear[0] == (!error && isc<3 && !soa));
    }
    // Both packs are sampled anew. Keep a confirmed vote across an
    // unreadable register until that same field explicitly clears.
    for (unsigned pack : {0,1}) for (int reg : {0x70,0x72}) for (bool unknown : {false,true}) {
        if (reg==0x70 && unknown) continue;
        Rig r;
        uint32_t latched = 0;
        for (int pass=0;pass<3;++pass) {
            auto current = Rig().health;
            for (unsigned index : {0,1}) {
                bus = {};
                if (index==pack && pass==0) {
                    if (reg==0x70) bus.soa = 2;
                    else bus.isc = 3;
                } else if (index==pack && pass==1) {
                    if (unknown) bus.isc = 255;
                    else bus.fail = reg;
                }
                current.checkAlerts(bus,index,0x55);
            }
            current.finishAlerts(latched);
            r.health = current;
            auto decision = r.step();
            unsigned charge=2, why=255;
            r.policy.reportModel([&](const char *key,unsigned value) {
                if (!strcmp(key,"ModelCharge")) charge=value;
                if (!strcmp(key,"ModelWhyOff")) why=value;
            });
            assert(decision.safe == (pass==2));
            assert(charge==unsigned(pass==2) && why==(pass==2 ? PIANO_CHG_OFF_NONE : PIANO_CHG_OFF_FAULT));
        }
    }
    // A missing bus must not erase its previous alarm, nor lend
    // the other pack a clear value from the preceding cycle.
    uint32_t latched = 0;
    for (unsigned pass=0; pass<4; ++pass) {
        McaProtection sample{};
        for (unsigned i : {0,1}) if (pass!=i+1) {
            bus = {};
            if (!pass && i==0) bus.isc = 3;
            if (!pass && i==1) bus.soa = 1;
            sample.checkAlerts(bus,i,0x55);
        }
        sample.finishAlerts(latched);
        assert(sample.alerts.active() == (pass<2));
        assert(sample.alertsClear[0] == (pass>=2));
        assert(sample.alertsClear[1] == (pass==1 || pass==3));
    }
    assert(h.cool(0,49999,1,3001));
    assert(!h.cool(0,50000,1,3001) && !h.cool(0,20000,1,3002));
    assert(!h.cool(1,30000,1,2) && !h.cool(0,20000,20,1));
}
static void offers() {
    Rig r;
    auto d = r.step();
    assert(d.safe && !d.fixed9Object && !d.fixed9Ma); // PPS covers 9 V
    r.c.source_pdo[3] = piano_contract_firmware_pdo_word(9000,9000,2000);
    d = r.step();
    assert(d.safe && d.next == 500 && d.ceiling == 2150);
    assert(d.fixed9Object == 4 && d.fixed9Ma == 2000);
    assert(!r.step(1000,false).fixed9Object);
    r.health.pumpOff = false;
    assert(!r.step().fixed9Ma);
    r.health.pumpOff = true;
    r.c.source_pdo[3] = piano_contract_firmware_pdo_word(12000,12000,3000);
    assert(!r.step().fixed9Object);
    r.c.source_pdo[3] = piano_contract_firmware_pdo_word(9000,9000,100);
    r.c.connector_event = 1;
    assert(!r.step().fixed9Ma);
}
static void unmappedOs4TypeCAndSag() {
    // Direct OS4 PD adapter reporting APDO-first 0x21012 list, TypeRaw=9, and 5 V/1 A sag to 4525 mV.
    const uint32_t os4List[7][3] = {
        {3600, 11000, 4100},
        {5000, 5000, 3000},
        {9000, 9000, 3000},
        {}, {}, {}, {}
    };
    auto makeUnmapped = [&](bool pd, unsigned expected, uint32_t uv, uint32_t ua) {
        Rig r;
        sm8750_contract_clear_source(&r.c);
        r.c.pd = pd ? 1 : 0;
        r.c.unmapped = pd ? 1 : 0;
        r.c.last_error = pd ? SM8750_CONTRACT_RDO : SM8750_CONTRACT_OK;
        r.c.rdo = pd ? 0x3301f452u : 0u;
        r.expected = expected;
        r.data.icl = expected;
        r.data.type = PIANO_CHG_T_TYPEC; // TypeRaw=9
        r.data.uv = uv;
        r.data.ua = ua;
        return r;
    };
    auto eval = [&](Rig &r, bool ppsFailed = false, unsigned delay = 500) {
        r.now += delay;
        r.c.updated_ms = r.now;
        r.c.seq++;
        return r.policy.evaluate(r.c, r.pan, r.data, r.health, r.now, r.expected, r.limit, r.stop,
                                 r.c.pd ? os4List : nullptr, false, false, false,
                                 HvKind::None, ppsFailed);
    };
    // 1. c.pd=1 + TypeRaw=9 + unmapped OS4 list + expected=1000 mA @ 4525 mV -> pps-ask (9 V / 3 A).
    {
        Rig r = makeUnmapped(true, 1000, 4525000, 987000);
        auto d0 = eval(r);
        assert(d0.safe && !d0.askHv()); // first sample primes consecutive
        auto d1 = eval(r);
        assert(d1.safe && d1.askHvKind == HvKind::Pps && d1.ppsWord == encodePpsWord(9000u, 3000u) &&
               !strcmp(d1.reason, "pps-ask"));
    }
    // 2. When PPS already failed, fall back to 9 V Fixed PD ask even at 1000 mA / 4525 mV.
    {
        Rig r = makeUnmapped(true, 1000, 4525000, 987000);
        assert(eval(r, true).safe);
        auto d1 = eval(r, true);
        assert(d1.safe && d1.askHvKind == HvKind::FixedPd && !strcmp(d1.reason, "hv-ask"));
    }
    // 3. Never relax TypeRaw=9 when c.pd == 0: 1000 mA @ 4525 mV stays at vbus-hold without HV ask.
    {
        Rig r = makeUnmapped(false, 1000, 4525000, 987000);
        assert(eval(r).safe);
        auto d1 = eval(r, false, 2000);
        assert(d1.safe && !d1.askHv() && !d1.next && !strcmp(d1.reason, "vbus-hold"));
    }
    // 4. Verify/OTG flags still refuse c.pd=1 + TypeRaw=9.
    for (unsigned mode : {0u, 1u}) {
        Rig r = makeUnmapped(true, 1000, 4525000, 987000);
        if (mode == 0) r.data.verify = 1;
        else r.data.otg = 1;
        assert(!eval(r).safe);
    }
}
static void hvConfirmation() {
    auto review = [](Rig &r, HvKind kind, bool owned, bool settling, unsigned busMv,
                     const uint32_t (*raw)[3] = nullptr, unsigned expected = 1000) {
        r.now += 1600;
        r.c.updated_ms = r.now;
        ++r.c.seq;
        r.follow(expected, (expected - 100u) * 1000u);
        r.data.uv = busMv * 1000u;
        // After handback, keep failed HV offers out of the way of the ordinary 5 V ladder.
        const bool released = kind == HvKind::None;
        return r.policy.evaluate(r.c, r.pan, r.data, r.health, r.now, expected, 0, false, raw,
                                 owned, released, settling, kind, released, false, false, false, false, released);
    };
    auto refused = [](McaDecision d) {
        assert(!d.safe && !d.fault && !d.hvActive && !d.next && !d.fcc && !d.askHv() && !d.ppsWord);
    };
    auto selectFixed = [](Rig &r, unsigned mv, unsigned ma = 1500) {
        r.c.pdos = 3;
        r.c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
        r.c.source_pdo[1] = piano_contract_firmware_pdo_word(9000, 9000, 3000);
        r.c.source_pdo[2] = piano_contract_firmware_pdo_word(12000, 12000, 2000);
        r.c.object = mv == 5000 ? 1 : mv == 9000 ? 2 : 3;
        r.c.rdo = (unsigned(r.c.object) << 28) | ((ma / 10) << 10) | (ma / 10);
        r.c.protocol = SM8750_CONTRACT_FIXED;
        r.c.mv = mv; r.c.ma = ma; r.c.source_ma = mv == 12000 ? 2000 : 3000;
        ++r.c.generation;
    };
    auto selectPps = [](Rig &r, unsigned mv) {
        r.c.source_pdo[6] = piano_contract_firmware_pdo_word(3300, 12000, 2150);
        r.c.rdo = (7u << 28) | ((mv / 20) << 9) | 40u;
        r.c.protocol = SM8750_CONTRACT_PPS; r.c.object = 7; r.c.mv = mv; r.c.ma = 2000;
    };
    // A settled 9 V session stays eligible through CV on both mapped and
    // grouped PD. Check the actual buck FCC separately from the model plan.
    for (auto kind : {HvKind::FixedPd, HvKind::Pps}) for (bool grouped : {false, true}) {
        Rig r;
        const uint32_t rows[7][3] = {{3600, 11000, 4100}, {5000, 5000, 3000}, {9000, 9000, 3000}};
        if (grouped) {
            sm8750_contract_clear_source(&r.c);
            r.c.unmapped = 1;
            r.c.last_error = SM8750_CONTRACT_RDO;
        } else if (kind == HvKind::FixedPd) selectFixed(r, 9000);
        else selectPps(r, 9000);
        r.health.pack[1].socPct = 90;
        for (unsigned fv : {5200, 5360}) {
            r.data.fv = fv;
            r.health.pack[1].voltageMv = fv == 5200 ? 4395 : 4480;
            auto d = review(r, kind, true, false, 9000, grouped ? rows : nullptr);
            assert(d.safe && d.hvActive && !d.wantBypass && !d.askHv());
            assert(d.fcc == (kind == HvKind::Pps ? 4000u : 3000u));
        }
        r.data.fv = 4520;
        r.health.pack[1].voltageMv = 4031;
        auto d = review(r, kind, true, false, 9000, grouped ? rows : nullptr);
        assert(d.safe && d.wantBypass && !d.next && !d.fcc && !d.askHv());
        d = review(r, kind, true, true, 9000, grouped ? rows : nullptr);
        assert(!d.safe && !d.askHv() && !strcmp(d.reason, "temperature"));
    }
    for (unsigned mv : {9000u, 12000u}) {
        const auto kind = mv == 9000 ? HvKind::FixedPd : HvKind::FixedPd12;
        const unsigned limit = mv == 9000 ? 1600 : 1500;
        for (unsigned other : {5000u, mv == 9000 ? 12000u : 9000u}) {
            Rig r;
            selectFixed(r, other);
            refused(review(r, kind, false, true, mv)); // AskHv before ACK
            refused(review(r, kind, true, true, mv));
            for (int i = 0; i < 2; ++i) refused(review(r, kind, true, false, mv));
            selectFixed(r, mv);
            assert(review(r, kind, true, true, mv).hvActive);
            auto first = review(r, kind, true, false, mv);
            assert(first.safe && first.hvActive && !first.next);
            assert(review(r, kind, true, false, mv).next == 1500);
        }
        // A fresh review cannot inherit the previous decision's pending 3000 mA vote.
        Rig f;
        selectFixed(f, mv);
        auto normal = review(f, kind, true, false, mv);
        assert(normal.safe && normal.fcc == 3000);
        normal.buckOffered = true;
        f.health.pack[0].tempDeciC = 420;
        auto warm = review(f, kind, true, false, mv);
        assert(normal.buckOffered && warm.safe && warm.fcc == 1500 && !warm.buckOffered);
        Rig r;
        selectFixed(r, mv, 900);
        refused(review(r, kind, true, true, mv));
        selectFixed(r, mv, 2000);
        refused(review(r, kind, true, true, 5000));
        r.pan.pending = 1;
        refused(review(r, kind, true, true, mv));
        r.pan.pending = 0;
        auto ready = review(r, kind, true, true, mv);
        assert(ready.safe && ready.hvActive && ready.ceiling == limit);
        for (int i = 0; i < 2; ++i) refused(review(r, kind, true, false, 5000));
        selectFixed(r, 5000);
        for (int i = 0; i < 2; ++i) refused(review(r, kind, true, false, 5000));
        assert(!review(r, HvKind::None, false, false, 5000).next);
        assert(review(r, HvKind::None, false, false, 5000).next == 1500);
        auto low = review(r, kind, true, true, 4400);
        assert(!low.safe && low.fault && !strcmp(low.reason, "bus"));
        assert(low.busFault == BusFault::UnderVoltage && low.transientBus);
        assert(!review(r, kind, true, false, 4400).transientBus);
        r.health.pack[1].tempDeciC = 450;
        assert(!review(r, kind, true, true, 4400).transientBus);
        r.health.pack[1].tempDeciC = 376;
        selectFixed(r, mv);
        r.c.notify_pending = 1;
        refused(review(r, kind, true, true, mv));
        r.c.notify_pending = 0;
        r.data.verify = 1;
        refused(review(r, kind, true, true, mv));
        r.data.verify = 0;
        r.c.rdo = 0; // no usable decoded contract
        refused(review(r, kind, true, true, mv));
        sm8750_contract_clear_source(&r.c);
        r.c.pd = 0; r.data.type = 3;
        refused(review(r, kind, true, true, mv));
        refused(review(r, kind, true, false, mv));

        // A historical OS4 object position cannot identify a grouped row. Check the target separately from 5 V.
        Rig g;
        sm8750_contract_clear_source(&g.c);
        g.c.unmapped = 1; g.c.last_error = SM8750_CONTRACT_RDO; g.c.rdo = 0x1304b12cu;
        uint32_t rows[7][3] = {{3600, 11000, 4100}, {5000, 5000, 3000}, {mv, mv, 0}};
        refused(review(g, kind, true, true, mv, rows));
        rows[2][2] = 900;
        refused(review(g, kind, true, true, mv, rows));
        rows[2][2] = 1000;
        refused(review(g, kind, true, true, 5000, rows));
        auto equal = review(g, kind, true, true, mv, rows);
        assert(equal.safe && equal.hvActive && equal.ceiling == 1000);
        assert(review(g, kind, true, false, mv, rows).hvActive);
        rows[2][2] = 3000;
        refused(review(g, kind, true, true, mv, rows, mv == 9000 ? 2000 : 1600));
        assert(review(g, kind, true, true, mv, rows).ceiling == limit);
        for (int i = 0; i < 2; ++i) refused(review(g, kind, true, false, 5000, rows));
        assert(!review(g, HvKind::None, false, false, 5000, rows).next);
        assert(review(g, HvKind::None, false, false, 5000, rows).next == 1500);

        Rig pps;
        selectPps(pps, mv);
        refused(review(pps, kind, true, true, mv));
        refused(review(pps, kind, true, false, mv));
    }
    for (auto kind : {HvKind::FixedPd, HvKind::FixedPd12, HvKind::Pps, HvKind::Qc}) {
        Rig r;
        const unsigned mv = kind == HvKind::FixedPd12 ? 12000 : 9000;
        if (kind == HvKind::Qc) {
            sm8750_contract_clear_source(&r.c);
            r.c.pd = 0; r.data.type = 6;
        } else if (kind == HvKind::Pps) selectPps(r, mv);
        else selectFixed(r, mv);
        assert(review(r, kind, true, true, mv).hvActive);
        r.data.otg = 1;
        refused(review(r, kind, true, true, mv));
        r.data.otg = 0;
        for (auto *role : {&r.c.linked, &r.c.connected, &r.c.sink}) {
            *role = 0;
            refused(review(r, kind, true, true, mv));
            *role = 1;
        }
        assert(review(r, kind, true, true, mv).hvActive);
    }
}
static void fixedPd12AndQcLimits() {
    auto eval = [](Rig &r, unsigned expected, uint32_t uv, uint32_t ua,
                   bool hvOwned = false, bool hvFailed = false, bool hvSettling = false,
                   HvKind kind = HvKind::None, bool ppsFailed = false,
                   bool hv12Failed = false, bool allowFixed12 = true,
                   const uint32_t (*raw)[3] = nullptr) {
        r.data.uv = uv; r.data.ua = ua; r.data.icl = expected;
        r.c.updated_ms = r.now;
        ++r.c.seq;
        return r.policy.evaluate(r.c, r.pan, r.data, r.health, r.now, expected, 0, false, raw,
                                 hvOwned, hvFailed, hvSettling, kind, ppsFailed,
                                 false, false, false, false, hv12Failed, allowFixed12);
    };
    // 1. Fixed PD 5V/9V/12V (no PPS): prefers 12 V Fixed PD Buck (1500 mA / 18 W).
    {
        Rig r;
        r.c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
        r.c.source_pdo[1] = piano_contract_firmware_pdo_word(9000, 9000, 3000);
        r.c.source_pdo[2] = piano_contract_firmware_pdo_word(12000, 12000, 2000);
        r.c.source_pdo[3] = 0;
        r.c.pdos = 3;
        r.c.rdo = (1u << 28) | (50u << 10) | 50u;
        r.c.mv = 5000; r.c.ma = 500; r.c.source_ma = 3000;
        assert(eval(r, 500, 5000000, 480000).safe);
        auto d = eval(r, 500, 5000000, 480000);
        assert(d.safe && d.askHvKind == HvKind::FixedPd12 && !strcmp(d.reason, "hv12-ask"));
        assert(d.fixed12Object == 3 && d.fixed12Ma == 2000);
        // When pump owns/is eligible (allowFixed12=false), skip 12 V and offer 9 V.
        auto dNo12 = eval(r, 500, 5000000, 480000, false, false, false, HvKind::None, false, false, false);
        assert(dNo12.safe && dNo12.askHvKind == HvKind::FixedPd && !strcmp(dNo12.reason, "hv-ask"));
        // When 12 V already failed, fall back to 9 V Fixed PD.
        auto dFb = eval(r, 500, 5000000, 480000, false, false, false, HvKind::None, false, true, true);
        assert(dFb.safe && dFb.askHvKind == HvKind::FixedPd && !strcmp(dFb.reason, "hv-ask"));
    }
    // 2. Supervising 12 V Fixed PD: settling window, vbus-hold < 11.1 V, rung cap 1500 mA, FCC 3000 mA.
    {
        Rig r;
        r.c.source_pdo[0] = piano_contract_firmware_pdo_word(5000, 5000, 3000);
        r.c.source_pdo[1] = piano_contract_firmware_pdo_word(9000, 9000, 3000);
        r.c.source_pdo[2] = piano_contract_firmware_pdo_word(12000, 12000, 3000);
        r.c.source_pdo[3] = 0;
        r.c.pdos = 3;
        r.c.rdo = (3u << 28) | (150u << 10) | 150u;
        r.c.mv = 12000; r.c.ma = 1500; r.c.source_ma = 3000;
        auto dSet = eval(r, 500, 12020000, 400000, true, false, true, HvKind::FixedPd12);
        assert(dSet.safe && dSet.hvActive && !strcmp(dSet.reason, "hv-ready"));
        assert(eval(r, 500, 12020000, 450000, true, false, false, HvKind::FixedPd12).safe);
        r.now += 1600;
        auto dHold = eval(r, 500, 11050000, 450000, true, false, false, HvKind::FixedPd12);
        assert(dHold.safe && !dHold.next && !strcmp(dHold.reason, "vbus-hold"));
        r.now += 1600;
        auto dStep = eval(r, 500, 12000000, 450000, true, false, false, HvKind::FixedPd12);
        assert(dStep.safe && dStep.next == 1000 && dStep.fcc == 3000);
        assert(eval(r, 1500, 12000000, 1400000, true, false, false, HvKind::FixedPd12).safe);
        r.now += 1600;
        auto dCeil = eval(r, 1500, 12000000, 1400000, true, false, false, HvKind::FixedPd12);
        assert(dCeil.safe && !dCeil.next && dCeil.ceiling == 1500 && !strcmp(dCeil.reason, "ceiling"));
    }
    // 3. 9 V PPS beats 12 V Fixed PD when both exist.
    {
        const uint32_t os4List[7][3] = {
            {3600, 11000, 4100},
            {5000, 5000, 3000},
            {9000, 9000, 3000},
            {12000, 12000, 2000},
            {}, {}, {}
        };
        Rig r;
        r.c.valid = 0; r.c.unmapped = 1; r.c.last_error = SM8750_CONTRACT_RDO;
        r.c.rdo = 0x1304b12cu; r.c.pd = 1; r.data.type = 11;
        assert(eval(r, 500, 5000000, 480000, false, false, false, HvKind::None, false, false, true, os4List).safe);
        auto d = eval(r, 500, 5000000, 480000, false, false, false, HvKind::None, false, false, true, os4List);
        assert(d.safe && d.askHvKind == HvKind::Pps && !strcmp(d.reason, "pps-ask"));
    }
    // 4. QC2 (type=5) caps at 1200 mA / fcc 2600 mA; QC3/3+ (type=6/7/8) cap at 1600 mA / fcc 3600 mA (DT alignment).
    for (unsigned qcType : {5u, 6u, 7u, 8u}) {
        Rig r;
        r.c.pd = 0; r.c.valid = 0; r.c.unmapped = 0; r.c.rdo = 0;
        r.data.type = qcType;
        const unsigned wantCap = qcType == 5u ? 1200u : 1600u;
        const unsigned wantFcc = qcType == 5u ? 2600u : 3600u;
        assert(eval(r, 1000, 9000000, 950000, true, false, false, HvKind::Qc).safe);
        r.now += 1600;
        auto dStep = eval(r, 1000, 9000000, 950000, true, false, false, HvKind::Qc);
        assert(dStep.safe && dStep.ceiling == wantCap && dStep.next == 1200u && dStep.fcc == wantFcc);
        assert(eval(r, wantCap, 9000000, (wantCap - 50u) * 1000u, true, false, false, HvKind::Qc).safe);
        r.now += 1600;
        auto dCeil = eval(r, wantCap, 9000000, (wantCap - 50u) * 1000u, true, false, false, HvKind::Qc);
        assert(dCeil.safe && !dCeil.next && dCeil.ceiling == wantCap && !strcmp(dCeil.reason, "ceiling"));
    }
}
static void workerHandoff() {
    for (bool transition : {false, true}) {
        for (const char *reason : {"contract", "source", "hv-settle", "readings"}) {
            McaDecision wait{reason};
            assert(wait.mustWithdraw(transition, false) == !transition);
            assert(wait.mustWithdraw(transition, true));
        }
        McaDecision ready{"hv-ready", 1500, 0, true};
        assert(!ready.mustWithdraw(transition, false) && ready.mustWithdraw(transition, true));
        assert(McaDecision::inhibit("liquid").mustWithdraw(transition, false));
        assert(McaDecision{"temperature"}.mustWithdraw(transition, false));
        assert(McaDecision{"stop"}.mustWithdraw(transition, false));
    }
    Rig r;
    auto d = r.step();
    auto &c = r.c;
    assert(d.safe && !d.buckOffered);
    const unsigned gen = c.generation;
    const uint64_t at = c.updated_ms;
    auto current = [&] { return r.policy.reviewCurrent(c, gen, at, at); };
    assert(current());
    assert(!r.policy.reviewCurrent(c, gen+1, at, at) && !r.policy.reviewCurrent(c, gen, at-1, at));
    ++c.seq;
    assert(!current());
    --c.seq;
    for (auto *bit : {&c.notify_pending, &c.connector_event, &c.quarantined}) {
        *bit = 1;
        assert(!current());
        *bit = 0;
    }
    c.status_valid = 0;
    assert(!current());
    c.status_valid = 1;
    sm8750_contract_clear_source(&c);
    assert(!current());
    c.unmapped = 1;
    assert(current());
    c.unmapped = c.pd = 0;
    assert(current());
}
int main() { offers(); parser(); port(); ramp(); faults(); faultPriority(); floatVoltage(); thermalHysteresis(); readings(); unmappedOs4TypeCAndSag(); fixedPd12AndQcLimits(); hvConfirmation(); workerHandoff(); }
