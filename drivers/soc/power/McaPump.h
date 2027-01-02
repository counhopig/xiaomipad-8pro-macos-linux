// SPDX-License-Identifier: BSD-2-Clause-Patent
// SC8541 2:1 charge pump (0x6a on i2c5 GPIO 52/53) controller for PianoPower on piano.
// Wraps ChargePumpSession.c (piano_cp_decide) and enforces the full SC8541 hardware
// allowlist, read-back verification, watchdog kick, thermal/OCP guards, and safe
// pump-off-before-voltage-drop teardown. Opt-in via boot-arg piano-power-cp=1.
#pragma once
#include <Sm8750TlmmPins.h>
#include "Bq27z561Gauge.h"
#include "ChargeContract.h"
#include "McaControl.h"
#include "McaPolicy.h"
#include "PianoCharging/PianoPower/ChargePump.h"
#include "PianoCharging/PianoPower/ChargePumpSession.h"
#include "PianoCharging/PianoPower/ChargeMipps.h"
#include <IOKit/IOLib.h>
#include <sys/random.h>
#include <string.h>

#if defined(PIANO_PUBLIC_PREBUILT) && (!defined(PIANO_DISABLE_LOCAL_MIPPS_KEYS) || defined(PIANO_MIPPS_KEYS_HEADER))
#error "Public builds must disable local MiPPS keys"
#endif
#if defined(PIANO_DISABLE_LOCAL_MIPPS_KEYS)
#define PIANO_HAS_LOCAL_MIPPS_KEYS 0
#elif defined(PIANO_MIPPS_KEYS_HEADER)
#define PIANO_HAS_LOCAL_MIPPS_KEYS 1
#include PIANO_MIPPS_KEYS_HEADER
#elif __has_include("mipps_keys_local.h")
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

inline bool mippsBootEnabled(const char *args) {
    constexpr char offKey[] = "piano-power-mipps=0";
    constexpr size_t n = sizeof(offKey) - 1;
    while (args && *args) {
        while (*args == ' ' || *args == '\t') ++args;
        const char *begin = args;
        while (*args && *args != ' ' && *args != '\t') ++args;
        if (size_t(args - begin) == n && !__builtin_memcmp(begin, offKey, n)) return false;
    }
    return true;
}

class Sc8541Hw {
    bool present_ = false, lost_ = false, switching_ = false, wdOwned_ = false;
    bool ctrl2Valid_ = false, chgEn_ = false, enabledSeen_ = false, stopProven_ = false;
    bool statValid_ = false, ctrl2ShadowValid_ = false;
    uint8_t ctrl2Shadow_ = 0;
    uint8_t failReg_ = 0, failExp_ = 0, failGot_ = 0;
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

