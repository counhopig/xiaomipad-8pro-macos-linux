// SPDX-License-Identifier: BSD-2-Clause-Patent
// SC8541 2:1 charge pump (0x6a on i2c5 GPIO 52/53) controller for PianoPower on piano.
// Wraps ChargePumpSession.c (piano_cp_decide) and enforces the full SC8541 hardware
// allowlist, read-back verification, watchdog kick, thermal/OCP guards, and safe
// pump-off-before-voltage-drop teardown. Opt-in via boot-arg piano-power-cp=1.
#pragma once
#include <Sm8750TlmmPins.h>
#include "Bq27z561Gauge.h"
#include "ChargeContract.h"
#include "McaPolicy.h"
#include "PianoCharging/PianoPower/ChargePump.h"
#include "PianoCharging/PianoPower/ChargePumpSession.h"
#include "PianoCharging/PianoPower/ChargeMipps.h"
#include <IOKit/IOLib.h>
#include <sys/random.h>
#include <string.h>

#if __has_include("mipps_keys_local.h")
#define PIANO_HAS_LOCAL_MIPPS_KEYS 1
#include "mipps_keys_local.h"
#else
#define PIANO_HAS_LOCAL_MIPPS_KEYS 0
#endif

extern "C" void piano_power_i2c5_lock(void);
extern "C" void piano_power_i2c5_unlock(void);

namespace pianopower {

inline bool cpBootEnabled(const char *args) {
    constexpr char key[] = "piano-power-cp=1";
    constexpr size_t n = sizeof(key) - 1;
    while (args && *args) {
        while (*args == ' ' || *args == '\t') ++args;
        const char *begin = args;
        while (*args && *args != ' ' && *args != '\t') ++args;
        if (size_t(args - begin) == n && !__builtin_memcmp(begin, key, n)) return true;
    }
    return false;
}

class Sc8541Hw {
    bool present_ = false, lost_ = false, switching_ = false, wdOwned_ = false;
    bool ctrl2Valid_ = false, chgEn_ = false, enabledSeen_ = false, stopProven_ = false;
    bool statValid_ = false, ctrl2ShadowValid_ = false;
    uint8_t ctrl2Shadow_ = 0;
    int wdSaved_ = -1;
    uint32_t faults_ = 0, busErrors_ = 0, busocpMa_ = 0, stopReason_ = 0;
    uint64_t lastKickMs_ = 0, guardAtMs_ = 0;
    uint8_t stat_[PIANO_CP_STAT_BYTES] = {};
    piano_cp_adc adc_{};

    static bool writeAllowed(uint8_t reg, uint8_t mask, uint8_t value, int savedWd) {
        const uint8_t v = uint8_t(value & mask);
        if (v != value) return false;
        for (const auto &w : pianopower::kCpAllowed)
            if (w.reg == reg && w.mask == mask && v >= w.lo && v <= w.hi) return true;
        return reg == PIANO_CP_REG_CTRL3 && mask == PIANO_CP_WD_MASK && savedWd >= 0 && v == uint8_t(savedWd);
    }

    void fail(uint32_t fault) {
        faults_ |= fault;
        lost_ = true;
        switching_ = false;
    }

    void busError() {
        faults_ |= PIANO_CP_FAULT_BUS;
        if (++busErrors_ >= PIANO_CP_MAX_BUS_ERRORS) {
            lost_ = true;
            switching_ = false;
        }
    }

    template<class Bus>
    bool readReg(Bus &bus, uint8_t reg, uint8_t *val) {
        if (bus.read(PIANO_CP_ADDRESS, reg, val, 1) != 0) { busError(); return false; }
        busErrors_ = 0;
        return true;
    }

    template<class Bus>
    bool writeRegRaw(Bus &bus, uint8_t reg, uint8_t val) {
        const uint8_t tx[2] = {reg, val};
        if (bus.write(PIANO_CP_ADDRESS, tx, 2) != 0) { busError(); return false; }
        busErrors_ = 0;
        return true;
    }

    template<class Bus>
    bool writeChecked(Bus &bus, uint8_t reg, uint8_t mask, uint8_t value) {
        if (lost_ || !present_) return false;
        if (!writeAllowed(reg, mask, value, wdSaved_)) { fail(PIANO_CP_FAULT_REFUSED); return false; }
        uint8_t old = 0, back = 0;
        if (!readReg(bus, reg, &old)) return false;
        if (mask != 0xff) {
            uint8_t again = 0;
            if (!readReg(bus, reg, &again)) return false;
            if (again != old) { fail(PIANO_CP_FAULT_READBACK); return false; }
        }
        const uint8_t next = uint8_t((old & ~mask) | value);
        if (!writeRegRaw(bus, reg, next)) return false;
        if (!readReg(bus, reg, &back)) return false;
        if ((back & mask) != value) { fail(PIANO_CP_FAULT_READBACK); return false; }
        return true;
    }

    template<class Bus>
    bool readStatus(Bus &bus, uint8_t out[PIANO_CP_STAT_BYTES]) {
        if (bus.read(PIANO_CP_ADDRESS, PIANO_CP_REG_STAT_FIRST, out, PIANO_CP_STAT_BYTES) != 0) {
            busError();
            return false;
        }
        busErrors_ = 0;
        return true;
    }

public:
    bool present() const { return present_; }
    bool lost() const { return lost_; }
    bool switching() const { return switching_; }
    bool chgEn() const { return chgEn_; }
    bool stopPending() const { return guardAtMs_ != 0; }
    uint32_t busOcpMa() const { return busocpMa_; }
    uint32_t faults() const { return faults_; }
    const uint8_t *stat() const { return stat_; }
    const piano_cp_adc &adc() const { return adc_; }
    bool kickDue(uint64_t now) const { return switching_ && now >= lastKickMs_ + PIANO_CP_KICK_MS; }
    bool guardDue(uint64_t now) const { return guardAtMs_ && now >= guardAtMs_; }

    template<class Bus>
    bool probe(Bus &bus) {
        uint8_t id = 0;
        if (!readReg(bus, PIANO_CP_REG_DEVICE, &id)) return false;
        present_ = (id == PIANO_CP_DEVICE_ID);
        if (!present_) faults_ |= PIANO_CP_FAULT_ID;
        return present_;
    }

