// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, db63836ae7da5cd70731462f93905010d8fcd364
// PianoMca.c OS4 ICL (0x2008), FCC (0x2005), and Fixed PD Voltage (0x21019) wire controller.
// The power worker owns the controller for the boot, across transport resets.
#pragma once
#include "McaInput.h"

namespace pianopower {
static constexpr uint32_t kPropIcl = 0x2008u;
static constexpr uint32_t kPropFcc = 0x2005u;
static constexpr uint32_t kPropChgEnable = 0x2003u;
static constexpr uint32_t kPropPdFixed = 0x21019u;
static constexpr uint32_t kPropPps = 0x21018u;
static constexpr uint32_t kPropQcVolt = 0x2011u;
static constexpr uint32_t kPropQcPulse = 0x201du;
static constexpr uint32_t kPropOtgCfg = 0x201au;
static constexpr uint32_t kPropCidCfg = 0x201bu;
static constexpr uint32_t kPropCpState = 0x201cu;
static constexpr uint32_t kPropVbus = 0x20002u;
static constexpr uint32_t kPropPdVerified = 0x21011u;

// Stock OS4 board configuration sent once per ADSP charger generation regardless of
// whether the 2:1 charge pump (piano-power-cp=1) is enabled.
struct McaBoardConfig {
    static constexpr uint8_t kAllDone = 7u;
    static constexpr uint8_t kMaxTries = 5u;

    bool enabled = false;
    uint32_t gen = 0;
    uint8_t done = 0;
    uint8_t tries = 0;

    void init(bool on) {
        enabled = on;
        gen = 0;
        done = 0;
        tries = 0;
    }
    void setGeneration(uint32_t serviceGen) {
        if (serviceGen && serviceGen != gen) {
            gen = serviceGen;
            done = 0;
            tries = 0;
        }
    }
    bool configured() const { return !enabled || done == kAllDone || tries >= kMaxTries; }
    bool next(uint32_t &prop, uint32_t &val, bool &isWrite, uint8_t blob[16], uint8_t &blobLen) const {
        blobLen = 0;
        if (!enabled || !gen || done == kAllDone || tries >= kMaxTries) return false;
        if (!(done & 1u)) {
            prop = kPropCpState; val = 1u; isWrite = true;
            return true;
        }
        if (!(done & 2u)) {
            static constexpr uint32_t kOtgCfg[4] = {0u, 1u, 0xffffffffu, 0xffffffffu};
            prop = kPropOtgCfg; val = 0u; isWrite = true;
            for (unsigned i = 0; i < 4; ++i) pbat_put32(blob + 4 * i, kOtgCfg[i]);
            blobLen = 16;
            return true;
        }
        if (!(done & 4u)) {
            prop = kPropCidCfg; val = 0x708u; isWrite = true;
            return true;
        }
        return false;
    }
    bool complete(uint32_t prop, bool isWrite, bool ok) {
        if (!isWrite || (prop != kPropCpState && prop != kPropOtgCfg && prop != kPropCidCfg)) return false;
        if (ok) {
            if (prop == kPropCpState) done |= 1u;
            else if (prop == kPropOtgCfg) done |= 2u;
            else if (prop == kPropCidCfg) done |= 4u;
        } else if (tries < kMaxTries) {
            ++tries;
        }
        return true;
    }
};

// Latch SC8541 hardware protection faults (PIANO_CP_FAULT_HW, 0x40) across brief
// attachSeq blips so the 2:1 pump stays off and falls back to 9 V/12 V Buck instead
// of retrying. Clears on sustained unplug (>= 3000 ms disconnected with VBUS < 4000 mV),
// a new ADSP charger generation, or waking from >= 3000 ms sleep with the port unplugged
// or switched to a different source class (e.g. PD charger -> PC USB SDP).
struct McaPumpFaultLatch {
    static constexpr uint32_t kHwFaultBit = 1u << 6;
    static constexpr uint64_t kUnplugClearMs = 3000u;
    static constexpr int32_t kOfflineMv = 4000;
    static constexpr int32_t kDetachVbusMaxMv = 2000;
    static constexpr unsigned kStatBytes = 10u;
    static constexpr uint8_t kProtMask[5] = {0xb2u, 0xa4u, 0xc0u, 0x5du, 0x18u};
    // Bits tolerated only on physical unplug (VBUS < 2 V and VAC1/VAC2/VBUS_PRESENT dropped):
    // 0x19 bit 5 (0x20, IBUS_UCP_FALL) and 0x17/0x1c bit 3 (0x08, VBUS_ERRORLO).
    static constexpr uint8_t kDetachAllow[5] = {0x00u, 0x20u, 0x00u, 0x00u, 0x08u};

    static bool isDetachSignature(uint32_t faults, const uint8_t *stat, bool adcValid, int32_t vbusMv) {
        if (faults != kHwFaultBit || !stat || !adcValid || vbusMv < 0 || vbusMv >= kDetachVbusMaxMv) return false;
        // Require VAC1/VAC2/VBUS_PRESENT (stat[2] bits 4:2 = 0x1c) all cleared.
        if ((stat[2] & 0x1cu) != 0) return false;
        // Allow any non-empty subset of kDetachAllow (IBUS_UCP_FALL, VBUS_ERRORLO): on fast
        // unplug VBUS_ERRORLO can fire before IBUS_UCP_FALL debounces. Reject empty STAT/FLAG.
        uint8_t seen = 0;
        for (unsigned i = 0; i < 5u; ++i) {
            const uint8_t fl = stat[i + 5u] & kProtMask[i];
            if ((stat[i] & kProtMask[i]) || (fl & ~kDetachAllow[i])) return false;
            seen |= fl;
        }
        return seen != 0;
    }

    bool latched = false;
    bool detachedTimerActive = false;
    bool faultSourceKnown = false;
    bool faultWasPd = false;
    bool wokeFromSleep = false;
    uint32_t gen = 0;
    // Historical snapshot survives detach and service generation changes. Only latched is live.
    uint32_t lastFaults = 0;
    uint64_t detachedSinceMs = 0;
    uint64_t lastFaultMs = 0;
    uint32_t lastIbusMa = 0;
    int32_t lastVbusMv = 0, lastVoutMv = 0, lastVbatMv = 0, lastSysVbatMv = 0;
    uint8_t lastStat[kStatBytes] = {};
    bool lastStatValid = false, lastAdcValid = false;

    void setGeneration(uint32_t serviceGen) {
        if (serviceGen && serviceGen != gen) {
            gen = serviceGen;
            latched = false;
            detachedTimerActive = false;
            detachedSinceMs = 0;
            wokeFromSleep = false;
            faultSourceKnown = false;
            faultWasPd = false;
        }
    }

    void noteSleepWake(uint64_t sleptMs) {
        if (sleptMs >= kUnplugClearMs) wokeFromSleep = true;
    }

