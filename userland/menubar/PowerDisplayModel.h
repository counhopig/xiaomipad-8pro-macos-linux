/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The battery tuple, actuator diagnostics and acknowledged requests have
 * different publishers. Never infer an input measurement from a vote or ADC. */
#ifndef POWER_DISPLAY_MODEL_H
#define POWER_DISPLAY_MODEL_H
#include "StatusFormat.h"
#include "StatusActions.h"

typedef struct {
    bool valid;
    int mv, ma;
    bool socValid;
    unsigned soc;
} GaugePack;

typedef struct {
    bool valid, sourceKnown, online, effectiveKnown, external, warn, critical;
    bool chargingKnown, charging, fullKnown, fullyCharged, limitHeld;
    bool percentValid, voltageValid, amperageValid, timesValid, thermalValid;
    int percent, voltageMv, amperageMa;
    double temperatureC;
    unsigned timeToFullMin, timeToEmptyMin;
    StatusPowerTelemetry telemetry;
    uint32_t systemVoltageInMv, systemCurrentInMa;
    bool requestKnown;
    uint32_t inputLimitRequestMa;

    bool controlsKnown, policyKnown, supervised, hvOwned, inhibited, unanswered;
    bool hvFailed, ppsFailed, bypassFailed, bypassActive, manualBypass;
    unsigned chargeLimitPct, typeRaw, hvMv, expectedMa;
    char mode[16], state[32], hvMode[16], bypassReason[16];

    bool pumpKnown, pumpPresent, pumpEnabled, pumpLost, pumpSwitching, hwFaultLatched;
    bool mippsVerified, adcValid, pumpTdieValid;
    uint32_t pumpVbusMv, pumpIbusMa, faults;
    double pumpTdieC;
    char pumpState[24], exitReason[64];
    GaugePack pack[2];
    bool dualPackValid;
} PianoPowerSample;

typedef enum { GlyphUnknown, GlyphBattery, GlyphExternal, GlyphFast } PowerGlyph;
typedef enum { BatteryUnknown, BatteryOffline, BatteryPlugged, BatteryCharging,
               BatteryFull, BatteryDraining, BatteryBypass } BatteryStatus;
typedef enum { NoBypass, BypassPending, BypassFailed, BypassInhibited, BypassUnconfirmed, BypassHeld,
               BypassLimit, BypassThermal, BypassFull, BypassManual } BypassStatus;
typedef enum { PumpOff, PumpOpening, PumpRunning, PumpStopping, PumpLost,
               PumpLatched, PumpFault, PumpPending } PumpStatus;
typedef enum { PathUnknown, PathBuck, PathHV, PathTransition, PathInhibited,
               PathFailed, PathPump } PathStatus;

typedef struct {
    StatusPowerDisplay measured;
    PowerGlyph glyph;
    BatteryStatus battery;
    BypassStatus bypass;
    PumpStatus pump;
    PathStatus path;
    const char *adapter, *protocol;
    bool writable, showVote, requested, pumpWattsKnown, low, reserve;
    unsigned voteMa, pumpMw, etaMinutes;
    int segment;
} PowerDisplayModel;

static inline int64_t status_signed32(int64_t value) {
    return value > INT32_MAX && value <= UINT32_MAX ? value - INT64_C(4294967296) : value;
}

static inline GaugePack status_pack(bool ok, int64_t error, int64_t mv, int64_t ma) {
    ma = status_signed32(ma);
    /* Bq27z561Gauge.h wordCredible and kMaxCurrentMa. */
    if (!ok || error || mv < 2500 || mv > 5000 || ma < -16000 || ma > 16000)
        return (GaugePack){0};
    return (GaugePack){.valid = true, .mv = (int)mv, .ma = (int)ma};
}

static inline bool status_fresh(int64_t stamp, int64_t now) {
    /* Expire after two missed 5 s direct-gauge publications (PianoPower.cpp). */
    return stamp > 0 && now >= stamp && now - stamp < 10000;
}

/* A fresh connector event can precede the next gauge poll. Keep independent
 * battery readings while withdrawing all evidence tied to the old cable.
 * Call before joining any policy, pump or pack diagnostics. */
typedef enum { ConnectorUnknown, ConnectorConflict, ConnectorSink } ConnectorState;

