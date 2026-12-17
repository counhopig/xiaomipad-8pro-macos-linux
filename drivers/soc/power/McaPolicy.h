// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, db63836ae7da5cd70731462f93905010d8fcd364
// Strict 5 V PianoPower buck decisions inside the local ICL envelope. No PD requests.
#pragma once
#include "Bq27z561Gauge.h"
#include "ChargeContract.h"
#include "UsbcPan.h"
#include "PianoCharging/PianoPower/ChargePolicy.h"
#include "PianoCharging/PianoPower/GaugeAlerts.h"

namespace erhaipower {
enum class McaMode { Off, Observe, Active };
inline McaMode mcaMode(const char *args) {
    constexpr char key[] = "piano-power-policy", observe[] = "=observe";
    constexpr size_t n = sizeof(key)-1;
    McaMode mode = McaMode::Off;
    while (args && *args) {
        while (*args == ' ' || *args == '\t') ++args;
        const char *begin = args;
        while (*args && *args != ' ' && *args != '\t') ++args;
        size_t len = args - begin;
        if (len < n || __builtin_memcmp(begin,key,n) || (len > n && begin[n] != '=')) continue;
        if (mode != McaMode::Off) return McaMode::Off;
        if (len == n+sizeof(observe)-1 && !__builtin_memcmp(begin+n,observe,sizeof(observe)-1))
            mode = McaMode::Observe;
        else if (len == n+2 && begin[n+1] == '1') mode = McaMode::Active;
        else return McaMode::Off;
    }
    return mode;
}

struct McaReadings {
    uint32_t uv, ua, icl, aicl, type, verify, lpd, wet, status, enable, suspend, aiclOn, tbat, otg, fv;
    uint32_t lpdControl = 0, lpdUart = 0;
    bool hasLpdControl = false, hasLpdUart = false;
};
struct McaProtection {
    bq27z561::GaugeReading pack[2];
    bool alertsClear[2], connectorCool[2], pumpOff;
    pianopower::GaugeAlerts alerts;
    bool thermistor[2];
    int32_t deciC[2];
    template<class Put>
    void reportGuards(const McaReadings &m, Put put) const {
        put("LpdEnableRaw",m.lpd); put("LpdStatusRaw",m.wet);
        if (m.hasLpdControl) put("LpdControlRaw",m.lpdControl);
        if (m.hasLpdUart) put("LpdUartControlRaw",m.lpdUart);
        put("TypeRaw",m.type); put("VerifyRaw",m.verify); put("OtgRaw",m.otg);
        put("FvRaw",m.fv); put("TbatRaw",m.tbat);
        put("PumpOff",pumpOff);
        put("AlertsClearA",alertsClear[0]); put("AlertsClearB",alertsClear[1]);
        put("ConnectorCoolA",connectorCool[0]); put("ConnectorCoolB",connectorCool[1]);
    }
    template<class Bus>
    void checkAlerts(Bus &bus, unsigned i, uint8_t address) {
        if (!bus.read(address,0x72,&alerts.isc[i],1)) alerts.valid |= 2u << (2*i);
        if (!bus.read(address,0x70,&alerts.soa[i],1)) alerts.valid |= 4u << (2*i);
    }
    void finishAlerts(uint32_t &latched) {
        // Keep confirmed faults across unreadable samples. Permission to
        // raise the input always requires all four fresh, recognized fields.
        alerts.alarms = latched;
        alerts.sampled(alerts.valid);
        latched = alerts.alarms;
        for (unsigned i=0; i<2; ++i) {
            const unsigned mask = 6u << (2*i);
            alertsClear[i] = (alerts.valid & mask) == mask && !(latched & mask);
        }
    }
    void connector(unsigned i, int result, int32_t mc, uint64_t at, uint64_t now) {
        thermistor[i] = !result && at && now >= at && now-at <= 3000;
        if (thermistor[i]) deciC[i] = mc >= 0 ? mc/100 : int32_t((int64_t(mc)-99)/100);
        connectorCool[i] = cool(result,mc,at,now);
    }
    static bool cool(int result, int32_t mc, uint64_t at, uint64_t now) {
        // Same 3 s freshness window as ErhaiPump.cpp for both thermistors.
        return !result && at && now >= at && now-at <= 3000 && mc >= 0 && mc < 50000;
    }
};
struct McaDecision {
    const char *reason;
    unsigned ceiling = 0, next = 0;
    bool safe = false, fault = false;
    unsigned fixed9Object = 0, fixed9Ma = 0; // Advertisement only, never a current grant.
    unsigned demandMinMa = 0; // Only on a demand hold, with the corresponding bus sample.
    // With AICL disabled a weak source can recover as soon as the vote is
    // removed. Never enter a cycle of raising, sagging and retrying.
    static McaDecision inhibit(const char *reason) { return {reason,0,0,false,true}; }
};
class McaPolicy {
    bool primed = false, held = false;
    uint32_t generation = 0, seq = 0, limit = 0;
    uint64_t since = 0, last = 0;

