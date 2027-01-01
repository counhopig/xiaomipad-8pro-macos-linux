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

namespace pianopower {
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
// 0x2007 encodes 2 * mV - 3600 (ChargePolicy.h). The 30 mV restart
// margin applies to reduced thermal floats only. During normal CV allow
// 20 mV of sampling tolerance below the absolute cell ceiling.
inline bool packFloatSafe(const McaReadings &m, int voltageMv, bool &thermal) {
    if (!m.fv || m.fv > 5360) return false;
    const int fvMv = int(m.fv + 3600) / 2;
    if (voltageMv > fvMv + 20 || voltageMv >= 4520) return false;
    if (m.fv <= 4520 && voltageMv > fvMv - 30) thermal = true;
    return true;
}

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
        // Same 3 s freshness window as PianoPump.cpp for both thermistors.
        return !result && at && now >= at && now-at <= 3000 && mc >= 0 && mc < 50000;
    }
};
enum class HvKind : uint8_t { None, FixedPd, FixedPd12, Pps, Qc };
inline const char *hvKindName(HvKind k) {
    switch (k) {
        case HvKind::Pps: return "pps";
        case HvKind::FixedPd12: return "fixed12";
        case HvKind::FixedPd: return "fixed";
        case HvKind::Qc: return "qc";
        default: return "5v";
    }
}
inline uint32_t encodePpsWord(unsigned mv, unsigned ma) {
    return ((mv / 20u) << 16) | ((ma / 50u) & 0xffffu);
}

enum class BusFault : uint8_t { None, OverVoltage, OverCurrent, SourceCurrent, UnderVoltage, ZeroCurrent };
inline const char *busFaultName(BusFault fault) {
    switch (fault) {
        case BusFault::OverVoltage: return "overvoltage";
        case BusFault::OverCurrent: return "overcurrent";
        case BusFault::SourceCurrent: return "source-current";
        case BusFault::UnderVoltage: return "undervoltage";
        case BusFault::ZeroCurrent: return "zero-current";
        default: return "none";
    }
}

struct McaDecision {
    const char *reason;
    unsigned ceiling = 0, next = 0;
    bool safe = false, fault = false;
    unsigned fixed9Object = 0, fixed9Ma = 0;
    unsigned fixed12Object = 0, fixed12Ma = 0;
    unsigned demandMinMa = 0; // Only on a demand hold, with the corresponding bus sample.
    HvKind askHvKind = HvKind::None;
    uint32_t ppsWord = 0;
    unsigned pps9Ma = 0;
    bool hvActive = false;
    unsigned fcc = 0;
    bool wantBypass = false;
    // An accepted buck write can wait behind a scalar read. A new decision gets no old vote.
    bool buckOffered = false;
    const char *bypassReason = nullptr;
    bool floorMismatch = false;
    BusFault busFault = BusFault::None;
    bool transientBus = false, fresh = false;
    bool thermalBypass() const { return bypassReason && !__builtin_strcmp(bypassReason, "thermal"); }
    bool askHv() const { return askHvKind != HvKind::None; }
    bool mustWithdraw(bool transition, bool interrupted) const {
        if (interrupted || fault) return true;
        if (safe) return false;
        return !transition || (reason && (!__builtin_strcmp(reason, "temperature") || !__builtin_strcmp(reason, "stop")));
    }
    // With AICL disabled a weak source can recover as soon as the vote is
    // removed. Never enter a cycle of raising, sagging and retrying.
    static McaDecision inhibit(const char *reason) { return {reason,0,0,false,true}; }
};
// Count thermal policy transitions separately from the firmware readings.
// An RDO renegotiation changes contract generation without changing sources.
struct McaThermalHistory {
    struct Source {
        uint64_t elapsed = 0, since = 0;
        unsigned entries = 0, exits = 0, enable = 0, status = 0;
        int peakDeciC = 0;
        bool sampled = false, havePeak = false, holding = false, pd = false;