static inline ConnectorState status_connector(PianoPowerSample *p, int64_t stamp, int64_t now,
                                    int64_t updated, bool known, bool sink) {
    /* SM8750_CONTRACT_FRESH_MS in Sm8750Power/ChargeContract.h. */
    if (!known || updated <= 0 || updated > now || now - updated > 15000) return ConnectorUnknown;
    if (updated >= stamp && p->sourceKnown && p->online != sink) {
        *p = (PianoPowerSample){
            .valid = p->valid, .warn = p->warn, .critical = p->critical,
            .percentValid = p->percentValid, .percent = p->percent,
            .voltageValid = p->voltageValid, .voltageMv = p->voltageMv,
            .amperageValid = p->amperageValid, .amperageMa = p->amperageMa,
            .thermalValid = p->thermalValid, .temperatureC = p->temperatureC,
            .telemetry = {.batteryKnown = p->telemetry.batteryKnown, .batteryMw = p->telemetry.batteryMw},
        };
        return ConnectorConflict;
    }
    return p->sourceKnown && p->online && sink ? ConnectorSink : ConnectorUnknown;
}

/* GaugePackA/B are published before the battery and have no common sequence.
 * Check the exact signed sum from Bq27z561Gauge::combinePacks and
 * PowerSourceMap::divRoundSigned before using per-pack details together. */
static inline bool status_packs_match(const PianoPowerSample *p) {
    int64_t uw = 0;
    int mv = 0, count = 0;
    for (unsigned i = 0; i < 2; ++i) {
        GaugePack pack = p->pack[i];
        if (!pack.valid) continue;
        ++count;
        mv += pack.mv;
        uw += (int64_t)pack.mv * pack.ma;
    }
    if (!count || !p->telemetry.batteryKnown) return false;
    return (!p->voltageValid || mv / count == p->voltageMv) &&
        (uw + (uw < 0 ? -500 : 500)) / 1000 == p->telemetry.batteryMw;
}

static inline const char *status_adapter(unsigned type) {
    switch (type) {
        case 1: return "SDP";
        case 2: return "CDP";
        case 3: return "DCP";
        case 4: return "Float";
        case 5: case 6: case 7: case 8: return "QC";
        case 9: return "Type-C";
        case 10: case 11: case 12: return "PD";
        case 15: return "OCP";
        default: return "USB";
    }
}

static inline bool status_valid_limit(unsigned pct) {
    return pct == 0 || (pct >= 55 && pct <= 100);
}

static inline int status_segment(unsigned pct, bool manual) {
    if (manual) return pct && pct < 100 ? -1 : 3;
    if (!pct || pct == 100) return 0;
    return pct == 80 ? 1 : pct == 85 ? 2 : -1;
}

typedef struct {
    unsigned limit;
    bool manual, pending, accepted;
    uint64_t generation;
    double deadline;
    int error;
    bool timedOut;
} ChargeIntent;

static inline bool status_suspended(bool systemAsleep, bool screenAsleep, bool sessionActive) {
    return systemAsleep || screenAsleep || !sessionActive;
}

typedef struct {
    unsigned limit;
    bool manual, known;
} ChargeSetting;

static inline bool status_same_charge(unsigned a, bool manualA, unsigned b, bool manualB) {
    return manualA == manualB && (a ? a : 100) == (b ? b : 100);
}

static inline bool status_can_restore(ChargeSetting saved, bool writable, bool pending,
                                      unsigned limit, bool manual) {
    return saved.known && status_valid_limit(saved.limit) && writable && !pending &&
        !status_same_charge(saved.limit, saved.manual, limit, manual);
}

static inline ChargeIntent status_begin_charge(ActionTicket ticket, unsigned limit, bool manual) {
    return (ChargeIntent){.limit = limit, .manual = manual, .pending = true,
        .generation = ticket.generation, .deadline = ticket.deadline};
}

static inline bool status_expire(ChargeIntent *intent, double now) {
    if (!intent->pending || now < intent->deadline) return false;
    intent->pending = false;
    intent->timedOut = true;
    return true;
}

static inline bool status_write_result(ChargeIntent *intent, uint64_t generation, int error, double now) {
    if (!intent->pending || generation != intent->generation || intent->accepted) return false;
    if (status_expire(intent, now)) return false;
    if (error) {
        intent->error = error;
        intent->pending = false;
    } else {
        intent->accepted = true;
    }
    return true;
}

/* Only an on-time readback after a successful write can be persisted. A late
 * match can still update the live label, even after a system call timed out. */
static inline bool status_reconcile(ChargeIntent *intent, uint64_t generation,
                                    const PianoPowerSample *p, double now) {
    if (!intent->pending || generation != intent->generation || status_expire(intent, now) ||
        !intent->accepted || !p->valid || !p->controlsKnown || strcmp(p->mode, "active") ||
        !status_same_charge(p->chargeLimitPct, p->manualBypass, intent->limit, intent->manual))
        return false;
    intent->pending = false;
    return true;
}