    // The same worker owns the imported state, its scratch space and the only
    // ICL writer. No codec, ACK path or planned writes from PianoPower here.
    PianoChargeState buck{};
    PianoChargeInput x{};
    PianoChargePlan plan{};
    bool live = false;
    enum class Report { None, Controls, UnmappedControls, Model };
    Report report = Report::None;
    uint32_t reportSeq = 0, groupedMa = 0;

    void decide(const Sm8750ChargeContract &c, const McaReadings &m, const McaProtection &h,
                uint64_t now, unsigned target, bool stop, const uint32_t (*raw)[3]) {
        // ChargeLink::fill for the worker's completed PD sample. Use the
        // narrower contract generation for both epochs. A relink always advances it.
        live = true;
        report = Report::Model;
        x.now_ms = now;
        x.valid |= PIANO_CHG_IN_BUS | PIANO_CHG_IN_IBUS | PIANO_CHG_IN_TYPE | PIANO_CHG_IN_ICL |
                   PIANO_CHG_IN_ENABLE | PIANO_CHG_IN_FV | PIANO_CHG_IN_VERIFY | PIANO_CHG_IN_STATUS |
                   PIANO_CHG_IN_HW_AICL | PIANO_CHG_IN_TBAT | PIANO_CHG_IN_AICL | PIANO_CHG_IN_GAUGES |
                   PIANO_CHG_IN_TYPEC | PIANO_CHG_IN_PDOS;
        x.bus_mv = m.uv/1000; x.ibus_ma = m.ua/1000;
        x.type = m.type; x.icl_ma = m.icl; x.enable = m.enable; x.fv_raw = m.fv; x.verify = m.verify;
        x.chgr_status = m.status; x.hw_aicl = m.aiclOn; x.tbat_c = m.tbat; x.aicl_ma = m.aicl;
        x.typec_source = 1; x.rp_ma = 500; // ChargeLink's UCSI PD fallback, never used as a grant.
        if (raw) {
            x.valid |= PIANO_CHG_IN_PD_UNMAPPED;
            x.rdo_object = c.rdo >> 28;
            for (unsigned i=0; i<7; ++i) {
                for (unsigned j=0; j<3; ++j) x.pdo[i][j] = raw[i][j];
                if (raw[i][0]) x.pdos = i+1;
            }
        }
        const auto &a = h.pack[0], &b = h.pack[1];
        x.soc_max_pct = a.socPct > b.socPct ? a.socPct : b.socPct;
        x.soc_min_pct = a.socPct < b.socPct ? a.socPct : b.socPct;
        x.vbat_max_mv = a.voltageMv > b.voltageMv ? a.voltageMv : b.voltageMv;
        x.t_warm_dc = a.tempDeciC > b.tempDeciC ? a.tempDeciC : b.tempDeciC;
        x.t_cool_dc = a.tempDeciC < b.tempDeciC ? a.tempDeciC : b.tempDeciC;
        x.ibat_ma = a.currentMa + b.currentMa;
        x.gauge_ms = c.updated_ms; // conservative lower bound, before either I2C transaction
        if (a.fullMah > 0 && a.fullMah < 0xffff && b.fullMah > 0 && b.fullMah < 0xffff &&
            a.remainingMah >= 0 && b.remainingMah >= 0 &&
            a.remainingMah <= a.fullMah && b.remainingMah <= b.fullMah) {
            x.valid |= PIANO_CHG_IN_RAW_SOC;
            x.raw_soc_bp = (a.remainingMah+b.remainingMah)*10000/(a.fullMah+b.fullMah);
        }
        if (h.thermistor[0]) { x.valid |= PIANO_CHG_IN_CONN1; x.t_conn1_dc = h.deciC[0]; }
        if (h.thermistor[1]) { x.valid |= PIANO_CHG_IN_CONN2; x.t_conn2_dc = h.deciC[1]; }
        if (h.pumpOff) x.safety |= PIANO_CHG_SAFE_CP_OFF;
        if (h.alertsClear[0] && h.alertsClear[1]) x.safety |= PIANO_CHG_SAFE_DTPT;
        if (h.alerts.active()) x.faults |= 2;
        // The upstream model tests only the status bit. Execution separately requires an enabled detector.
        if (!m.wet) x.safety |= PIANO_CHG_SAFE_LPD_DRY;
        else x.faults |= 1;
        PianoChargeConfig cfg;
        piano_charge_config_default(&cfg);
        cfg.writes = cfg.kick = 0;
        cfg.strict_contract = 1;
        cfg.admin_stop = stop;
        // ChargeControls admits 55..100 or the default. A configuration refusal cannot authorize a step.
        if (piano_charge_config_limit(&cfg,1,target,0)) cfg.admin_stop = 1;
        piano_charge_decide(&cfg,&x,&buck,&plan);
    }