    template<class Bus>
    bool readAdc(Bus &bus, piano_cp_adc *out) {
        static constexpr struct { uint32_t num, den; } kScale[PIANO_CP_ADC_CHANNELS] = {
            {2500, 1000}, {3750, 1000}, {5000, 1000}, {5000, 1000}, {1250, 1000},
            {1250, 1000}, {3125, 1000}, {1, 1}, {1, 1}, {5, 1},
        };
        out->valid = 0;
        uint8_t ctrl = 0;
        if (!readReg(bus, PIANO_CP_REG_ADC_CTRL1, &ctrl)) return false;
        if (!(ctrl & PIANO_CP_ADC_EN)) return false;
        uint8_t raw[2 * PIANO_CP_ADC_CHANNELS] = {};
        if (bus.read(PIANO_CP_ADDRESS, PIANO_CP_REG_ADC_BASE, raw, sizeof raw) != 0) {
            busError();
            return false;
        }
        busErrors_ = 0;
        int32_t v[PIANO_CP_ADC_CHANNELS] = {};
        for (unsigned c = 0; c < PIANO_CP_ADC_CHANNELS; ++c) {
            const uint32_t r = (uint32_t(raw[2 * c]) << 8) | raw[2 * c + 1];
            v[c] = int32_t(uint64_t(r) * kScale[c].num / kScale[c].den);
        }
        out->ibus_ma = v[PIANO_CP_ADC_IBUS];
        out->vbus_mv = v[PIANO_CP_ADC_VBUS];
        out->vac1_mv = v[PIANO_CP_ADC_VAC1];
        out->vac2_mv = v[PIANO_CP_ADC_VAC2];
        out->vout_mv = v[PIANO_CP_ADC_VOUT];
        out->vbat_mv = v[PIANO_CP_ADC_VBAT];
        out->ibat_ma = v[PIANO_CP_ADC_IBAT];
        out->tsbus_raw = v[PIANO_CP_ADC_TSBUS];
        out->tsbat_raw = v[PIANO_CP_ADC_TSBAT];
        out->tdie_dc = v[PIANO_CP_ADC_TDIE];
        out->valid = (1u << PIANO_CP_ADC_CHANNELS) - 1u;
        return true;
    }

    template<class Bus>
    void poll(Bus &bus) {
        uint8_t ctrl2 = 0;
        ctrl2Valid_ = readReg(bus, PIANO_CP_REG_CTRL2, &ctrl2);
        chgEn_ = ctrl2Valid_ && (ctrl2 & PIANO_CP_CHG_EN) != 0;
        if (chgEn_) stopProven_ = false;
        if (!switching_ && !chgEn_) {
            adc_.valid = 0;
            return;
        }
        statValid_ = readStatus(bus, stat_);
        bool fault = ctrl2Valid_ && enabledSeen_ && !chgEn_;
        if (statValid_) {
            for (unsigned i = 0; i < sizeof(pianopower::kCpProtectionMask); ++i)
                fault |= ((stat_[i] | stat_[i + sizeof(pianopower::kCpProtectionMask)]) & pianopower::kCpProtectionMask[i]) != 0;
        }
        if (fault) faults_ |= PIANO_CP_FAULT_HW;
        enabledSeen_ |= chgEn_;
        readAdc(bus, &adc_);
    }

    template<class Bus>
    bool kick(Bus &bus, uint64_t now) {
        if (switching_ && lastKickMs_ && now > lastKickMs_ + PIANO_CP_KICK_LATE_MS) {
            faults_ |= PIANO_CP_FAULT_KICK_LATE;
            stop(bus, now, 0x4b49434bu);
            return false;
        }
        if (!writeChecked(bus, PIANO_CP_REG_CTRL3, PIANO_CP_WD_MASK, PIANO_CP_WD_ACTIVE)) {
            if (switching_ || lost_) stop(bus, now, 0x57444f47u);
            return false;
        }
        lastKickMs_ = now;
        return true;
    }

    template<class Bus>
    bool setBusOcp(Bus &bus, uint32_t ma, uint64_t now) {
        if (ma < PIANO_CP_BUSOCP_MIN_MA) ma = PIANO_CP_BUSOCP_MIN_MA;
        if (ma > PIANO_CP_BUSOCP_MAX_MA) ma = PIANO_CP_BUSOCP_MAX_MA;
        ma = PIANO_CP_BUSOCP_MIN_MA + (ma - PIANO_CP_BUSOCP_MIN_MA) / 250u * 250u;
        if (!writeChecked(bus, PIANO_CP_REG_BUSOCP, 0x9f, PIANO_CP_ENC_BUSOCP(ma))) {
            if (switching_ || lost_) stop(bus, now, 0x4f435053u);
            return false;
        }
        busocpMa_ = ma;
        return true;
    }

    template<class Bus>
    bool start(Bus &bus, uint32_t busocpMa, uint64_t now) {
        if (lost_ || !present_ || switching_ || guardAtMs_) return false;
        uint8_t usbovp = 0;
        if (!readReg(bus, PIANO_CP_REG_USBOVP, &usbovp)) return false;
        if ((usbovp & PIANO_CP_USBOVP_MASK) != PIANO_CP_USBOVP_STOCK) {
            faults_ |= PIANO_CP_FAULT_VACOVP;
            return false;
        }
        if (!wdOwned_) {
            uint8_t ctrl3 = 0;
            if (!readReg(bus, PIANO_CP_REG_CTRL3, &ctrl3)) return false;
            wdSaved_ = ctrl3 & PIANO_CP_WD_MASK;
            wdOwned_ = true;
        }
        if (!writeChecked(bus, PIANO_CP_REG_CTRL3, PIANO_CP_WD_MASK, PIANO_CP_WD_ACTIVE)) return false;
        lastKickMs_ = now;
        uint32_t ocp = busocpMa ? busocpMa : PIANO_CP_BUSOCP_START_MA;
        if (ocp < PIANO_CP_BUSOCP_MIN_MA) ocp = PIANO_CP_BUSOCP_MIN_MA;
        if (ocp > PIANO_CP_BUSOCP_MAX_MA) ocp = PIANO_CP_BUSOCP_MAX_MA;
        ocp = PIANO_CP_BUSOCP_MIN_MA + (ocp - PIANO_CP_BUSOCP_MIN_MA) / 250u * 250u;
        const struct { uint8_t reg, mask, value; } seq[] = {
            {PIANO_CP_REG_BATOVP,     0xff, PIANO_CP_ENC_BATOVP(PIANO_CP_BATOVP_MV)},
            {PIANO_CP_REG_BATOVP_ALM, 0xff, PIANO_CP_ENC_BATOVP(PIANO_CP_BATOVP_ALM_MV)},
            {PIANO_CP_REG_BUSOVP,     0xff, PIANO_CP_ENC_BUSOVP(PIANO_CP_BUSOVP_MV)},
            {PIANO_CP_REG_BUSOVP_ALM, 0xff, PIANO_CP_ENC_BUSOVP(PIANO_CP_BUSOVP_ALM_MV)},
            {PIANO_CP_REG_BUSOCP,     0x9f, PIANO_CP_ENC_BUSOCP(ocp)},
            {PIANO_CP_REG_BATOCP,     0xff, PIANO_CP_ENC_BATOCP(PIANO_CP_BATOCP_MA)},
            {PIANO_CP_REG_TEMP_CTRL,  PIANO_CP_TSHUT_DISABLE, 0},
            {PIANO_CP_REG_CTRL2,      PIANO_CP_EN_BYPASS, 0},
            {PIANO_CP_REG_ADC_CTRL2,  0xff, 0},
            {PIANO_CP_REG_ADC_CTRL1,  0xc3, PIANO_CP_ADC_EN},
        };
        for (const auto &w : seq) {
            if (!writeChecked(bus, w.reg, w.mask, w.value)) { stop(bus, now, 0x41524d00u); return false; }
        }
        busocpMa_ = ocp;
        ctrl2ShadowValid_ = false;
        {
            uint8_t c = 0, d = 0;
            if (readReg(bus, PIANO_CP_REG_CTRL2, &c) && readReg(bus, PIANO_CP_REG_CTRL2, &d) && c == d) {
                ctrl2Shadow_ = uint8_t(c & ~(PIANO_CP_CHG_EN | PIANO_CP_EN_BYPASS));
                ctrl2ShadowValid_ = true;
            }
        }
        if (!ctrl2ShadowValid_) { stop(bus, now, 0x43544c32u); return false; }
        piano_cp_adc checkAdc{};
        if (!readAdc(bus, &checkAdc) || checkAdc.tdie_dc > (PIANO_CP_TDIE_START_MAX_C - 1) * 10 || !readStatus(bus, stat_)) {
            if (checkAdc.tdie_dc > (PIANO_CP_TDIE_START_MAX_C - 1) * 10) faults_ |= PIANO_CP_FAULT_HW;
            stop(bus, now, 0x53544154u);
            return false;
        }
        statValid_ = false;
        if (!writeRegRaw(bus, PIANO_CP_REG_CTRL2, uint8_t(ctrl2Shadow_ | PIANO_CP_CHG_EN))) {
            stop(bus, now, 0x43484745u);
            return false;
        }
        ctrl2Valid_ = chgEn_ = enabledSeen_ = stopProven_ = false;
        switching_ = true;
        return true;
    }