static inline PumpStatus status_pump(const PianoPowerSample *p) {
    if (p->pumpLost) return PumpLost;
    if (p->hwFaultLatched || !strcmp(p->pumpState, "fault")) return PumpFault;
    if (!strcmp(p->pumpState, "latched")) return PumpLatched;
    if (!strcmp(p->pumpState, "stopping")) return PumpStopping;
    if (!strcmp(p->pumpState, "opening") || !strcmp(p->pumpState, "enabling") ||
        !strcmp(p->pumpState, "set-start") || !strcmp(p->pumpState, "buck-hold")) return PumpOpening;
    if (!p->pumpSwitching) return PumpOff;
    if (p->pumpKnown && p->pumpEnabled && p->pumpPresent &&
        (!strcmp(p->pumpState, "cc") || !strcmp(p->pumpState, "cv"))) return PumpRunning;
    return PumpPending;
}

static inline BypassStatus status_bypass(const PianoPowerSample *p, bool active) {
    if (!active) return NoBypass;
    if (p->bypassFailed) return BypassFailed;
    bool manual = !strcmp(p->bypassReason, "manual");
    if (p->inhibited && (p->manualBypass || p->bypassActive)) return BypassInhibited;
    if (!p->bypassActive) {
        if (p->limitHeld) return BypassHeld;
        if (p->manualBypass) {
            /* McaPolicy.h manualBypassLow latches on the lowest SOC. The
             * driver does not publish its history inside the 20..24% band. */
            if (!p->dualPackValid || !p->pack[0].socValid || !p->pack[1].socValid)
                return BypassUnconfirmed;
            unsigned a = p->pack[0].soc, b = p->pack[1].soc;
            unsigned lowest = a < b ? a : b;
            if (lowest < 20) return BypassInhibited;
            if (lowest < 25) return BypassUnconfirmed;
            return BypassPending;
        }
        return strstr(p->state, "bypass") ? BypassPending : NoBypass;
    }
    if (!p->policyKnown || strcmp(p->state, "bypass") || !p->supervised ||
        p->unanswered || p->hvFailed || p->ppsFailed || !p->chargingKnown || p->charging)
        return BypassPending;
    if (!strcmp(p->bypassReason, "thermal")) return BypassThermal;
    if (!strcmp(p->bypassReason, "full")) return BypassFull;
    if (!strcmp(p->bypassReason, "limit") && p->chargeLimitPct >= 55 && p->chargeLimitPct < 100)
        return BypassLimit;
    if (manual && p->manualBypass) return BypassManual;
    return BypassPending;
}

/* Match McaControl::state() rather than treating every owned control as HV.
 * A 5 V dirty controller can publish "supervising" with an unverified floor. */
static inline const char *status_hv(const PianoPowerSample *p) {
    if (!p->hvOwned || p->hvMv < 8000 || p->hvMv > 13000) return NULL;
    /* McaPolicy.h busInRange and hvActive use wider hold windows after
     * the boost has settled. Never promote a vote contradicted by VBUS. */
    unsigned bus = p->systemVoltageInMv;
    if (bus && (p->hvMv == 12000 ? (bus < 10800 || bus > 13200) : (bus < 7800 || bus > 10200)))
        return NULL;
    if (!strcmp(p->hvMode, "fixed12") && !strcmp(p->state, "supervising-12v") && p->hvMv == 12000) return "PD";
    if (!strcmp(p->hvMode, "fixed") && !strcmp(p->state, "supervising-9v") && p->hvMv == 9000) return "PD";
    if (!strcmp(p->hvMode, "pps") && !strcmp(p->state, "supervising-pps")) return "PPS";
    if (!strcmp(p->hvMode, "qc") && !strcmp(p->state, "supervising-qc")) return "QC";
    return NULL;
}