    // Returns true on the transition from unlatched to latched.
    bool recordHwFault(uint32_t faults, const uint8_t *stat, bool sourceKnown = false, bool isPd = false,
                       int32_t vbusMv = -1, int32_t voutMv = 0, int32_t vbatMv = 0, int32_t sysVbatMv = 0,
                       uint64_t now = 0, int32_t ibusMa = 0) {
        if (!(faults & kHwFaultBit)) return false;
        const bool newly = !latched;
        latched = true;
        detachedTimerActive = false;
        detachedSinceMs = 0;
        wokeFromSleep = false;
        if (newly || sourceKnown) {
            faultSourceKnown = sourceKnown;
            faultWasPd = sourceKnown && isPd;
        }
        lastFaults = faults;
        lastAdcValid = vbusMv >= 0;
        lastFaultMs = now;
        lastIbusMa = lastAdcValid && ibusMa > 0 ? uint32_t(ibusMa) : 0;
        lastVbusMv = lastAdcValid ? vbusMv : 0;
        lastVoutMv = lastAdcValid ? voutMv : 0;
        lastVbatMv = lastAdcValid ? vbatMv : 0;
        lastSysVbatMv = sysVbatMv;
        lastStatValid = stat != nullptr;
        for (unsigned i = 0; i < kStatBytes; ++i) lastStat[i] = stat ? stat[i] : 0;
        return newly;
    }

    // Returns true if a sustained unplug or wake-after-swap just cleared the latch.
    bool observeLink(bool connected, int32_t vbusMv, uint64_t now, bool sourceKnown = false, bool isPd = false) {
        if (wokeFromSleep) {
            if (!connected && vbusMv < kOfflineMv) {
                const bool wasLatched = latched;
                latched = false;
                detachedTimerActive = false;
                detachedSinceMs = 0;
                wokeFromSleep = false;
                return wasLatched;
            }
            if (connected) {
                if (latched && faultSourceKnown && sourceKnown && isPd != faultWasPd) {
                    latched = false;
                    detachedTimerActive = false;
                    detachedSinceMs = 0;
                    wokeFromSleep = false;
                    return true;
                }
                if (!faultSourceKnown || sourceKnown) wokeFromSleep = false;
            }
        }
        if (!connected && vbusMv < kOfflineMv) {
            if (!detachedTimerActive) {
                detachedTimerActive = true;
                detachedSinceMs = now;
                return false;
            }
            if (now >= detachedSinceMs && now - detachedSinceMs >= kUnplugClearMs) {
                const bool wasLatched = latched;
                latched = false;
                detachedTimerActive = false;
                detachedSinceMs = 0;
                return wasLatched;
            }
            return false;
        }
        detachedTimerActive = false;
        detachedSinceMs = 0;
        return false;
    }
};

// Grouped offers age from the original statusAt. firstRead times only the four reads.
// Even an empty list is a new publication. Generation alone cannot identify it.
struct McaPumpOffer {
    uint32_t service, generation, seq, rdo, minMv, maxMv, ma;
    uint64_t observed;
    bool grouped;

    bool same(uint64_t now, uint32_t svc, const Sm8750ChargeContract &c) const {
        if (!ma || svc != service || c.generation != generation || c.seq != seq || c.rdo != rdo ||
            !c.linked || !c.status_valid || !c.connected || !c.pd || !c.sink || c.quarantined || c.connector_event ||
            now < c.updated_ms || now - c.updated_ms > SM8750_CONTRACT_FRESH_MS || now < observed) return false;
        return grouped ? !c.valid && c.unmapped && c.last_error == SM8750_CONTRACT_RDO && now - observed <= SM8750_CONTRACT_FRESH_MS :
            c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE && c.pdos && now - observed <= SM8750_CONTRACT_FRESH_MS;
    }
};

// An unchanged UCSI refresh advances seq but is not a new voltage reading.
// The operation owner serializes direct reads. A complete review instead
// carries the issue time of its first scalar, before either measurement.
struct McaPumpBus {
    uint32_t service, generation, rdo;
    bool pd, live, reading;
    // Final staged buck writes belong to this service and contract only.
    bool zeroIclAck, floorFccAck;
    uint64_t voltageAfter, currentAfter, voltageAt, currentAt;
    uint64_t classAt;
    uint32_t type;
    int32_t mv, ua;

    void observe(uint64_t now, uint32_t svc, const Sm8750ChargeContract &c) {
        if (!c.linked || !c.connected || !c.sink || !c.status_valid || c.connector_event || c.quarantined ||
            now < c.updated_ms || now - c.updated_ms > SM8750_CONTRACT_FRESH_MS) {
            *this = {};
            return;
        }
        if (!live || service != svc || generation != c.generation || rdo != c.rdo || pd != bool(c.pd)) {
            *this = {};
            live = true;
            service = svc;
            generation = c.generation;
            rdo = c.rdo;
            pd = c.pd;
        }
    }
    void pair(uint64_t at, const McaReadings &m) {
        if (!live || !at) return;
        if (at > classAt) {
            classAt = at;
            type = m.type;
        }
        if (at > voltageAfter && at > voltageAt) {
            voltageAt = at;
            mv = int32_t(m.uv) / 1000;
        }
        if (at > currentAfter && at > currentAt) {
            currentAt = at;
            ua = int32_t(m.ua);
        }
    }
    void direct(uint64_t now, bool ok, uint32_t uv) {
        if (reading && ok && now >= voltageAfter && now >= voltageAt) {
            voltageAt = now;
            mv = int32_t(uv) / 1000;
        }
        reading = false;
    }
    void written(uint64_t now, uint32_t prop) {
        if (prop == kPropPps || prop == kPropQcPulse || prop == kPropPdFixed || prop == kPropQcVolt) {
            voltageAfter = now;
            voltageAt = 0;
        } else if (prop != kPropIcl && prop != kPropFcc) return;
        currentAfter = now;
        currentAt = 0;
    }
    static bool recent(uint64_t now, uint64_t at) { return at && now >= at && now - at <= 5000; }
    uint64_t voltage(uint64_t now) const { return mv >= 4000 && recent(now,voltageAt) ? voltageAt : 0; }
    int32_t current(uint64_t now) const { return ua > 0 && recent(now,currentAt) ? ua : 0; }
};

// Preserve a real adapter admission separately from an outer controller veto.
// Only McaInput::take's complete, same-sink review is eligible for retention.
struct McaPumpAdmission {
    struct Sample {
        const char *reason;
        uint64_t atMs;
        uint32_t generation, seq, rdo, type, busMv;
        int socA, socB, tempA, tempB;
    } checked{}, skipped{};
    const char *current = "unseen";
    bool evaluated = false;

    static bool adapter(uint64_t now, const Sm8750ChargeContract &c, const McaReadings *review) {
        if (!review || !c.linked || !c.connected || !c.sink || c.connector_event || c.quarantined ||
            !sm8750_contract_status_fresh(&c, now)) return false;
        const uint32_t type = review->type;
        return c.pd ? c.rdo && type >= PIANO_CHG_T_TYPEC && type <= PIANO_CHG_T_PD_VERIFY :
                      type == PIANO_CHG_T_HVDCP3_B || type == PIANO_CHG_T_HVDCP3P5;
    }