    template<class Bus>
    void stop(Bus &bus, uint64_t now, uint32_t reason) {
        if (guardAtMs_) return;
        stopReason_ = reason;
        switching_ = false;
        if (!present_) return;
        stopProven_ = false;
        enabledSeen_ = false;
        uint8_t ctrl2 = 0, again = 0;
        const bool a = bus.read(PIANO_CP_ADDRESS, PIANO_CP_REG_CTRL2, &ctrl2, 1) == 0;
        const bool b = a && bus.read(PIANO_CP_ADDRESS, PIANO_CP_REG_CTRL2, &again, 1) == 0;
        const bool agree = a && b && ((ctrl2 ^ again) & uint8_t(~PIANO_CP_CHG_EN)) == 0;
        const uint8_t base = agree ? ctrl2 : ctrl2Shadow_;
        const bool okBase = agree || ctrl2ShadowValid_;
        const uint8_t stopBits = PIANO_CP_CHG_EN | PIANO_CP_EN_BYPASS;
        if (okBase) {
            const uint8_t next = uint8_t(base & ~stopBits);
            const uint8_t tx[2] = {PIANO_CP_REG_CTRL2, next};
            if (bus.write(PIANO_CP_ADDRESS, tx, 2) != 0) busError();
        }
        guardAtMs_ = now + PIANO_CP_GUARD_MS;
    }

    template<class Bus>
    bool guard(Bus &bus, uint64_t now) {
        if (!guardAtMs_ || now < guardAtMs_) return false;
        uint8_t ctrl2 = 0;
        if (!readReg(bus, PIANO_CP_REG_CTRL2, &ctrl2)) {
            guardAtMs_ = now + PIANO_CP_GUARD_MS;
            return false;
        }
        ctrl2Valid_ = true;
        chgEn_ = (ctrl2 & PIANO_CP_CHG_EN) != 0;
        if (chgEn_) {
            faults_ |= PIANO_CP_FAULT_STOP_STUCK;
            guardAtMs_ = 0;
            stop(bus, now, 0x53545543u);
            return false;
        }
        guardAtMs_ = 0;
        stopProven_ = true;
        if (wdOwned_ && wdSaved_ >= 0 && !lost_) {
            if (writeChecked(bus, PIANO_CP_REG_CTRL3, PIANO_CP_WD_MASK, uint8_t(wdSaved_))) {
                wdOwned_ = false;
            }
        }
        return true;
    }

    void fill(piano_cp_in *in, uint64_t now, bool armed, bool verified) {
        memset(in, 0, sizeof(*in));
        in->now_ms = now;
        in->armed = armed ? 1 : 0;
        in->present = present_ ? 1 : 0;
        in->lost = lost_ ? 1 : 0;
        in->switching = chgEn_ ? 1 : 0;
        in->ctrl2_valid = ctrl2Valid_ ? 1 : 0;
        in->stop_proven = stopProven_ ? 1 : 0;
        in->faults = faults_;
        faults_ = 0;
        in->stat_valid = statValid_ ? 1 : 0;
        memcpy(in->stat, stat_, sizeof(stat_));
        in->adc = adc_;
        in->busocp_ma = busocpMa_;
        in->last_kick_ms = lastKickMs_;
        in->mipps_done = 1;
        in->mipps_verified = verified ? 1 : 0;
        in->post_start_verified = verified ? 1 : 0;
        in->source_budget_ma = verified ? PIANO_CP_BUDGET_VERIFIED_MA : PIANO_CP_BUDGET_STANDARD_MA;
    }
};

class McaPump {
    bool enabled_ = false;
    bool probed_ = false;
    Sc8541Hw hw_;
    PianoCpConfig cfg_{};
    PianoCpState st_{};
    PianoCpPlan plan_{};
    piano_cp_in drv_{};

    uint32_t attachSeq_ = 0;
    uint32_t boardGen_ = 0;
    uint8_t boardDone_ = 0, boardTries_ = 0;
    bool wasConnected_ = false;
    bool pdVerified_ = false;

    // HyperOS 4 MiPPS 67 W authenticator
    PianoMippsKeys mippsKeys_{};
    PianoMipps mipps_{};
    bool mippsActive_ = false, mippsAttempted_ = false, mippsOpInFlight_ = false;
    bool needPdoRefresh_ = false;
    uint32_t mippsServiceGen_ = 0, mippsAttachSeq_ = 0;
    uint64_t mippsWaitUntil_ = 0;
    uint32_t cachedApdoMin_ = 0, cachedApdoMax_ = 0, cachedApdoMa_ = 0;
    uint32_t lastApdoMaxMv_ = 0, lastApdoMa_ = 0;
    uint32_t peakBusMw_ = 0, peakVbusMv_ = 0, peakIbusMa_ = 0;
    int32_t peakIbatMa_ = 0;