        uint64_t duration(uint64_t now) const {
            return elapsed + (holding && now >= since ? now - since : 0);
        }
    } current, previous;

    void observe(uint64_t now, const Sm8750ChargeContract &c) {
        if (!c.status_valid || !current.sampled) return;
        if (c.connected && c.sink && current.pd == bool(c.pd)) return;
        previous = current;
        previous.elapsed = current.duration(now);
        previous.holding = false; // Detach closes the interval without claiming a cool recovery.
        current = {};
    }
    void sample(uint64_t now, const Sm8750ChargeContract &c, const McaReadings &m, const McaProtection &h) {
        observe(now, c);
        if (!c.status_valid || !c.connected || !c.sink) return;
        current.sampled = true;
        current.pd = c.pd;
        current.enable = m.enable;
        current.status = m.status;
        for (const auto &p : h.pack) {
            if (!p.ok || bq27z561::hasSentinel(p) || (p.status & bq27z561::kStatusInit)) continue;
            if (!current.havePeak || p.tempDeciC > current.peakDeciC) current.peakDeciC = p.tempDeciC;
            current.havePeak = true;
        }
    }
    void review(uint64_t now, const McaDecision &d) {
        if (!current.sampled || !d.safe || current.holding == d.thermalBypass()) return;
        if (current.holding) {
            current.elapsed = current.duration(now);
            ++current.exits;
        } else {
            current.since = now;
            ++current.entries;
        }
        current.holding = d.thermalBypass();
    }
};

