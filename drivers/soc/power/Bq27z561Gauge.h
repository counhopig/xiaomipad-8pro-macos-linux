// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only TI BQ27Z561 dual-pack fuel gauge logic for Xiaomi Pad 8 Pro (piano).
// Hardware reference: linux-sm8750 sm8750-xiaomi-piano.dts (&i2c5 fuel-gauge@55 on GPIO 52/53,
// &i2c11 fuel-gauge@55 on GPIO 12/13) and UniXNU-piano/package/PianoPower/Gauge.h.
// Strictly read-only: only sends single-byte standard command pointers followed by 2-byte reads.
#pragma once
#include <stdint.h>
#include "BatteryBattmgr.h"
#include "PowerValues.h"

namespace pianopower::bq27z561 {

constexpr uint8_t kAddress = 0x55;

enum Command : uint8_t {
    kTemperature = 0x06,     // 0.1 K
    kVoltage = 0x08,         // mV
    kStatus = 0x0a,          // BatteryStatus flags
    kCurrent = 0x0c,         // mA (signed, + charging)
    kRemaining = 0x10,       // mAh
    kFull = 0x12,            // mAh
    kAverageCurrent = 0x14,  // mA (signed, + charging)
    kTimeToEmpty = 0x16,     // minutes (0xffff unknown)
    kTimeToFull = 0x18,      // minutes (0xffff unknown)
    kCycles = 0x2a,          // cycle count
    kSoc = 0x2c,             // RelativeStateOfCharge (%)
    kDesign = 0x3c,          // DesignCapacity (mAh)
};

constexpr uint16_t kStatusFd = 1u << 4;
constexpr uint16_t kStatusFc = 1u << 5;
constexpr uint16_t kStatusDsg = 1u << 6;
constexpr uint16_t kStatusInit = 1u << 7;
constexpr uint16_t kTimeUnknown = 0xffffu;
constexpr int kMaxCurrentMa = 16000;

struct GaugeReading {
    bool ok = false;
    int lastError = 0;
    uint8_t failedCommand = 0;
    int voltageMv = 0;
    int currentMa = 0;
    int averageMa = 0;
    int socPct = 0;
    int remainingMah = 0;
    int fullMah = 0;
    int designMah = 0;
    int tempDeciC = 0;  // 0.1 degC
    int cycles = 0;
    uint16_t status = 0;
    uint16_t timeToEmpty = kTimeUnknown;
    uint16_t timeToFull = kTimeUnknown;
};

struct CombinedPack {
    bool ok = false;
    unsigned packs = 0;
    int voltageMv = 0;
    int currentMa = 0;
    int64_t powerUw = 0;
    int averageMa = 0;
    int socPct = 0;
    int remainingMah = 0;
    int fullMah = 0;
    int designMah = 0;
    int tempDeciC = 0;
    int cycles = -1;
    bool charging = false;
    bool discharging = false;
    bool full = false;
    uint16_t timeToEmpty = kTimeUnknown;
    uint16_t timeToFull = kTimeUnknown;
};

inline bool wordCredible(uint8_t cmd, uint16_t val)
{
    switch (cmd) {
    case kVoltage:
        return val >= 2500 && val <= 5000;
    case kCurrent:
    case kAverageCurrent: {
        const int ma = int16_t(val);
        return ma >= -kMaxCurrentMa && ma <= kMaxCurrentMa;
    }
    case kSoc:
        return val <= 100;
    case kTemperature:
        return val > 2332 && val < 3632;  // -40.0 C .. +90.0 C in 0.1 K
    case kRemaining:
    case kFull:
    case kStatus:
    case kCycles:
        return val != 0xffffu;
    default:
        return true;
    }
}

template <typename ReadWordFn>
inline GaugeReading readOnce(ReadWordFn &&readWord)
{
    static constexpr uint8_t kOrder[] = {
        kVoltage, kCurrent, kAverageCurrent, kSoc, kRemaining,
        kFull, kTemperature, kStatus, kCycles,
    };
    GaugeReading g;
    uint16_t v[sizeof(kOrder)] = {};
    for (unsigned i = 0; i < sizeof(kOrder); ++i) {
        int rc = readWord(kOrder[i], &v[i]);
        if (rc != 0) {
            g.lastError = rc;
            g.failedCommand = kOrder[i];
            return g;
        }
        if (!wordCredible(kOrder[i], v[i])) {
            uint16_t retry = 0;
            rc = readWord(kOrder[i], &retry);
            if (rc != 0) {
                g.lastError = rc;
                g.failedCommand = kOrder[i];
                return g;
            }
            v[i] = retry;
        }
    }
    g.voltageMv = int(v[0]);
    g.currentMa = int(int16_t(v[1]));
    g.averageMa = int(int16_t(v[2]));
    g.socPct = int(v[3]);
    g.remainingMah = int(v[4]);
    g.fullMah = int(v[5]);
    g.tempDeciC = int(v[6]) - 2732;
    g.status = v[7];
    g.cycles = int(v[8]);

    uint16_t design = 0;
    if (readWord(kDesign, &design) == 0 && design != 0 && design != 0xffffu)
        g.designMah = int(design);

    g.ok = wordCredible(kVoltage, v[0]) &&
           wordCredible(kCurrent, v[1]) &&
           wordCredible(kAverageCurrent, v[2]) &&
           wordCredible(kSoc, v[3]) &&
           wordCredible(kTemperature, v[6]);
    if (!g.ok) g.failedCommand = 0xffu;
    return g;
}

inline bool hasSentinel(const GaugeReading &g)
{
    return g.remainingMah == 0xffff || g.fullMah == 0xffff ||
           g.status == 0xffffu || g.cycles == 0xffff;
}

template <typename ReadWordFn>
inline GaugeReading readGauge(ReadWordFn &&readWord, bool readTimes = true)
{
    GaugeReading first = readOnce(readWord);
    GaugeReading result = first;
    if (!first.ok || hasSentinel(first)) {
        GaugeReading second = readOnce(readWord);
        if (second.ok || !first.ok) result = second;
    }
    if (readTimes && result.ok) {
        uint16_t tte = kTimeUnknown, ttf = kTimeUnknown;
        if (readWord(kTimeToEmpty, &tte) == 0) result.timeToEmpty = tte;
        if (readWord(kTimeToFull, &ttf) == 0) result.timeToFull = ttf;
    }
    return result;
}

inline CombinedPack combinePacks(const GaugeReading *packs, unsigned n)
{
    CombinedPack p;
    int64_t voltageSum = 0;
    int tempMax = 0;
    bool allFull = true;
    bool allCyclesValid = true;
    int maxCycles = 0;
    bool tteValid = true;
    uint16_t minTte = kTimeUnknown;
    bool ttfValid = true;
    uint16_t maxTtf = 0;

    for (unsigned i = 0; i < n; ++i) {
        if (!packs[i].ok) continue;
        p.packs++;
        voltageSum += packs[i].voltageMv;
        if (p.packs == 1 || packs[i].tempDeciC > tempMax) tempMax = packs[i].tempDeciC;
        p.currentMa += packs[i].currentMa;
        // TI SLUUC54C 12.1.5, 12.1.7 and 12.1.10: pair each mV reading
        // with signed Current (mA), independent of filtered AverageCurrent.
        p.powerUw += int64_t(packs[i].voltageMv) * packs[i].currentMa;
        p.averageMa += packs[i].averageMa;
        if (packs[i].remainingMah != 0xffff) p.remainingMah += packs[i].remainingMah;
        if (packs[i].fullMah != 0xffff) p.fullMah += packs[i].fullMah;
        if (packs[i].designMah > 0) p.designMah += packs[i].designMah;

        const bool packFull = wordCredible(kStatus, packs[i].status) && ((packs[i].status & kStatusFc) != 0);
        allFull = allFull && packFull;

        if (packs[i].cycles >= 0 && packs[i].cycles != 0xffff) {
            if (packs[i].cycles > maxCycles) maxCycles = packs[i].cycles;
        } else {
            allCyclesValid = false;
        }

        if (packs[i].timeToEmpty != kTimeUnknown) {
            if (packs[i].timeToEmpty < minTte) minTte = packs[i].timeToEmpty;
        } else {
            tteValid = false;
        }

        if (packs[i].timeToFull != kTimeUnknown) {
            if (packs[i].timeToFull > maxTtf) maxTtf = packs[i].timeToFull;
        } else {
            ttfValid = false;
        }
    }

    if (!p.packs) return p;
    p.ok = true;
    p.voltageMv = int(voltageSum / int64_t(p.packs));
    p.tempDeciC = tempMax;
    if (p.designMah <= 0) p.designMah = p.fullMah;
    if (p.fullMah > 0) {
        p.socPct = int((int64_t(p.remainingMah) * 100 + p.fullMah / 2) / p.fullMah);
    } else {
        int64_t socSum = 0;
        for (unsigned i = 0; i < n; ++i)
            if (packs[i].ok) socSum += packs[i].socPct;
        p.socPct = int(socSum / int64_t(p.packs));
    }
    if (p.socPct < 0) p.socPct = 0;
    if (p.socPct > 100) p.socPct = 100;
    p.charging = p.currentMa > 20;
    p.discharging = p.currentMa < -20;
    p.full = allFull;
    if (allCyclesValid) p.cycles = maxCycles;
    if (tteValid && minTte != kTimeUnknown) p.timeToEmpty = minTte;
    if (ttfValid && maxTtf > 0) p.timeToFull = maxTtf;
    return p;
}

// Populate PbmState from combined BQ27Z561 readings so PowerSource.cpp / PowerSourceMap.h
// can publish AppleSmartBattery without sending any OPLUS battmgr requests to Xiaomi MCA ADSP.
inline bool populatePbmState(PbmState &b, const CombinedPack &pack, bool externalOnline, ChargeView &view)
{
    // A new pack poll never inherits the preceding bus sample.
    view = {};
    b.valid = 0;
    b.value[PbmUsbVoltage] = b.value[PbmUsbCurrent] = b.value[PbmUsbCurrentMax] = 0;
    if (!pack.ok || pack.fullMah <= 0 || pack.designMah <= 0 || pack.voltageMv <= 0)
        return false;

    auto setField = [&](int field, int32_t value) {
        b.value[field] = value;
        b.valid |= pagani_bm_bit(field);
    };

    const bool online = externalOnline || pack.charging;
    const bool full = online && (pack.full || pack.socPct >= 100);
    // Linux POWER_SUPPLY_STATUS: 1 charging, 2 discharging, 3 not charging, 4 full.
    const int32_t status = full ? 4 : (online && pack.charging) ? 1 : online ? 3 : 2;
    const int32_t currentMa = pack.averageMa != 0 ? pack.averageMa : pack.currentMa;
    view.hasInstant = true;
    view.instantMa = pack.currentMa;
    view.instantUw = pack.powerUw;

    setField(PbmPresent, 1);
    setField(PbmStatus, status);
    setField(PbmHealth, 1);  // Good
    setField(PbmCapacity, pack.socPct * 100);
    setField(PbmVoltage, pack.voltageMv * 1000);
    // PbmCurrent uses Qualcomm/OPLUS discharge-positive convention (uA).
    setField(PbmCurrent, -currentMa * 1000);
    setField(PbmTemperature, pack.tempDeciC * 10);
    setField(PbmChargeCounter, pack.remainingMah * 1000);
    setField(PbmFull, pack.fullMah * 1000);
    setField(PbmDesign, pack.designMah * 1000);
    setField(PbmUsbOnline, online ? 1 : 0);

    if (pack.cycles >= 0) {
        setField(PbmCycles, pack.cycles);
    } else {
        b.valid &= ~pagani_bm_bit(PbmCycles);
    }
    if (pack.timeToEmpty != kTimeUnknown && pack.timeToEmpty > 0) {
        setField(PbmTimeToEmpty, int32_t(pack.timeToEmpty) * 60);
    } else {
        b.valid &= ~pagani_bm_bit(PbmTimeToEmpty);
    }
    if (pack.timeToFull != kTimeUnknown && pack.timeToFull > 0) {
        setField(PbmTimeToFull, int32_t(pack.timeToFull) * 60);
    } else {
        b.valid &= ~pagani_bm_bit(PbmTimeToFull);
    }
    return true;
}

}  // namespace pianopower::bq27z561