    // Pending MCA operations serialized through McaControl::PumpOp
    uint32_t wantIcl_ = 0xffffffffu, wantFcc_ = 0xffffffffu;
    uint32_t setIcl_ = 100, setFcc_ = 500;
    bool buckReadbackOk_ = false;
    uint32_t ppsPendingWord_ = 0, ppsTakenWord_ = 0;
    uint64_t ppsAckMs_ = 0, ppsBusMs_ = 0;
    uint8_t qcPendingPulse_ = 0;
    int32_t qcPulsesTaken_ = 0;
    uint64_t qcAckMs_ = 0, qcBusMs_ = 0;
    bool needVbusRead_ = false;
    bool needHandback5v_ = false;
    bool needRestoreIcl100_ = false;
    uint32_t handbackProp_ = 0x21019u;
    int32_t freshVbusMv_ = 0;
    uint64_t freshVbusAt_ = 0;
    bool opInFlight_ = false;
    uint32_t opProp_ = 0;
    bool mayStartCached_ = false;

    char traceBuf_[1024] = {};
    size_t traceLen_ = 0;

    void trace(const char *msg) {
        size_t n = strlen(msg);
        if (!n) return;
        if (traceLen_ + n + 3 >= sizeof(traceBuf_)) {
            size_t drop = (traceLen_ + n + 3) - sizeof(traceBuf_);
            if (drop < traceLen_) {
                memmove(traceBuf_, traceBuf_ + drop, traceLen_ - drop);
                traceLen_ -= drop;
            } else traceLen_ = 0;
        }
        memcpy(traceBuf_ + traceLen_, msg, n);
        traceLen_ += n;
        traceBuf_[traceLen_++] = ';';
        traceBuf_[traceLen_++] = ' ';
        traceBuf_[traceLen_] = 0;
    }

    template<class Fn>
    void withI2c5(Fn fn) {
        const unsigned pins[2] = {PIANO_POWER_GAUGE_A_SDA, PIANO_POWER_GAUGE_A_SCL};
        sm8750tlmm::I2cBus bus;
        piano_power_i2c5_lock();
        if (bus.map(PIANO_POWER_TLMM, pins)) {
            sm8750i2c::I2cTiming timing = sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs);
            nanoseconds_to_absolutetime(100000ULL, &timing.busFree);
            nanoseconds_to_absolutetime(50000000ULL, &timing.stretch);
            bus.take(timing);
            fn(bus);
            bus.close();
        }
        piano_power_i2c5_unlock();
    }

    static bool bestApdo(const Sm8750ChargeContract &c, const uint32_t (*unmapped)[3],
                         uint32_t &minMv, uint32_t &maxMv, uint32_t &ma) {
        minMv = maxMv = ma = 0;
        if (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE && c.pdos) {
            for (unsigned i = 0; i < c.pdos && i < 7; ++i) {
                uint32_t p = c.source_pdo[i];
                if ((p >> 28) != 12u) continue;
                uint32_t lo = ((p >> 8) & 255u) * 100u;
                uint32_t hi = ((p >> 17) & 255u) * 100u;
                uint32_t cur = (p & 127u) * 50u;
                if (lo >= 3300 && hi >= 9000 && hi <= 21000 && cur >= 1500 && cur > ma) {
                    minMv = lo; maxMv = hi; ma = cur;
                }
            }
        }
        if (!ma && unmapped) {
            for (unsigned i = 0; i < 7; ++i) {
                const uint32_t lo = unmapped[i][0], hi = unmapped[i][1], cur = unmapped[i][2];
                if (!lo || lo >= hi) continue;
                if (lo >= 3300 && hi >= 9000 && hi <= 21000 && cur >= 1500 && cur <= 6350) {
                    const uint32_t clamped = cur > 6000u ? 6000u : cur;
                    if (clamped > ma) { minMv = lo; maxMv = hi; ma = clamped; }
                }
            }
        }
        return ma != 0;
    }

public:
    void init(bool enabled) {
        enabled_ = enabled;
        piano_cp_config_default(&cfg_);
        cfg_.mca = 1;
        cfg_.fast = 1;
        cfg_.full_charge = 1;
        cfg_.qc3 = 1;
        cfg_.mipps = 0;
        cfg_.require_auth = 0;
        piano_cp_init(&st_);
        plan_ = {};
        drv_ = {};
        memset(&mippsKeys_, 0, sizeof(mippsKeys_));
        memset(&mipps_, 0, sizeof(mipps_));
#if PIANO_HAS_LOCAL_MIPPS_KEYS
        const unsigned count = unsigned(sizeof(piano_mipps_keys) / sizeof(piano_mipps_keys[0]));
        mippsKeys_.count = count < PIANO_MIPPS_KEYS_MAX ? count : PIANO_MIPPS_KEYS_MAX;
        for (unsigned i = 0; i < mippsKeys_.count; ++i) {
            memcpy(mippsKeys_.k[i].seed, piano_mipps_keys[i].seed, 16);
            memcpy(mippsKeys_.k[i].key, piano_mipps_keys[i].key, 32);
        }
        if (mippsKeys_.count) cfg_.mipps = 1;
#endif
    }

    bool enabled() const { return enabled_; }
    bool active() const { return plan_.owns_volt || hw_.switching() || hw_.stopPending() || needHandback5v_ || needRestoreIcl100_; }
    bool ownsVolt() const { return plan_.owns_volt != 0 || needHandback5v_ || needRestoreIcl100_; }
    bool mayStart() const { return enabled_ && mayStartCached_; }
    bool mippsBusy() const { return enabled_ && (mippsActive_ || piano_mipps_cleanup_pending(&mipps_)); }
    bool boardConfigured() const { return !enabled_ || boardDone_ == 7 || boardTries_ >= 5; }
    bool takePdoRefresh() { bool r = needPdoRefresh_; needPdoRefresh_ = false; return r; }
    bool sleepReady() const { return !enabled_ || (plan_.sleep_ready && !hw_.switching() && !hw_.stopPending() && !needHandback5v_ && !needRestoreIcl100_ && !piano_mipps_cleanup_pending(&mipps_)); }
    bool switching() const { return hw_.switching() || hw_.chgEn(); }
    bool adcValid() const { return hw_.adc().valid != 0; }
    int32_t adcVbusMv() const { return hw_.adc().vbus_mv; }
    int32_t adcIbusMa() const { return hw_.adc().ibus_ma; }
    bool buckPaused() const { return setIcl_ == 0u; }
    const char *stateName() const { return piano_cp_state_name(st_.state); }
    const char *exitName() const { return piano_cp_exit_name(st_.exit_reason); }
    const char *traceText() const { return traceBuf_; }