    void note(const char *reason, bool check, bool skip, uint64_t now, const Sm8750ChargeContract &c,
              const McaReadings *review, const McaProtection &h) {
        current = reason;
        evaluated = check;
        if ((!check && !skip) || !adapter(now, c, review)) return;
        const uint32_t type = review->type;
        const auto &a = h.pack[0], &b = h.pack[1];
        (skip ? skipped : checked) = {reason, now, c.generation, c.seq, c.pd ? c.rdo : 0u, type, review->uv / 1000u,
                                      a.ok ? int(a.socPct) : -1, b.ok ? int(b.socPct) : -1,
                                      a.ok ? int(a.tempDeciC) : -1000, b.ok ? int(b.tempDeciC) : -1000};
    }
};

// Captured under runtime.lock before the pump decision. A delayed send
// cannot adopt a later event, a new channel or a stop/resume cycle.
struct McaPumpStamp {
    uint32_t epoch, events, drops, controls;
    bool clear;
    bool same(const McaPumpStamp &s) const {
        return clear && s.clear && epoch == s.epoch && events == s.events && drops == s.drops && controls == s.controls;
    }
};

// Protected by runtime.lock. The driver can revoke even a queued write.
// A write past this point must be counted as possible until proven otherwise.
struct McaTicket {
    uint32_t id, prop, val, event;
    uint64_t until;
    bool possible, pump, paused;
    void arm(uint32_t seq, uint32_t property, unsigned value, uint32_t version, uint64_t deadline, bool guard = false) {
        *this = {seq,property,value,version,deadline,false,guard,false};
    }
    void pausePump() { if (pump) paused = true; }
    bool allow(uint32_t seq, uint32_t property, unsigned value, uint32_t version, uint64_t now) {
        if (!id || id != seq || prop != property || val != value || event != version || now >= until || possible || paused) return false;
        possible = true;
        return true;
    }
    void again(uint32_t seq) { if (seq == id) possible = false; }
};

// Autonomous 5 V Buck sleep handover aligned with ChargePolicy.c handover() (Ubuntu v1.1.0).
// Faults, detach, wet port, OTG, stop, and emergency heat still fall back to withdraw() (100 mA).
struct McaSleepTarget {
    bool allowCharge = false, faultWithdraw = false;
    unsigned iclMa = 100, fccMa = 500;
    const char *reason = "sleep-withdraw";
};

inline unsigned extractFixed5vMa(const Sm8750ChargeContract &c, const uint32_t (*unmapped)[3]) {
    if (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE) {
        for (unsigned i = 0; i < c.pdos; ++i) {
            const uint32_t p = c.source_pdo[i];
            if (p && !(p >> 30) && ((p >> 10) & 1023u) * 50u == 5000u) return (p & 1023u) * 10u;
        }
        return 0;
    }
    if (c.unmapped && unmapped)
        for (unsigned i = 0; i < 7u; ++i)
            if (unmapped[i][0] == 5000u && unmapped[i][1] == 5000u && unmapped[i][2]) return unmapped[i][2];
    return 0;
}

// Match McaProtection::cool() (McaPolicy.h:78) 3 s active thermistor freshness window.
inline constexpr uint64_t kSleepSnapshotFreshMs = 3000u;
inline bool sleepSnapshotFresh(bool hasSample, uint64_t sampleAt, uint64_t now) {
    return hasSample && sampleAt && now >= sampleAt && now - sampleAt <= kSleepSnapshotFreshMs;
}
// When holdForPump is active, bypassHoldOverride only permits the SetBypass toggle itself.
inline McaDecision scopeBypassOverrideOffer(McaDecision d, bool holdForPump, bool bypassHoldOverride) {
    if (holdForPump && bypassHoldOverride) {
        d.askHvKind = HvKind::None;
        d.ppsWord = 0;
        d.next = 0;
        d.fcc = 0;
    }
    return d;
}

inline McaSleepTarget computeSleepHandover(const Sm8750ChargeContract &c, const McaReadings *m,
                                           const McaProtection *h, unsigned fixed5Ma,
                                           bool healthy, bool hwFaultLatched, bool inhibited,
                                           bool stop, bool limitHeld, bool thermalHold,
                                           bool manualBypass, bool manualBypassLow, bool bypassFailed) {
    auto failClosed = [](const char *why) -> McaSleepTarget { return {false, true, 100u, 500u, why}; };
    if (!c.linked || !c.connected || !c.sink || c.quarantined || c.connector_event) return failClosed("sleep-detached");
    if (stop) return failClosed("sleep-stop");
    if (!healthy || hwFaultLatched || inhibited) return failClosed("sleep-fault");
    if (!m || !h) return failClosed("sleep-missing-sample");
    if (m->wet) return failClosed("sleep-liquid");
    if (m->otg || m->suspend || m->enable > 1 || m->status > 8) return failClosed("sleep-charger");
    if (!h->pumpOff) return failClosed("sleep-pump-on");
    if (!h->alertsClear[0] || !h->alertsClear[1]) return failClosed("sleep-alarm");
    if (!h->connectorCool[0] || !h->connectorCool[1]) return failClosed("sleep-connector-hot");
    // JEITA & emergency temperature gates (matching McaPolicy.h thresholds).
    bool tempEmergency = m->tbat <= 0 || m->tbat >= 52, tempOut = thermalHold || m->tbat < 15 || m->tbat >= 45;
    bool tempWarm = m->tbat >= 42, anyFc = false;
    for (unsigned i = 0; i < 2u; ++i) {
        const auto &p = h->pack[i];
        if (!p.ok || bq27z561::hasSentinel(p) || (p.status & bq27z561::kStatusInit)) return failClosed("sleep-pack");
        if (!packFloatSafe(*m, p.voltageMv, tempOut)) return failClosed("sleep-pack");
        if (p.status & ((1u << 14) | bq27z561::kStatusFd)) return failClosed("sleep-alarm");
        if (p.status & bq27z561::kStatusFc) anyFc = true;
        if (p.tempDeciC <= 0 || p.tempDeciC >= 520) tempEmergency = true;
        if (p.tempDeciC < 150 || p.tempDeciC >= 450) tempOut = true;
        if (p.tempDeciC >= 420) tempWarm = true;
    }
    if (tempEmergency) return failClosed("sleep-temp-emergency");
    // Autonomous 5 V ceilings matching ChargePolicy.h PIANO_CHG_ICL_5V_STOCK_MAX and McaPolicy.h rows.
    unsigned iclMa = 0;
    const char *why = "sleep-buck-5v";
    if (c.pd) { iclMa = fixed5Ma >= 500u ? (fixed5Ma < 3000u ? fixed5Ma : 3000u) : 1500u; why = "sleep-pd-5v"; }
    else if (m->type == PIANO_CHG_T_DCP || m->type == PIANO_CHG_T_OCP) { iclMa = 2000u; why = "sleep-dcp-5v"; }
    else if (m->type >= PIANO_CHG_T_HVDCP3 && m->type <= PIANO_CHG_T_HVDCP3P5) { iclMa = 1500u; why = "sleep-qc3-5v"; }
    else if (m->type == PIANO_CHG_T_HVDCP) { iclMa = 1200u; why = "sleep-qc2-5v"; }
    else if (m->type == PIANO_CHG_T_CDP || m->type == PIANO_CHG_T_TYPEC) { iclMa = 1500u; why = "sleep-cdp-5v"; }
    else if (m->type == PIANO_CHG_T_SDP || m->type == PIANO_CHG_T_FLOAT) { iclMa = 500u; why = "sleep-sdp-5v"; }
    else return failClosed("sleep-unknown-src");
    // CHLS/full/manual bypass or JEITA out-of-range: 0x2003=0 at <= 1500 mA (McaPolicy.h bypass headroom).
    if (tempOut || limitHeld || anyFc || (manualBypass && !manualBypassLow)) {
        if (bypassFailed) return failClosed(tempOut ? "sleep-temp-hold" : "sleep-limit-hold");
        return {false, false, iclMa < 1500u ? iclMa : 1500u, 500u,
                tempOut ? "sleep-thermal-bypass" : limitHeld ? "sleep-limit-bypass" : anyFc ? "sleep-full-bypass" : "sleep-manual-bypass"};
    }
    // 42..44.9 C warm taper cap (McaPolicy.h).
    return {true, false, iclMa, (tempWarm && iclMa > 1500u) ? 1500u : iclMa, why};
}

class McaControl {
    enum Phase { Idle, Raise, Verify, RaiseFcc, SetBypass, AskHv, HvSettle, RenewPps, PumpOp, Inspect, Lower, Confirm, RestoreChg, LowerFcc, LowerHv, SleepFcc, SleepIcl, SleepChg };
    Phase phase = Idle;
    struct BusRecovery {
        const char *fault = nullptr;
        uint64_t at = 0, since = 0, last = 0;
        unsigned uv = 0, ua = 0, expected = 0, cap = 0, event = 0, seq = 0, generation = 0;
        unsigned count = 0, lastSeq = 0, source = 0, type = 0, windowEvent = 0, windowGeneration = 0;
        uint64_t floorAt = 0;
        HvKind kind = HvKind::None;
        bool candidate = false, attempted = false, probing = false, writeFailed = false;
    } bus;
    void hardFault() { inhibit = true; bus.candidate = false; bus.count = 0; }
    HvKind hvKind = HvKind::None;
    McaPumpStamp qcAsk{};
    uint32_t qcService = 0, qcGeneration = 0, qcType = 0;
    uint32_t id = 0, late = 0, activeProp = kPropIcl, ppsWord = 0;
    uint32_t pumpProp = 0, pumpVal = 0;
    uint8_t pumpData[16] = {}, pumpDoneData[16] = {};
    uint8_t pumpLen = 0, pumpDoneLen = 0;
    bool pumpWriteOp = false, pumpDone = false, pumpDoneOk = false, pumpDoneWrite = false;
    bool pumpDoneUnknown = false;
    uint32_t pumpDoneProp = 0, pumpDoneVal = 0;
    uint64_t pumpDoneAt = 0;
    unsigned verified = 100, goal = 100, possibleSleepIcl = 0;
    unsigned fccSet = 0, fccGoal = 0;
    unsigned hvMv = 5000, hvGoalMv = 9000;
    uint64_t started = 0, dueAt = 0, hvAskedAt = 0, hvConfirmedAt = 0, bypassChangedAt = 0;
    uint64_t ppsRenewAt = 0, ppsExpiresAt = 0;
    uint64_t floorRetryAt = 0;
    bool floorSync = false;
    bool owned = false, fccOwned = false, hvOwned = false, bypassOwned = false, bypassGoal = false;
    bool hvFailed = false, hv12Failed = false, ppsFailed = false, fccFailed = false, bypassFailed = false, inhibit = false, detached = false;
    bool sleepActive = false, sleepDone = false, sleepBypass = false, sleepFault = false;
    bool sleepFccDone = false, sleepIclDone = false, sleepForceSync = false;
    McaSleepTarget sleepTarget{};

