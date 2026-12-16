// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for piano dual-BQ27Z561 gauge aggregation and board header parameterization.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ErhaiPowerBoard.h"
#include "Bq27z561Gauge.h"
#include "PowerSourceMap.h"

namespace {

using namespace erhaipower;
using namespace erhaipower::bq27z561;

struct FakeGauge {
    uint16_t regs[64] = {};
    bool glitchOnce = false;
    bool fail = false;
    unsigned reads = 0;

    FakeGauge(uint16_t mv, int16_t ma, uint16_t soc, uint16_t rem, uint16_t full,
              uint16_t design, uint16_t tempDeciK, uint16_t status, uint16_t cycles,
              uint16_t tte = kTimeUnknown, uint16_t ttf = kTimeUnknown)
    {
        regs[kVoltage] = mv;
        regs[kCurrent] = uint16_t(ma);
        regs[kAverageCurrent] = uint16_t(ma);
        regs[kSoc] = soc;
        regs[kRemaining] = rem;
        regs[kFull] = full;
        regs[kDesign] = design;
        regs[kTemperature] = tempDeciK;
        regs[kStatus] = status;
        regs[kCycles] = cycles;
        regs[kTimeToEmpty] = tte;
        regs[kTimeToFull] = ttf;
    }

    int readWord(uint8_t cmd, uint16_t *out)
    {
        ++reads;
        if (fail || cmd >= 64) return -6;
        if (glitchOnce && cmd == kVoltage) {
            glitchOnce = false;
            *out = 0xffffu;
            return 0;
        }
        *out = regs[cmd];
        return 0;
    }
};

void testPianoBoardHeader()
{
    assert(strcmp(ERHAI_POWER_MANUFACTURER, "Xiaomi") == 0);
    assert(strcmp(ERHAI_POWER_DEVICE_NAME, "xiaomi-bq27z561") == 0);
    assert(strcmp(kPackSerial, "PIANO-BATTERY-INTERNAL") == 0);
    assert(ERHAI_POWER_CAPACITY_MAH == 9200u);
    assert(kMinFullMah == 2000);
    assert(ERHAI_POWER_USE_BQ27Z561 == 1);
    assert(ERHAI_POWER_ALLOW_OPLUS_BATTMGR == 0);
    assert(ERHAI_POWER_GAUGE_ADDR == 0x55u);
    assert(ERHAI_POWER_GAUGE_A_SDA == 52u && ERHAI_POWER_GAUGE_A_SCL == 53u);
    assert(ERHAI_POWER_GAUGE_B_SDA == 12u && ERHAI_POWER_GAUGE_B_SCL == 13u);
}

void testDualPackCombineAndMap()
{
    // Two parallel 4600 mAh packs charging at +1500 mA and +1400 mA
    FakeGauge a(4100, 1500, 72, 3300, 4550, 4600, 3032, 0x0080, 14, kTimeUnknown, 50);
    FakeGauge b(4120, 1400, 70, 3200, 4550, 4600, 3062, 0x0080, 16, kTimeUnknown, 55);
    a.glitchOnce = true;  // verify single-word implausible reread succeeds

    GaugeReading packs[2];
    packs[0] = readGauge([&](uint8_t cmd, uint16_t *out) { return a.readWord(cmd, out); });
    packs[1] = readGauge([&](uint8_t cmd, uint16_t *out) { return b.readWord(cmd, out); });
    assert(packs[0].ok && packs[1].ok);

    const CombinedPack c = combinePacks(packs, 2);
    assert(c.ok && c.packs == 2u);
    assert(c.voltageMv == 4110);
    assert(c.currentMa == 2900);
    assert(c.averageMa == 2900);
    assert(c.remainingMah == 6500);
    assert(c.fullMah == 9100);
    assert(c.designMah == 9200);
    assert(c.tempDeciC == 330);  // warmer pack B: 3062 - 2732 = 330 (33.0 C)
    assert(c.cycles == 16);
    assert(c.charging && !c.discharging && !c.full);
    assert(c.timeToFull == 55u);
    assert(c.socPct == 71);  // (6500 * 100 + 4550) / 9100 = 71

    PbmState bm{};
    pagani_bm_init(&bm);
    assert(populatePbmState(bm, c, true, 9000, 3000));

    Sm8750ChargeContract ucsi{};
    sm8750_contract_init(&ucsi);
    ChargeView view{};
    view.online = true;
    view.enabled = true;
    const PowerValues pv = mapPower(bm, ucsi, view, 1000);
    assert(pv.valid);
    assert(pv.percent == 71);
    assert(pv.fullMah == 9100);
    assert(pv.designMah == 9200);
    assert(pv.rawMah == 6500);
    assert(pv.voltageMv == 4110);
    assert(pv.amperageMa == 2900);
    assert(pv.online && pv.charging && !pv.full);
    assert(pv.hasCycleCount && pv.cycleCount == 16u);
    assert(pv.toFull == 55u);
}

void testSinglePackDegradedMode()
{
    // Pack A reads (~4550 mAh), Pack B NACKs; single-pack fallback must still publish validly
    // because kMinFullMah == 2000 on piano.
    FakeGauge a(3850, -900, 50, 2275, 4550, 4600, 2982, kStatusDsg, 10, 150, kTimeUnknown);
    FakeGauge b(3850, -900, 50, 2275, 4550, 4600, 2982, kStatusDsg, 10);
    b.fail = true;

    GaugeReading packs[2];
    packs[0] = readGauge([&](uint8_t cmd, uint16_t *out) { return a.readWord(cmd, out); });
    packs[1] = readGauge([&](uint8_t cmd, uint16_t *out) { return b.readWord(cmd, out); });
    assert(packs[0].ok && !packs[1].ok);

    const CombinedPack c = combinePacks(packs, 2);
    assert(c.ok && c.packs == 1u);
    assert(c.fullMah == 4550 && c.designMah == 4600 && c.discharging && c.timeToEmpty == 150u);

    PbmState bm{};
    pagani_bm_init(&bm);
    assert(populatePbmState(bm, c, false));
    Sm8750ChargeContract ucsi{};
    sm8750_contract_init(&ucsi);
    ChargeView view{};
    const PowerValues pv = mapPower(bm, ucsi, view, 1000);
    assert(pv.valid && !pv.online && !pv.charging && pv.amperageMa == -900 && pv.toEmpty == 150u);
}

}  // namespace

int main()
{
    testPianoBoardHeader();
    testDualPackCombineAndMap();
    testSinglePackDegradedMode();
    printf("Piano BQ27Z561 power host tests passed\n");
    return 0;
}