    static bool busInRange(const McaReadings &m, unsigned expected, unsigned cap) {
        // vSafe5V and one 500 mA step at most on the initial 100 mA
        // request (394 mA measured). No inference of a hardware floor.
        const unsigned maxMa = expected == 100 ? 500 : expected + 50;
        return m.uv >= 4750000 && m.uv <= 5500000 && m.ua && m.ua <= maxMa*1000 && (!cap || m.ua <= cap*1000);
    }

    // On OS4 the producer of McaSource::kPdos appends filtered PPS ranges first,
    // then fixed supplies. Neither the index nor the count is a wire
    // position. Bound the upstream 5 V estimate without creating a PDO.
    unsigned grouped5v(const Sm8750ChargeContract &c, const McaReadings &m, unsigned expected) const {
        if (!(x.valid & PIANO_CHG_IN_PD_UNMAPPED) || !c.stage_unmapped || c.last_error != SM8750_CONTRACT_RDO ||
            !plan.charge || plan.writes || m.type != PIANO_CHG_T_PPS || m.verify || m.otg || x.pdos < 2) return 0;
        // Accept just one visible range. The OS4 filter excludes <500 mA
        // and >11 V. Require exact 100 mV/50 mA PPS and 50 mV/10 mA fixed units.
        const auto &range = x.pdo[0];
        if (range[0] < 3300 || range[0] > 5000 || range[1] < 5000 || range[0] >= range[1] ||
            range[1] > 11000 || range[0]%100 || range[1]%100 ||
            range[2] < 500 || range[2] > 5000 || range[2]%50 || x.pdo[1][0] != 5000) return 0;
        unsigned lastMv = 0;
        for (unsigned i = 1; i < x.pdos; ++i) {
            const auto &p = x.pdo[i];
            if (p[0] != p[1] || p[0] <= lastMv || p[0] > 21000 || p[0]%50 ||
                p[2] < 100 || p[2] > 5000 || p[2]%10) return 0;
            lastMv = p[0];
        }
        // USB PD SPR PPS RDO. Only allow USB communications and no-suspend
        // flags. Exclude positions occupied by visible fixed supplies. At
        // 5000 mV the fixed interpretation would have operating code 125
        // and a maximum of at most 100 (5000 mA / 50), so cannot apply.
        const uint32_t r = c.rdo;
        unsigned ma = (r&127u)*50;
        if ((r>>28) < x.pdos || (r>>28) > 7 || (r & ((3u<<26)|(7u<<21)|(3u<<7))) ||
            ((r>>9)&4095u)*20 != 5000 || !ma || ma > range[2]) return 0;
        if (ma > x.pdo[1][2]) ma = x.pdo[1][2];
        if (ma > 1500) ma = 1500;
        if (ma > plan.icl_ma) ma = plan.icl_ma;
        return busInRange(m,expected,ma) ? ma : 0;
    }