    void advanceSleep(uint64_t now) {
        if (!sleepActive || sleepTarget.faultWithdraw) return;
        if (hvOwned) { phase = LowerHv; dueAt = now; return; }
        if (sleepTarget.allowCharge) {
            if (bypassOwned && fccSet <= sleepTarget.fccMa) { phase = RestoreChg; dueAt = now; return; }
            if (!sleepFccDone && (sleepForceSync || fccSet != sleepTarget.fccMa)) { phase = SleepFcc; dueAt = now; return; }
        } else {
            if (!sleepFccDone && (sleepForceSync || fccSet != 500u)) { phase = SleepFcc; dueAt = now; return; }
            // Do not increase VSYS headroom until the charger is disabled.
            if (!bypassOwned) { phase = SleepChg; dueAt = now; return; }
        }
        if (!sleepIclDone && (sleepForceSync || verified != sleepTarget.iclMa || goal != verified)) { phase = SleepIcl; dueAt = now; return; }
        sleepBypass = !sleepTarget.allowCharge;
        verified = goal = sleepTarget.iclMa;
        fccSet = sleepTarget.allowCharge ? sleepTarget.fccMa : 500u;
        owned = false; fccOwned = false; hvOwned = false; bypassOwned = false;
        sleepActive = false; sleepDone = true; sleepForceSync = false;
        phase = Idle; dueAt = 0;
    }

