// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compare the worker's adapter against the upstream owner on the same source and guard inputs.
#include <cassert>
#include <cstring>
#include <initializer_list>
#include "McaInput.h"
#include "PianoCharging/PianoPower/ChargeLink.h"

namespace {
using erhaipower::McaPolicy;
using erhaipower::McaProtection;
using erhaipower::McaReadings;
struct Report {
    unsigned icl = 0, fcc = 0, charge = 0, why = 0, unmapped = 0, grouped = 0, fields = 0;
    explicit Report(const McaPolicy &policy) {
        policy.reportModel([&](const char *k,unsigned n) {
            if (!strcmp(k,"ModelIclMa")) icl = n;
            else if (!strcmp(k,"ModelFccMa")) fcc = n;
            else if (!strcmp(k,"ModelCharge")) charge = n;
            else if (!strcmp(k,"ModelWhyOff")) why = n;
            else if (!strcmp(k,"ModelUnmapped")) unmapped = n;
            else if (!strcmp(k,"Grouped5vMa")) { assert(n); grouped=n; return; }
            else assert(false);
            ++fields;
        });
    }
};

void compare(bool external, unsigned fault) {
    // Two OS4 records. Gauge quantities and individual connector temperatures are fixtures.
    McaPolicy policy;
    Sm8750ChargeContract c{};
    PianoChargeContract ref{};
    c.linked = c.status_valid = c.pd = c.sink = c.connected = c.initialized = 1;
    c.status_flags = 11u<<16; c.enabled = 0xd8050000;
    c.updated_ms = 300; c.generation = 2; c.seq = 1;
    c.rdo = external ? 0x7301f42bu : 0x1304b12cu;
    ref.connected = ref.linked = ref.status_valid = ref.pd = ref.sink = 1;
    ref.updated_ms = c.updated_ms; ref.generation = c.generation;
    ref.rdo = c.rdo; ref.status_flags = c.status_flags;
    PianoMca m{};
    m.links = c.generation;
    const uint32_t raw[7][3] = {{3300,11000,3000},{5000,5000,3000},{9000,9000,3000}};
    if (external) {
        c.stage_unmapped = 1;
        c.last_error = SM8750_CONTRACT_RDO; ref.last_error = PIANO_CONTRACT_RDO;
        m.pdos = 3;
        for (unsigned i=0; i<3; ++i) for (unsigned j=0; j<3; ++j) m.pdo[i][j] = raw[i][j];
    } else {
        ref.pdo_origin = PIANO_CONTRACT_PDO_FIRMWARE;
        c.pdo_origin = SM8750_CONTRACT_PDO_FIRMWARE;
        c.valid = ref.valid = ref.object = c.object = ref.pdos = c.pdos = m.pdos = 1;
        c.protocol = SM8750_CONTRACT_FIXED; ref.protocol = PIANO_CONTRACT_FIXED;
        ref.mv = c.mv = m.pdo[0][0] = m.pdo[0][1] = 5000;
        ref.ma = c.source_ma = c.ma = m.pdo[0][2] = 3000;
        ref.source_pdo[0] = c.source_pdo[0] = (100u<<10)|300u;
    }
    UsbcPanState port{}; port.subscribed = 1;
    McaReadings b{external?5098000u:4990000u,394000,100,100,external?11u:10u,0,
                  unsigned(fault!=0),unsigned(fault==2),3,1,0,0,external?35u:36u,0,5200};
    auto put = [&](int field,unsigned n){m.valid |= 1u<<field; m.value[field] = n;};
    put(McaBusVoltage,b.uv); put(McaBusCurrent,b.ua); put(McaIcl,b.icl); put(McaAiclStatus,b.aicl);
    put(McaType,b.type); put(McaVerify,b.verify); put(McaStatus,b.status); put(McaLpd,b.wet);
    put(McaChargeEnable,b.enable); put(McaAiclEnable,b.aiclOn); put(McaTbat,b.tbat);
    put(McaTermVolt,b.fv); put(McaPdState,2); put(McaPdos,0);
    McaProtection h{};
    pianopower::GaugeReading packs[2]{};
    piano_board_temps board{}; board.version = PIANO_BOARD_TEMPS_VERSION;
    for (unsigned i=0; i<2; ++i) {
        auto &a = h.pack[i]; auto &p = packs[i];
        a.ok = p.ok = true; a.tempDeciC = p.tempDeciC = i && fault==3 ? 555 : 355;
        a.socPct = p.socPct = i && fault==4 ? 80 : 33;
        a.currentMa = p.currentMa = -900; a.voltageMv = p.voltageMv = 3770;
        a.fullMah = p.fullMah = 4500; a.remainingMah = p.remainingMah = 1500;
        if (i && fault==5) h.alerts.soa[i] = 1;
        unsigned index = i ? PIANO_BOARD_TEMP_CONNECTOR2 : PIANO_BOARD_TEMP_CONNECTOR;
        int mc = i && fault==7 ? 60999 : 25999;
        bool fresh = !(i && fault==8);
        h.connector(i,!fresh,mc,250,310);
        if (fresh) board.valid |= 1u<<index;
        board.milli_c[index] = mc;
    }
    uint32_t alarms = 0;
    h.alerts.valid = fault==6 ? 0 : 0x1e;
    h.finishAlerts(alarms);
    h.pumpOff = fault!=9;
    bool stop = fault==10;
    auto d = policy.evaluate(c,port,b,h,310,100,0,stop,external ? raw : nullptr);
    Report out(policy);
    pianopower::LinkView v;
    v.contract = &ref; v.safetyFresh = true; v.cpOff = h.pumpOff; v.dtptValid = fault!=6; v.dtpt = fault==5;
    v.nowMs = 310; v.packs = packs; v.packsFresh = true; v.packsMs = c.updated_ms; v.board = &board;
    PianoChargeInput x{}; PianoChargeConfig cfg{}; PianoChargeState state{}; PianoChargePlan plan{};
    pianopower::ChargeLink::fill(x,m,v);
    piano_charge_config_default(&cfg);
    cfg.writes = cfg.kick = 0; cfg.strict_contract = 1; cfg.admin_stop = stop;
    assert(!piano_charge_config_limit(&cfg,1,80,75));
    piano_charge_init(&state);
    piano_charge_decide(&cfg,&x,&state,&plan);
    assert(out.fields==5 && !plan.writes && out.icl==plan.icl_ma && out.fcc==plan.fcc_ma);
    assert(out.charge==plan.charge && out.why==plan.why_off && out.unmapped==external);
    assert(!d.next && d.safe==(!external && fault==1));
    if (!fault) assert(out.icl==1500 && out.fcc==1500 && out.charge && !strcmp(d.reason,"liquid"));
    if (fault==2 || fault==5) assert(!out.charge && out.why==PIANO_CHG_OFF_FAULT);
    if (fault==6) assert(out.icl==100);
    if (fault==7) assert(out.icl==100 && !strcmp(d.reason,"connector"));
    if (external) assert(!c.valid && !c.mv && !c.ma);
    if (!fault && external) {
        // With the detector off, a source estimate must not create even a first step.
        assert(out.grouped == 1500 && !d.ceiling && !d.safe && d.fault);
        auto trial = [&](auto change, unsigned want = 0) {
            auto status = c;
            auto bus = b;
            uint32_t group[7][3];
            memcpy(group,raw,sizeof group);
            ++status.seq;
            change(status,bus,group);
            auto copy = policy;
            auto denied = copy.evaluate(status,port,bus,h,320,100,0,false,group);
            assert(!denied.safe && !denied.next && !denied.ceiling && !status.valid && !status.ma);
            assert(Report(copy).grouped == want);
        };
        trial([](auto &s,auto &,auto){s.rdo=0x7301f414;},1000);
        trial([](auto &,auto &,auto g){g[1][2]=600;},600);
        trial([](auto &,auto &,auto g){g[0][2]=2000;});
        trial([](auto &,auto &,auto g){g[0][1]=11100;});
        trial([](auto &,auto &,auto g){g[0][1]=4900;});
        trial([](auto &,auto &,auto g){g[0][0]=5100;});
        trial([](auto &,auto &,auto g){g[0][0]=3301;});
        trial([](auto &,auto &,auto g){g[0][2]=2990;});
        trial([](auto &,auto &,auto g){g[1][2]=601;});
        trial([](auto &,auto &,auto g){g[2][0]=g[2][1]=5000;});
        trial([](auto &,auto &,auto g){g[3][0]=1;});
        trial([](auto &,auto &,auto g){g[4][0]=g[4][1]=12000;g[4][2]=3000;});
        trial([](auto &,auto &,auto g){g[2][0]=3300;});
        trial([](auto &,auto &,auto g){g[1][0]=g[1][1]=5100;});
        trial([](auto &,auto &v,auto){v.type=10;});
        trial([](auto &,auto &v,auto){v.type=12;});
        trial([](auto &,auto &v,auto){v.otg=1;});
        trial([](auto &,auto &v,auto){v.verify=1;});
        trial([](auto &,auto &v,auto){v.uv=4749999;});
        trial([](auto &,auto &v,auto){v.uv=5500001;});
        trial([](auto &,auto &v,auto){v.ua=500001;});
        trial([](auto &,auto &v,auto){v.ua=0;});
        trial([](auto &,auto &v,auto g){v.ua=400001; g[1][2]=400;});
        trial([](auto &s,auto &,auto){s.stage_unmapped=0;});
        trial([](auto &s,auto &,auto){s.last_error=SM8750_CONTRACT_CHANGED;});
        trial([](auto &s,auto &,auto){s.quarantined=1;});
        trial([](auto &s,auto &,auto){s.connector_event=1;});
        trial([](auto &s,auto &,auto){s.wanted=1;});
        for (unsigned bad : {0x0301f42bu,0x1301f42bu,0x2301f42bu,0x8301f42bu,0x7301f400u,0x7301f62bu,
                             0x7301f42bu | (1u<<7),0x7301f42bu | (1u<<8),0x7301f42bu | (1u<<21),
                             0x7301f42bu | (1u<<22),0x7301f42bu | (1u<<23),0x7701f42bu,0x7b01f42bu})
            trial([&](auto &s,auto &,auto){s.rdo=bad;});
    } else if (!external) assert(!out.grouped);
    if (!fault && !external) {
        // A local LPD veto does not erase the engine's SOC or connector hysteresis.
        auto sample = [&](unsigned pct, int mc) {
            c.updated_ms += 2000; ++c.seq;
            h.pack[0].socPct = pct;
            h.connector(0,0,mc,c.updated_ms,c.updated_ms+5);
            h.connector(1,0,28000,c.updated_ms,c.updated_ms+5);
            auto denied = policy.evaluate(c,port,b,h,c.updated_ms+10,100,0,false);
            assert(!denied.safe && !strcmp(denied.reason,"liquid"));
            policy.invalidate(); // same local veto as reportPolicy
            Report current(policy);
            assert(current.fields==5);
            return current;
        };
        assert(!sample(80,27000).charge);
        assert(!sample(79,27000).charge);
        assert(sample(75,27000).charge);
        assert(sample(75,60000).icl==100);
        assert(sample(75,55000).icl==100);
        assert(sample(75,49999).icl==1500);
    }
    if (fault==1 && !external) {
        // A high bus leaves PianoPower waiting for a return to 5 V.
        // With no voltage writer its transition ceiling remains binding.
        auto run = [&](unsigned uv, unsigned ma) {
            b.uv = uv;
            b.icl = b.aicl = ma;
            c.updated_ms += 2000; ++c.seq;
            return policy.evaluate(c,port,b,h,c.updated_ms+10,ma,0,false);
        };
        assert(!strcmp(run(6000000,100).reason,"bus"));
        auto limited = run(5000000,100);
        assert(limited.safe && limited.ceiling==500 && Report(policy).icl==500);
        auto veto = run(5000000,1000);
        assert(!veto.safe && !veto.next && !strcmp(veto.reason,"model"));
    }
    c.stage_unmapped = external;
    assert(!policy.retire(c,c.updated_ms+50,true));
    for (unsigned event=0; event<10; ++event) {
        auto copy = policy;
        auto changed = c;
        switch (event) {
            case 0: ++changed.generation; break;
            case 1: ++changed.seq; break;
            case 2: changed.stage = Sm8750ContractStatus; break;
            case 3: changed.valid = changed.stage_unmapped = 0; break;
            case 4: changed.connector_event = 1; break;
            case 5: changed.wanted = 1; break;
            case 6: changed.notify_pending = 1; break;
            case 7: changed.linked = 0; break;
        }
        assert(copy.retire(changed,c.updated_ms+(event==8 ? 5000 : 50),event!=9));
        Report retired(copy);
        assert(!retired.fields && !retired.grouped && !copy.retire(changed,c.updated_ms+5001,false));
    }
    c.notify_pending = 1;
    assert(!policy.evaluate(c,port,b,h,311,100,0,false,raw).safe);
    assert(!Report(policy).fields && !Report(policy).grouped);
}
}

int main() {
    for (bool external : {false,true}) for (unsigned fault=0; fault<=10; ++fault) compare(external,fault);
}
