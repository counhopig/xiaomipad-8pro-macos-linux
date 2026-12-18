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
    bool stop = false, suspended = false;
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
        return policy.evaluate(c, pan, data, health, now, expected, limit, stop || suspended);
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
        for (unsigned i=0; i<3; ++i) t.step();
        auto d = t.step();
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
    for (int i=0; i<3; ++i) assert(!r.step().next);
    assert(r.step().next == 1000);
    r.follow(1000,590000);
    for (int i=0; i<4; ++i) assert(!r.step().next);
    r.data.ua = 900000;
    assert(r.step().next == 1500);
    r.follow(1500,1450000);
    for (int i=0; i<3; ++i) assert(!r.step().next);
    assert(r.step().next == 2000);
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
    BLOCK(r.data.type = 9); BLOCK(r.data.verify = 1); BLOCK(r.data.otg = 1);
    BLOCK(r.data.wet = 1); BLOCK(r.data.suspend = 1);
    BLOCK(r.data.enable = 0); BLOCK(r.data.aiclOn = 2);
    BLOCK(r.data.icl = 500);
    BLOCK(r.data.uv = 4499999); BLOCK(r.data.uv = 5500001); BLOCK(r.data.ua = 0);
    BLOCK(r.data.ua = 3500001); BLOCK(r.data.tbat = 14); BLOCK(r.data.tbat = 42);
    BLOCK(r.health.pumpOff = false); BLOCK(r.stop = true); BLOCK(r.suspended = true);
    for (unsigned i : {0,1}) {
        BLOCK(r.health.pack[i].status |= bq27z561::kStatusInit); BLOCK(r.health.pack[i].status |= 1u<<14);
        BLOCK(r.health.pack[i].status |= bq27z561::kStatusFc); BLOCK(r.health.pack[i].ok = false);
        BLOCK(r.health.pack[i].voltageMv = 4371);
        BLOCK(r.data.fv = 0xffffffffu); BLOCK(r.data.fv = 0);
        BLOCK(r.data.fv = 4520; r.health.pack[i].voltageMv = 4031);
        BLOCK(r.health.pack[i].tempDeciC = 420); BLOCK(r.health.pack[i].tempDeciC = 149);
        BLOCK(r.health.alertsClear[i] = false); BLOCK(r.health.connectorCool[i] = false);
    }
    for (unsigned s : {0u,4u,5u,6u,7u,0xffffffffu}) BLOCK(r.data.status = s);
    for (unsigned s : {1,2,3}) { Rig r; r.data.status = s; assert(r.step().safe && r.step().next == 500); }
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
    assert(!partial.step().safe && !partial.step().safe);
    partial.health.pack[1].socPct = 75;
    partial.data.aiclOn = 2;
    assert(!partial.step().safe);
    partial.health.pack[1].socPct = 79;
    partial.data.aiclOn = 0;
    assert(!partial.step().safe && !partial.step().safe);
    partial.health.pack[1].socPct = 75;
    assert(partial.step().safe && partial.step().next);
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
        assert(!t.step().safe);
        t.policy.invalidate();
        t.c.connected = 0;
        assert(!t.step().safe);
        t.c.connected = 1;
        --t.health.pack[1].socPct;
        assert(!t.step().safe);
        t.health.pack[1].socPct -= 4;
        assert(t.step().safe && t.step().next);
    }
}

// Clearing a user setting or reacquiring the contract must never erase
// a fault from a complete review while the worker owns a raised request.
static void faultPriority() {
    for (unsigned mode = 0; mode < 6; ++mode) {
        for (unsigned hazard = 0; hazard < 11; ++hazard) {
            Rig r;
            r.follow(500,490000);
            switch (mode) {
                case 0: r.stop = true; break;
                case 1: r.limit = 55; r.health.pack[0].socPct = 55; break;
                case 2: r.data.type = 5; break;
                case 3: r.c.pdos = 0; break;
                case 4: r.pan.pending = 1; break;
                case 5: r.c.connected = 0; break;
            }
            switch (hazard) {
                case 0: break;
                case 1: r.data.uv = 4400000; break;
                case 2: r.data.ua = 3500001; break;
                case 3: r.data.aiclOn = 2; break;
                case 4: r.data.icl = 0; break;
                case 5: r.data.wet = 1; break;
                case 6: r.data.enable = 0; break;
                case 7: r.data.tbat = 42; break;
                case 8: r.health.alertsClear[1] = false; break;
                case 9: r.health.pumpOff = false; break;
                case 10: r.health.connectorCool[0] = false; break;
            }
            const auto d = r.step();
            assert(!d.safe && !d.next && d.fault == (hazard != 0));
        }
    }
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
int main() { offers(); parser(); port(); ramp(); faults(); faultPriority(); readings(); }