    void finishRecovery() {
        id = 0;
        possibleSleepIcl = 0;
        floorSync = false;
        if (fccOwned) { phase = LowerFcc; dueAt = 0; }
        else if (bypassOwned) { phase = RestoreChg; dueAt = 0; }
        else if (hvOwned) { phase = LowerHv; dueAt = 0; }
        else { phase = Idle; dueAt = 0; if (detached) resetAttach(); }
    }
    // Linux xiaomi_mca_restore_icl: the ADSP preserves ICL across
    // disconnect. Recheck on the next poll if recovery is inconclusive.
    void inspect(uint64_t at) {
        id = 0;
        if (owned) { phase = Inspect; dueAt = at; }
        else finishRecovery();
    }
    void dropGoal() {
        goal = verified;
        owned = verified > 100;
    }
    void retry(uint64_t now) {
        id = 0;
        // Yield the bus on a failed floor check until a fresh review after cooldown.
        if (floorSync) { floorRetryAt = now + 2000; finishRecovery(); return; }
        if (phase == RestoreChg || phase == LowerFcc || phase == LowerHv) { dueAt = now + 2000; return; }
        inspect(now + 2000);
    }
    void failure(uint64_t now, bool possible) {
        if (writing()) bus.writeFailed = true;
        if (bus.candidate || bus.attempted) {
            hardFault();
            if (sleepActive) { abortSleepHandover(now, possible, true); return; }
            if (!recovering() && phase != PumpOp) {
                withdraw(now, possible, true);
                return;
            }
        }
        if (phase == RaiseFcc) {
            id = 0;
            if (sleepActive) { abortSleepHandover(now, possible, false); return; }
            // A refused reduction must remain retryable on a new review.
            if (!bypassOwned || fccGoal >= fccSet) fccFailed = true;
            phase = Idle;
            return;
        }
        if (phase == SetBypass) {
            id = 0;
            if (bypassGoal) {
                bypassFailed = true;
                // A refused hold revokes even votes still in transition grace.
                if (sleepActive) abortSleepHandover(now, possible, false);
                else withdraw(now, possible, false);
            } else {
                bypassOwned = true;
                // Never retry an enable on a timer after the pack may have reheated.
                if (sleepActive) abortSleepHandover(now, possible, false);
                else phase = Idle;
            }
            return;
        }
        if (phase == AskHv) {
            id = 0;
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else if (hvKind == HvKind::FixedPd12) hv12Failed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            if (possible) { phase = LowerHv; dueAt = now; }
            else { hvOwned = false; hvMv = 5000; hvGoalMv = 9000; hvKind = HvKind::None; ppsWord = 0; phase = Idle; }
            return;
        }
        if (phase == RenewPps) {
            id = 0;
            ppsFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            inspect(now);
            return;
        }
        if (phase == PumpOp) {
            id = 0;
            pumpDone = true;
            pumpDoneOk = false;
            pumpDoneUnknown = pumpWriteOp && possible;
            pumpDoneProp = pumpProp;
            pumpDoneVal = pumpVal;
            pumpDoneLen = 0;
            pumpDoneWrite = pumpWriteOp;
            pumpDoneAt = now;
            phase = Idle;
            return;
        }
        if (phase == SleepFcc || phase == SleepIcl || phase == SleepChg) {
            id = 0;
            sleepFault |= sleepActive; // Preserve a second sleep request without relatching on wake.
            sleepActive = false;
            sleepTarget.faultWithdraw = true;
            withdraw(now, possible, false);
            return;
        }
        if (recovering()) retry(now);
        else withdraw(now, possible, true);
    }
public:
    const BusRecovery &busRecovery() const { return bus; }
    // Snapshot the actual review before another status update can replace it.
    void recordBus(McaDecision &d, const McaReadings &m, const Sm8750ChargeContract &c,
                   uint64_t now, uint32_t event) {
        if (d.busFault == BusFault::None) return;
        if (bus.fault) { d.transientBus = false; return; }
        bus.fault = busFaultName(d.busFault);
        bus.at = now;
        bus.uv = m.uv;
        bus.ua = m.ua;
        bus.expected = verified;
        bus.cap = d.ceiling;
        bus.kind = hvKind;
        bus.event = event;
        bus.seq = c.seq;
        bus.generation = c.generation;
    }
    // Only the worker consumes a complete review. Re-publishing a decision
    // or servicing a transport callback cannot contribute another sample.
    bool reviewBus(McaDecision &d, const McaReadings &m, const Sm8750ChargeContract &c,
                   uint64_t now, uint32_t event, bool current, bool clear, bool hard, bool transientBus) {
        const bool fresh = d.fresh;
        d.fresh = false;
        // Quiesce can win between the review and withdrawal. Latch the
        // verdict before sleep takes over or an existing rollback finishes.
        // An unowned floor inspection has its own retry and cooldown.
        if (!inhibit && d.fault && !transientBus && !floorSync && (dirty() || busy() || sleepDone))
            hardFault();
        if ((bus.candidate || bus.attempted) && (hard || (d.fault && (d.busFault == BusFault::None || fresh))))
            hardFault();
        if (!bus.candidate) return false;
        if (!clear || !d.safe || busy() || dirty() || unanswered() || pumpDone ||
            sleepActive || sleepDone || sleepFault) {
            bus.count = 0;
            return false;
        }
        if (!fresh) return false;
        // #284: allow one unloaded probe after 10 s. Require three independent
        // 5 V readings spanning 4 s with no gap longer than one gauge period.
        if (!current || !bus.floorAt || now < bus.floorAt || now-bus.floorAt < 10000 ||
            verified != 100 || m.icl != 100 || m.uv < 4650000 || m.uv > 5500000 ||
            !m.ua || d.ceiling < 500 || c.seq <= bus.lastSeq) {
            bus.count = 0;
            return false;
        }
        if (now <= bus.last || now-bus.last > 5000 || event != bus.windowEvent ||
            c.generation != bus.windowGeneration || c.connector != bus.source || m.type != bus.type)
            bus.count = 0;
        bus.windowEvent = event;
        bus.windowGeneration = c.generation;
        if (!bus.count) bus.since = now;
        bus.last = now;
        bus.lastSeq = c.seq;
        bus.source = c.connector;
        bus.type = m.type;
        ++bus.count;
        return busReady();
    }
    bool busReady() const {
        return bus.candidate && !bus.attempted && bus.count >= 3 && bus.last-bus.since >= 4000;
    }
    bool retryBus() {
        if (!busReady() || busy() || dirty() || unanswered()) return false;
        bus.attempted = true;
        bus.probing = true;
        bus.candidate = inhibit = false;
        goal = 500;
        phase = Raise;
        dueAt = 0;
        return true;
    }
    bool probingBus() const { return bus.probing; }
    bool isSleepHandover() const { return sleepActive; }
    bool sleepHandedOver() const { return sleepDone; }
    bool sleepFaulted() const { return sleepFault; }
    // Retire failure here so the final rollback ACK cannot restart handover.
    bool finishSleepRollback() {
        if (!sleepFault || dirty() || busy()) return false;
        sleepFault = false;
        return true;
    }
    const McaSleepTarget &sleepPlan() const { return sleepTarget; }
    bool allowSleepWrite(uint32_t prop, uint32_t val) const {
        if (!sleepActive || sleepTarget.faultWithdraw) return false;
        if ((prop == kPropPdFixed || prop == kPropQcVolt) && val == 5000u) return true;
        if (prop == kPropChgEnable) return val == (sleepTarget.allowCharge ? 1u : 0u);
        if (prop == kPropFcc) return val == (sleepTarget.allowCharge ? sleepTarget.fccMa : 500u);
        if (prop == kPropIcl) return val == sleepTarget.iclMa;
        return false;
    }
    void beginSleepHandover(const McaSleepTarget &t, uint64_t now, bool forceSync = false, bool possible = false) {
        if (recovering()) {
            // Preserve the old write's ID and target through reply, timeout and rollback.
            sleepActive = false;
            sleepFault = sleepTarget.faultWithdraw = true;
            // An unowned floor check needs a fresh read under the quiesce event.
            if (floorSync) { id = 0; phase = Inspect; dueAt = now; }
            return;
        }
        sleepTarget = t; sleepActive = true;
        sleepDone = sleepBypass = sleepFault = sleepFccDone = sleepIclDone = false;
        sleepForceSync = forceSync;
        if (t.faultWithdraw) {
            sleepActive = false;
            sleepFault = true;
            if (dirty() || busy()) withdraw(now, possible, false);
            return;
        }
        if (!waiting()) advanceSleep(now);
    }
    void abortSleepHandover(uint64_t now, bool possible, bool fault) {
        sleepActive = false;
        sleepFault = true;
        sleepTarget.faultWithdraw = true;
        withdraw(now, possible, fault);
    }
    void noteWake(bool lowerForHv = false) {
        const bool wasDone = sleepDone, wasBypass = sleepBypass;
        // A pending write must retire on reply or timeout. Cancel unsent steps now.
        if (sleepActive && !waiting()) inspect(0);
        sleepActive = sleepDone = sleepFault = sleepBypass = false;
        sleepFccDone = sleepIclDone = sleepForceSync = false;
        if (wasDone) {
            bypassOwned = wasBypass;
            owned = verified > 100u;
            fccOwned = fccSet > 500u;
            if (lowerForHv && !bypassOwned && verified > 1500u && phase == Idle) {
                owned = true; phase = Lower; dueAt = 0;
            }
        }
    }
    bool syncingFloor() const { return floorSync; }
    // Inspect retained ADSP ICL without adopting it as a verified host vote.
    bool syncFloor(uint64_t now, bool holdForPump = false) {
        if (holdForPump || busy() || dirty() || blocked() || unanswered() || pumpDone ||
            sleepActive || sleepDone || sleepFault || verified != 100 || now < floorRetryAt) return false;
        floorRetryAt = now + 2000;
        floorSync = true;
        phase = Inspect; dueAt = now;
        return true;
    }
    bool dirty() const { return owned || fccOwned || hvOwned || bypassOwned; }
    bool blocked() const { return inhibit; }
    bool unanswered() const { return late != 0; }
    bool waiting() const { return id != 0; }
    bool busy() const { return phase != Idle; }
    bool isPumpOp() const { return phase == PumpOp; }
    bool pumpUnresolved() const { return (isPumpOp() && pumpWriteOp) || (pumpDone && pumpDoneWrite); }
    bool settlingHv() const { return phase == AskHv || phase == HvSettle; }
    bool releasingBypass() const { return phase == SetBypass && !bypassGoal; }
    bool settlingBypass() const { return phase == SetBypass || phase == RestoreChg; }
    bool hvGrace(uint64_t now) const { return hvMv == hvGoalMv && hvConfirmedAt && now >= hvConfirmedAt && now - hvConfirmedAt < 6000u; }
    bool bypassGrace(uint64_t now) const { return bypassChangedAt && now >= bypassChangedAt && now - bypassChangedAt < 4000u; }
    bool ppsRenewDue(uint64_t now) const { return hvKind == HvKind::Pps && hvMv == 9000 && phase == Idle && ppsRenewAt && now >= ppsRenewAt; }
    bool recovering() const { return phase == Inspect || phase == Lower || phase == Confirm || phase == RestoreChg || phase == LowerFcc || phase == LowerHv || phase == SleepFcc || phase == SleepIcl || phase == SleepChg; }
    bool writing() const { return phase == Raise || phase == RaiseFcc || phase == SetBypass || phase == AskHv || phase == RenewPps || (phase == PumpOp && pumpWriteOp) || phase == Lower || phase == RestoreChg || phase == LowerFcc || phase == LowerHv || phase == SleepFcc || phase == SleepIcl || phase == SleepChg; }
    bool due(uint64_t now) const { return busy() && phase != HvSettle && !waiting() && now >= dueAt; }
    unsigned expected() const { return verified; }
    unsigned hvVoltage() const { return hvMv; }
    unsigned fccCurrent() const { return fccSet; }
    HvKind activeHvKind() const { return hvKind; }
    bool isHvOwned() const { return hvOwned; }
    bool isHvFailed() const { return hvFailed; }
    bool isHv12Failed() const { return hv12Failed; }
    bool isPpsFailed() const { return ppsFailed; }
    bool isBypassOwned() const { return bypassOwned; }
    bool isBypassFailed() const { return bypassFailed; }
    const char *pumpStartBlock(bool wantBypass) const {
        if (busy()) return "control-busy";
        if (isHvOwned()) return "hv-owned";
        if (hvVoltage() > 10000u) return "hv-high";
        if (blocked()) return "inhibited";
        if (isBypassOwned() || wantBypass) return "bypass";
        return nullptr;
    }
    uint32_t targetProp() const {
        if (phase == PumpOp) return pumpProp;
        if (phase == SetBypass || phase == RestoreChg || phase == SleepChg) return kPropChgEnable;
        if (phase == RaiseFcc || phase == LowerFcc || phase == SleepFcc) return kPropFcc;
        if (phase == RenewPps) return kPropPps;
        if (phase == AskHv) return hvKind == HvKind::Pps ? kPropPps : hvKind == HvKind::Qc ? kPropQcVolt : kPropPdFixed;
        if (phase == LowerHv) return hvKind == HvKind::Qc ? kPropQcVolt : kPropPdFixed;
        return kPropIcl;
    }
    unsigned target() const {
        switch (phase) {
            case PumpOp: return pumpVal;
            case Raise: case Verify: return goal;
            case RaiseFcc: return fccGoal;
            case SetBypass: return bypassGoal ? 0u : 1u;
            case RestoreChg: return 1u;
            case SleepChg: return 0u;
            case SleepFcc: return sleepTarget.allowCharge ? sleepTarget.fccMa : 500u;
            case SleepIcl: return sleepTarget.iclMa;
            case AskHv: return hvKind == HvKind::Pps ? ppsWord : hvGoalMv;
            case RenewPps: return ppsWord;
            case LowerFcc: return 500;
            case LowerHv: return 5000;
            case Inspect: case Lower: case Confirm: return 100;
            default: return 0;
        }
    }
    uint32_t request() const { return id; }
    const char *state() const {
        switch (phase) {
            case PumpOp: return "pump-io";
            case Raise: return "raising";
            case Verify: return "verifying";
            case RaiseFcc: return fccGoal < fccSet ? "lowering-fcc" : "raising-fcc";
            case SetBypass: return bypassGoal ? "entering-bypass" : "leaving-bypass";
            case AskHv: return hvKind == HvKind::Pps ? "asking-pps" : hvKind == HvKind::FixedPd12 ? "asking-12v" : hvKind == HvKind::Qc ? "asking-qc" : "asking-9v";
            case HvSettle: return hvKind == HvKind::Pps ? "settling-pps" : hvKind == HvKind::FixedPd12 ? "settling-12v" : hvKind == HvKind::Qc ? "settling-qc" : "settling-9v";
            case RenewPps: return "renewing-pps";
            case Inspect: return late ? "unanswered" : "checking";
            case Lower: return "restoring";
            case Confirm: return "confirming";
            case RestoreChg: return "restoring-chg";
            case LowerFcc: return "restoring-fcc";
            case LowerHv: return "restoring-5v";
            case SleepFcc: return "sleep-fcc";
            case SleepIcl: return "sleep-icl";
            case SleepChg: return "sleep-chg";
            default:
                if (!dirty()) return inhibit ? "inhibited" : "idle";
                if (bypassOwned) return "bypass";
                if (hvMv != hvGoalMv) return "supervising";
                return hvKind == HvKind::Pps ? "supervising-pps" : hvKind == HvKind::FixedPd12 ? "supervising-12v" : hvKind == HvKind::Qc ? "supervising-qc" : "supervising-9v";
        }
    }

