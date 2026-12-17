// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, db63836ae7da5cd70731462f93905010d8fcd364
// PD-only subset of PianoPower/ChargePolicy.c and GaugeAlerts.h. No PD requests.
#pragma once
#include "Bq27z561Gauge.h"
#include "ChargeContract.h"
#include "UsbcPan.h"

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
};
struct McaProtection {
    bq27z561::GaugeReading pack[2];
    bool alertsClear[2], connectorCool[2], pumpOff;
    template<class Put>
    void reportGuards(const McaReadings &m, Put put) const {
        put("LpdEnableRaw",m.lpd); put("LpdStatusRaw",m.wet);
        put("TypeRaw",m.type); put("VerifyRaw",m.verify); put("OtgRaw",m.otg);
        put("FvRaw",m.fv); put("TbatRaw",m.tbat);
        put("PumpOff",pumpOff);
        put("AlertsClearA",alertsClear[0]); put("AlertsClearB",alertsClear[1]);
        put("ConnectorCoolA",connectorCool[0]); put("ConnectorCoolB",connectorCool[1]);
    }
    template<class Bus>
    void checkAlerts(Bus &bus, unsigned i, uint8_t address) {
        uint8_t isc = 0, soa = 0;
        alertsClear[i] = !bus.read(address, 0x72, &isc, 1) && isc < 3 &&
                         !bus.read(address, 0x70, &soa, 1) && !soa;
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
    // With AICL disabled a weak source can recover as soon as the vote is
    // removed. Never enter a cycle of raising, sagging and retrying.
    static McaDecision inhibit(const char *reason) { return {reason,0,0,false,true}; }
};
class McaPolicy {
    bool primed = false, held = false;
    uint32_t generation = 0, seq = 0, limit = 0;
    uint64_t since = 0, last = 0;

    // ChargePolicy.c: piano_charge_pdo_5v_ma and the stage A PD cap.
    // Also bound it by the selected object's *operating* current.
    static unsigned ceiling(const Sm8750ChargeContract &c, unsigned &object, unsigned &rating) {
        Sm8750ContractDecoded d{};
        if ((c.rdo & (3u<<26)) || !sm8750_contract_decode(c.source_pdo,c.pdos,c.rdo,&d) ||
            d.mv != 5000 || d.mv != c.mv || d.ma != c.ma || d.source_ma != c.source_ma) return 0;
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
            if (lo <= 5000 && hi >= 5000 && available < ma) ma = available;
        }
        return ma;
    }
public:
    void invalidate() { primed = false; } // A disconnect cannot release the SOC hold.
    // Latch a high pack even if the other pack or the PD sample is missing.
    // Only a complete subsequent review can clear a hold.
    void recordSoc(const McaProtection &h, unsigned userLimit) {
        const unsigned target = userLimit && userLimit < 80 ? userLimit : 80;
        for (const auto &p : h.pack)
            if (p.ok && unsigned(p.socPct) >= target) held = true;
    }
    McaDecision evaluate(const Sm8750ChargeContract &c, const UsbcPanState &port, const McaReadings &m,
                         const McaProtection &h, uint64_t now, unsigned expected, unsigned userLimit, bool stop) {
        recordSoc(h,userLimit);
        // Local age limit: one normal 5 s gauge period, across missing observations.
        const bool consecutive = primed && c.generation == generation && expected == limit &&
                                 now >= last && now-last <= 5000;
        invalidate();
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
        const bool source = c.linked && c.connected && c.sink && c.pd && !c.quarantined && !c.connector_event &&
            sm8750_contract_status_fresh(&c,now) && sm8750_contract_fresh(&c,now) &&
            c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE && c.stage == Sm8750ContractIdle &&
            !c.wanted && !c.wire && !c.in_flight && now-c.updated_ms < 1000;
        unsigned object = 0, rating = 0;
        const unsigned cap = source ? ceiling(c,object,rating) : 0;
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
        // Local guards: USB-C vSafe5V and one 500 mA step at most on the
        // initial 100 mA request (394 mA measured). No inference of a hardware floor.
        unsigned maxMa = expected == 100 ? 500 : expected + 50;
        if (m.uv < 4750000 || m.uv > 5500000 || !m.ua || m.ua > maxMa*1000 || (cap && m.ua > cap*1000))
            return McaDecision::inhibit("bus");
        if (stop) return {"stop"};
        if (!source) return {"source"};
        if (!c.initialized || (c.enabled & 0xd8050000u) != 0xd8050000u || !port.subscribed ||
            port.enable || port.pending || port.in_flight) return {"notifications"};
        if (!cap || cap < expected || m.type < 10 || m.type > 12 || m.verify || m.otg) return {"contract"};
        if (held && highest+5 > target) return {"hold"};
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
        unsigned slack = expected/8 > 100 ? expected/8 : 100;
        if (m.ua < 100000 || m.ua/1000 + slack < expected) return eligible("demand");
        return eligible("step",next);
    }
};
}