    bool mismatch(uint8_t reg, uint8_t expected, uint8_t got) {
        failReg_ = reg;
        failExp_ = expected;
        failGot_ = got;
        fail(PIANO_CP_FAULT_READBACK);
        return false;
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

    template<class Bus, class Check = bool()>
    bool writeChecked(Bus &bus, uint8_t reg, uint8_t mask, uint8_t value, const Check *check = nullptr) {
        if (lost_ || !present_) return false;
        if (!writeAllowed(reg, mask, value, wdSaved_)) { fail(PIANO_CP_FAULT_REFUSED); return false; }
        uint8_t old = 0, back = 0;
        if (!readReg(bus, reg, &old)) return false;
        if (mask != 0xff) {
            uint8_t again = 0;
            if (!readReg(bus, reg, &again)) return false;
            // A bit-bang glitch can corrupt unrelated CTRL2 bits. Require a fresh
            // agreeing pair on the single retry before preserving unmasked bits.
            if (again != old) {
                if (!readReg(bus, reg, &old) || !readReg(bus, reg, &again)) return false;
                if (again != old) return mismatch(reg, old, again);
            }
        }
        const uint8_t next = uint8_t((old & ~mask) | value);
        const bool raise = reg == PIANO_CP_REG_BUSOCP && (next & 31) > (old & 31);
        if (raise && (!check || (*check)())) return false;
        if (!writeRegRaw(bus, reg, next)) return false;
        if (!readReg(bus, reg, &back)) return false;
        if ((back & mask) != value) {
            if (!readReg(bus, reg, &back)) return false;  // Never replay the write.
            if ((back & mask) != value) return mismatch(reg, value, back);
        }
        return reg != PIANO_CP_REG_BUSOCP || !check || !(*check)();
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
    enum class PollResult { Quiet, Unplug, Protection };
    // No register was read. Preserve pending faults and any guard in progress.
    void mapFailed(bool missedStop) {
        ctrl2Valid_ = statValid_ = false;
        adc_.valid = 0;
        if (missedStop) stopProven_ = false;
        faults_ |= PIANO_CP_FAULT_BUS;
    }

    bool present() const { return present_; }
    bool lost() const { return lost_; }
    bool switching() const { return switching_; }
    bool chgEn() const { return chgEn_; }
    bool stopPending() const { return guardAtMs_ != 0; }
    bool wdOwned() const { return wdOwned_; }
    uint32_t busOcpMa() const { return busocpMa_; }
    uint32_t faults() const { return faults_; }
    uint8_t failReg() const { return failReg_; }
    uint8_t failExp() const { return failExp_; }
    uint8_t failGot() const { return failGot_; }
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
    PollResult poll(Bus &bus) {
        statValid_ = false;
        uint8_t ctrl2 = 0;
        ctrl2Valid_ = readReg(bus, PIANO_CP_REG_CTRL2, &ctrl2);
        chgEn_ = ctrl2Valid_ && (ctrl2 & PIANO_CP_CHG_EN) != 0;
        if (chgEn_) stopProven_ = false;
        if (!switching_ && !chgEn_) {
            adc_.valid = 0;
            return PollResult::Quiet;
        }
        statValid_ = readStatus(bus, stat_);
        bool fault = ctrl2Valid_ && enabledSeen_ && !chgEn_;
        if (statValid_) {
            for (unsigned i = 0; i < sizeof(pianopower::kCpProtectionMask); ++i)
                fault |= ((stat_[i] | stat_[i + sizeof(pianopower::kCpProtectionMask)]) & pianopower::kCpProtectionMask[i]) != 0;
        }
        enabledSeen_ |= chgEn_;
        const bool adcOk = readAdc(bus, &adc_);
        // Only this poll may classify its own fault. A prior command fault must reach fill().
        if (!fault) return PollResult::Quiet;
        if (ctrl2Valid_ && statValid_ &&
            McaPumpFaultLatch::isDetachSignature(faults_ | PIANO_CP_FAULT_HW, stat_, adcOk, adc_.vbus_mv))
            return faults_ ? PollResult::Quiet : PollResult::Unplug;
        faults_ |= PIANO_CP_FAULT_HW;
        return PollResult::Protection;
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

    template<class Bus, class Check>
    bool setBusOcp(Bus &bus, uint32_t ma, uint64_t now, const Check &check) {
        if (ma < PIANO_CP_BUSOCP_MIN_MA) ma = PIANO_CP_BUSOCP_MIN_MA;
        if (ma > PIANO_CP_BUSOCP_MAX_MA) ma = PIANO_CP_BUSOCP_MAX_MA;
        ma = PIANO_CP_BUSOCP_MIN_MA + (ma - PIANO_CP_BUSOCP_MIN_MA) / 250u * 250u;
        if (!writeChecked(bus, PIANO_CP_REG_BUSOCP, 0x9f, PIANO_CP_ENC_BUSOCP(ma), &check)) {
            if (switching_ || lost_) stop(bus, now, 0x4f435053u);
            return false;
        }
        busocpMa_ = ma;
        return true;
    }

    template<class Bus, class Check>
    bool start(Bus &bus, uint32_t busocpMa, uint64_t now, const Check &check) {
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
            if (!writeChecked(bus, w.reg, w.mask, w.value, &check)) { stop(bus, now, 0x41524d00u); return false; }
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
        // The check releases the runtime lock before I2C. If the veto
        // arrived after that point, the transfer may already have applied.
        if (check() || !writeRegRaw(bus, PIANO_CP_REG_CTRL2, uint8_t(ctrl2Shadow_ | PIANO_CP_CHG_EN)) || check()) {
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
    McaBoardConfig boardCfg_{};
    McaPumpFaultLatch hwLatch_{};
    McaPumpAdmission admission_{};
    bool wasConnected_ = false;
    bool pdVerified_ = false;
    static_assert(McaPumpFaultLatch::kHwFaultBit == PIANO_CP_FAULT_HW, "HW fault bit mismatch");
    static_assert(McaPumpFaultLatch::kStatBytes == PIANO_CP_STAT_BYTES, "STAT byte count mismatch");
    static_assert(McaPumpFaultLatch::kProtMask[0] == kCpProtectionMask[0] &&
                  McaPumpFaultLatch::kProtMask[1] == kCpProtectionMask[1] &&
                  McaPumpFaultLatch::kProtMask[2] == kCpProtectionMask[2] &&
                  McaPumpFaultLatch::kProtMask[3] == kCpProtectionMask[3] &&
                  McaPumpFaultLatch::kProtMask[4] == kCpProtectionMask[4], "protection mask mismatch");

    // HyperOS 4 MiPPS 67 W authenticator
    PianoMippsKeys mippsKeys_{};
    PianoMipps mipps_{};
    bool mippsEnabled_ = true;
    bool mippsActive_ = false, mippsAttempted_ = false, mippsOpInFlight_ = false, mippsAborted_ = false;
    bool needPdoRefresh_ = false;
    uint32_t mippsServiceGen_ = 0, mippsAttachSeq_ = 0;
    uint32_t mippsPollStep_ = 0, mippsVbusPolls_ = 0;
    uint32_t mippsOfferLo_ = 0, mippsOfferHi_ = 0, mippsOfferMa_ = 0;
    uint64_t mippsWaitUntil_ = 0, mippsStartMs_ = 0;
    // Guard against pre-switching set-start -> detach hard-reset loops across rapid reconnects.
    // Reuses ChargePumpSession.c RETRY_OTHER_MS (30s) window and RETRY_TAPER_MS (5m) backoff,
    // and McaPumpBus::recent (5s) continuous disconnect window to tell hard-reset from unplug.
    static constexpr uint64_t kDetachRetryWindowMs = 30000u;
    static constexpr uint64_t kDetachBackoffMs = 300000u;
    static constexpr uint64_t kTrueUnplugClearMs = 5000u; // McaControl.h:274 McaPumpBus::recent
    static constexpr uint8_t  kDetachFailLimit = 2u;
    struct StartDetachGuard {
        uint32_t minMv = 0, maxMv = 0, ma = 0;
        uint8_t fails = 0;
        uint64_t lastFailMs = 0, suppressUntilMs = 0, detachedSinceMs = 0;
        bool matches(uint32_t lo, uint32_t hi, uint32_t cur) const {
            if (ma == 0 || minMv != lo || ma != cur) return false;
            // Xiaomi private 3.6 V MiPPS APDOs can shift maxMv (10 V vs 11 V) across reset.
            if (lo == 3600u) return true;
            return maxMv == hi;
        }
        bool suppressed(uint64_t now, uint32_t lo, uint32_t hi, uint32_t cur) const {
            return suppressUntilMs && now < suppressUntilMs && matches(lo, hi, cur);
        }
        void noteDetachState(bool connected, uint64_t now) {
            if (!connected) {
                if (!detachedSinceMs) detachedSinceMs = now;
            } else if (detachedSinceMs) {
                if (now >= detachedSinceMs && now - detachedSinceMs >= kTrueUnplugClearMs) {
                    clearOnProgress();
                }
                detachedSinceMs = 0;
            }
        }
        bool recordEarlyDetach(uint64_t now, uint32_t lo, uint32_t hi, uint32_t cur) {
            if (!cur) return false;
            if (!matches(lo, hi, cur) || !lastFailMs || now < lastFailMs ||
                now - lastFailMs > kDetachRetryWindowMs) {
                minMv = lo; maxMv = hi; ma = cur;
                fails = 1;
            } else if (fails < 255) {
                ++fails;
            }
            lastFailMs = now;
            if (fails >= kDetachFailLimit) {
                suppressUntilMs = now + kDetachBackoffMs;
                return true;
            }
            return false;
        }
        void clearOnProgress() {
            minMv = maxMv = ma = 0;
            fails = 0;
            lastFailMs = suppressUntilMs = 0;
        }
    } startDetach_{};
    uint32_t sessionOfferLo_ = 0, sessionOfferHi_ = 0, sessionOfferMa_ = 0;
    uint32_t lastReqMv_ = 0, lastReqMa_ = 0;
    bool sessionReachedSwitching_ = false;
    bool startDetachSuppressed_ = false;
    bool healthHoldActive_ = false;
    // Match ChargePumpSession.c start_fails >= 2 non-progress cap: release McaPolicy after 2 consecutive CONTRACT/BUCK exits.
    static constexpr uint8_t kMaxRetryHold = 2u;
    uint8_t contractBuckRetries_ = 0;

    McaPumpOffer offer_{};
    uint32_t peakBusMw_ = 0, peakVbusMv_ = 0, peakIbusMa_ = 0;
    int32_t peakIbatMa_ = 0;
    char lastSwitching_[320]{};

    // Pending MCA operations serialized through McaControl::PumpOp
    uint32_t wantIcl_ = 0xffffffffu, wantFcc_ = 0xffffffffu;
    uint32_t setIcl_ = 100, setFcc_ = 500;
    bool buckReadbackOk_ = false;
    enum class ZeroCheck { Idle, ReadIcl, ReadCurrent, Verified };
    ZeroCheck zeroCheck_ = ZeroCheck::Idle;
    static constexpr uint32_t kPropIbus = 0x20004u; // PianoMca.h, microamps
    uint64_t zeroReadAt_ = 0, zeroCurrentAt_ = 0;
    uint32_t zeroUa_ = 0;
    static constexpr uint64_t kZeroReadMs = 1000; // xiaomi_mca.c MCA_REQUEST_TIMEOUT = HZ, one timeout for both reads

    bool checkingZero() const {
        return st_.state == PIANO_CPS_CC && st_.cv_deadline_ms && !st_.buck_step &&
               bus_.zeroIclAck && bus_.floorFccAck && !setIcl_ && setFcc_ == 500 && !correcting();
    }

    uint32_t ppsPendingWord_ = 0, ppsTakenWord_ = 0;
    uint64_t ppsAckMs_ = 0;
    uint8_t qcPendingPulse_ = 0;
    int32_t qcPulsesTaken_ = 0;
    uint64_t qcAckMs_ = 0;
    bool needVbusRead_ = false, suppressReadback_ = false;
    bool guardStop_ = false, guardOtg_ = false;
    bool needHandback5v_ = false;
    bool needRestoreIcl100_ = false;
    bool sleepHandover_ = false;
    // The last ACK is not a readback of a later, unanswered write. These
    // obligations survive STOPPING, attach changes and controller resets.
    bool oweIcl0_ = false, oweFcc500_ = false, raised_ = false, mustStop_ = false;
    bool correcting() const { return oweIcl0_ || oweFcc500_; }
    uint32_t handbackProp_ = 0x21019u;
    McaPumpBus bus_{};
    bool opInFlight_ = false;
    uint32_t opProp_ = 0, opService_ = 0;
    // A single step can queue two buck votes and a voltage request. Keep
    // their own clocks when an earlier request holds the controller.
    struct Grant {
        McaPumpStamp stamp;
        McaPumpOffer source;
        uint64_t at, classAt;
        uint32_t type, phase, attach;
    } iclGrant_{}, fccGrant_{}, voltGrant_{}, sending_{};
    McaPumpStamp owner_{};
    uint32_t ownerService_ = 0, inheritedType_ = 0, inheritedGeneration_ = 0;
    bool ownerPd_ = false, disconnected_ = false, uncertain_ = false;
    bool mayStartCached_ = false;
    unsigned hostHvMv_ = 5000;

    char traceBuf_[1024] = {};
    size_t traceLen_ = 0;
    char ucsiTraceBuf_[512] = {};
    size_t ucsiTraceLen_ = 0;
    char mippsTraceBuf_[512] = {};
    size_t mippsTraceLen_ = 0;
    struct MippsTraceState {
        bool vbusValid = false, stValid = false;
        uint32_t vbusStep = 0, vbusCmd = 0, vbusMv = 0;
        uint32_t stStep = 0, stCmd = 0, stVal = 0;
    } mippsTrace_{};
    struct UcsiTraceState {
        bool valid = false;
        uint32_t seq = 0, rdo = 0;
        uint8_t connected = 0, sink = 0, pd = 0, opMode = 0, ce = 0, np = 0;
        int32_t err = 0;
    } ucsiTrace_{};

    static void appendRing(char *buf, size_t cap, size_t &len, const char *msg) {
        size_t n = strlen(msg);
        if (!n) return;
        if (len + n + 3 >= cap) {
            size_t drop = (len + n + 3) - cap;
            if (drop < len) {
                memmove(buf, buf + drop, len - drop);
                len -= drop;
            } else len = 0;
        }
        memcpy(buf + len, msg, n);
        len += n;
        buf[len++] = ';';
        buf[len++] = ' ';
        buf[len] = 0;
    }

    void trace(const char *msg) {
        appendRing(traceBuf_, sizeof(traceBuf_), traceLen_, msg);
    }

    void traceMipps(const char *msg) {
        appendRing(mippsTraceBuf_, sizeof(mippsTraceBuf_), mippsTraceLen_, msg);
    }

    void traceMippsReply(uint64_t now, uint32_t step, uint32_t cmd, uint32_t prop,
                         bool isWrite, bool ok, uint32_t val) {
        char msg[80];
        if (!ok) {
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u p=%x err",
                     (unsigned long long)now, step, cmd, prop);
            traceMipps(msg);
            return;
        }
        if (isWrite) {
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u p=%x ack",
                     (unsigned long long)now, step, cmd, prop);
            traceMipps(msg);
            return;
        }
        if (prop == PIANO_MIPPS_PROP_VBUS) {
            const uint32_t mv = val / 1000u;
            const uint32_t diff = mv > mippsTrace_.vbusMv ? mv - mippsTrace_.vbusMv : mippsTrace_.vbusMv - mv;
            if (mippsTrace_.vbusValid && mippsTrace_.vbusStep == step && mippsTrace_.vbusCmd == cmd && diff < 100u)
                return;
            mippsTrace_.vbusValid = true;
            mippsTrace_.vbusStep = step;
            mippsTrace_.vbusCmd = cmd;
            mippsTrace_.vbusMv = mv;
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u vbus=%u",
                     (unsigned long long)now, step, cmd, mv);
            traceMipps(msg);
            return;
        }
        if (prop == PIANO_MIPPS_PROP_UVDM_STATE) {
            if (mippsTrace_.stValid && mippsTrace_.stStep == step && mippsTrace_.stCmd == cmd &&
                mippsTrace_.stVal == val)
                return;
            mippsTrace_.stValid = true;
            mippsTrace_.stStep = step;
            mippsTrace_.stCmd = cmd;
            mippsTrace_.stVal = val;
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u st=%u",
                     (unsigned long long)now, step, cmd, val);
            traceMipps(msg);
            return;
        }
        if (prop == PIANO_MIPPS_PROP_VERSION) {
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u ver=%x",
                     (unsigned long long)now, step, cmd, val);
        } else if (prop == PIANO_MIPPS_PROP_ADAPTER_ID) {
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u id=%x",
                     (unsigned long long)now, step, cmd, val);
        } else if (prop == PIANO_MIPPS_PROP_AUTH) {
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u auth=ok",
                     (unsigned long long)now, step, cmd);
        } else {
            snprintf(msg, sizeof(msg), "ms=%llu s=%u c=%u p=%x ok",
                     (unsigned long long)now, step, cmd, prop);
        }
        traceMipps(msg);
    }

    void traceUcsi(uint64_t now, const Sm8750ChargeContract &c, int32_t vbusMv) {
        const uint8_t op = uint8_t(sm8750_contract_power_mode(&c));
        if (ucsiTrace_.valid && ucsiTrace_.seq == c.seq &&
            ucsiTrace_.connected == c.connected && ucsiTrace_.sink == c.sink &&
            ucsiTrace_.pd == c.pd && ucsiTrace_.opMode == op &&
            ucsiTrace_.ce == c.connector_event && ucsiTrace_.np == c.notify_pending &&
            ucsiTrace_.rdo == c.rdo && ucsiTrace_.err == c.last_error) {
            return;
        }
        ucsiTrace_ = {true, c.seq, c.rdo, c.connected, c.sink, c.pd, op,
                      c.connector_event, c.notify_pending, c.last_error};
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "ms=%llu seq=%u c=%u s=%u p=%u op=%u ce=%u np=%u rdo=%x err=%d mv=%d",
                 (unsigned long long)now, c.seq, c.connected, c.sink, c.pd, op,
                 c.connector_event, c.notify_pending, c.rdo, c.last_error, vbusMv);
        appendRing(ucsiTraceBuf_, sizeof(ucsiTraceBuf_), ucsiTraceLen_, msg);
    }

    template<class Fn>
    bool withI2c5(Fn fn) {
        const unsigned pins[2] = {PIANO_POWER_GAUGE_A_SDA, PIANO_POWER_GAUGE_A_SCL};
        sm8750tlmm::I2cBus bus;
        piano_power_i2c5_lock();
        const bool mapped = bus.map(PIANO_POWER_TLMM, pins);
        if (mapped) {
            sm8750i2c::I2cTiming timing = sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs);
            nanoseconds_to_absolutetime(100000ULL, &timing.busFree);
            nanoseconds_to_absolutetime(50000000ULL, &timing.stretch);
            bus.take(timing);
            fn(bus);
        }
        bus.close();   // SDA can have mapped even if SCL did not
        piano_power_i2c5_unlock();
        return mapped;
    }

    static bool isPrivateXiaomiApdo(uint32_t lo, uint32_t hi, uint32_t ma) {
        // Xiaomi private MiPPS APDOs advertise a 3.6 V floor with >3 A current
        // (e.g. Xiaomi 45W C2C: 3600/11000/4100) or 5-20 V with >5 A current
        // (e.g. Xiaomi 90W/120W: 5000/20000/6000). Standard USB PD PPS starts at
        // 3.3 V or 5.0 V and is <= 5 A (e.g. Cuktech 10 mini: 5000/11000/5000).
        if (lo == 3600u && hi >= 9000u && hi <= 21000u && ma > 3000u) return true;
        return lo == 5000u && hi >= 19000u && hi <= 21000u && ma > 5000u;
    }

    // The initial 5 V / 3 A RDO also occurs on 5 V-only sources. Use only
    // the list published with this contract, never staged or unmapped rows.
    static uint32_t initialFixed9Ma(const Sm8750ChargeContract &c, uint64_t now) {
        if (c.rdo != 0x1304b12cu || !c.generation || c.stage != Sm8750ContractIdle ||
            !sm8750_contract_fresh(&c, now) ||
            (c.pdo_origin != SM8750_CONTRACT_PDO_UCSI && c.pdo_origin != SM8750_CONTRACT_PDO_FIRMWARE)) return 0;
        Sm8750ContractDecoded d{};
        if (!sm8750_contract_decode(c.source_pdo, c.pdos, c.rdo, &d) ||
            d.protocol != SM8750_CONTRACT_FIXED || d.mv != 5000u ||
            c.object != d.object || c.protocol != d.protocol || c.mv != d.mv ||
            c.ma != d.ma || c.source_ma != d.source_ma) return 0;
        for (unsigned i = 1; i < c.pdos; ++i) {
            const uint32_t p = c.source_pdo[i];
            // Publication only decodes the selected 5 V PDO. Apply the same fixed current limits here.
            const uint32_t ma = (p & 1023u) * 10u;
            if (!(p >> 30) && ((p >> 10) & 1023u) * 50u == 9000u && ma >= 100u && ma <= 5000u)
                return ma;
        }
        return 0;
    }

    static bool bestApdo(const Sm8750ChargeContract &c, const uint32_t (*unmapped)[3],
                         uint32_t &minMv, uint32_t &maxMv, uint32_t &ma,
                         bool allowPrivateUnmapped = true) {
        minMv = maxMv = ma = 0;
        if (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE && c.pdos) {
            for (unsigned i = 0; i < c.pdos && i < 7; ++i) {
                uint32_t p = c.source_pdo[i];
                if ((p >> 28) != 12u) continue;
                uint32_t lo = ((p >> 8) & 255u) * 100u;
                uint32_t hi = ((p >> 17) & 255u) * 100u;
                uint32_t cur = (p & 127u) * 50u;
                if (!allowPrivateUnmapped && isPrivateXiaomiApdo(lo, hi, cur)) continue;
                if (lo >= 3300 && hi >= 9000 && hi <= 21000 && cur >= 1500 &&
                    (cur > ma || (cur == ma && hi > maxMv))) {
                    minMv = lo; maxMv = hi; ma = cur;
                }
            }
        }
        if (!ma && unmapped) {
            for (unsigned i = 0; i < 7; ++i) {
                const uint32_t lo = unmapped[i][0], hi = unmapped[i][1], cur = unmapped[i][2];
                if (!lo || lo >= hi) continue;
                if (!allowPrivateUnmapped && isPrivateXiaomiApdo(lo, hi, cur)) continue;
                if (lo >= 3300 && hi >= 9000 && hi <= 21000 && cur >= 1500 && cur <= 6350) {
                    const uint32_t clamped = cur > 6000u ? 6000u : cur;
                    if (clamped > ma || (clamped == ma && hi > maxMv)) { minMv = lo; maxMv = hi; ma = clamped; }
                }
            }
        }
        return ma != 0;
    }

    bool canBridgeOffer(uint64_t now, uint32_t serviceGen, const Sm8750ChargeContract &c) const {
        if (!offer_.ma || offer_.service != serviceGen || !c.linked || c.quarantined ||
            c.connector_event || uncertain_ || disconnected_ || now < offer_.observed) return false;
        const bool offerFresh = now - offer_.observed <= SM8750_CONTRACT_FRESH_MS;
        if (!offerFresh) return false;
        const bool continuousPd = c.status_valid
            ? (c.connected && c.sink && c.pd && now >= c.updated_ms && now - c.updated_ms <= SM8750_CONTRACT_FRESH_MS)
            : (c.stage >= Sm8750ContractPdos0 && c.stage <= Sm8750ContractCommit &&
               c.stage_connected && c.stage_sink && c.stage_pd && c.stage_rdo != 0);
        const bool refreshing = c.stage == Sm8750ContractIdle
            ? (c.notify_pending || c.wanted || c.wire || c.in_flight)
            : (c.stage >= Sm8750ContractStatus && c.stage <= Sm8750ContractNotifyRead);
        return continuousPd && refreshing;
    }