    void rememberQc(const McaPumpStamp &stamp, uint32_t service, uint32_t generation, uint32_t type) {
        if (phase == AskHv && hvKind == HvKind::Qc) {
            qcAsk = stamp;
            qcService = service;
            qcGeneration = generation;
            qcType = type;
        }
    }
    void observeQc(uint32_t type) {
        if (qcAsk.clear && type != qcType) qcAsk = {};
    }
    bool canYieldQc(const McaPumpStamp &stamp, uint32_t service, const Sm8750ChargeContract &c,
                    const McaReadings &m, const McaDecision &d) const {
        return phase == Idle && !inhibit && !id && !late && !pumpDone && !bypassOwned &&
               hvOwned && hvKind == HvKind::Qc && hvConfirmedAt && hvMv == 9000 && !hvFailed &&
               verified == 500 && m.icl == verified && !m.verify && d.safe && d.hvActive && !d.fault &&
               !d.buckOffered && !d.wantBypass && !c.pd && !c.notify_pending &&
               (m.type == PIANO_CHG_T_HVDCP3_B || m.type == PIANO_CHG_T_HVDCP3P5) &&
               qcAsk.same(stamp) && service == qcService && c.generation == qcGeneration && m.type == qcType;
    }
    // Worker only, after the pump has accepted the 5 V return duty.
    void yieldQc() {
        hvOwned = false;
        hvKind = HvKind::None;
        hvConfirmedAt = 0;
        qcAsk = {};
    }
    void confirmHv(uint64_t now) {
        if (phase == HvSettle) {
            hvMv = hvGoalMv;
            hvConfirmedAt = now ? now : 1;
            phase = Idle;
        }
    }
    bool startPpsRenew() {
        if (phase != Idle || hvKind != HvKind::Pps || hvMv != 9000 || !ppsWord) return false;
        phase = RenewPps;
        dueAt = 0;
        return true;
    }
    void cancelPump(uint64_t now) {
        if (isPumpOp()) failure(now,false);
    }
    bool startPumpOp(uint32_t prop, uint32_t val, bool isWrite, const uint8_t *blob = nullptr, uint8_t blobLen = 0) {
        if (phase != Idle || waiting() || pumpDone) return false;
        phase = PumpOp;
        pumpProp = prop;
        pumpVal = val;
        pumpLen = (blob && blobLen <= 16) ? blobLen : 0;
        if (pumpLen) {
            for (unsigned i = 0; i < pumpLen; ++i) pumpData[i] = blob[i];
            if (pumpLen >= 4) pumpVal = pbat_le32(pumpData);
        }
        pumpWriteOp = isWrite;
        dueAt = 0;
        return true;
    }
    bool takePumpOpDone(uint32_t &prop, uint32_t &val, bool &isWrite, bool &ok, uint64_t &at,
                        uint8_t outData[16] = nullptr, uint8_t *outLen = nullptr, bool *unknown = nullptr) {
        if (!pumpDone) return false;
        pumpDone = false;
        if (unknown) *unknown = pumpDoneUnknown;
        prop = pumpDoneProp; val = pumpDoneVal; isWrite = pumpDoneWrite; ok = pumpDoneOk; at = pumpDoneAt;
        if (outData && pumpDoneLen) for (unsigned i = 0; i < pumpDoneLen; ++i) outData[i] = pumpDoneData[i];
        if (outLen) *outLen = pumpDoneLen;
        return true;
    }
    void syncAfterPump(unsigned iclMa = 100, unsigned fccMa = 500) {
        if (phase == Idle) {
            verified = goal = iclMa;
            owned = iclMa > 100;
            fccSet = fccMa > 500 ? fccMa : 0;
            fccOwned = fccSet != 0;
            hvOwned = false;
            hvMv = 5000;
            hvGoalMv = 9000;
            hvKind = HvKind::None;
            ppsWord = 0;
            hvConfirmedAt = ppsRenewAt = ppsExpiresAt = 0;
        }
    }
    void noteDetach() {
        detached = !floorSync;
        resetAttach();
    }
    void resetAttach() {
        const bool unplugged = detached;
        if (floorSync) finishRecovery();
        floorRetryAt = 0;
        if (!dirty() && !busy()) {
            sleepFault = false;
            detached = false;
            hvFailed = false;
            hv12Failed = false;
            ppsFailed = false;
            fccFailed = false;
            bypassFailed = false;
            bypassOwned = false;
            bypassGoal = false;
            if (unplugged && !unanswered() && !pumpDone) { inhibit = false; bus = {}; }
            hvKind = HvKind::None;
            ppsWord = 0;
            hvMv = 5000;
            hvGoalMv = 9000;
            hvConfirmedAt = 0;
            bypassChangedAt = 0;
            ppsRenewAt = ppsExpiresAt = 0;
        }
    }
    bool canToggleBypass(const McaDecision &d) const {
        // An accepted vote consumes the review, even after its ACK clears busy().
        if (bypassOwned && d.buckOffered) return false;
        // Disable charging before increasing ICL when already near a thermal float.
        return d.wantBypass != bypassOwned && !bypassFailed && (!d.wantBypass || verified >= 500 || d.thermalBypass());
    }
    bool offer(const McaDecision &d) {
        if (busy() || inhibit || !d.safe || (d.wantBypass && bypassFailed)) return false;
        if (d.askHv() && verified >= 500 && verified <= 1500 && !hvOwned &&
            (d.askHvKind != HvKind::Qc || verified == 500)) {
            if (d.askHvKind == HvKind::Pps && !ppsFailed && d.ppsWord) {
                hvKind = HvKind::Pps;
                hvGoalMv = 9000;
                ppsWord = d.ppsWord;
                phase = AskHv;
                dueAt = 0;
                return true;
            }
            if (d.askHvKind == HvKind::FixedPd12 && !hv12Failed) {
                hvKind = HvKind::FixedPd12;
                hvGoalMv = 12000;
                ppsWord = 0;
                phase = AskHv;
                dueAt = 0;
                return true;
            }
            if ((d.askHvKind == HvKind::FixedPd || d.askHvKind == HvKind::Qc) && !hvFailed) {
                qcAsk = {};
                hvKind = d.askHvKind;
                hvGoalMv = 9000;
                ppsWord = 0;
                phase = AskHv;
                dueAt = 0;
                return true;
            }
        }
        // Zero means no FCC vote at a low PD ceiling. canToggleBypass
        // checks buckOffered separately to reject a consumed review.
        const bool lower = bypassOwned && !d.wantBypass && d.fcc && d.fcc < fccSet;
        if (!lower && canToggleBypass(d)) {
            bypassGoal = d.wantBypass;
            phase = SetBypass;
            dueAt = 0;
            return true;
        }
        if (d.fcc && d.fcc != fccSet && (lower || !fccFailed) && verified >= 500 && d.fcc >= 500 && d.fcc <= 4000) {
            fccGoal = d.fcc;
            phase = RaiseFcc;
            dueAt = 0;
            return true;
        }
        if (d.next > verified && d.next <= 3000 && d.next <= d.ceiling) {
            goal = d.next;
            phase = Raise;
            dueAt = 0;
            return true;
        }
        return false;
    }
    void withdraw(uint64_t now, bool possible, bool fault, bool transientBus = false) {
        const bool eligible = transientBus && owned && !inhibit && !bus.attempted && !bus.writeFailed &&
                              !waiting() && !unanswered() && !pumpDone;
        if (phase == Raise) {
            if (!possible) dropGoal();
            else if (id) late = id;
        } else if (phase == AskHv) {
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else if (hvKind == HvKind::FixedPd12) hv12Failed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            if (!possible) { hvOwned = false; hvMv = 5000; hvGoalMv = 9000; hvKind = HvKind::None; ppsWord = 0; }
        } else if (phase == HvSettle) {
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else if (hvKind == HvKind::FixedPd12) hv12Failed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
        } else if (phase == RenewPps) {
            ppsFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
        } else if (phase == SleepIcl && possible) {
            // Preserve both the previous readback and an ACKed but unverified Raise.
            possibleSleepIcl = sleepTarget.iclMa;
            owned |= possibleSleepIcl > 100;
        } else if (phase == SleepFcc && possible) {
            fccOwned |= target() > 500;
        } else if (phase == SleepChg && possible) {
            bypassOwned = true;
        } else if (phase == SetBypass) {
            if (bypassGoal && !possible) bypassOwned = false;
            else bypassOwned = true;
        }
        if (fault || unanswered() || probingBus()) {
            inhibit = true;
            bus.candidate = eligible && !unanswered();
            bus.lastSeq = bus.seq;
            bus.probing = false;
        }
        inspect(now);
    }
    bool notSent(uint32_t seq, uint64_t now) {
        if (!late || late != seq) return false;
        late = 0;
        dropGoal();
        inspect(now);
        return true;
    }
    void expire(uint64_t now, bool possible) {
        if (phase == HvSettle && now - hvAskedAt >= 8000u) {
            if (hvKind == HvKind::Pps) ppsFailed = true;
            else if (hvKind == HvKind::FixedPd12) hv12Failed = true;
            else hvFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            phase = LowerHv;
            dueAt = now;
            return;
        }
        if (hvKind == HvKind::Pps && hvMv == 9000 && !recovering() && phase != AskHv && phase != HvSettle &&
            ppsExpiresAt && now >= ppsExpiresAt) {
            ppsFailed = true;
            ppsRenewAt = ppsExpiresAt = 0;
            withdraw(now, true, false);
            return;
        }
        if (id && now-started >= (writing() && possible ? 3000u : 1000u)) failure(now, possible);
    }
    template<class Send>
    void send(McaInput &in, uint64_t now, Send submit) {
        if (!due(now) || in.pending || in.source.busy()) return;
        uint8_t p[276]{};
        const uint32_t prop = targetProp();
        activeProp = prop;
        pbat_put32(p, PBM_OWNER);
        pbat_put32(p+4, PBM_TYPE_REQUEST);
        pbat_put32(p+8, writing() ? 2 : 1);
        pbat_put32(p+12, prop);
        if (!++in.serial) ++in.serial;
        id = in.serial;
        pbat_put32(p+16, id);
        if (writing()) {
            if (phase == PumpOp && pumpLen) {
                for (unsigned i = 0; i < pumpLen; ++i) p[20 + i] = pumpData[i];
            } else {
                pbat_put32(p+20, target());
            }
        }
        if (phase == Raise) owned = true;
        else if (phase == RaiseFcc) fccOwned = true;
        else if (phase == SetBypass) { if (bypassGoal) bypassOwned = true; bypassChangedAt = now ? now : 1; }
        else if (phase == RestoreChg) bypassChangedAt = now ? now : 1;
        else if (phase == AskHv) hvOwned = true;
        started = now;
        if (submit(p, sizeof p)) failure(now, false);
    }
    static bool answer(const uint8_t *p, unsigned n) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST)
            return false;
        const uint32_t op = pbat_le32(p+8), prop = pbat_le32(p+12);
        if (op == 2) {
            return prop == kPropIcl || prop == kPropFcc || prop == kPropChgEnable || prop == kPropPdFixed ||
                   prop == kPropPps || prop == kPropQcVolt || prop == kPropQcPulse ||
                   prop == kPropCpState || prop == kPropOtgCfg || prop == kPropCidCfg ||
                   (prop >= 0x21002u && prop <= 0x21009u) || prop == kPropPdVerified;
        }
        if (op == 1) {
            return prop == 0x21003u || prop == 0x21007u || prop == 0x2100fu ||
                   prop == kPropPdVerified || prop == 0x21013u;
        }
        return false;
    }
    bool receive(const uint8_t *p, unsigned n, uint64_t now, bool sameEvent, bool quiesced = false) {
        if (n != 280 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST) return false;
        const uint32_t prop = pbat_le32(p+12), op = pbat_le32(p+8), seq = pbat_le32(p+20);
        const bool rejected = pbat_le32(p+16) != 0;
        if (late && prop == kPropIcl && op == 2 && seq == late) {
            if (rejected) return notSent(seq, now);
            late = 0;
            inspect(now);
            return true;
        }
        if (!id || seq != id || prop != activeProp || op != (writing() ? 2u : 1u)) return false;
        id = 0;
        if (rejected || now-started >= (writing() ? 3000u : 1000u)) {
            failure(now, !rejected);
            return true;
        }
        // The matching reply retires the request, but a quiesced probe
        // cannot promote its vote. Inspect the possibly applied 500 mA.
        if (probingBus() && !sameEvent) {
            withdraw(now, true, true);
            return true;
        }
        // A source change can race even the final sleep ACK. Keep rollback ownership.
        if (sleepActive && !sameEvent) {
            abortSleepHandover(now, true, false);
            return true;
        }
        const uint32_t ma = pbat_le32(p+24);
        if (phase == PumpOp) {
            pumpDone = true;
            pumpDoneOk = true;
            pumpDoneUnknown = false;
            pumpDoneProp = pumpProp;
            pumpDoneVal = pumpWriteOp ? pumpVal : ma;
            pumpDoneLen = pumpWriteOp ? 0 : 16;
            if (!pumpWriteOp) for (unsigned i = 0; i < 16; ++i) pumpDoneData[i] = p[24 + i];
            pumpDoneWrite = pumpWriteOp;
            pumpDoneAt = now;
            phase = Idle;
            return true;
        }
        if (phase == Raise) {
            if (sleepActive && !sleepTarget.faultWithdraw) { advanceSleep(now); return true; }
            phase = Verify;
        }
        else if (phase == RaiseFcc) {
            fccSet = fccGoal;
            if (sleepActive && !sleepTarget.faultWithdraw) advanceSleep(now);
            else phase = Idle;
        }
        else if (phase == SetBypass) {
            bypassOwned = bypassGoal; bypassChangedAt = now ? now : 1;
            if (sleepActive && !sleepTarget.faultWithdraw) advanceSleep(now);
            else phase = Idle;
        }
        else if (phase == AskHv) {
            hvAskedAt = now;
            if (hvKind == HvKind::Pps) { ppsRenewAt = now + 3500u; ppsExpiresAt = now + 8500u; }
            if (sleepActive && !sleepTarget.faultWithdraw) advanceSleep(now);
            else phase = HvSettle;
        } else if (phase == RenewPps) {
            ppsRenewAt = now + 3500u;
            ppsExpiresAt = now + 8500u;
            if (sleepActive && !sleepTarget.faultWithdraw) advanceSleep(now);
            else phase = Idle;
        }
        else if (phase == Lower) phase = Confirm;
        else if (phase == RestoreChg) {
            bypassOwned = false; bypassChangedAt = now ? now : 1;
            if (sleepActive && !sleepTarget.faultWithdraw) advanceSleep(now);
            else inspect(now);
        }
        else if (phase == LowerFcc) { fccOwned = false; fccSet = 0; inspect(now); }
        else if (phase == LowerHv) {
            hvOwned = false; hvMv = 5000; hvGoalMv = 9000; hvKind = HvKind::None; ppsWord = 0;
            hvConfirmedAt = 0; ppsRenewAt = ppsExpiresAt = 0;
            if (sleepActive && !sleepTarget.faultWithdraw) {
                advanceSleep(now);
            } else {
                inspect(now);
            }
        }
        else if (phase == SleepFcc) {
            fccSet = sleepTarget.allowCharge ? sleepTarget.fccMa : 500u;
            fccOwned |= fccSet > 500;
            if (!sleepActive) { inspect(now); return true; }
            sleepFccDone = true;
            advanceSleep(now);
        } else if (phase == SleepIcl) {
            verified = goal = sleepTarget.iclMa;
            owned |= verified > 100;
            if (!sleepActive) { inspect(now); return true; }
            sleepIclDone = true;
            advanceSleep(now);
        } else if (phase == SleepChg) {
            bypassOwned = true;
            bypassChangedAt = now ? now : 1;
            if (!sleepActive) { inspect(now); return true; }
            advanceSleep(now);
        }
        else if (phase == Verify) {
            if (ma != goal) withdraw(now, true, true);
            else { verified = goal; bus.probing = false; phase = Idle; }
        } else if (!sameEvent) {
            if (!floorSync) inspect(now);
            else if (quiesced) phase = Inspect; // Discard the awake value, keep the pending check.
            else retry(now);
        } else if (phase == Inspect && floorSync) {
            if (ma == 100) finishRecovery();
            else phase = Lower;
        } else if (phase == Inspect && ma == 100 && (verified > 100 || !late)) {
            phase = Lower;
        } else if (ma == 100) {
            verified = 100;
            if (late) retry(now);
            else { goal = 100; owned = false; finishRecovery(); }
        } else if (phase == Inspect && ma > 100 && (ma == verified || ma == goal || ma == possibleSleepIcl)) {
            phase = Lower;
        } else {
            if (bus.candidate) hardFault();
            retry(now);
        }
        if (bus.candidate && !bus.floorAt && !dirty() && !busy()) bus.floorAt = now;
        return true;
    }
};
}