class McaPolicy {
    bool primed = false, held = false, thermalHold = false, manualBypassLow = false;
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
        cfg.source_max = 1;
        cfg.hv = 1;
        cfg.admin_stop = stop;
        // ChargeControls admits 55..100 or the default. A configuration refusal cannot authorize a step.
        if (piano_charge_config_limit(&cfg,1,target,0)) cfg.admin_stop = 1;
        piano_charge_decide(&cfg,&x,&buck,&plan);
    }

    static BusFault busFault(const McaReadings &m, unsigned expected, unsigned cap, bool hvActive, bool hvSettling,
                           bool allowZeroCurrent = false, unsigned targetMv = 9000) {
        // vSafe5V (4.50..5.50 V), 9 V (7.80..10.20 V), or 12 V fixed PD (10.80..13.20 V), or settle window.
        const unsigned maxMa = expected == 100 ? 500 : expected + 350;
        const unsigned capMa = cap ? cap + 350 : 0;
        const bool is12 = targetMv == 12000;
        const bool vOk = hvSettling ? (m.uv >= 4500000 && m.uv <= (is12 ? 13200000u : 10200000u)) :
                         hvActive   ? (is12 ? (m.uv >= 10800000 && m.uv <= 13200000) : (m.uv >= 7800000 && m.uv <= 10200000)) :
                                      (m.uv >= 4500000 && m.uv <= 5500000);
        if (!vOk && m.uv >= 4500000) return BusFault::OverVoltage;
        if (m.ua > maxMa*1000) return BusFault::OverCurrent;
        if (capMa && m.ua > capMa*1000) return BusFault::SourceCurrent;
        if (!vOk) return BusFault::UnderVoltage;
        if (!allowZeroCurrent && !m.ua) return BusFault::ZeroCurrent;
        return BusFault::None;
    }
    static bool busInRange(const McaReadings &m, unsigned expected, unsigned cap, bool active, bool settling,
                           bool allowZero, unsigned targetMv) {
        return busFault(m, expected, cap, active, settling, allowZero, targetMv) == BusFault::None;
    }

    static unsigned fixedOfferMa(HvKind kind, unsigned fixed9, unsigned fixed12) {
        if (kind == HvKind::FixedPd12) return fixed12 < 1500u ? fixed12 : 1500u;
        return fixed9 < 1600u ? fixed9 : 1600u;
    }

    // On OS4 the producer of McaSource::kPdos appends filtered PPS ranges first,
    // then fixed supplies. Extract safe 5 V fixed, 9 V fixed, 12 V fixed, and 9 V PPS ratings.
    unsigned groupedOffer(const Sm8750ChargeContract &c, const McaReadings &m, unsigned expected,
                          bool hvActive, bool hvSettling, HvKind activeKind,
                          unsigned &fixed9Ma, unsigned &fixed12Ma, unsigned &pps9Ma, bool &has5v,
                          bool allowZeroCurrent = false) const {
        const bool bypassOff = !plan.charge && (plan.why_off == PIANO_CHG_OFF_LIMIT ||
                                                plan.why_off == PIANO_CHG_OFF_HOT ||
                                                plan.why_off == PIANO_CHG_OFF_COLD ||
                                                plan.why_off == PIANO_CHG_OFF_FIRMWARE);
        if (!(x.valid & PIANO_CHG_IN_PD_UNMAPPED) || !c.pd || !c.unmapped || c.last_error != SM8750_CONTRACT_RDO ||
            (!plan.charge && !bypassOff) || plan.writes ||
            (m.type != PIANO_CHG_T_TYPEC && (m.type < PIANO_CHG_T_PD || m.type > PIANO_CHG_T_PD_VERIFY)) ||
            m.verify || m.otg || !x.pdos) return 0;
        // OS4 0x21012 lists zero or more PPS ranges followed by fixed supplies.
        unsigned fixed5Ma = 0, fixed9 = 0, fixed12 = 0, pps9 = 0;
        for (unsigned i = 0; i < x.pdos; ++i) {
            const auto &p = x.pdo[i];
            if (!p[0] || p[0] < 3300 || p[1] < p[0] || p[1] > 21000 || !p[2] || p[2] > 6350) continue;
            if (p[0] == p[1]) {
                if (p[0]%50 || p[2] < 100 || p[2] > 5000 || p[2]%10) continue;
                if (p[0] == 5000 && !fixed5Ma) fixed5Ma = p[2];
                if (p[0] == 9000 && !fixed9) fixed9 = p[2];
                if (p[0] == 12000 && !fixed12) fixed12 = p[2];
            } else if (p[0] <= 9000 && p[1] >= 9000 && p[2] >= 1000) {
                unsigned ma = p[2] > 6000u ? 6000u : p[2];
                if (ma > pps9) pps9 = ma;
            }
        }
        if (!fixed5Ma) return 0;
        has5v = true;
        fixed9Ma = fixed9;
        fixed12Ma = fixed12;
        pps9Ma = pps9;
        if (hvActive) {
            if (activeKind == HvKind::Pps) {
                if (!pps9) return 0;
                unsigned ma = pps9 < 2500u ? pps9 : 2500u;
                return busInRange(m, expected, ma, true, false, allowZeroCurrent, 9000) ? ma : 0;
            }
            const unsigned ma = fixedOfferMa(activeKind, fixed9, fixed12);
            const unsigned mv = activeKind == HvKind::FixedPd12 ? 12000u : 9000u;
            return ma && busInRange(m, expected, ma, true, false, allowZeroCurrent, mv) ? ma : 0;
        }
        const unsigned settleMv = activeKind == HvKind::FixedPd12 ? 12000u : 9000u;
        unsigned ma = fixed5Ma < 3000u ? fixed5Ma : 3000u;
        return busInRange(m, expected, ma, false, hvSettling, allowZeroCurrent, settleMv) ? ma : 0;
    }

    // ChargePolicy.c: 5 V fixed, 9 V fixed PD (1600 mA), 12 V fixed PD (1500 mA / 18 W Buck-only), and 9 V PPS buck (2500 mA).
    unsigned ceiling(const Sm8750ChargeContract &c, HvKind activeKind,
                     unsigned &object, unsigned &rating, unsigned &object12, unsigned &rating12,
                     unsigned &pps9Ma, bool &has5v, unsigned &contractMv) {
        Sm8750ContractDecoded d{};
        if ((c.rdo & (3u<<26)) || !sm8750_contract_decode(c.source_pdo,c.pdos,c.rdo,&d) ||
            (d.mv != 5000 && d.mv != 9000 && d.mv != 12000) || d.mv != c.mv || d.ma != c.ma || d.source_ma != c.source_ma) return 0;
        contractMv = d.mv;
        x.contract_generation = x.contract_link_generation = c.generation;
        x.contract_mv = d.mv; x.contract_ma = d.ma;
        x.contract_protocol = d.protocol; x.contract_object = d.object;
        x.pdos = c.pdos;
        const bool isPps9 = d.mv == 9000 && (activeKind == HvKind::Pps || d.protocol == SM8750_CONTRACT_PPS);
        const unsigned maxCap = d.mv == 12000 ? 1500u : d.mv == 9000 ? (isPps9 ? 2500u : 1600u) : 3000u;
        unsigned ma = d.ma < maxCap ? d.ma : maxCap;
        for (unsigned i = 0; i < c.pdos; ++i) {
            uint32_t p = c.source_pdo[i];
            if (!p) continue;
            unsigned lo, hi, available;
            if (!(p >> 30)) {
                lo = hi = ((p>>10)&1023u)*50;
                available = (p&1023u)*10;
                if (lo == 5000 && available >= 500) has5v = true;
                if (lo == 9000 && !object) { object = i+1; rating = available; }
                if (lo == 12000 && !object12) { object12 = i+1; rating12 = available; }
            } else if (p >> 28 == 12) {
                lo = ((p>>8)&255u)*100;
                hi = ((p>>17)&255u)*100;
                available = (p&127u)*50;
            } else return 0;
            x.pdo[i][0] = lo; x.pdo[i][1] = hi; x.pdo[i][2] = available;
            if (lo < hi && lo <= 9000 && hi >= 9000 && available > x.pps9_ma) {
                x.pps9_object = i+1; x.pps9_ma = available;
            }
            if (d.mv == 5000 && lo <= 5000 && hi >= 5000 && available < ma) ma = available;
            if (d.mv == 9000 && !isPps9 && lo == 9000 && hi == 9000 && available < ma) ma = available;
            if (d.mv == 12000 && lo == 12000 && hi == 12000 && available < ma) ma = available;
        }
        pps9Ma = x.pps9_ma;
        if (isPps9 && pps9Ma && pps9Ma < ma) ma = pps9Ma;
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
    // A status commit advances seq even when its timestamp and generation match.
    bool reviewCurrent(const Sm8750ChargeContract &c, uint32_t generation, uint64_t at, uint64_t now) const {
        return c.seq == reportSeq && c.generation == generation && c.updated_ms == at &&
               !c.quarantined && !c.connector_event && sm8750_contract_status_fresh(&c, now) &&
               (!c.pd || c.valid || c.unmapped);
    }
    bool retire(const Sm8750ChargeContract &c, uint64_t now, bool current) {
        if (!hasReport()) return false;
        const bool source = report == Report::UnmappedControls ?
            (!c.valid && c.rdo && c.last_error == SM8750_CONTRACT_RDO) :
            (x.valid & PIANO_CHG_IN_PD_UNMAPPED) ? (!c.valid && c.unmapped) :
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
        const unsigned target = userLimit >= 55 && userLimit <= 100 ? userLimit : 100;
        for (const auto &p : h.pack)
            if (p.ok && unsigned(p.socPct) >= target) held = true;
    }
    bool isLimitHeld() const { return held; }
    bool isManualBypassLow() const { return manualBypassLow; }
    bool isThermalHold() const { return thermalHold; }
    static bool validExpected(unsigned expected) {
        return expected == 100 || expected == 500 || expected == 1000 || expected == 1200 ||
               expected == 1500 || expected == 1600 || expected == 2000 || expected == 2500 || expected == 3000;
    }
    static unsigned nextRung(unsigned expected, HvKind kind) {
        if (kind == HvKind::FixedPd12) {
            if (expected < 500) return 500;
            if (expected < 1000) return 1000;
            if (expected < 1500) return 1500;
            return 0;
        }
        if (kind == HvKind::FixedPd) {
            if (expected < 500) return 500;
            if (expected < 1000) return 1000;
            if (expected < 1500) return 1500;
            if (expected < 1600) return 1600;
            return 0;
        }
        if (kind == HvKind::Qc) {
            if (expected < 500) return 500;
            if (expected < 1000) return 1000;
            if (expected < 1200) return 1200;
            if (expected < 1500) return 1500;
            if (expected < 1600) return 1600;
            return 0;
        }
        if (kind == HvKind::Pps) {
            if (expected < 500) return 500;
            if (expected < 1000) return 1000;
            if (expected < 1500) return 1500;
            if (expected < 2000) return 2000;
            if (expected < 2500) return 2500;
            return 0;
        }
        if (expected < 500) return 500;
        if (expected < 1000) return 1000;
        if (expected < 1500) return 1500;
        if (expected < 2000) return 2000;
        if (expected < 2500) return 2500;
        if (expected < 3000) return 3000;
        return 0;
    }
    McaDecision evaluate(const Sm8750ChargeContract &c, const UsbcPanState &port, const McaReadings &m,
                         const McaProtection &h, uint64_t now, unsigned expected, unsigned userLimit, bool stop,
                         const uint32_t (*unmapped)[3] = nullptr,
                         bool hvOwned = false, bool hvFailed = false, bool hvSettling = false,
                         HvKind activeKind = HvKind::None, bool ppsFailed = false,
                         bool bypassOwned = false, bool bypassFailed = false, bool manualBypass = false,
                         bool bypassGrace = false, bool hv12Failed = false, bool allowFixed12 = true) {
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
        unsigned target = userLimit >= 55 && userLimit <= 100 ? userLimit : 100;
        unsigned highest = 0, lowest = 100;
        for (const auto &p : h.pack) {
            // SLUUC54C 12.1.6: INIT=1 means initialization is still active.
            if (!p.ok || bq27z561::hasSentinel(p) || (p.status & bq27z561::kStatusInit)) return McaDecision::inhibit("pack");
            if (unsigned(p.socPct) > highest) highest = unsigned(p.socPct);
            if (unsigned(p.socPct) < lowest) lowest = unsigned(p.socPct);
        }
        const unsigned targetMv = activeKind == HvKind::FixedPd12 ? 12000u : 9000u;
        const bool hvActive = hvOwned && !hvSettling &&
            (activeKind == HvKind::FixedPd12 ? (m.uv >= 10800000 && m.uv <= 13200000) :
                                               (m.uv >= 7800000 && m.uv <= 10200000));
        const bool baseStatus = c.generation && c.linked && c.connected && c.sink && !c.quarantined && !c.connector_event &&
            sm8750_contract_status_fresh(&c,now) && c.stage == Sm8750ContractIdle &&
            !c.wanted && !c.wire && !c.in_flight && now-c.updated_ms < 1000;
        const bool pdStatus = baseStatus && c.pd;
        const bool nonPdStatus = baseStatus && !c.pd;
        const bool source = pdStatus && sm8750_contract_fresh(&c,now) && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE;
        unsigned object = 0, rating = 0, object12 = 0, rating12 = 0, pps9Ma = 0, contractMv = 5000;
        bool has5v = false;
        unsigned cap = source ? ceiling(c,activeKind,object,rating,object12,rating12,pps9Ma,has5v,contractMv) : 0;
        const bool bypassTolerant = bypassOwned || bypassGrace;
        if (cap || (pdStatus && !c.valid && unmapped)) decide(c,m,h,now,target,stop,cap ? nullptr : unmapped);
        groupedMa = report == Report::Model ? groupedOffer(c,m,expected,hvActive,hvSettling,activeKind,rating,rating12,pps9Ma,has5v,bypassTolerant) : 0;
        if (!source && groupedMa) cap = groupedMa;
        bool isQcCapable = false;
        if (nonPdStatus && !m.otg && !m.verify) {
            if (m.type == 5) {
                isQcCapable = true;
                cap = 1200u; // DT in_hvdcp = 1200 mA
            } else if (m.type >= 6 && m.type <= 8) {
                isQcCapable = true;
                cap = hvActive && activeKind == HvKind::Qc ? 1600u : 1500u; // DT in_hvdcp3/3p5 = 1600 mA
            } else if (m.type == 3 || m.type == 15) {
                cap = 2000u; // DCP / DCP_B
            } else if (m.type == 2 || m.type == 9) {
                cap = 1500u; // CDP / Type-C
            } else if (m.type == 1 || m.type == 4) {
                cap = 500u;  // SDP / Float
            }
        }
        // OS4 stock firmware ships with en-lpd=0 (LpdEnableRaw=0). Keep real wet-port fault veto.
        if (m.wet) return McaDecision::inhibit("liquid");
        if (m.suspend) return McaDecision::inhibit("charger");
        if (m.enable > 1 || m.status > 8) return McaDecision::inhibit("charger");
        // Outside bypass/transition grace, allow normal SMB charging/taper/full states (1..5);
        // treat transient disable/inhibit states (0, 6..8) or firmware enable=0 as recoverable wait.
        const bool chargerPaused = !bypassTolerant && (m.enable != 1 || m.status < 1 || m.status > 5);
        if (!h.pumpOff) return McaDecision::inhibit("pump");
        bool anyFc = false, thermalFloat = false;
        for (unsigned i = 0; i != 2; ++i) {
            const auto &p = h.pack[i];
            if (!packFloatSafe(m, p.voltageMv, thermalFloat))
                return McaDecision::inhibit("pack");
            if (!h.alertsClear[i] || (p.status & ((1u<<14)|bq27z561::kStatusFd))) return McaDecision::inhibit("alarm");
            if (p.status & bq27z561::kStatusFc) anyFc = true;
            if (!h.connectorCool[i]) return McaDecision::inhibit("connector");
        }
        if (!validExpected(expected)) return McaDecision::inhibit("limit");
        // OS4 AICL status ramps gradually when AiclEnabled=0; verify the 0x2008 ICL readback.
        if (m.icl != expected || m.aiclOn > 1) {
            auto d = McaDecision::inhibit("limit");
            d.floorMismatch = expected == 100 && m.aiclOn <= 1;
            return d;
        }
        // Emergency thermal ceiling (>= 52 C or <= 0 C): withdraw external ICL to 100 mA and restore 0x2003=1.
        bool tempEmergency = m.tbat <= 0 || m.tbat >= 52;
        // JEITA 15..45 C window: outside 15..45 C enters thermal bypass (0x2003=0, keeping external
        // VSYS power so the battery stops charging/discharging and cools down faster), resuming at 17..43 C.
        bool tempOutOfRange = m.tbat < 15 || m.tbat >= 45;
        bool tempRecovered = m.tbat >= 17 && m.tbat <= 43;
        bool tempWarm = m.tbat >= 42;
        for (unsigned i = 0; i != 2; ++i) {
            const auto &p = h.pack[i];
            if (p.tempDeciC <= 0 || p.tempDeciC >= 520) tempEmergency = true;
            if (p.tempDeciC < 150 || p.tempDeciC >= 450) tempOutOfRange = true;
            if (p.tempDeciC < 170 || p.tempDeciC > 430) tempRecovered = false;
            if (p.tempDeciC >= 420) tempWarm = true;
        }
        const auto fault = busFault(m,expected,cap,hvActive,hvSettling,bypassTolerant,targetMv);
        if (fault != BusFault::None) {
            auto d = McaDecision::inhibit("bus");
            d.busFault = fault;
            d.ceiling = cap;
            d.fresh = true;
            d.transientBus = !tempOutOfRange && !thermalFloat && !thermalHold && !chargerPaused &&
                !m.otg && !m.verify && !stop && !bypassTolerant &&
                (fault == BusFault::ZeroCurrent ||
                 (hvSettling && m.uv && m.ua && fault == BusFault::UnderVoltage));
            return d;
        }
        if (tempEmergency) {
            thermalHold = true;
            return {"temperature"};
        }
        if (thermalFloat && (bypassFailed || hvSettling)) return {"temperature"};
        if (chargerPaused) return {"charger"};
        if (tempOutOfRange || thermalFloat) thermalHold = true;
        else if (thermalHold && tempRecovered) thermalHold = false;
        if (stop) return {"stop"};
        if (hvSettling && (!c.linked || !c.connected || !c.sink || m.otg)) return {"source"};
        // The controller owns the fixed request until handback, even if VBUS has fallen back to 5 V.
        const bool fixed = (hvSettling || hvOwned) && (activeKind == HvKind::FixedPd || activeKind == HvKind::FixedPd12);
        if (fixed) {
            if (!pdStatus || (!hvSettling && !hvActive)) return {"source"};
            if (source) {
                if (x.contract_protocol != SM8750_CONTRACT_FIXED || contractMv != targetMv) return {"contract"};
            } else {
                // OS4 grouped rows cannot be indexed by the RDO. During settling cap still describes 5 V.
                const unsigned offered = fixedOfferMa(activeKind, rating, rating12);
                if (offered < cap) cap = offered;
            }
        }
        if (!hvSettling || fixed) {
            if (!source && !groupedMa && !(nonPdStatus && cap)) return {"source"};
            if (!c.initialized || (c.enabled & 0xd8050000u) != 0xd8050000u || !port.subscribed ||
                port.enable || port.pending || port.in_flight) return {"notifications"};
            const bool pdType = m.type == 9 || (m.type >= 10 && m.type <= 12);
            if (!cap || cap < expected || (c.pd && !pdType) || m.verify || m.otg) return {"contract"};
        }
        if (hvSettling) {
            // Wait for VBUS to reach 9 V (8.0..10.0 V) or 12 V (11.0..13.0 V) after HV request.
            const bool arrived = activeKind == HvKind::FixedPd12 ? (m.uv >= 11000000 && m.uv <= 13000000)
                                                                 : (m.uv >= 8000000 && m.uv <= 10000000);
            if (fixed && !arrived) return {"hv-settle"};
            McaDecision d{arrived ? "hv-ready" : "hv-settle", cap ? cap : 500, 0, true, false, object, rating};
            d.fixed12Object = object12;
            d.fixed12Ma = rating12;
            d.hvActive = arrived;
            d.pps9Ma = pps9Ma;
            return d;
        }
        if (anyFc && target == 100) held = true;
        if (held && highest + 5 <= target && !(target == 100 && anyFc)) held = false;
        if (lowest < 20) manualBypassLow = true;
        else if (lowest >= 25) manualBypassLow = false;
        const char *bypassWhy = nullptr;
        if (thermalHold) bypassWhy = "thermal";
        else if (held) bypassWhy = (userLimit >= 55 && userLimit < 100) ? "limit" : "full";
        else if (manualBypass && !manualBypassLow) bypassWhy = "manual";
        const bool wantBypass = bypassWhy != nullptr && !bypassFailed;
        if (bypassWhy && bypassFailed) return {thermalHold ? "temperature" : "hold"};
        if (!wantBypass && !bypassTolerant && c.pd && (!plan.charge || !plan.fcc_ma || plan.writes)) return {"model"};
        unsigned desiredFcc = 0;
        if (hvActive) {
            if (activeKind == HvKind::Pps) desiredFcc = 4000u;
            else if (activeKind == HvKind::Qc) desiredFcc = m.type == 5 ? 2600u : 3600u;
            else desiredFcc = 3000u;
        } else if (expected >= 1500) {
            desiredFcc = 2500u;
        } else if (!c.pd && expected >= 500) {
            desiredFcc = 1500u;
        }
        // In the 42..44.9 C warm band, taper battery charge current without starving bus input.
        if (tempWarm && desiredFcc > 1500u) desiredFcc = 1500u;
        auto eligible = [&](const char *reason, unsigned next = 0, HvKind askKind = HvKind::None, uint32_t ppsW = 0) {
            McaDecision d{reason,cap,next,true,false,object,rating};
            d.fresh = true;
            d.fixed12Object = object12;
            d.fixed12Ma = rating12;
            d.askHvKind = askKind;
            d.ppsWord = ppsW;
            d.pps9Ma = pps9Ma;
            d.hvActive = hvActive;
            d.fcc = thermalHold ? 0 : desiredFcc;
            d.wantBypass = wantBypass;
            d.bypassReason = bypassWhy;
            return d;
        };
        // Only a later review with an acknowledged bypass can grant VSYS headroom.
        if (thermalHold && !bypassOwned) return eligible("thermal");
        primed = true;
        if (consecutive && seq == c.seq) return eligible("duplicate");
        seq = c.seq; generation = c.generation; limit = expected; last = now;
        if (!consecutive) { since = now; return eligible("sample"); }
        // At 5 V / 500 mA barrier, negotiate highest supported HV protocol:
        // 1. 9 V PPS (0x21018, up to 2500 mA buck / 22.5 W; or 2:1 pump when enabled)
        // 2. 12 V Fixed PD (0x21019, 1500 mA / 18 W Buck-only when pump is inactive)
        // 3. 9 V Fixed PD (0x21019, up to 1600 mA / 14.4 W)
        // 4. 9 V HVDCP / QC2 / QC3 / QC3+ (0x2011, 1200 mA QC2 / 1600 mA QC3/3+)
        if (!hvOwned && !bypassOwned && !thermalHold &&
            ((expected == 500 && m.uv >= 4650000) ||
             (c.pd && expected >= 500 && expected <= 1500 && m.uv >= 4400000))) {
            if (c.pd && has5v && pps9Ma >= 1000 && !ppsFailed) {
                unsigned reqMa = pps9Ma < 3000u ? pps9Ma : 3000u;
                reqMa = (reqMa / 50u) * 50u;
                if (reqMa >= 1000u) return eligible("pps-ask", 0, HvKind::Pps, encodePpsWord(9000u, reqMa));
            }
            if (allowFixed12 && c.pd && has5v && rating12 >= 1500 && !hv12Failed) {
                return eligible("hv12-ask", 0, HvKind::FixedPd12);
            }
            if (c.pd && has5v && rating >= 1000 && !hvFailed) {
                return eligible("hv-ask", 0, HvKind::FixedPd);
            }
            if (!c.pd && isQcCapable && !hvFailed) {
                return eligible("qc-ask", 0, HvKind::Qc);
            }
        }
        unsigned next = nextRung(expected, hvActive ? activeKind : HvKind::None);
        if (!next || next > cap) return eligible("ceiling");
        // Settle 1.5 s between higher rungs; avoid sagging on thin cables (4.65 V at 5 V, 8.30 V at 9 V, 11.10 V at 12 V).
        if (expected > 100 && now-since < 1500) return eligible("settling");
        if (!hvActive && expected >= 1000 && m.uv < 4650000) return eligible("vbus-hold");
        if (hvActive && expected >= 500 && m.uv < (activeKind == HvKind::FixedPd12 ? 11100000u : 8300000u)) return eligible("vbus-hold");
        // Demand check: allow stepping up whenever bus current is at least 75% of expected (or >= 400 mA at 500 mA).
        // In power-path bypass, still step up to 1500 mA headroom so CPU/GPU bursts stay on external VSYS without pulling from the battery.
        const bool bypassHeadroom = bypassOwned && expected < 1500u;
        const unsigned slack = expected/4 > 100 ? expected/4 : 100;
        const unsigned minimum = expected > slack ? expected - slack : 100;
        if (!bypassHeadroom && expected > 100 && m.ua/1000 < minimum) {
            auto wait = eligible("demand");
            wait.demandMinMa = minimum;
            return wait;
        }
        return eligible("step",next);
    }
};
}