public:
    static bool bestApdoForTest(const Sm8750ChargeContract &c, const uint32_t (*unmapped)[3],
                                uint32_t &minMv, uint32_t &maxMv, uint32_t &ma,
                                bool allowPrivateUnmapped = true) {
        return bestApdo(c, unmapped, minMv, maxMv, ma, allowPrivateUnmapped);
    }
    static bool detachGuardDistinctTest() {
        StartDetachGuard g{};
        // Xiaomi 3.6 V private APDO matches across 10 V / 11 V shift.
        if (g.recordEarlyDetach(1000, 3600, 10000, 4100)) return false;
        if (!g.recordEarlyDetach(2000, 3600, 10000, 4100)) return false;
        if (!g.suppressed(3000, 3600, 10000, 4100)) return false;
        if (!g.suppressed(3000, 3600, 11000, 4100)) return false;
        if (g.suppressed(3000, 5000, 11000, 5000)) return false;
        // Standard 5.0 V PPS distinguishes maxMv (e.g. 5-11V/5A vs 5-20V/5A).
        StartDetachGuard g2{};
        if (g2.recordEarlyDetach(1000, 5000, 11000, 5000)) return false;
        if (!g2.recordEarlyDetach(2000, 5000, 11000, 5000)) return false;
        if (!g2.suppressed(3000, 5000, 11000, 5000)) return false;
        if (g2.suppressed(3000, 5000, 20000, 5000)) return false;
        return true;
    }
    void init(bool enabled) { init(enabled, enabled, true); }
    void init(bool enabled, bool boardCfg, bool mippsEnabled = true) {
        enabled_ = enabled;
        mippsEnabled_ = mippsEnabled;
        boardCfg_.init(enabled || boardCfg);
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
        mippsActive_ = mippsAttempted_ = mippsOpInFlight_ = mippsAborted_ = false;
        mippsWaitUntil_ = 0;
        mippsStartMs_ = 0;
        mippsPollStep_ = mippsVbusPolls_ = 0;
        mippsOfferLo_ = mippsOfferHi_ = mippsOfferMa_ = 0;
        mippsTraceBuf_[0] = 0;
        mippsTraceLen_ = 0;
        mippsTrace_ = {};
#if PIANO_HAS_LOCAL_MIPPS_KEYS
        if (mippsEnabled_) {
            const unsigned count = unsigned(sizeof(piano_mipps_keys) / sizeof(piano_mipps_keys[0]));
            mippsKeys_.count = count < PIANO_MIPPS_KEYS_MAX ? count : PIANO_MIPPS_KEYS_MAX;
            for (unsigned i = 0; i < mippsKeys_.count; ++i) {
                memcpy(mippsKeys_.k[i].seed, piano_mipps_keys[i].seed, 16);
                memcpy(mippsKeys_.k[i].key, piano_mipps_keys[i].key, 32);
            }
            if (mippsKeys_.count) cfg_.mipps = 1;
        }
#endif
    }

    void setMippsKeys(const PianoMippsKeys &keys) {
        if (!mippsEnabled_) return;
        mippsKeys_ = keys;
        if (mippsKeys_.count > PIANO_MIPPS_KEYS_MAX) mippsKeys_.count = PIANO_MIPPS_KEYS_MAX;
        cfg_.mipps = mippsKeys_.count != 0 ? 1 : 0;
    }

    bool enabled() const { return enabled_; }
    bool boardCfgEnabled() const { return boardCfg_.enabled; }
    bool active() const { return ownsVolt() || switching() || hw_.stopPending(); }
    bool ownsVolt() const {
        // A reset can finish the session before a write settles. Keep
        // observing intervening detach events and preserve the old votes.
        const bool pending = opInFlight_ && (opProp_ == kPropIcl || opProp_ == kPropFcc ||
            opProp_ == kPropPps || opProp_ == kPropQcPulse || opProp_ == kPropPdFixed || opProp_ == kPropQcVolt);
        return plan_.owns_volt || pending || correcting() || raised_ || needHandback5v_ || (needRestoreIcl100_ && !sleepHandover_);
    }
    bool mayStart() const { return enabled_ && !hwLatch_.latched && hostHvMv_ <= 10000u && mayStartCached_; }
    bool mippsBusy() const { return enabled_ && mippsEnabled_ && (mippsActive_ || piano_mipps_cleanup_pending(&mipps_)); }
    bool boardConfigured() const { return boardCfg_.configured(); }
    bool hwFaultLatched() const { return hwLatch_.latched; }
    bool wdOwned() const { return hw_.wdOwned(); }
    bool sleepHandover() const { return sleepHandover_; }
    uint32_t setIclMa() const { return setIcl_; }
    uint32_t setFccMa() const { return setFcc_; }
    void setSleepHandover(bool on) {
        sleepHandover_ = on;
        if (on && !disconnected_ && !plan_.owns_volt && !switching() && !hw_.stopPending())
            needRestoreIcl100_ = false;
    }
    uint8_t boardDone() const { return boardCfg_.done; }
    uint8_t boardTries() const { return boardCfg_.tries; }
    void setBoardGeneration(uint32_t serviceGen) {
        if (serviceGen != boardCfg_.gen) {
            mayStartCached_ = false;
            bus_.zeroIclAck = bus_.floorFccAck = false;
            zeroCheck_ = ZeroCheck::Idle;
        }
        boardCfg_.setGeneration(serviceGen);
    }
    void setHostHvMv(unsigned mv) { hostHvMv_ = mv; }
    // An idle worker can miss every sleeping tick between kOff and kOn.
    void noteResume(uint64_t at) {
        if (st_.was_awake && st_.awake_since_ms < at) st_.awake_since_ms = at;
        mayStartCached_ = false;
    }
    void noteSleepWake(uint64_t sleptMs) { hwLatch_.noteSleepWake(sleptMs); }
    void observeLink(uint64_t now, uint32_t serviceGen, const Sm8750ChargeContract &c, const McaReadings *m) {
        if (!enabled_) return;
        setBoardGeneration(serviceGen);
        hwLatch_.setGeneration(serviceGen);
        bus_.observe(now, serviceGen, c);
        const bool heldPps = st_.state >= PIANO_CPS_BUCK_HOLD && st_.state <= PIANO_CPS_CV &&
                             st_.active_src == PIANO_CPS_SRC_PPS &&
                             st_.active_attach == attachSeq_ && st_.active_service == serviceGen;
        if (!offer_.same(now, serviceGen, c) && !(heldPps && canBridgeOffer(now, serviceGen, c))) offer_ = {};
        if (!McaPumpAdmission::adapter(now, c, m) || !McaInput::timely(c, now) || (c.pd && !offer_.ma))
            mayStartCached_ = false;
        // Never clear MiPPS verification on ActiveRDO/generation changes while continuously connected:
        // unlocking vendor APDOs after auth makes ADSP update ActiveRDO (e.g. 3301f452->4301f452,
        // 7301f464->7301f478). Reset only on real detach, connector_event, non-PD, or service reset.
        if (!c.linked || !c.connected || !c.sink || !c.pd || c.connector_event || c.quarantined ||
            serviceGen != mippsServiceGen_) {
            pdVerified_ = false;
            mippsAttempted_ = false;
        }
        const bool connected = c.connected && c.sink;
        startDetach_.noteDetachState(connected, now);
        const int32_t liveVbusMv = m ? int32_t(m->uv / 1000u) : (hw_.adc().valid ? hw_.adc().vbus_mv : 0);
        traceUcsi(now, c, liveVbusMv);
        const bool sourceKnown = connected && (c.pd || (m && m->type >= 1));
        if (hwLatch_.observeLink(connected, liveVbusMv, now, sourceKnown, c.pd)) {
            trace("hw-fault-cleared-unplug");
        }
    }
    void abortMipps() {
        if (!enabled_ || !mippsEnabled_) return;
        if (mippsActive_ || piano_mipps_cleanup_pending(&mipps_)) {
            mippsAborted_ = true;
            if (!mippsOpInFlight_) mippsWaitUntil_ = 0;
        }
    }
    void cancelPendingOp(uint64_t now = 0) {
        bus_.reading = false;
        opInFlight_ = false;
        opProp_ = 0;
        if (mippsOpInFlight_) {
            mippsOpInFlight_ = false;
            const uint64_t at = now ? now : mippsWaitUntil_;
            piano_mipps_reply(&mipps_, at, -1, nullptr, 0);
            mippsWaitUntil_ = at;
        }
    }
    void suppressReadback() { suppressReadback_ = true; }
    bool sameOpService(uint32_t svc) const { return !opInFlight_ || opService_ == svc; }
    bool takePdoRefresh() { bool r = needPdoRefresh_; needPdoRefresh_ = false; return r; }
    bool sleepReady() const {
        // The finish tick leaves sleep_ready clear for its handback.
        // active() holds it through the final ACK, even between gauge ticks.
        return !enabled_ || ((plan_.sleep_ready || plan_.handback) && !active() && !piano_mipps_cleanup_pending(&mipps_));
    }
    bool switching() const { return hw_.switching() || hw_.chgEn(); }
    bool adcValid() const { return hw_.adc().valid != 0; }
    int32_t adcVbusMv() const { return hw_.adc().vbus_mv; }
    int32_t adcIbusMa() const { return hw_.adc().ibus_ma; }
    int32_t buckUa(uint64_t now) const {
        if (opInFlight_ && (opProp_ == kPropIcl || opProp_ == kPropFcc || opProp_ == kPropPps || opProp_ == kPropQcPulse))
            return 0;
        if (!setIcl_ || wantIcl_ != 0xffffffffu || wantFcc_ != 0xffffffffu || ppsPendingWord_ ||
            qcPendingPulse_ || needHandback5v_ || needRestoreIcl100_) return 0;
        return bus_.current(now);
    }
    const char *stateName() const { return piano_cp_state_name(st_.state); }
    const char *exitName() const { return piano_cp_exit_name(st_.exit_reason); }
    const char *traceText() const { return traceBuf_; }
    const char *ucsiTraceText() const { return ucsiTraceBuf_; }
    const char *mippsTraceText() const { return mippsTraceBuf_; }

    void syncBuckFromControl(unsigned expectedIcl, unsigned currentFcc) {
        if (!ownsVolt()) {
            setIcl_ = expectedIcl;
            setFcc_ = currentFcc ? currentFcc : 500u;
            buckReadbackOk_ = (expectedIcl <= 500u);
        }
    }

    void measure(uint64_t now, uint32_t serviceGen, const Sm8750ChargeContract &c,
                 const McaReadings *m, uint64_t issued) {
        bus_.observe(now, serviceGen, c);
        if (m && issued <= now && !c.notify_pending) {
            bus_.pair(issued, *m);
            if (m->icl && issued >= zeroReadAt_ && checkingZero()) zeroCheck_ = ZeroCheck::Idle;
            if (inheritedType_ && ownsVolt() && m->type != inheritedType_) {
                uncertain_ = true;
                revokeRaises();
            }
        }
    }

    bool guardStop() const { return guardStop_; }
    bool guardOtg() const { return guardOtg_; }
    void tripGuard(bool otg) {
        guardStop_ = true;
        guardOtg_ |= otg;
        mayStartCached_ = false;
        mustStop_ |= plan_.owns_volt;
        needVbusRead_ = false;
        suppressReadback();
        revokeRaises();
    }
    // A later complete clean review can lift the veto. The running
    // session still owes its stop, even if the new review arrived first.
    void reviewGuard(const McaReadings &m) {
        if (!m.wet && !m.suspend && !m.otg && !mustStop_ && !switching() && !hw_.stopPending())
            guardStop_ = guardOtg_ = false;
    }
    void revokeRaises() {
        // The send deadline bars retries. A possible write keeps its own
        // completion deadline while the hardware safety checks continue.
        if (wantIcl_ > 100) wantIcl_ = 0xffffffffu;
        if (wantFcc_ > 500) wantFcc_ = 0xffffffffu;
        ppsPendingWord_ = qcPendingPulse_ = 0;
        sending_.at = 0;
    }
    // Inspect every commit, even a detach and reattach in the same drain.
    // The same adapter's natural RDO transition can advance generation.
    void observeSource(const Sm8750ChargeContract &c) {
        if (!ownerService_ || !ownsVolt()) return;
        if (inheritedType_ && c.status_valid && c.generation != inheritedGeneration_) uncertain_ = true;
        // STATUS invalidates the published RDO until VERIFY and ACK commit
        // the replacement. Only a continuous sink can bridge that gap.
        if (c.connector_event || c.quarantined || !c.linked || (!c.status_valid &&
            (c.stage == Sm8750ContractIdle || !c.stage_connected || !c.stage_sink || ownerPd_ != bool(c.stage_pd))))
            uncertain_ = true;
        if (c.status_valid && (!c.connected || !c.sink || ownerPd_ != bool(c.pd))) {
            disconnected_ = true;
            raised_ = false;
            if (needHandback5v_) {
                needHandback5v_ = false;
                if (setIcl_ != 100) needRestoreIcl100_ = true;
            }
        }
        if (disconnected_ || uncertain_) revokeRaises();
    }
    static bool guarded(uint32_t p, uint32_t v) {
        return p == kPropPps || p == kPropQcPulse || (p == kPropIcl && v > 100) ||
               (p == kPropFcc && v > 500) || ((p == kPropPdFixed || p == kPropQcVolt) && v == 5000);
    }
    // Exclusive upper bound for checkWrite. Only the worker reads the
    // source tables. It freezes this deadline while holding runtime.lock.
    uint64_t permitUntil(uint64_t now, uint32_t svc, const Sm8750ChargeContract &c, const McaSource &source,
                         const McaPumpStamp &stamp, uint32_t p, uint32_t v) const {
        if (guardOtg_ || !opInFlight_ || p != opProp_ || !stamp.clear || !c.linked || !c.connected || !c.sink ||
            c.connector_event || c.quarantined || !sm8750_contract_status_fresh(&c,now) ||
            uncertain_ || disconnected_ || ownerService_ != svc || ownerPd_ != bool(c.pd) ||
            owner_.epoch != stamp.epoch || owner_.drops != stamp.drops) return 0;
        uint64_t until = c.updated_ms + SM8750_CONTRACT_FRESH_MS + 1;
        if (inheritedType_) {
            if (c.notify_pending || c.generation != inheritedGeneration_ || !bus_.live || bus_.type != inheritedType_ ||
                !McaPumpBus::recent(now, bus_.classAt)) return 0;
            if (until > bus_.classAt + 5001) until = bus_.classAt + 5001;
        }
        if (p == kPropPdFixed || p == kPropQcVolt) {
            if (!needHandback5v_ || p != handbackProp_ || v != 5000 || (p == kPropPdFixed) != ownerPd_) return 0;
            return until < now+1000 ? until : now+1000;
        }
        if (guardStop_) return 0;
        const Grant &g = sending_;
        const auto &o = g.source;
        if (!g.at || now < g.at || !g.stamp.same(stamp) || g.attach != attachSeq_ || st_.state != g.phase ||
            svc != o.service || c.generation != o.generation || c.seq != o.seq || c.rdo != o.rdo ||
            (p == kPropIcl && v != wantIcl_) || (p == kPropFcc && v != wantFcc_) ||
            (p == kPropPps && v != ppsPendingWord_) || (p == kPropQcPulse && v != qcPendingPulse_)) return 0;
        if (until > g.at+1000) until = g.at+1000;
        if (!c.pd) {
            if ((g.type != PIANO_CHG_T_HVDCP3_B && g.type != PIANO_CHG_T_HVDCP3P5) ||
                !bus_.live || bus_.type != g.type || bus_.classAt < g.classAt ||
                !McaPumpBus::recent(now,g.classAt) || !McaPumpBus::recent(now,bus_.classAt)) return 0;
            if (until > g.classAt+5001) until = g.classAt+5001;
        } else {
            uint64_t at = 0;
            const auto rows = o.grouped ? source.unmapped(c,now,&at) : nullptr;
            uint32_t lo, hi, ma;
            if (!o.same(now,svc,c) || o.observed != (o.grouped ? at : c.updated_ms) ||
                !bestApdo(c,rows,lo,hi,ma,pdVerified_) || lo != o.minMv || hi != o.maxMv || ma != o.ma) return 0;
            if (o.grouped && until > at + SM8750_CONTRACT_FRESH_MS + 1) until = at + SM8750_CONTRACT_FRESH_MS + 1;
            if (p == kPropPps) {
                const unsigned mv = (v >> 16)*20u, req = (v & 65535u)*50u;
                const bool verified = drv_.mipps_verified && drv_.post_start_verified;
                if (!piano_cp_write_allowed(&cfg_,p,v,4) || mv < lo || mv > hi || req > ma ||
                    (!verified && req > PIANO_CP_BUDGET_STANDARD_MA) ||
                    (verified && drv_.source_budget_ma && req > drv_.source_budget_ma) ||
                    mv*req > PIANO_CPS_POWER_MW*1000u) return 0;
            }
        }
        return now < until ? until : 0;
    }

    bool nextMcaOp(uint64_t now, uint32_t &prop, uint32_t &val, bool &isWrite, uint8_t blob[16], uint8_t &blobLen) {
        blobLen = 0;
        if ((!enabled_ && !boardCfg_.enabled) || opInFlight_) return false;
        suppressReadback_ = false;
        opService_ = boardCfg_.gen;
        // 0. Stock board configuration on every ADSP charger generation (0x201c=1, 0x201a=OTG_CFG, 0x201b=0x708).
        if (boardCfg_.next(prop, val, isWrite, blob, blobLen)) {
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        // When piano-power-cp=1 is off, never emit teardown, VBUS-read, MiPPS, or charge-pump ops.
        if (!enabled_) return false;
        // 1. Safe teardown / handback ops have highest priority.
        if (correcting()) {
            // Re-arm on the next protection tick after a rejection. Even
            // a matching cached setpoint cannot substitute for this ACK.
            if (wantIcl_ == 0) { prop = kPropIcl; val = 0; }
            else if (oweFcc500_ && wantFcc_ == 500) { prop = kPropFcc; val = 500; }
            else return false;
            isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (!plan_.owns_volt && (needHandback5v_ || needRestoreIcl100_) && (switching() || hw_.stopPending())) return false;
        if (needHandback5v_) {
            prop = handbackProp_; val = 5000u; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (needRestoreIcl100_ && !plan_.owns_volt && !sleepHandover_) {
            prop = 0x2008u; val = 100u; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (needVbusRead_) {
            prop = kPropVbus; val = 0; isWrite = false;
            bus_.reading = bus_.live;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        // 2. HyperOS 4 MiPPS 67 W authentication (runs while at 5 V before pump/HV).
        if (mippsActive_ && !mippsOpInFlight_ && now >= mippsWaitUntil_) {
            const int attachOk = (!mippsAborted_ && mippsAttempted_ && wasConnected_ && attachSeq_ == mippsAttachSeq_ && boardCfg_.gen == mippsServiceGen_) ? 1 : 0;
            const int svcOk = (boardCfg_.gen == mippsServiceGen_) ? 1 : 0;
            PianoMippsRequest req{};
            // Digest chunks and confirmation are local work. Sleeping a poll interval between chunks can lose VBUS.
            constexpr unsigned maxSteps = PIANO_MIPPS_ID_SEARCH / PIANO_MIPPS_ID_CHUNK + 8u;
            for (unsigned i = 0; i < maxSteps; ++i) {
                piano_mipps_next(&mipps_, now, attachOk, svcOk, &req);
                if (req.kind != PIANO_MIPPS_REQ_NONE || mipps_.state == PIANO_MIPPS_DONE || req.wait_until_ms > now)
                    break;
            }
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
                    if (prop == PIANO_MIPPS_PROP_VBUS) {
                        if (mipps_.step != mippsPollStep_) {
                            mippsPollStep_ = mipps_.step;
                            mippsVbusPolls_ = 0;
                        }
                        ++mippsVbusPolls_;
                    }
                }
                opInFlight_ = true;
                mippsOpInFlight_ = true;
                opProp_ = prop;
                return true;
            }
            mippsWaitUntil_ = req.wait_until_ms;
            if (mipps_.state == PIANO_MIPPS_DONE) {
                mippsActive_ = false;
                mippsAborted_ = false;
                pdVerified_ = attachOk && mipps_.verified;
                const uint64_t durMs = (mippsStartMs_ && now >= mippsStartMs_) ? (now - mippsStartMs_) : 0;
                char msg[224];
                if (mipps_.error == PIANO_MIPPS_E_GONE) {
                    snprintf(msg, sizeof(msg),
                             "mipps-done v=%u id=%08x ki=%u cmd=%u gcmd=%u step=%u sub=%u why=%s uv=%u polls=%u dur=%llu err=%s",
                             mipps_.verified, mipps_.adapter_id, mipps_.key_index,
                             mipps_.last_cmd, mipps_.gone_cmd,
                             mipps_.gone_step, mipps_.gone_sub,
                             piano_mipps_gone_name(mipps_.gone_reason), mipps_.gone_vbus_uv,
                             mippsVbusPolls_, (unsigned long long)durMs,
                             piano_mipps_error_name(mipps_.error));
                    trace(msg);
                    if (!mipps_.verified && mippsOfferMa_ &&
                        startDetach_.recordEarlyDetach(now, mippsOfferLo_, mippsOfferHi_, mippsOfferMa_)) {
                        startDetachSuppressed_ = true;
                        trace("mipps-gone-backoff");
                    }
                } else {
                    snprintf(msg, sizeof(msg), "mipps-done v=%u id=%08x ki=%u cmd=%u polls=%u dur=%llu err=%s",
                             mipps_.verified, mipps_.adapter_id, mipps_.key_index, mipps_.last_cmd,
                             mippsVbusPolls_, (unsigned long long)durMs,
                             piano_mipps_error_name(mipps_.error));
                    trace(msg);
                }
                if (pdVerified_) {
                    // Do not clear StartDetachGuard here: MiPPS auth passing does not prove the pump survived CHG_EN=1.
                    offer_ = {};
                    needPdoRefresh_ = true;
                }
            }
        }
        if (!ownsVolt()) return false;
        if (wantIcl_ != 0xffffffffu && wantIcl_ != setIcl_) {
            sending_ = iclGrant_;
            prop = 0x2008u; val = wantIcl_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (wantFcc_ != 0xffffffffu && wantFcc_ != setFcc_) {
            sending_ = fccGrant_;
            prop = 0x2005u; val = wantFcc_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (checkingZero() && now < st_.cv_deadline_ms &&
            (zeroCheck_ == ZeroCheck::ReadIcl || zeroCheck_ == ZeroCheck::ReadCurrent)) {
            prop = zeroCheck_ == ZeroCheck::ReadIcl ? kPropIcl : kPropIbus;
            if (prop == kPropIcl) zeroReadAt_ = now;
            else zeroCurrentAt_ = now;
            val = 0; isWrite = false;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (ppsPendingWord_) {
            sending_ = voltGrant_;
            prop = 0x21018u; val = ppsPendingWord_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        if (qcPendingPulse_) {
            sending_ = voltGrant_;
            prop = 0x201du; val = qcPendingPulse_; isWrite = true;
            opInFlight_ = true; opProp_ = prop;
            return true;
        }
        return false;
    }

    void onMcaOpDone(uint32_t prop, uint32_t val, bool isWrite, bool ok, uint64_t now,
                     const uint8_t *data = nullptr, uint8_t dataLen = 0, bool unknown = false) {
        const bool matched = opInFlight_ && opProp_ == prop;
        const bool same = sameOpService(boardCfg_.gen);
        opInFlight_ = false;
        opProp_ = 0;
        if (!same) {
            // A reply or timeout from the old charger cannot configure or
            // spend a retry on the replacement service.
            if (prop == kPropCpState || prop == kPropOtgCfg || prop == kPropCidCfg) return;
            if (isWrite && ok) unknown = true;
            ok = false;
        }
        if (mippsOpInFlight_ && matched) {
            mippsOpInFlight_ = false;
            const uint32_t preStep = mipps_.step;
            const uint32_t preCmd = mipps_.cmd;
            uint8_t tmp[16] = {};
            uint32_t len = 0;
            uint32_t replyWord = 0;
            if (!isWrite && ok) {
                if (data && dataLen >= 16) { memcpy(tmp, data, 16); len = 16; }
                else { pbat_put32(tmp, val); len = 4; }
                replyWord = (data && dataLen >= 4) ? pbat_le32(data) : val;
            }
            traceMippsReply(now, preStep, preCmd, prop, isWrite, ok, replyWord);
            piano_mipps_reply(&mipps_, now, ok ? 0 : -1, tmp, len);
            mippsWaitUntil_ = now;
            return;
        }
        if (boardCfg_.complete(prop, isWrite, ok)) {
            if (boardCfg_.done == McaBoardConfig::kAllDone) trace("board-cfg-ok(cp+otg+cid)");
            return;
        }
        if (!isWrite && prop == kPropVbus) {
            needVbusRead_ = false;
            bus_.direct(now, ok, val);
            return;
        }
        // OS4 FCC reads return zero. Verify requested ICL and actual bus
        // current independently after both writes, even when ICL is zero.
        const bool valid = matched && ok && !unknown && !suppressReadback_ && bus_.live;
        if (!isWrite && (prop == kPropIcl || prop == kPropIbus)) {
            if (valid && checkingZero() && prop == kPropIcl && zeroCheck_ == ZeroCheck::ReadIcl && !val)
                zeroCheck_ = ZeroCheck::ReadCurrent;
            else if (valid && checkingZero() && prop == kPropIbus && zeroCheck_ == ZeroCheck::ReadCurrent &&
                     int32_t(val) >= 0) {
                zeroUa_ = val;
                zeroCheck_ = ZeroCheck::Verified;
            } else zeroCheck_ = ZeroCheck::Idle;
            return;
        }
        if (isWrite) {
            bus_.written(now, prop);
            zeroCheck_ = ZeroCheck::Idle;
            if (prop == kPropIcl) bus_.zeroIclAck = valid && !val && wantIcl_ == val;
            if (prop == kPropFcc) bus_.floorFccAck = valid && val == 500 && wantFcc_ == val;
        }
        const bool voltage = prop == kPropPps || prop == kPropQcPulse;
        if (isWrite && (ok || unknown) && (voltage || (prop == kPropIcl && val > 100) ||
                                          (prop == kPropFcc && val > 500))) {
            if (voltage && !disconnected_) raised_ = true;
            if (unknown || !sending_.at || (voltage && suppressReadback_)) {
                // A confirmed late vote is still a known value. Retain a
                // live VBUS measurement without crediting start or pulses.
                if (unknown && prop == kPropIcl) oweIcl0_ = true;
                if (prop == kPropFcc) oweFcc500_ = true;
                needVbusRead_ = voltage && ok && !suppressReadback_ && plan_.owns_volt && st_.state != PIANO_CPS_STOPPING;
                if (voltage) ok = false;
                mustStop_ = plan_.owns_volt;
                revokeRaises();
            }
        }
        if (isWrite && (prop == 0x21019u || prop == 0x2011u) && val == 5000u) {
            if (ok && needHandback5v_ && !disconnected_ && !uncertain_) {
                needHandback5v_ = false;
                raised_ = false;
                ppsTakenWord_ = 0; ppsAckMs_ = 0;
                qcPulsesTaken_ = 0; qcAckMs_ = 0;
                if (setIcl_ != 100u && (!sleepHandover_ || disconnected_)) needRestoreIcl100_ = true;
                trace("handback-5v-ok");
            }
            return;
        }
        if (isWrite && prop == 0x2008u && needRestoreIcl100_ && val == 100u && !plan_.owns_volt) {
            if (ok) { setIcl_ = 100u; buckReadbackOk_ = true; needRestoreIcl100_ = false; }
            return;
        }
        if (isWrite && prop == 0x2008u) {
            if (ok) { setIcl_ = val; buckReadbackOk_ = (val <= 500u); }
            if (ok && !val) oweIcl0_ = false;
            // A lost pause may have taken effect even when the last known
            // value is 100. Restore only once the session has released it.
            if (unknown && !val && (!sleepHandover_ || disconnected_)) needRestoreIcl100_ = true;
            if (ok && !plan_.owns_volt && val != 100 && (!sleepHandover_ || disconnected_)) needRestoreIcl100_ = true;
            wantIcl_ = 0xffffffffu;
            if (checkingZero()) zeroCheck_ = ZeroCheck::ReadIcl;
            return;
        }
        if (isWrite && prop == 0x2005u) {
            if (ok) { setFcc_ = val; }
            if (ok && val == 500) oweFcc500_ = false;
            wantFcc_ = 0xffffffffu;
            if (ok && checkingZero()) zeroCheck_ = ZeroCheck::ReadIcl;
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

    template<class Check>
    void step(uint64_t now, uint32_t serviceGen, const Sm8750ChargeContract &c,
              const McaReadings *m, const McaProtection &h, const uint32_t (*unmapped)[3], uint64_t sourceAt,
              unsigned userLimit, bool stop, bool awake, bool sleepPending, bool online, bool healthy,
              const McaPumpStamp &stamp, const Check &checkGuard,
              uint64_t (*checkQc)(const McaPumpStamp &, unsigned) = nullptr, bool healthHold = false) {
        if (!enabled_) return;

        healthHoldActive_ = healthHold;
        observeLink(now, serviceGen, c, m);
        const bool connected = c.connected && c.sink;
        const bool sourceKnown = connected && (c.pd || (m && m->type >= 1));
        if (connected && !wasConnected_) {
            ++attachSeq_;
            pdVerified_ = false;
            mippsAttempted_ = false;
            contractBuckRetries_ = 0;
            offer_ = {};
            if (!mippsActive_) memset(&mipps_, 0, sizeof(mipps_));
            ppsTakenWord_ = 0; ppsAckMs_ = 0;
            qcPulsesTaken_ = 0; qcAckMs_ = 0;
            ppsPendingWord_ = 0; qcPendingPulse_ = 0;
            wantIcl_ = wantFcc_ = 0xffffffffu;
        } else if (!connected && wasConnected_) {
            pdVerified_ = false;
            mippsAttempted_ = false;
            contractBuckRetries_ = 0;
            offer_ = {};
            ppsPendingWord_ = 0; qcPendingPulse_ = 0;
            wantIcl_ = wantFcc_ = 0xffffffffu;
            if (!plan_.owns_volt && setIcl_ != 100u && (!sleepHandover_ || disconnected_)) needRestoreIcl100_ = true;
        }
        wasConnected_ = connected;
        const bool running = st_.state >= PIANO_CPS_BUCK_HOLD && st_.state <= PIANO_CPS_CV;
        const bool sameSession = running && st_.active_attach == attachSeq_ && st_.active_service == serviceGen;
        const bool admission = !active() && st_.state == PIANO_CPS_IDLE && McaInput::timely(c, now) &&
                               McaPumpAdmission::adapter(now, c, m);

        // Start HyperOS 4 MiPPS authentication on eligible PD adapters (>5 V) before pump/HV starts.
        startDetachSuppressed_ = false;
        if (mippsEnabled_ && mippsKeys_.count && admission && !mippsAttempted_ && !mippsActive_ &&
            boardConfigured() && connected && c.pd && online && !stop && m &&
            m->type >= PIANO_CHG_T_PD && m->type <= PIANO_CHG_T_PD_VERIFY &&
            m->uv >= 4000000u && m->uv < 6000000u) {
            uint32_t mippsLo = 0, mippsHi = 0, mippsMa = 0;
            const bool hasApdo = bestApdo(c, unmapped, mippsLo, mippsHi, mippsMa, true);
            // A fixed fingerprint is for probe backoff only. Equal endpoints
            // distinguish it from an APDO and never populate the pump offer.
            if (!hasApdo) {
                mippsMa = initialFixed9Ma(c, now);
                if (mippsMa) mippsLo = mippsHi = 9000u;
            }
            if (mippsMa && startDetach_.suppressed(now, mippsLo, mippsHi, mippsMa)) {
                startDetachSuppressed_ = true;
            } else if (mippsMa || (c.rdo && c.rdo != 0x1304b12cu)) {
                uint8_t challenge[16] = {};
                uint32_t keyChoice = 0;
                read_random(challenge, sizeof(challenge));
                read_random(&keyChoice, sizeof(keyChoice));
                if (piano_mipps_start(&mipps_, &mippsKeys_, keyChoice % mippsKeys_.count, challenge, now) == PIANO_MIPPS_OK) {
                    mippsAttempted_ = true;
                    mippsActive_ = true;
                    mippsAborted_ = false;
                    mippsServiceGen_ = serviceGen;
                    mippsAttachSeq_ = attachSeq_;
                    mippsWaitUntil_ = now;
                    mippsStartMs_ = now;
                    mippsPollStep_ = mippsVbusPolls_ = 0;
                    mippsOfferLo_ = mippsLo;
                    mippsOfferHi_ = mippsHi;
                    mippsOfferMa_ = mippsMa;
                    mippsTrace_ = {};
                    char msg[64];
                    snprintf(msg, sizeof(msg), "mipps-start ki=%u", mipps_.key_index);
                    trace(msg);
                    traceMipps(msg);
                }
            }
        }

        // 1. Hardware I2C pass: probe, kick watchdog, guard, poll CTRL2/STAT/ADC.
        auto poll = Sc8541Hw::PollResult::Quiet;
        bool ioOk = withI2c5([&](sm8750tlmm::I2cBus &bus) {
            if (!probed_) {
                probed_ = true;
                hw_.probe(bus);
            }
            if (!hw_.present()) return;
            if (hw_.kickDue(now)) hw_.kick(bus, now);
            if (hw_.guardDue(now)) hw_.guard(bus, now);
            poll = hw_.poll(bus);
        });
        if (!ioOk) hw_.mapFailed(false);

        // 2. Build PianoCpSys & piano_cp_in.
        hw_.fill(&drv_, now, enabled_ && online && healthy && !stop, pdVerified_);
        const int32_t sysVbatNow = (h.pack[0].ok && h.pack[1].ok)
            ? (h.pack[0].voltageMv > h.pack[1].voltageMv ? h.pack[0].voltageMv : h.pack[1].voltageMv) : 0;
        if (poll == Sc8541Hw::PollResult::Unplug) {
            if (drv_.stat_valid) {
                const uint8_t *s = drv_.stat;
                char msg[112];
                snprintf(msg, sizeof(msg),
                         "hw-detach-ignored bus=%d st=%02x%02x%02x%02x%02x fl=%02x%02x%02x%02x%02x",
                         drv_.adc.valid ? drv_.adc.vbus_mv : -1,
                         s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]);
                trace(msg);
            } else {
                trace("hw-detach-ignored");
            }
        }
        // A command fault was latched when issued. Deliver it to the session exactly once.
        const bool newlyLatched = poll == Sc8541Hw::PollResult::Protection &&
            hwLatch_.recordHwFault(drv_.faults, drv_.stat_valid ? drv_.stat : nullptr, sourceKnown, c.pd,
                                   drv_.adc.valid ? drv_.adc.vbus_mv : -1, drv_.adc.vout_mv, drv_.adc.vbat_mv, sysVbatNow,
                                   now, drv_.adc.ibus_ma);
        if (newlyLatched) trace("hw-fault-latched");
        if (hwLatch_.latched && !(drv_.faults & PIANO_CP_FAULT_HW) && st_.state != PIANO_CPS_STOPPING) drv_.lost = 1;
        if (cfg_.mipps) {
            const bool willRun = mippsKeys_.count && connected && c.pd && mippsAttempted_ &&
                (mippsActive_ || mipps_.state == PIANO_MIPPS_DONE);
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
        y.health_hold = healthHold ? 1 : 0;

        // Only a running session can bridge a temporary absence in the same publication.
        bool offerLive = false;
        const bool held = sameSession && st_.active_src == PIANO_CPS_SRC_PPS;
        const bool bridgeOk = held && canBridgeOffer(now, serviceGen, c);
        uint32_t lo = 0, hi = 0, ma = 0;
        if ((admission || held) && c.pd && c.rdo && !c.notify_pending && bestApdo(c, unmapped, lo, hi, ma, pdVerified_)) {
            if (!held && startDetach_.suppressed(now, lo, hi, ma)) {
                offer_ = {};
                startDetachSuppressed_ = true;
            } else {
                offer_ = {serviceGen, c.generation, c.seq, c.rdo, lo, hi, ma, c.valid ? c.updated_ms : sourceAt, !c.valid};
                if (!offer_.same(now, serviceGen, c)) offer_ = {};
                else offerLive = true;
            }
        } else {
            uint32_t supLo = 0, supHi = 0, supMa = 0;
            if (!startDetachSuppressed_ && !held && !pdVerified_ && c.pd && c.rdo && !c.notify_pending &&
                bestApdo(c, unmapped, supLo, supHi, supMa, true) &&
                startDetach_.suppressed(now, supLo, supHi, supMa)) {
                startDetachSuppressed_ = true;
            }
            if (!held || (!c.notify_pending && (c.valid || unmapped)) || !bridgeOk) offer_ = {};
        }
        y.mca_blocked = c.notify_pending || opInFlight_ || correcting() || (offer_.ma && !offerLive);
        if (offer_.ma) {
            y.src_kind = PIANO_CPS_SRC_PPS;
            y.apdo_min_mv = offer_.minMv;
            y.apdo_max_mv = offer_.maxMv;
            y.apdo_ma = offer_.ma;
            y.mca_ready = 1;
            y.mca_entry = 1;
            if (c.valid && c.pdo_origin == SM8750_CONTRACT_PDO_FIRMWARE) {
                y.contract_valid = 1;
                y.contract_mv = c.mv;
                y.contract_ma = c.ma;
                Sm8750ContractDecoded d{};
                if (sm8750_contract_decode(c.source_pdo, c.pdos, c.rdo, &d))
                    y.contract_pps = (d.protocol == SM8750_CONTRACT_PPS) ? 1 : 0;
            }
        } else if ((admission || (sameSession && st_.active_src != PIANO_CPS_SRC_PPS)) && !c.pd && m &&
                   McaPumpBus::recent(now, bus_.classAt) && bus_.type == m->type &&
                   (m->type == PIANO_CHG_T_HVDCP3_B || m->type == PIANO_CHG_T_HVDCP3P5)) {
            y.src_kind = (m->type == PIANO_CHG_T_HVDCP3P5) ? PIANO_CPS_SRC_QC35 : PIANO_CPS_SRC_QC3B;
            y.mca_ready = 1;
            y.mca_entry = 1;
        }
        y.verify_idle = (!m || !m->verify) ? 1 : 0;
        y.pd_authenticated = pdVerified_ ? 1 : 0;
        y.mipps_cleanup_pending = (mippsActive_ || piano_mipps_cleanup_pending(&mipps_)) ? 1 : 0;

        // ADC samples protect the switching converter. Only an MCA response
        // can confirm a source request or measure the parallel buck share.
        const uint64_t busAt = bus_.voltage(now);
        const int32_t ua = buckUa(now);
        if (busAt) {
            y.bus_valid = 1;
            y.vbus_mv = bus_.mv;
            y.ibus_ma = ua / 1000;
        } else if (hw_.switching() && hw_.adc().valid && hw_.adc().vbus_mv >= 4000) {
            y.bus_valid = 1;
            y.vbus_mv = hw_.adc().vbus_mv;
            y.ibus_ma = hw_.adc().ibus_ma;
        }

        // Buck state
        y.buck_icl_set_ma = setIcl_;
        y.buck_fcc_set_ma = setFcc_;
        y.buck_pending = opInFlight_ || correcting();
        y.buck_readback = buckReadbackOk_ ? 1 : 0;
        y.buck_zero_verified = checkingZero() && zeroCheck_ == ZeroCheck::Verified &&
                               zeroCurrentAt_ >= zeroReadAt_ && now >= zeroCurrentAt_ &&
                               now - zeroReadAt_ < kZeroReadMs;
        // Consume once. Retry failed or stale pairs at most once per protection tick.
        if (!checkingZero()) zeroCheck_ = ZeroCheck::Idle;
        else if (!opInFlight_ && zeroCheck_ != ZeroCheck::ReadCurrent) zeroCheck_ = ZeroCheck::ReadIcl;
        if (y.buck_zero_verified) {
            // A later full review can increase the reserve, never erase it.
            if (bus_.currentAt >= zeroCurrentAt_ && bus_.ua < 0) y.buck_zero_verified = 0;
            if (bus_.currentAt >= zeroCurrentAt_ && bus_.ua > int32_t(zeroUa_)) zeroUa_ = bus_.ua;
            y.buck_ibus_valid = y.buck_zero_verified;
            y.buck_ibus_ma = (zeroUa_ + 999u) / 1000u;
        } else if (ua >= 1000) {
            y.buck_ibus_valid = 1;
            y.buck_ibus_ma = ua / 1000;
        }

        // Safety stop: wet port, OTG, suspended, or gauge alarms
        const bool packAlarm = (h.pack[0].ok && (h.pack[0].status & ((1u << 14) | bq27z561::kStatusFc | bq27z561::kStatusFd))) ||
                               (h.pack[1].ok && (h.pack[1].status & ((1u << 14) | bq27z561::kStatusFc | bq27z561::kStatusFd)));
        y.safety_stop = ((m && (m->wet || m->otg || m->suspend)) || !h.alertsClear[0] || !h.alertsClear[1] || packAlarm || stop || !healthy) ? 1 : 0;
        if (checkGuard() || mustStop_ || (running && (uncertain_ || disconnected_ || owner_.epoch != stamp.epoch ||
            owner_.drops != stamp.drops || owner_.controls != stamp.controls))) y.safety_stop = 1;

        // Voltage ACK tracking
        y.pps_taken_word = ppsTakenWord_;
        y.pps_ack_ms = ppsAckMs_;
        y.pps_bus_ms = ppsAckMs_ ? busAt : 0;
        y.qc_pulses_taken = qcPulsesTaken_;
        y.qc_inherited = inheritedType_ && plan_.owns_volt;
        y.qc_ack_ms = qcAckMs_;
        y.qc_bus_ms = busAt;
        y.volt_pending = qcPendingPulse_ || opInFlight_ || correcting() || (st_.state == PIANO_CPS_IDLE && ownsVolt());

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

        // During a QC takeover the worker must still own a live grant
        // after the unlocked I2C poll, including at the exact expiry tick.
        if (checkQc) {
            const auto at = checkQc(stamp, userLimit);
            if (!at || !ioOk || !bus_.voltage(at) || bus_.voltageAt != bus_.classAt ||
                (y.src_kind != PIANO_CPS_SRC_QC3B && y.src_kind != PIANO_CPS_SRC_QC35)) {
                y.mca_entry = y.mca_ready = 0;
            } else y.now_ms = now = at;
        }
        // Check mayStart before deciding (never start 2:1 pump while host holds 12 V Fixed PD)
        mayStartCached_ = !hwLatch_.latched && hostHvMv_ <= 10000u && piano_cp_may_start(&cfg_, &y, &drv_, &st_) != 0;

        // Pair the poll with the settings *before* regulation changes them.
        if (sameSession && connected && healthy && ioOk && hw_.switching() && drv_.switching &&
            drv_.stat_valid && !drv_.faults && !drv_.lost && drv_.adc.valid && y.gauges_valid &&
            poll == Sc8541Hw::PollResult::Quiet && !hwLatch_.latched) {
            const auto &adc = drv_.adc;
            snprintf(lastSwitching_, sizeof(lastSwitching_),
                     "ms=%llu ibatTargetMa=%u ibusTargetMa=%u reqMv=%u reqMa=%u ocpMa=%u "
                     "buckIclMa=%u buckFccMa=%u buckIbusMa=%d vbusMv=%d ibusMa=%d voutMv=%d "
                     "vbatMv=%d gaugeMv=%d/%d gaugeMa=%d/%d",
                     (unsigned long long)now, st_.ibat_target_ma, st_.ibus_target_ma, st_.req_mv, st_.req_ma,
                     drv_.busocp_ma, setIcl_, setFcc_, y.buck_ibus_valid ? int(y.buck_ibus_ma) : -1,
                     adc.vbus_mv, adc.ibus_ma, adc.vout_mv, adc.vbat_mv, a.voltageMv, b.voltageMv,
                     a.currentMa, b.currentMa);
        }

        const uint8_t was = st_.state;
        const auto oldOcp = st_.busocp_ma;
        const auto oldSet = st_.busocp_set;
        const auto oldTime = st_.state_ms;
        const auto oldBattery = st_.ibat_target_ma;
        const auto oldBus = st_.ibus_target_ma;
        const auto oldGear = st_.buck_step;
        piano_cp_decide(&cfg_, &y, &drv_, &st_, &plan_);
        // A pending request cannot inherit the authorization of a lower
        // current target, even if the source and phase have not changed.
        if (opInFlight_ && (st_.ibat_target_ma < oldBattery || st_.ibus_target_ma < oldBus ||
                            st_.buck_step < oldGear)) revokeRaises();
        // Keep all protection decisions, including stricter OCP, while the
        // transport is busy. Do not record a start or increase we withheld.
        if (opInFlight_ && (plan_.out.action == PIANO_CP_ACT_START ||
            (plan_.out.action == PIANO_CP_ACT_SET_BUSOCP && plan_.out.busocp_ma > drv_.busocp_ma))) {
            if (plan_.out.action == PIANO_CP_ACT_START) {
                st_.start_sent = 0;
                st_.state_ms = oldTime;
            }
            st_.busocp_ma = oldOcp;
            st_.busocp_set = oldSet;
            plan_.out.action = PIANO_CP_ACT_NONE;
        }

        // 3. Execute SC8541 hardware action over I2C5.
        if (plan_.out.action != PIANO_CP_ACT_NONE) {
            const bool mapped = withI2c5([&](sm8750tlmm::I2cBus &bus) {
                if (plan_.out.action == PIANO_CP_ACT_START) {
                    const uint32_t ocp = plan_.out.busocp_ma > PIANO_CP_BUSOCP_START_MA ? plan_.out.busocp_ma : PIANO_CP_BUSOCP_START_MA;
                    if (!hw_.start(bus, ocp, now, checkGuard)) ioOk = false;
                } else if (plan_.out.action == PIANO_CP_ACT_STOP) {
                    hw_.stop(bus, now, 0x53455353u ^ plan_.out.stop_reason);
                } else if (plan_.out.action == PIANO_CP_ACT_SET_BUSOCP) {
                    const uint32_t ocp = plan_.out.busocp_ma > PIANO_CP_BUSOCP_START_MA ? plan_.out.busocp_ma : PIANO_CP_BUSOCP_START_MA;
                    if (!hw_.setBusOcp(bus, ocp, now, checkGuard)) ioOk = false;
                }
            });
            if (!mapped) {
                hw_.mapFailed(plan_.out.action == PIANO_CP_ACT_STOP);
                ioOk = false;
            }
        }
        // Command failures (e.g. hot die at start) have no associated poll sample.
        if (hwLatch_.recordHwFault(hw_.faults(), nullptr, sourceKnown, c.pd, -1, 0, 0, y.vbat_max_mv, now))
            trace("hw-fault-latched");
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
        if (was == PIANO_CPS_IDLE && plan_.owns_volt) {
            // The buck's 9 V was acknowledged before any pump pulse.
            inheritedType_ = checkQc ? bus_.type : 0;
            inheritedGeneration_ = c.generation;
            if (inheritedType_) raised_ = true;
            owner_ = stamp;
            ownerService_ = serviceGen;
            ownerPd_ = c.pd;
            disconnected_ = uncertain_ = false;
            sessionOfferLo_ = offer_.minMv;
            sessionOfferHi_ = offer_.maxMv;
            sessionOfferMa_ = offer_.ma;
            lastReqMv_ = lastReqMa_ = 0;
            sessionReachedSwitching_ = false;
        }
        if (st_.req_mv != 0) {
            lastReqMv_ = st_.req_mv;
            lastReqMa_ = st_.req_ma;
        }
        if ((plan_.events & PIANO_CPS_EV_OPENED) ||
            (st_.state >= PIANO_CPS_CC && st_.state <= PIANO_CPS_CV)) {
            sessionReachedSwitching_ = true;
            contractBuckRetries_ = 0;
            startDetach_.clearOnProgress();
        }
        if ((plan_.events & PIANO_CPS_EV_EXIT) &&
            (st_.exit_reason == PIANO_CPS_EXIT_CONTRACT || st_.exit_reason == PIANO_CPS_EXIT_BUCK) &&
            contractBuckRetries_ < 255) {
            ++contractBuckRetries_;
        }
        if ((plan_.events & PIANO_CPS_EV_EXIT) && st_.exit_reason == PIANO_CPS_EXIT_DETACH &&
            !sessionReachedSwitching_ && sessionOfferMa_ != 0) {
            if (startDetach_.recordEarlyDetach(now, sessionOfferLo_, sessionOfferHi_, sessionOfferMa_)) {
                trace("set-start-detach-backoff");
            }
        }
        McaPumpOffer source = offer_;
        if (!c.pd) source = {serviceGen,c.generation,c.seq,c.rdo,0,0,0,c.updated_ms,false};
        const Grant g{stamp,source,now,bus_.classAt,bus_.type,st_.state,attachSeq_};
        if (!opInFlight_ && (plan_.out.req_valid & PIANO_CP_REQ_BUCK)) {
            if (wantIcl_ != plan_.out.buck_icl_ma) iclGrant_ = g;
            if (wantFcc_ != plan_.out.buck_fcc_ma) fccGrant_ = g;
            wantIcl_ = plan_.out.buck_icl_ma != setIcl_ ? plan_.out.buck_icl_ma : 0xffffffffu;
            wantFcc_ = plan_.out.buck_fcc_ma != setFcc_ ? plan_.out.buck_fcc_ma : 0xffffffffu;
        }
        if (!opInFlight_ && (plan_.out.req_valid & PIANO_CP_REQ_PPS) && plan_.pps_word &&
            piano_cp_write_allowed(&cfg_, PIANO_CHG_PPS, plan_.pps_word, 4)) {
            if (ppsPendingWord_ != plan_.pps_word) { ppsPendingWord_ = plan_.pps_word; voltGrant_ = g; }
        }
        if (!opInFlight_ && (plan_.out.req_valid & PIANO_CPS_REQ_QC_PULSE) &&
            piano_cp_write_allowed(&cfg_, PIANO_CHG_QC_PULSE, plan_.qc_pulse, 4)) {
            if (qcPendingPulse_ != plan_.qc_pulse) { qcPendingPulse_ = plan_.qc_pulse; voltGrant_ = g; }
        }
        const bool finished = !plan_.owns_volt && (was == PIANO_CPS_STOPPING || (plan_.events & PIANO_CPS_EV_EXIT));
        if (st_.state == PIANO_CPS_STOPPING || finished) {
            revokeRaises();
            needVbusRead_ = false;
            // A pending FCC can occupy the entire pause window. Retain
            // the requested zero until it gets its first chance to run.
            if (!finished && !plan_.out.buck_icl_ma && setIcl_) wantIcl_ = 0;
            if (setIcl_ > 500) oweIcl0_ = true;
            if (setFcc_ > 500) oweFcc500_ = true;
        }
        if (!plan_.owns_volt) {
            mustStop_ = false;
            if ((plan_.handback || raised_) && !disconnected_) {
                handbackProp_ = ownerPd_ ? kPropPdFixed : kPropQcVolt;
                needHandback5v_ = true;
            }
            if (finished && setIcl_ != 100u && (!sleepHandover_ || disconnected_)) needRestoreIcl100_ = true;
            wantIcl_ = wantFcc_ = 0xffffffffu;
        }
        if (oweIcl0_) wantIcl_ = 0;
        if (oweFcc500_) wantFcc_ = 500;

        // A QC read in the same millisecond as its pulse ACK needs a later sample.
        // A new RDO can invalidate VBUS while ICL is zero before START.
        const bool rearmBus = st_.active_src == PIANO_CPS_SRC_PPS &&
            ((st_.state == PIANO_CPS_ENABLING && !st_.start_sent) || st_.state == PIANO_CPS_CC || st_.state == PIANO_CPS_CV) &&
            y.mca_ready && !y.mca_blocked && !y.volt_pending && st_.req_word && st_.req_word == ppsTakenWord_ &&
            ppsAckMs_ >= st_.pps_sent_ms && busAt < ppsAckMs_;
        const bool waitPps = (st_.state == PIANO_CPS_SET_START || st_.state == PIANO_CPS_OPENING || rearmBus) &&
                             y.mca_ready && !y.mca_blocked && ppsAckMs_;
        const bool waitQc = st_.state >= PIANO_CPS_SET_START && st_.state <= PIANO_CPS_CV &&
                            st_.active_src != PIANO_CPS_SRC_PPS && y.mca_ready && !y.mca_blocked && busAt <= qcAckMs_;
        if ((waitPps || waitQc) && !opInFlight_) needVbusRead_ = true;
        else if (st_.active_src == PIANO_CPS_SRC_PPS && y.mca_ready && y.mca_blocked && !opInFlight_)
            needVbusRead_ = false;

        // A failed action can invalidate an increase planned by this very step.
        if (!ioOk || guardStop_) revokeRaises();

        // 5. Compact state transition trace for diagnostics.
        if (st_.state != was || plan_.events) {
            const uint32_t traceMv = st_.req_mv ? st_.req_mv : ((plan_.events & PIANO_CPS_EV_EXIT) ? lastReqMv_ : 0u);
            const uint32_t traceMa = st_.req_ma ? st_.req_ma : ((plan_.events & PIANO_CPS_EV_EXIT) ? lastReqMa_ : 0u);
            char line[240];
            if (st_.exit_faults && poll == Sc8541Hw::PollResult::Protection && drv_.stat_valid) {
                const uint8_t *s = drv_.stat;
                snprintf(line, sizeof(line), "%s->%s ev=%x v=%u i=%u bus=%d/%d vout=%d vbat=%d/%d ibat=%d/%d ex=%s f=%x st=%02x%02x%02x%02x%02x/%02x%02x%02x%02x%02x",
                         piano_cp_state_name(was), piano_cp_state_name(st_.state), plan_.events,
                         traceMv, traceMa, hw_.adc().vbus_mv, hw_.adc().ibus_ma,
                         hw_.adc().vout_mv, hw_.adc().vbat_mv, y.vbat_max_mv,
                         y.ibat_a_ma, y.ibat_b_ma, piano_cp_exit_name(st_.exit_reason), st_.exit_faults,
                         s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]);
            } else if (was != PIANO_CPS_STOPPING && st_.state == PIANO_CPS_STOPPING &&
                       st_.exit_reason == PIANO_CPS_EXIT_CONTRACT) {
                const unsigned long long leaseAge = (st_.pps_confirmed_ms && now >= st_.pps_confirmed_ms)
                    ? (unsigned long long)(now - st_.pps_confirmed_ms) : 0ull;
                snprintf(line, sizeof(line), "%s->%s ev=%x v=%u i=%u bus=%d/%d vout=%d vbat=%d/%d ibat=%d/%d ex=%s f=%x ce=%u sv=%u unm=%u stg=%u w=%u n=%u unc=%u g=%u q=%u l=%llu bm=%d",
                         piano_cp_state_name(was), piano_cp_state_name(st_.state), plan_.events,
                         traceMv, traceMa, hw_.adc().vbus_mv, hw_.adc().ibus_ma,
                         hw_.adc().vout_mv, hw_.adc().vbat_mv, y.vbat_max_mv,
                         y.ibat_a_ma, y.ibat_b_ma, piano_cp_exit_name(st_.exit_reason), st_.exit_faults,
                         c.connector_event, c.status_valid, c.unmapped, c.stage, c.wanted, c.notify_pending,
                         uncertain_ ? 1u : 0u, c.generation, c.seq, leaseAge, bus_.mv);
            } else {
                snprintf(line, sizeof(line), "%s->%s ev=%x v=%u i=%u bus=%d/%d vout=%d vbat=%d/%d ibat=%d/%d ex=%s f=%x",
                         piano_cp_state_name(was), piano_cp_state_name(st_.state), plan_.events,
                         traceMv, traceMa, hw_.adc().vbus_mv, hw_.adc().ibus_ma,
                         hw_.adc().vout_mv, hw_.adc().vbat_mv, y.vbat_max_mv,
                         y.ibat_a_ma, y.ibat_b_ma, piano_cp_exit_name(st_.exit_reason), st_.exit_faults);
            }
            trace(line);
        }
    }

    // Hold McaPolicy off 9 V during a bounded non-fault CONTRACT/BUCK retry cooldown while the APDO is still live.
    // Never hold on hw-fault-latched, startDetachSuppressed_, health_hold, LATCHED, taper, thermal, or fault exits.
    bool retryHold() const {
        return enabled_ && boardConfigured() && hw_.present() && !hwLatch_.latched && !startDetachSuppressed_ &&
               !healthHoldActive_ && contractBuckRetries_ <= kMaxRetryHold &&
               st_.state == PIANO_CPS_IDLE && !active() && offer_.ma != 0 &&
               plan_.start_block && !strcmp(plan_.start_block, "retry") &&
               (st_.exit_reason == PIANO_CPS_EXIT_CONTRACT || st_.exit_reason == PIANO_CPS_EXIT_BUCK);
    }

    // Only consume the matching, unskipped review, never a queued or renewing vote.
    void deferBuckPps(McaDecision &d, unsigned expected) const {
        if (enabled_ && boardConfigured() && hw_.present() && !hwLatch_.latched && !startDetachSuppressed_ &&
            st_.state == PIANO_CPS_IDLE && !active() && (plan_.wake_only || retryHold()) &&
            expected == 500 && d.safe && !d.fault && !d.wantBypass && !d.buckOffered &&
            !d.hvActive && d.askHvKind == HvKind::Pps) {
            d.askHvKind = HvKind::None;
            d.ppsWord = 0;
        }
    }

    bool tookQc() const { return inheritedType_ && (plan_.events & PIANO_CPS_EV_START); }
    void deferQcRise(McaDecision &d) const {
        if (plan_.wake_only && !active() && d.next > 500) d.next = 0;
    }
    void noteAdmission(const char *skip, uint64_t now, const Sm8750ChargeContract &c,
                       const McaReadings *review, const McaProtection &h) {
        const bool admitted = plan_.events & PIANO_CPS_EV_START;
        const bool checked = !skip && (plan_.start_block || admitted);
        const char *why = skip ? skip : admitted ? "none" : plan_.start_block ? plan_.start_block :
            hwLatch_.latched ? "hw-latched" : (plan_.events & PIANO_CPS_EV_STUCK) ? "stuck" :
            plan_.latched ? "latched" : (plan_.events & PIANO_CPS_EV_EXIT) ? "exit" : "active";
        admission_.note(why, checked, skip != nullptr, now, c, review, h);
    }

    template<class PutNum, class PutText>
    void report(PutNum put, PutText text) const {
        put("Enabled", enabled_ ? 1u : 0u);
        put("Present", hw_.present() ? 1u : 0u);
        put("Lost", hw_.lost() ? 1u : 0u);
        put("Switching", switching() ? 1u : 0u);
        put("OwnsVolt", ownsVolt() ? 1u : 0u);
        // Keep the preflight bit separate from the decision after attach and wake processing.
        put("MayStart", mayStartCached_ ? 1u : 0u);
        put("StartChecked", admission_.evaluated ? 1u : 0u);
        text("MayStartBlock", admission_.current);
        auto sample = [&](const char *key, const McaPumpAdmission::Sample &s) {
            if (!s.reason) return;
            char line[192];
            snprintf(line, sizeof(line), "%s ms=%llu gen=%u seq=%u rdo=%08x type=%u mv=%u soc=%d/%d tdc=%d/%d",
                     s.reason, (unsigned long long)s.atMs, s.generation, s.seq, s.rdo, s.type, s.busMv,
                     s.socA, s.socB, s.tempA, s.tempB);
            text(key, line);
        };
        sample("LastStartCheck", admission_.checked);
        sample("LastStartSkip", admission_.skipped);
        put("Sessions", st_.sessions);
        put("ReqMv", st_.req_mv);
        put("ReqMa", st_.req_ma);
        put("IbatTargetMa", plan_.ibat_target_ma);
        put("IbusTargetMa", plan_.ibus_target_ma);
        put("BusOcpMa", hw_.busOcpMa());
        if (*lastSwitching_) text("LastHealthySwitching", lastSwitching_);
        put("PeakBusMw", peakBusMw_);
        put("PeakVbusMv", peakVbusMv_);
        put("PeakIbusMa", peakIbusMa_);
        put("PeakIbatMa", uint32_t(peakIbatMa_ > 0 ? peakIbatMa_ : 0));
        put("MiPpsVerified", pdVerified_ ? 1u : 0u);
#if !defined(PIANO_PUBLIC_PREBUILT)
        put("MiPpsKeys", mippsKeys_.count);
#endif
        put("MiPpsState", mipps_.state);
        put("MiPpsAdapterId", mippsAttempted_ ? mipps_.adapter_id : 0u);
        put("BoardDone", boardCfg_.done);
        put("HwFaultLatched", hwLatch_.latched ? 1u : 0u);
        // Last hardware fault across sessions. FaultMs is uptime, FaultIbusMa is zero without ADC.
        put("FaultStatValid", hwLatch_.lastStatValid ? 1u : 0u);
        put("FaultAdcValid", hwLatch_.lastAdcValid ? 1u : 0u);
        put("FaultMs", hwLatch_.lastFaultMs);
        put("FaultIbusMa", hwLatch_.lastIbusMa);
        put("FaultVbusMv", uint32_t(hwLatch_.lastVbusMv > 0 ? hwLatch_.lastVbusMv : 0));
        put("FaultVoutMv", uint32_t(hwLatch_.lastVoutMv > 0 ? hwLatch_.lastVoutMv : 0));
        put("FaultVbatMv", uint32_t(hwLatch_.lastVbatMv > 0 ? hwLatch_.lastVbatMv : 0));
        put("FaultSysVbatMv", uint32_t(hwLatch_.lastSysVbatMv > 0 ? hwLatch_.lastSysVbatMv : 0));
        put("ApdoMaxMv", offer_.maxMv);
        put("ApdoMa", offer_.ma);
        put("BudgetMa", !pdVerified_ && drv_.source_budget_ma > PIANO_CP_BUDGET_STANDARD_MA ?
                        PIANO_CP_BUDGET_STANDARD_MA : drv_.source_budget_ma);
        put("Faults", st_.exit_faults);
        put("StartDetachFails", startDetach_.fails);
        put("StartDetachSuppressed", startDetachSuppressed_ ? 1u : 0u);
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
        char statHex[16], flagHex[16];
        const uint8_t *ls = hwLatch_.lastStat;
        snprintf(statHex, sizeof(statHex), "%02x%02x%02x%02x%02x", ls[0], ls[1], ls[2], ls[3], ls[4]);
        snprintf(flagHex, sizeof(flagHex), "%02x%02x%02x%02x%02x", ls[5], ls[6], ls[7], ls[8], ls[9]);
        text("FaultStat", statHex);
        text("FaultFlag", flagHex);
    }
};

} // namespace pianopower