    void syncBuckFromControl(unsigned expectedIcl, unsigned currentFcc) {
        if (!ownsVolt()) {
            setIcl_ = expectedIcl;
            setFcc_ = currentFcc ? currentFcc : 500u;
            buckReadbackOk_ = (expectedIcl <= 500u);
        }
    }

    void updateVbus(int32_t mv, uint64_t now) {
        if (mv >= 4000) {
            freshVbusMv_ = mv;
            freshVbusAt_ = now;
            if (ppsAckMs_ && now >= ppsAckMs_) ppsBusMs_ = now;
            if (qcAckMs_ && now >= qcAckMs_) qcBusMs_ = now;
        }
    }

    bool nextMcaOp(uint64_t now, uint32_t &prop, uint32_t &val, bool &isWrite, uint8_t blob[16], uint8_t &blobLen) {
        blobLen = 0;
        if (!enabled_ || opInFlight_) return false;
        // 0. Stock board configuration on every ADSP charger generation (0x201c=1, 0x201a=OTG_CFG, 0x201b=0x708).
        if (boardGen_ && boardDone_ != 7 && boardTries_ < 5) {
            if (!(boardDone_ & 1u)) {
                prop = 0x201cu; val = 1u; isWrite = true;
                opInFlight_ = true; opProp_ = prop;
                return true;
            }
            if (!(boardDone_ & 2u)) {
                static constexpr uint32_t kOtgCfg[4] = {0u, 1u, 0xffffffffu, 0xffffffffu};
                prop = 0x201au; val = 0u; isWrite = true;
                for (unsigned i = 0; i < 4; ++i) pbat_put32(blob + 4 * i, kOtgCfg[i]);
                blobLen = 16;
                opInFlight_ = true; opProp_ = prop;
                return true;
            }
            if (!(boardDone_ & 4u)) {
                prop = 0x201bu; val = 0x708u; isWrite = true;
                opInFlight_ = true; opProp_ = prop;
                return true;
            }
        }
        // 1. Safe teardown / handback ops have highest priority.
        if (needHandback5v_) {
            prop = handbackProp_; val = 5000u; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (needRestoreIcl100_) {
            prop = 0x2008u; val = 100u; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (needVbusRead_) {
            prop = 0x20002u; val = 0; isWrite = false;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        // 2. HyperOS 4 MiPPS 67 W authentication (runs while at 5 V before pump/HV).
        if (mippsActive_ && !mippsOpInFlight_ && now >= mippsWaitUntil_) {
            const int attachOk = (wasConnected_ && attachSeq_ == mippsAttachSeq_ && boardGen_ == mippsServiceGen_) ? 1 : 0;
            const int svcOk = (boardGen_ == mippsServiceGen_) ? 1 : 0;
            PianoMippsRequest req{};
            piano_mipps_next(&mipps_, now, attachOk, svcOk, &req);
            if (req.kind == PIANO_MIPPS_REQ_WRITE || req.kind == PIANO_MIPPS_REQ_READ) {
                prop = req.prop;
                isWrite = (req.kind == PIANO_MIPPS_REQ_WRITE);
                if (isWrite) {
                    if (req.len == 16) {
                        memcpy(blob, req.data, 16);
                        blobLen = 16;
                        val = pbat_le32(req.data);
                    } else {
                        val = pbat_le32(req.data);
                    }
                } else {
                    val = 0;
                }
                opInFlight_ = true;
                mippsOpInFlight_ = true;
                opProp_ = prop;
                return true;
            }
            mippsWaitUntil_ = req.wait_until_ms;
            if (mipps_.state == PIANO_MIPPS_DONE) {
                mippsActive_ = false;
                pdVerified_ = (mipps_.verified != 0);
                char msg[112];
                snprintf(msg, sizeof(msg), "mipps-done v=%u id=%08x cmd=%u err=%s",
                         mipps_.verified, mipps_.adapter_id, mipps_.last_cmd, piano_mipps_error_name(mipps_.error));
                trace(msg);
                if (pdVerified_) {
                    cachedApdoMin_ = cachedApdoMax_ = cachedApdoMa_ = 0;
                    needPdoRefresh_ = true;
                }
            }
        }
        if (!ownsVolt()) return false;
        if (wantIcl_ != 0xffffffffu && wantIcl_ != setIcl_) {
            prop = 0x2008u; val = wantIcl_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (wantFcc_ != 0xffffffffu && wantFcc_ != setFcc_) {
            prop = 0x2005u; val = wantFcc_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (ppsPendingWord_) {
            prop = 0x21018u; val = ppsPendingWord_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (qcPendingPulse_) {
            prop = 0x201du; val = qcPendingPulse_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        return false;
    }

    void onMcaOpDone(uint32_t prop, uint32_t val, bool isWrite, bool ok, uint64_t now,
                     const uint8_t *data = nullptr, uint8_t dataLen = 0) {
        opInFlight_ = false;
        opProp_ = 0;
        if (mippsOpInFlight_) {
            mippsOpInFlight_ = false;
            uint8_t tmp[16] = {};
            uint32_t len = 0;
            if (!isWrite && ok) {
                if (data && dataLen >= 16) { memcpy(tmp, data, 16); len = 16; }
                else { pbat_put32(tmp, val); len = 4; }
            }
            piano_mipps_reply(&mipps_, now, ok ? 0 : -1, tmp, len);
            mippsWaitUntil_ = now;
            return;
        }
        if (isWrite && (prop == 0x201cu || prop == 0x201au || prop == 0x201bu)) {
            if (ok) {
                if (prop == 0x201cu) boardDone_ |= 1u;
                else if (prop == 0x201au) boardDone_ |= 2u;
                else if (prop == 0x201bu) boardDone_ |= 4u;
                if (boardDone_ == 7u) trace("board-cfg-ok(cp+otg+cid)");
            } else {
                ++boardTries_;
            }
            return;
        }
        if (!isWrite && prop == 0x20002u) {
            needVbusRead_ = false;
            if (ok && val >= 4000000u) {
                freshVbusMv_ = int32_t(val / 1000u);
                freshVbusAt_ = now;
                if (ppsAckMs_) ppsBusMs_ = now;
                if (qcAckMs_) qcBusMs_ = now;
            }
            return;
        }
        if (isWrite && (prop == 0x21019u || prop == 0x2011u) && val == 5000u) {
            if (ok) {
                needHandback5v_ = false;
                ppsTakenWord_ = 0; ppsAckMs_ = 0; ppsBusMs_ = 0;
                qcPulsesTaken_ = 0; qcAckMs_ = 0; qcBusMs_ = 0;
                if (setIcl_ != 100u) needRestoreIcl100_ = true;
                trace("handback-5v-ok");
            }
            return;
        }
        if (isWrite && prop == 0x2008u && needRestoreIcl100_ && val == 100u) {
            if (ok) { setIcl_ = 100u; buckReadbackOk_ = true; needRestoreIcl100_ = false; }
            return;
        }
        if (isWrite && prop == 0x2008u) {
            if (ok) { setIcl_ = val; buckReadbackOk_ = (val <= 500u); }
            wantIcl_ = 0xffffffffu;
            return;
        }
        if (isWrite && prop == 0x2005u) {
            if (ok) { setFcc_ = val; }
            wantFcc_ = 0xffffffffu;
            return;
        }
        if (isWrite && prop == 0x21018u) {
            if (ok) {
                ppsTakenWord_ = val;
                ppsAckMs_ = now;
                needVbusRead_ = true;
            }
            ppsPendingWord_ = 0;
            return;
        }
        if (isWrite && prop == 0x201du) {
            if (ok) {
                qcPulsesTaken_ += (val == PIANO_CHG_QC_UP ? 1 : -1);
                qcAckMs_ = now;
                needVbusRead_ = true;
            }
            qcPendingPulse_ = 0;
            return;
        }
    }

    void step(uint64_t now, uint32_t serviceGen, const Sm8750ChargeContract &c,
              const McaReadings *m, const McaProtection &h, const uint32_t (*unmapped)[3],
              unsigned userLimit, bool stop, bool awake, bool sleepPending, bool online, bool healthy) {
        if (!enabled_) return;

        if (serviceGen && serviceGen != boardGen_) {
            boardGen_ = serviceGen;
            boardDone_ = 0;
            boardTries_ = 0;
        }

        const bool connected = c.connected && c.sink;
        if (connected && !wasConnected_) {
            ++attachSeq_;
            pdVerified_ = false;
            mippsAttempted_ = false;
            mippsActive_ = false;
            mippsOpInFlight_ = false;
            cachedApdoMin_ = cachedApdoMax_ = cachedApdoMa_ = 0;
            memset(&mipps_, 0, sizeof(mipps_));
            ppsTakenWord_ = 0; ppsAckMs_ = 0; ppsBusMs_ = 0;
            qcPulsesTaken_ = 0; qcAckMs_ = 0; qcBusMs_ = 0;
            ppsPendingWord_ = 0; qcPendingPulse_ = 0;
            wantIcl_ = wantFcc_ = 0xffffffffu;
        } else if (!connected && wasConnected_) {
            pdVerified_ = false;
            mippsAttempted_ = false;
            cachedApdoMin_ = cachedApdoMax_ = cachedApdoMa_ = 0;
            ppsPendingWord_ = 0; qcPendingPulse_ = 0;
            wantIcl_ = wantFcc_ = 0xffffffffu;
            if (setIcl_ == 0u || setIcl_ != 100u) needRestoreIcl100_ = true;
        }
        wasConnected_ = connected;

        // Start HyperOS 4 MiPPS authentication on eligible PD adapters (>5 V) before pump/HV starts.
        if (mippsKeys_.count && !mippsAttempted_ && !mippsActive_ && !ownsVolt() &&
            boardConfigured() && connected && c.pd && online && !stop && m &&
            m->type >= PIANO_CHG_T_PD && m->type <= PIANO_CHG_T_PD_VERIFY &&
            m->uv >= 4000000u && m->uv < 6000000u) {
            uint32_t maxMv = 0, tmpMin = 0, tmpMa = 0;
            if (bestApdo(c, unmapped, tmpMin, maxMv, tmpMa) || (c.rdo && c.rdo != 0x1304b12cu)) {
                uint8_t challenge[16] = {};
                uint32_t keyChoice = 0;
                read_random(challenge, sizeof(challenge));
                read_random(&keyChoice, sizeof(keyChoice));
                if (piano_mipps_start(&mipps_, &mippsKeys_, keyChoice % mippsKeys_.count, challenge, now) == PIANO_MIPPS_OK) {
                    mippsAttempted_ = true;
                    mippsActive_ = true;
                    mippsServiceGen_ = serviceGen;
                    mippsAttachSeq_ = attachSeq_;
                    mippsWaitUntil_ = now;
                    trace("mipps-start");
                }
            }
        }

        // 1. Hardware I2C pass: probe, kick watchdog, guard, poll CTRL2/STAT/ADC.
        withI2c5([&](sm8750tlmm::I2cBus &bus) {
            if (!probed_) {
                probed_ = true;
                hw_.probe(bus);
            }
            if (!hw_.present()) return;
            if (hw_.kickDue(now)) hw_.kick(bus, now);
            if (hw_.guardDue(now)) hw_.guard(bus, now);
            hw_.poll(bus);
        });

        // 2. Build PianoCpSys & piano_cp_in.
        hw_.fill(&drv_, now, enabled_ && online && healthy && !stop, pdVerified_);
        if (cfg_.mipps) {
            const bool willRun = mippsKeys_.count && connected && c.pd &&
                (mippsActive_ || (mippsAttempted_ && mipps_.state == PIANO_MIPPS_DONE));
            piano_mipps_fill_cp_in(&mipps_, willRun ? 1 : 0, &drv_);
            drv_.post_start_verified = drv_.mipps_verified;
        }

        PianoCpSys y{};
        y.now_ms = now;
        y.attach_seq = attachSeq_;
        y.service_generation = serviceGen;
        y.attached = (connected && online) ? 1 : 0;
        y.physical_sink = connected ? 1 : 0;
        y.awake = awake ? 1 : 0;
        y.sleep_pending = (sleepPending || stop || !online || !healthy) ? 1 : 0;
        const unsigned targetSoc = (userLimit >= 55 && userLimit <= 100) ? userLimit : 100;
        y.soc_entry_max = uint8_t(targetSoc > 3 ? (targetSoc - 3 < PIANO_CPS_SOC_ENTRY ? targetSoc - 3 : PIANO_CPS_SOC_ENTRY) : 55);
        y.health_hold = 0;

        // Source capability: PPS (mapped or unmapped OS4, retained across transient UCSI re-reads) or QC3-B/QC3.5.
        uint32_t apdoMin = 0, apdoMax = 0, apdoMa = 0;
        if (c.pd && bestApdo(c, unmapped, apdoMin, apdoMax, apdoMa)) {
            cachedApdoMin_ = apdoMin;
            cachedApdoMax_ = apdoMax;
            cachedApdoMa_ = apdoMa;
        } else if (connected && c.pd && cachedApdoMa_) {
            apdoMin = cachedApdoMin_;
            apdoMax = cachedApdoMax_;
            apdoMa = cachedApdoMa_;
        }
        if (connected && c.pd && apdoMa) {
            lastApdoMaxMv_ = apdoMax;
            lastApdoMa_ = apdoMa;
            y.src_kind = PIANO_CPS_SRC_PPS;
            y.apdo_min_mv = apdoMin;
            y.apdo_max_mv = apdoMax;
            y.apdo_ma = apdoMa;
            y.mca_ready = 1;
            y.mca_entry = 1;
            y.mca_blocked = 0;
            if (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE) {
                y.contract_valid = 1;
                y.contract_mv = c.mv;
                y.contract_ma = c.ma;
                Sm8750ContractDecoded d{};
                if (sm8750_contract_decode(c.source_pdo, c.pdos, c.rdo, &d))
                    y.contract_pps = (d.protocol == SM8750_CONTRACT_PPS) ? 1 : 0;
            }
        } else if (!c.pd && m && (m->type == PIANO_CHG_T_HVDCP3_B || m->type == PIANO_CHG_T_HVDCP3P5)) {
            y.src_kind = (m->type == PIANO_CHG_T_HVDCP3P5) ? PIANO_CPS_SRC_QC35 : PIANO_CPS_SRC_QC3B;
            y.mca_ready = 1;
            y.mca_entry = 1;
        }
        y.verify_idle = (!m || !m->verify) ? 1 : 0;
        y.pd_authenticated = pdVerified_ ? 1 : 0;
        y.mipps_cleanup_pending = (mippsActive_ || piano_mipps_cleanup_pending(&mipps_)) ? 1 : 0;

        // Bus voltage/current: prefer freshVbusMv (updated by 0x20002 readback or McaReadings).
        if (m && m->uv >= 4000000u) {
            updateVbus(int32_t(m->uv / 1000u), now);
        }
        if (freshVbusMv_ >= 4000 && now - freshVbusAt_ <= 5000u) {
            y.bus_valid = 1;
            y.vbus_mv = freshVbusMv_;
            y.ibus_ma = m ? int32_t(m->ua / 1000u) : (hw_.adc().valid ? hw_.adc().ibus_ma : 0);
        } else if (hw_.adc().valid && hw_.adc().vbus_mv >= 4000) {
            y.bus_valid = 1;
            y.vbus_mv = hw_.adc().vbus_mv;
            y.ibus_ma = hw_.adc().ibus_ma;
        }

        // Buck state
        y.buck_icl_set_ma = setIcl_;
        y.buck_fcc_set_ma = setFcc_;
        y.buck_pending = (opInFlight_ && (opProp_ == 0x2008u || opProp_ == 0x2005u)) ? 1 : 0;
        y.buck_readback = buckReadbackOk_ ? 1 : 0;
        if (m && m->ua > 0) {
            y.buck_ibus_valid = 1;
            y.buck_ibus_ma = int32_t(m->ua / 1000u);
        }

        // Safety stop: wet port, OTG, suspended, or gauge alarms
        const bool packAlarm = (h.pack[0].ok && (h.pack[0].status & ((1u << 14) | bq27z561::kStatusFc | bq27z561::kStatusFd))) ||
                               (h.pack[1].ok && (h.pack[1].status & ((1u << 14) | bq27z561::kStatusFc | bq27z561::kStatusFd)));
        y.safety_stop = ((m && (m->wet || m->otg || m->suspend)) || !h.alertsClear[0] || !h.alertsClear[1] || packAlarm || stop || !healthy) ? 1 : 0;

        // Voltage ACK tracking
        y.pps_taken_word = ppsTakenWord_;
        y.pps_ack_ms = ppsAckMs_;
        y.pps_bus_ms = ppsBusMs_;
        y.qc_pulses_taken = qcPulsesTaken_;
        y.qc_ack_ms = qcAckMs_;
        y.qc_bus_ms = qcBusMs_;
        y.volt_pending = (opInFlight_ && (opProp_ == 0x21018u || opProp_ == 0x201du)) ? 1 : 0;

        // Gauges (both packs)
        const auto &a = h.pack[0], &b = h.pack[1];
        if (a.ok && b.ok && !bq27z561::hasSentinel(a) && !bq27z561::hasSentinel(b) &&
            !(a.status & bq27z561::kStatusInit) && !(b.status & bq27z561::kStatusInit)) {
            y.gauges_valid = 1;
            y.cells_valid = 1;
            y.soc_pct = a.socPct > b.socPct ? a.socPct : b.socPct;
            y.vbat_max_mv = a.voltageMv > b.voltageMv ? a.voltageMv : b.voltageMv;
            y.vbat_min_mv = a.voltageMv < b.voltageMv ? a.voltageMv : b.voltageMv;
            y.ibat_a_ma = a.currentMa;
            y.ibat_b_ma = b.currentMa;
            y.t_cool_dc = a.tempDeciC < b.tempDeciC ? a.tempDeciC : b.tempDeciC;
            y.t_warm_dc = a.tempDeciC > b.tempDeciC ? a.tempDeciC : b.tempDeciC;
        }
        if (h.thermistor[0] && h.thermistor[1] && h.connectorCool[0] && h.connectorCool[1]) {
            y.conn_valid = 1;
            y.t_conn_dc = h.deciC[0] > h.deciC[1] ? h.deciC[0] : h.deciC[1];
        }

        // Check mayStart before deciding
        mayStartCached_ = piano_cp_may_start(&cfg_, &y, &drv_, &st_) != 0;

        const uint8_t was = st_.state;
        piano_cp_decide(&cfg_, &y, &drv_, &st_, &plan_);

        // 3. Execute SC8541 hardware action over I2C5.
        if (plan_.out.action != PIANO_CP_ACT_NONE) {
            withI2c5([&](sm8750tlmm::I2cBus &bus) {
                if (plan_.out.action == PIANO_CP_ACT_START) {
                    const uint32_t ocp = plan_.out.busocp_ma > PIANO_CP_BUSOCP_START_MA ? plan_.out.busocp_ma : PIANO_CP_BUSOCP_START_MA;
                    hw_.start(bus, ocp, now);
                } else if (plan_.out.action == PIANO_CP_ACT_STOP) {
                    hw_.stop(bus, now, 0x53455353u ^ plan_.out.stop_reason);
                } else if (plan_.out.action == PIANO_CP_ACT_SET_BUSOCP) {
                    const uint32_t ocp = plan_.out.busocp_ma > PIANO_CP_BUSOCP_START_MA ? plan_.out.busocp_ma : PIANO_CP_BUSOCP_START_MA;
                    hw_.setBusOcp(bus, ocp, now);
                }
            });
        }
        if (hw_.switching() && hw_.adc().valid && hw_.adc().vbus_mv > 0 && hw_.adc().ibus_ma > 0) {
            const uint32_t mw = uint32_t(uint64_t(hw_.adc().vbus_mv) * uint64_t(hw_.adc().ibus_ma) / 1000u);
            if (mw > peakBusMw_) {
                peakBusMw_ = mw;
                peakVbusMv_ = uint32_t(hw_.adc().vbus_mv);
                peakIbusMa_ = uint32_t(hw_.adc().ibus_ma);
            }
            const int32_t totIbat = y.gauges_valid ? (y.ibat_a_ma + y.ibat_b_ma) : hw_.adc().ibat_ma;
            if (totIbat > peakIbatMa_) peakIbatMa_ = totIbat;
        }

        // 4. Queue requested MCA operations.
        if (plan_.out.req_valid & PIANO_CP_REQ_BUCK) {
            if (plan_.out.buck_icl_ma != setIcl_) wantIcl_ = plan_.out.buck_icl_ma;
            if (plan_.out.buck_fcc_ma != setFcc_) wantFcc_ = plan_.out.buck_fcc_ma;
        }
        if ((plan_.out.req_valid & PIANO_CP_REQ_PPS) && plan_.pps_word &&
            piano_cp_write_allowed(&cfg_, PIANO_CHG_PPS, plan_.pps_word, 4)) {
            ppsPendingWord_ = plan_.pps_word;
        }
        if ((plan_.out.req_valid & PIANO_CPS_REQ_QC_PULSE) &&
            piano_cp_write_allowed(&cfg_, PIANO_CHG_QC_PULSE, plan_.qc_pulse, 4)) {
            qcPendingPulse_ = plan_.qc_pulse;
        }
        if (plan_.handback) {
            handbackProp_ = (plan_.handback_prop == PIANO_CHG_QC_VOLT) ? 0x2011u : 0x21019u;
            needHandback5v_ = true;
            ppsPendingWord_ = 0;
            qcPendingPulse_ = 0;
            wantIcl_ = wantFcc_ = 0xffffffffu;
        } else if (was == PIANO_CPS_STOPPING && (st_.state == PIANO_CPS_IDLE || st_.state == PIANO_CPS_LATCHED)) {
            if (setIcl_ != 100u) needRestoreIcl100_ = true;
            ppsPendingWord_ = 0;
            qcPendingPulse_ = 0;
            wantIcl_ = wantFcc_ = 0xffffffffu;
        }

        // Poll VBUS every 250 ms while waiting for SET_START or OPENING PPS voltage to arrive.
        if ((st_.state == PIANO_CPS_SET_START || st_.state == PIANO_CPS_OPENING) && ppsAckMs_ && !opInFlight_) {
            needVbusRead_ = true;
        }

        // 5. Compact state transition trace for diagnostics.
        if (st_.state != was || plan_.events) {
            char line[160];
            if (st_.exit_faults) {
                const uint8_t *s = hw_.stat();
                snprintf(line, sizeof(line), "%s->%s ev=%x v=%u i=%u bus=%d/%d ibat=%d/%d ex=%s f=%x st=%02x%02x%02x%02x%02x/%02x%02x%02x%02x%02x",
                         piano_cp_state_name(was), piano_cp_state_name(st_.state), plan_.events,
                         st_.req_mv, st_.req_ma, hw_.adc().vbus_mv, hw_.adc().ibus_ma,
                         y.ibat_a_ma, y.ibat_b_ma, piano_cp_exit_name(st_.exit_reason), st_.exit_faults,
                         s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]);
            } else {
                snprintf(line, sizeof(line), "%s->%s ev=%x v=%u i=%u bus=%d/%d ibat=%d/%d ex=%s f=%x",
                         piano_cp_state_name(was), piano_cp_state_name(st_.state), plan_.events,
                         st_.req_mv, st_.req_ma, hw_.adc().vbus_mv, hw_.adc().ibus_ma,
                         y.ibat_a_ma, y.ibat_b_ma, piano_cp_exit_name(st_.exit_reason), st_.exit_faults);
            }
            trace(line);
        }
    }

    template<class PutNum, class PutText>
    void report(PutNum put, PutText text) const {
        put("Enabled", enabled_ ? 1u : 0u);
        put("Present", hw_.present() ? 1u : 0u);
        put("Lost", hw_.lost() ? 1u : 0u);
        put("Switching", switching() ? 1u : 0u);
        put("OwnsVolt", ownsVolt() ? 1u : 0u);
        put("MayStart", mayStartCached_ ? 1u : 0u);
        put("Sessions", st_.sessions);
        put("ReqMv", st_.req_mv);
        put("ReqMa", st_.req_ma);
        put("IbatTargetMa", plan_.ibat_target_ma);
        put("IbusTargetMa", plan_.ibus_target_ma);
        put("BusOcpMa", hw_.busOcpMa());
        put("PeakBusMw", peakBusMw_);
        put("PeakVbusMv", peakVbusMv_);
        put("PeakIbusMa", peakIbusMa_);
        put("PeakIbatMa", uint32_t(peakIbatMa_ > 0 ? peakIbatMa_ : 0));
        put("MiPpsVerified", pdVerified_ ? 1u : 0u);
        put("MiPpsKeys", mippsKeys_.count);
        put("MiPpsState", mipps_.state);
        put("MiPpsAdapterId", mipps_.adapter_id);
        put("BoardDone", boardDone_);
        put("ApdoMaxMv", lastApdoMaxMv_);
        put("ApdoMa", lastApdoMa_);
        put("BudgetMa", drv_.source_budget_ma);
        put("Faults", st_.exit_faults);
        put("AdcValid", hw_.adc().valid);
        if (hw_.adc().valid) {
            put("AdcVbusMv", uint32_t(hw_.adc().vbus_mv > 0 ? hw_.adc().vbus_mv : 0));
            put("AdcIbusMa", uint32_t(hw_.adc().ibus_ma > 0 ? hw_.adc().ibus_ma : 0));
            put("AdcVbatMv", uint32_t(hw_.adc().vbat_mv > 0 ? hw_.adc().vbat_mv : 0));
            put("AdcIbatMa", uint32_t(hw_.adc().ibat_ma > 0 ? hw_.adc().ibat_ma : 0));
            put("AdcTdieDeciC", uint32_t(hw_.adc().tdie_dc > 0 ? hw_.adc().tdie_dc : 0));
        }
        text("State", stateName());
        text("ExitReason", exitName());
    }
};

} // namespace pianopower