    // ChargePolicy.c: piano_charge_pdo_5v_ma and the stage A PD cap.
    // Also bound it by the selected object's *operating* current.
    unsigned ceiling(const Sm8750ChargeContract &c, unsigned &object, unsigned &rating) {
        Sm8750ContractDecoded d{};
        if ((c.rdo & (3u<<26)) || !sm8750_contract_decode(c.source_pdo,c.pdos,c.rdo,&d) ||
            d.mv != 5000 || d.mv != c.mv || d.ma != c.ma || d.source_ma != c.source_ma) return 0;
        x.contract_generation = x.contract_link_generation = c.generation;
        x.contract_mv = d.mv; x.contract_ma = d.ma;
        x.contract_protocol = d.protocol; x.contract_object = d.object;
        x.pdos = c.pdos;
        unsigned ma = d.ma < 1500 ? d.ma : 1500;
        for (unsigned i = 0; i < c.pdos; ++i) {
            uint32_t p = c.source_pdo[i];
            if (!p) continue;
            unsigned lo, hi, available;
            if (!(p >> 30)) {
                lo = hi = ((p>>10)&1023u)*50;
                available = (p&1023u)*10;
                // McaSource preserves source positions (including holes)
                // and accepts only strictly increasing fixed voltages.
                if (lo == 9000) { object = i+1; rating = available; }
            } else if (p >> 28 == 12) {
                lo = ((p>>8)&255u)*100;
                hi = ((p>>17)&255u)*100;
                available = (p&127u)*50;
            } else return 0;
            x.pdo[i][0] = lo; x.pdo[i][1] = hi; x.pdo[i][2] = available;
            if (lo < hi && lo <= 9000 && hi >= 9000 && available > x.pps9_ma) {
                x.pps9_object = i+1; x.pps9_ma = available;
            }
            if (lo <= 5000 && hi >= 5000 && available < ma) ma = available;
        }
        x.valid |= PIANO_CHG_IN_CONTRACT | PIANO_CHG_IN_SOURCE;
        x.fixed9_object = object; x.fixed9_ma = rating;
        return ma;
    }
public:
    template<class Put>
    void reportModel(Put put) const {
        if (report != Report::Model) return;
        put("ModelIclMa",plan.icl_ma); put("ModelFccMa",plan.fcc_ma);
        put("ModelCharge",plan.charge); put("ModelWhyOff",plan.why_off);
        if (groupedMa) put("Grouped5vMa",groupedMa);
        put("ModelUnmapped",!!(x.valid & PIANO_CHG_IN_PD_UNMAPPED));
    }
    // A local veto ends the ramp sample, not the model's temperature or SOC holds.
    void invalidate() { primed = false; }
    void resetLink() { primed = live = false; clearReport(); } // Keep the independent high-pack latch.
    bool hasReport() const { return report != Report::None; }
    void clearReport() { report = Report::None; }
    bool retire(const Sm8750ChargeContract &c, uint64_t now, bool current) {
        if (!hasReport()) return false;
        const bool source = report == Report::UnmappedControls ?
            (!c.valid && c.rdo && c.last_error == SM8750_CONTRACT_RDO) :
            (x.valid & PIANO_CHG_IN_PD_UNMAPPED) ? (!c.valid && c.stage_unmapped) :
            (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE);
        if (current && source && c.seq == reportSeq && c.generation == x.generation && c.linked &&
            c.connected && c.sink && c.pd && !c.quarantined && !c.connector_event &&
            c.stage == Sm8750ContractIdle && !c.wanted && !c.wire && !c.in_flight &&
            sm8750_contract_status_fresh(&c,now) && now-c.updated_ms < 5000) return false;
        clearReport();
        return true;
    }
    // Latch a high pack even if the other pack or the PD sample is missing.
    // Only a complete subsequent review can clear a hold.
    void recordSoc(const McaProtection &h, unsigned userLimit) {
        const unsigned target = userLimit && userLimit < 80 ? userLimit : 80;
        for (const auto &p : h.pack)
            if (p.ok && unsigned(p.socPct) >= target) held = true;
    }
    McaDecision evaluate(const Sm8750ChargeContract &c, const UsbcPanState &port, const McaReadings &m,
                         const McaProtection &h, uint64_t now, unsigned expected, unsigned userLimit, bool stop,
                         const uint32_t (*unmapped)[3] = nullptr) {
        recordSoc(h,userLimit);
        // Local age limit: one normal 5 s gauge period, across missing observations.
        const bool consecutive = primed && c.generation == generation && expected == limit &&
                                 now >= last && now-last <= 5000;
        primed = false;
        clearReport();
        if (!live || x.generation != c.generation || now-x.now_ms > 5000) piano_charge_init(&buck);
        live = false;
        x = {};
        x.generation = c.generation;
        reportSeq = c.seq;
        // Guard words can be published even when no model input exists.
        if (m.hasLpdControl || m.hasLpdUart)
            report = c.valid ? Report::Controls : Report::UnmappedControls;
        unsigned target = userLimit && userLimit < 80 ? userLimit : 80;
        unsigned highest = 0;
        for (const auto &p : h.pack) {
            // SLUUC54C 12.1.6: INIT=1 means initialization is still active.
            if (!p.ok || bq27z561::hasSentinel(p) || (p.status & bq27z561::kStatusInit)) return McaDecision::inhibit("pack");
            if (unsigned(p.socPct) > highest) highest = unsigned(p.socPct);
        }
        // A stop, SOC hold or transient change of charger type may
        // coincide with a fault. Evaluate every hard veto first so that
        // clearing the temporary condition cannot re-arm a failed step.
        const bool status = c.generation && c.linked && c.connected && c.sink && c.pd && !c.quarantined && !c.connector_event &&
            sm8750_contract_status_fresh(&c,now) && c.stage == Sm8750ContractIdle &&
            !c.wanted && !c.wire && !c.in_flight && now-c.updated_ms < 1000;
        const bool source = status && sm8750_contract_fresh(&c,now) && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE;
        unsigned object = 0, rating = 0;
        unsigned cap = source ? ceiling(c,object,rating) : 0;
        if (cap || (status && !c.valid && unmapped)) decide(c,m,h,now,target,stop,cap ? nullptr : unmapped);
        groupedMa = report == Report::Model ? grouped5v(c,m,expected) : 0;
        if (m.lpd != 1 || m.wet) return McaDecision::inhibit("liquid");
        if (m.enable != 1 || m.suspend || m.status < 1 || m.status > 3) return McaDecision::inhibit("charger");
        if (!h.pumpOff) return McaDecision::inhibit("pump");
        for (unsigned i = 0; i != 2; ++i) {
            const auto &p = h.pack[i];
            // BatteryStatus TCA (bit 14), FC and FD. Never replace a failed read with a previous sample.
            // PianoPower fv_in_force, capped at the unmodified firmware default.
            // Never assume a 4480 mV float or change it. Retain the 30 mV restart margin.
            if (!m.fv || m.fv > 5360 || p.voltageMv > int((m.fv > 5200 ? 5200 : m.fv)+3600)/2-30)
                return McaDecision::inhibit("pack");
            if (!h.alertsClear[i] || (p.status & ((1u<<14)|bq27z561::kStatusFc|bq27z561::kStatusFd))) return McaDecision::inhibit("alarm");
            if (!h.connectorCool[i]) return McaDecision::inhibit("connector");
            if (p.tempDeciC < 150 || p.tempDeciC >= 420 || m.tbat < 15 || m.tbat >= 42) return McaDecision::inhibit("temperature");
        }
        if (expected != 100 && expected != 500 && expected != 1000 && expected != 1500) return McaDecision::inhibit("limit");
        if (m.icl != expected || m.aicl != expected || m.aiclOn > 1) return McaDecision::inhibit("limit");
        if (!busInRange(m,expected,cap)) return McaDecision::inhibit("bus");
        if (stop) return {"stop"};
        if (!source) return {"source"};
        if (!c.initialized || (c.enabled & 0xd8050000u) != 0xd8050000u || !port.subscribed ||
            port.enable || port.pending || port.in_flight) return {"notifications"};
        if (!cap || cap < expected || m.type < 10 || m.type > 12 || m.verify || m.otg) return {"contract"};
        if (held && highest+5 > target) return {"hold"};
        if (!plan.charge || !plan.fcc_ma || plan.writes || plan.icl_ma < expected) return {"model"};
        if (plan.icl_ma < cap) cap = plan.icl_ma;
        held = false;
        auto eligible = [&](const char *reason, unsigned next = 0) {
            return McaDecision{reason,cap,next,true,false,object,rating};
        };
        primed = true;
        if (consecutive && seq == c.seq) return eligible("duplicate");
        seq = c.seq; generation = c.generation; limit = expected; last = now;
        if (!consecutive) { since = now; return eligible("sample"); }
        unsigned next = expected == 100 ? 500 : expected + 500;
        if (next > cap) return eligible("ceiling");
        // ChargePolicy.c ramp: two fresh decisions, 10 s under each raised
        // limit and demand within max(100 mA, one eighth) of that limit.
        if (expected > 100 && now-since < 10000) return eligible("settling");
        const unsigned slack = expected/8 > 100 ? expected/8 : 100;
        const unsigned minimum = expected-slack > 100 ? expected-slack : 100;
        if (m.ua/1000 < minimum) {
            auto wait = eligible("demand");
            wait.demandMinMa = minimum;
            return wait;
        }
        return eligible("step",next);
    }
};
}