static inline PowerDisplayModel status_resolve(const PianoPowerSample *p) {
    PowerDisplayModel d = {.segment = -1};
    if (!p || !p->valid) return d;
    bool active = !strcmp(p->mode, "active");
    d.writable = active && p->controlsKnown && status_valid_limit(p->chargeLimitPct);
    if (d.writable) d.segment = status_segment(p->chargeLimitPct, p->manualBypass);
    d.measured = status_power_display(p->online && p->sourceKnown, p->telemetry);
    d.low = p->critical || p->warn || (p->percentValid && p->percent < 25);
    if (!p->sourceKnown) {
        d.measured.showLoad = false;
        if (d.measured.source == StatusPowerLoad)
            d.measured = status_power_display(false, (StatusPowerTelemetry){
                .batteryKnown = p->telemetry.batteryKnown, .batteryMw = p->telemetry.batteryMw});
        return d;
    }
    if (!p->online) {
        d.glyph = GlyphBattery;
        d.battery = BatteryOffline;
    } else {
        d.glyph = GlyphExternal;
        d.adapter = status_adapter(p->typeRaw);
        d.reserve = p->effectiveKnown && !p->external;
        d.pump = status_pump(p);
        d.bypass = status_bypass(p, active);
        bool draining = !p->charging && p->telemetry.batteryKnown && p->telemetry.batteryMw < 0;
        /* Instantaneous negative power describes battery flow, not source
         * quality. Keep a settled bypass unless reserve takes precedence. */
        if (draining || d.reserve || p->critical || p->warn) d.glyph = GlyphBattery;
        if (d.reserve || p->critical || p->warn) d.battery = BatteryDraining;
        else if (d.bypass >= BypassLimit) d.battery = BatteryBypass;
        else if (draining) d.battery = BatteryDraining;
        else if (p->chargingKnown && p->charging) d.battery = BatteryCharging;
        else if (p->fullKnown && p->fullyCharged) d.battery = BatteryFull;
        else d.battery = BatteryPlugged;

        bool failed = p->hvFailed || p->ppsFailed || p->bypassFailed || p->unanswered;
        bool steady = active && p->policyKnown && p->supervised && !failed && !p->inhibited;
        const char *hv = steady ? status_hv(p) : NULL;
        if (d.pump == PumpRunning) {
            d.path = PathPump;
            d.protocol = p->mippsVerified ? "MiPPS 2:1" :
                hv && !strcmp(hv, "PPS") ? "PPS 2:1" : "SC8541 2:1";
            if (p->adcValid && p->pumpVbusMv >= 4000 && p->pumpVbusMv <= 22000 && p->pumpIbusMa <= 16000) {
                d.pumpWattsKnown = true;
                d.pumpMw = (unsigned)(((uint64_t)p->pumpVbusMv * p->pumpIbusMa + 500) / 1000);
            }
        } else if (active && failed) d.path = PathFailed;
        else if (active && p->inhibited) d.path = PathInhibited;
        else if (hv) {
            d.path = PathHV;
            d.protocol = hv;
        } else if (steady && !strcmp(p->state, "supervising") && !strcmp(p->hvMode, "5v") &&
                   !p->hvOwned && p->systemVoltageInMv >= 4500 && p->systemVoltageInMv <= 5500 &&
                   p->systemCurrentInMa && (p->requestKnown || p->expectedMa > 100)) {
            d.path = PathBuck;
        } else if (active && p->state[0] && strcmp(p->state, "idle") && strcmp(p->state, "bypass"))
            d.path = PathTransition;

        if (d.pump == PumpOff && (d.path == PathHV || d.path == PathBuck) && !d.bypass) {
            d.requested = p->requestKnown;
            d.voteMa = p->requestKnown ? p->inputLimitRequestMa : p->expectedMa;
            d.showVote = d.voteMa > 0 && (p->requestKnown || d.voteMa > 100);
        }
        if (active && d.battery == BatteryCharging && !d.bypass && !failed && !p->inhibited &&
            (d.pump == PumpRunning || (d.pump == PumpOff && d.path == PathHV))) d.glyph = GlyphFast;
    }
    if (p->timesValid) {
        if (d.battery == BatteryDraining || d.battery == BatteryOffline) d.etaMinutes = p->timeToEmptyMin;
        if (d.battery == BatteryCharging && !d.bypass && !p->manualBypass && !p->limitHeld &&
            (!p->chargeLimitPct || p->chargeLimitPct == 100)) d.etaMinutes = p->timeToFullMin;
        if (d.etaMinutes >= 65535) d.etaMinutes = 0;
    }
    return d;
}

static inline double status_refresh_hz(int64_t mhz) {
    return mhz >= 1000 && mhz <= 1000000 ? (double)mhz / 1000.0 : 0;
}

static inline int status_brightness(int64_t value, int64_t min, int64_t max) {
    if (min < 0 || max <= min || value < 0 || value > max || (value && value < min)) return -1;
    return value ? (int)llround(100.0 * (double)(value - min) / (double)(max - min)) : 0;
}

static inline uint8_t status_usb_step(int64_t byte) {
    return byte >= INT8_MIN && byte <= UINT8_MAX ? (uint8_t)byte : 0;
}

static inline bool status_tick_delta(uint32_t prev, uint32_t cur, uint64_t *sum) {
    uint32_t delta = cur - prev;
    if (delta > INT32_MAX) return false; /* reset rather than a nearby wrap */
    *sum += delta;
    return true;
}
#endif
