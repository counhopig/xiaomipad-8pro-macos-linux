// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for piano dual-BQ27Z561 gauge aggregation and board header parameterization.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "PianoPowerBoard.h"
#include "Bq27z561Gauge.h"
#include "PowerSourceMap.h"
#include "McaInput.h"
#include <initializer_list>

namespace {

using namespace pianopower;
using namespace pianopower::bq27z561;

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

// Wire bytes and one read per field match PianoMca.c at the revision in
// pins/piano-peripherals.lock.toml. No ACK or write request.
struct InputFixture {
    McaInput reader{};
    Sm8750ChargeContract c{};
    uint8_t packet[280]{};
    uint64_t now = 50;
    uint32_t dropped = 0;
    unsigned sends = 0;
    int rc = 0;

    InputFixture() {
        c.linked = c.status_valid = c.connected = c.sink = c.pd = 1;
        c.updated_ms = now;
        c.generation = c.seq = 1; // Sink with no GET_PDOS support.
    }
    void step() {
        reader.poll(c, now, dropped, [&](const uint8_t *p, unsigned n) {
            assert(n == 276 && pbat_le32(p) == 0x800a);
            assert(pbat_le32(p+4) == 1 && pbat_le32(p+8) == 1);
            for (unsigned i = 20; i < n; ++i) assert(!p[i]);
            memcpy(packet, p, 16);
            pbat_put32(packet+20, pbat_le32(p+16));
            pbat_put32(packet+16, 0);
            ++sends;
            return rc;
        });
    }
    void answer(uint32_t value, unsigned size = 280) {
        pbat_put32(packet+24, value);
        reader.receive(packet, size, now);
        step();
    }
    void voltage(uint32_t uv = 8950000) {
        step();
        assert(sends == 1 && pbat_le32(packet+12) == 0x20002);
        answer(uv);
        assert(sends == 2 && pbat_le32(packet+12) == 0x20004);
    }
    PowerValues result(bool stable = true) {
        bq27z561::GaugeReading pack{};
        pack.ok = true;
        pack.voltageMv = 4000;
        pack.averageMa = pack.currentMa = 750;
        pack.socPct = 50;
        pack.remainingMah = 4500;
        pack.designMah = pack.fullMah = 9000;
        PbmState b{};
        ChargeView view;
        assert(populatePbmState(b, combinePacks(&pack, 1), true, view));
        reader.take(b, view.input, c, now, dropped, stable);
        return mapPower(b, c, view, now);
    }
};

void testInput() {
    InputFixture pd;
    pd.voltage();
    assert(pbat_le32(pd.packet+20) == 2);
    pd.answer(2400000);
    auto p = pd.result();
    assert(p.valid && p.online && !p.contractKnown && !p.watts);
    assert(p.systemPowerInMw == 21480 && p.batteryPowerMw == 3000 && p.systemLoadMw == 18480);
    assert(!pd.result().systemPowerInMw); // A new gauge sample cannot inherit the pair.
    pd.step();
    assert(pd.sends == 3); // Gauge tick consumed the pair during the limit read.
    InputFixture plain;
    plain.c.pd = 0;
    plain.voltage(5000000);
    plain.answer(600000);
    assert(plain.result().systemPowerInMw == 3000);

    InputFixture rated;
    rated.c.valid = 1;
    rated.c.mv = 9000;
    rated.c.ma = 3000;
    p = rated.result();
    assert(p.contractKnown && p.watts == 27 && !p.systemVoltageInMv && !p.systemPowerInMw);
    for (unsigned i = 0; i < 6; ++i) {
        InputFixture bad;
        bad.step();
        pbat_put32(bad.packet+4*i, 0xffffffff);
        bad.answer(5000000);
        assert(bad.sends == 1 && !bad.result().systemPowerInMw);
    }
    for (unsigned size = 0; size <= 281; ++size) {
        if (size == 280) continue;
        InputFixture bad;
        bad.step();
        bad.answer(5000000, size);
        assert(bad.sends == 1);
    }
    for (uint32_t raw : {0u, 3999999u, 0x80000000u, 0xffffffffu}) {
        InputFixture low;
        low.step();
        low.answer(raw);
        assert(low.sends == 1 && !low.result().systemPowerInMw);
    }
    for (uint32_t raw : {0u, 0x80000000u, 0xffffffffu}) {
        InputFixture reverse;
        reverse.voltage();
        reverse.answer(raw);
        assert(!reverse.result().systemPowerInMw);
    }
    for (unsigned fault = 0; fault < 11; ++fault) {
        InputFixture f;
        f.voltage();
        switch (fault) {
            case 0: f.c.sink = 0; break;
            case 1: f.c.connected = 0; break;
            case 2: f.c.notify_pending = 1; break;
            case 3: f.c.generation++; break;
            case 4: f.now += 1000; break;
            case 5: ++f.dropped; break;
            case 6: f.reader.cancel(f.c); break;
            case 7: pbat_put32(f.packet+16, 1); break;
            case 8: pbat_put32(f.packet+20, 1); break;
            case 9: f.c.status_valid = 0; break;
            case 10: f.c.linked = 0; break;
        }
        f.answer(600000);
        assert(f.sends == 2 && !f.result().systemPowerInMw);
    }
    for (int fail : {1, 2}) {
        InputFixture f;
        if (fail == 1) f.rc = -1;
        f.step();
        f.rc = -1;
        f.answer(5000000);
        f.answer(1500000);
        assert(f.sends == unsigned(fail) && !f.result().systemPowerInMw);
    }
    InputFixture late;
    late.voltage();
    late.answer(1000000);
    late.now += SM8750_CONTRACT_FRESH_MS + 1;
    assert(!late.result().systemPowerInMw);
    InputFixture queued;
    queued.voltage();
    queued.answer(1000000);
    assert(!queued.result(false).systemPowerInMw);
    InputFixture noLink;
    noLink.c.linked = 0;
    noLink.step();
    assert(!noLink.sends);
    InputFixture reset;
    reset.step();
    reset.c = {};
    reset.reader.cancel(reset.c);
    reset.c = InputFixture{}.c;
    reset.step();
    assert(pbat_le32(reset.packet+20) == 2);
    pbat_put32(reset.packet+20, 1);
    reset.answer(5000000);
    assert(reset.sends == 2 && !reset.result().systemPowerInMw);
}

void testInputLimits()
{
    InputFixture f;
    f.c.status_flags = 3u << 16;
    f.c.rdo = 0x1304b12c;
    f.voltage(5080000);
    f.answer(390000);
    assert(f.sends == 3 && pbat_le32(f.packet+12) == 0x2008);
    f.answer(100);
    assert(f.sends == 4 && pbat_le32(f.packet+12) == 0x2029);
    f.answer(0x64);
    auto p = f.result();
    assert(f.sends == 4 && p.systemPowerInMw == 1981 && p.systemCurrentInMa == 390);
    assert(p.input.limitMa == 100 && p.input.aiclRaw == 0x64);
    assert(p.input.mode == 3 && p.input.rdo == 0x1304b12c);
    assert(!p.contractKnown && !p.watts && !p.ma);
    assert(f.result().input.mode == -1); // single-use snapshot

    InputFixture partial;
    partial.voltage(5080000);
    partial.answer(390000);
    partial.answer(100);
    p = partial.result(); // tick during AICL, before the answer
    assert(p.input.limitMa == 100 && p.input.aiclRaw < 0 && p.systemPowerInMw == 1981);
    partial.answer(0x64);
    ++partial.c.seq;
    partial.step();
    partial.answer(5200000);
    partial.answer(600000);
    p = partial.result();
    assert(p.input.limitMa < 0 && p.input.aiclRaw < 0 && p.systemPowerInMw == 3120);

    for (unsigned fault = 0; fault < 9; ++fault) {
        InputFixture x;
        x.c.pd = 0;
        x.c.rdo = 0x1304b12c; // never report an RDO in non-PD mode
        x.voltage(5080000);
        if (fault == 0) x.rc = -1; // ICL send failed
        x.answer(390000);
        x.rc = 0;
        switch (fault) {
            case 0: x.step(); break;
            case 1: x.now += 1000; x.step(); break;
            case 2: pbat_put32(x.packet+16, 1); x.answer(100); break;
            case 3: x.answer(0xffffffff); break;
            case 4: x.rc = -1; x.answer(0); break;
            default: x.answer(0); break;
        }
        assert(x.sends == 4 && pbat_le32(x.packet+12) == 0x2029);
        switch (fault) {
            case 5: x.now += 1000; x.step(); break;
            case 6: pbat_put32(x.packet+16, 1); break;
            case 7: pbat_put32(x.packet+20, 3); break;
        }
        x.answer(fault == 8 ? 0 : 0x80000000u);
        p = x.result();
        assert(p.systemPowerInMw == 1981 && !p.input.mode && !p.input.rdo && !p.watts);
        assert(p.input.limitMa == (fault < 4 ? -1 : 0));
        assert(p.input.aiclRaw == (fault < 4 ? 0x80000000LL : fault == 8 ? 0 : -1));
        x.answer(100);
        assert(!x.result().systemPowerInMw && x.sends == 4);
    }
    for (unsigned edge = 0; edge < 6; ++edge) {
        InputFixture x;
        x.voltage();
        x.answer(390000);
        x.answer(100);
        switch (edge) {
            case 0: ++x.dropped; break;
            case 1: ++x.c.generation; break;
            case 2: x.c.sink = 0; break;
            case 3: x.c.notify_pending = 1; break;
            case 4: ++x.c.seq; break;
        }
        p = x.result(edge != 5);
        assert(!p.systemPowerInMw && p.input.limitMa < 0 && p.input.mode < 0);
        x.answer(0x64); // late AICL
        if (edge == 4)
            assert(x.sends == 5 && pbat_le32(x.packet+12) == 0x20002);
        else assert(x.sends == 4);
    }
}

void testInputQueue()
{
    struct Frame { unsigned size; uint8_t bytes[280]; } queue[3]{};
    auto &ack = queue[2];
    ack.size = 16;
    pbat_put32(ack.bytes, SM8750_CONTRACT_OWNER);
    pbat_put32(ack.bytes+4, 1);
    pbat_put32(ack.bytes+8, SM8750_CONTRACT_WRITE);
    InputFixture x;
    x.voltage();
    x.answer(390000);
    queue[0].size = 280;
    memcpy(queue[0].bytes, x.packet, 280);
    assert(McaInput::onlyReplies(queue, 2, 2)); // ACK, ICL across ring wrap
    auto &tail = queue[1];
    tail = ack;
    pbat_put32(tail.bytes, 0x800c); // PAN event
    assert(!McaInput::onlyReplies(queue, 2, 3));
    tail = ack;
    pbat_put32(tail.bytes+8, SM8750_CONTRACT_NOTIFY);
    assert(!McaInput::onlyReplies(queue, 2, 3));
    tail = ack;
    pbat_put32(tail.bytes+12, 1); // failed ACK
    assert(!McaInput::onlyReplies(queue, 2, 3));
    tail = queue[0];
    pbat_put32(tail.bytes+12, 0x2029);
    assert(McaInput::onlyReplies(queue, 2, 3));
    pbat_put32(tail.bytes+8, 2); // not a scalar read
    assert(!McaInput::onlyReplies(queue, 2, 3));
    tail = queue[0];
    pbat_put32(tail.bytes+12, 0x2012); // outside the allowlist
    assert(!McaInput::onlyReplies(queue, 2, 3));
}

void testPianoBoardHeader()
{
    assert(strcmp(PIANO_POWER_MANUFACTURER, "Xiaomi") == 0);
    assert(strcmp(PIANO_POWER_DEVICE_NAME, "xiaomi-bq27z561") == 0);
    assert(strcmp(kPackSerial, "PIANO-BATTERY-INTERNAL") == 0);
    assert(PIANO_POWER_CAPACITY_MAH == 9200u);
    assert(kMinFullMah == 2000);
    assert(PIANO_POWER_USE_BQ27Z561 == 1);
    assert(PIANO_POWER_ALLOW_OPLUS_BATTMGR == 0);
    assert(PIANO_POWER_GAUGE_ADDR == 0x55u);
    assert(PIANO_POWER_GAUGE_A_SDA == 52u && PIANO_POWER_GAUGE_A_SCL == 53u);
    assert(PIANO_POWER_GAUGE_B_SDA == 12u && PIANO_POWER_GAUGE_B_SCL == 13u);
}

void testDirectGaugeRefresh()
{
    Sm8750ChargeContract c{};
    const uint64_t now = 1000;
    c.linked = c.stage_connected = c.stage_sink = 1;
    sm8750_contract_publish(&c, now);
    assert(!c.pd && !c.valid);
    assert(shouldRefreshDirectGauge(false, false, c, now));
    // Even a failed pack read consumes this connector transition.
    PbmState bm{};
    ChargeView view{};
    const bool online = directGaugeExternalOnline(c, now);
    assert(online && !populatePbmState(bm, {}, online, view));
    assert(!shouldRefreshDirectGauge(false, online, c, now));

    // A notification can simply announce command completion.
    c.notify_pending = 1;
    assert(!shouldRefreshDirectGauge(false, true, c, now));
    assert(shouldRefreshDirectGauge(true, true, c, now));
    c.notify_pending = 0;
    c.stage = Sm8750ContractStatus;
    c.connector_event = 1;
    assert(!shouldRefreshDirectGauge(false, true, c, now));
    c.connector_event = 0;
    assert(!shouldRefreshDirectGauge(false, false, c, now));

    c.stage_connected = 0;
    sm8750_contract_publish(&c, now);
    assert(shouldRefreshDirectGauge(false, true, c, now));
    assert(!shouldRefreshDirectGauge(false, false, c, now));
    c.stage_connected = 1;
    c.stage_sink = 0;
    sm8750_contract_publish(&c, now);
    assert(shouldRefreshDirectGauge(false, true, c, now));

    c.stage_sink = 1;
    sm8750_contract_publish(&c, now);
    auto expectOfflineOnce = [&](uint64_t at) {
        assert(shouldRefreshDirectGauge(false, true, c, at));
        const bool polledOnline = directGaugeExternalOnline(c, at);
        assert(!polledOnline);
        assert(!shouldRefreshDirectGauge(false, polledOnline, c, at));
    };
    assert(!shouldRefreshDirectGauge(false, true, c, now + SM8750_CONTRACT_FRESH_MS));
    expectOfflineOnce(now + SM8750_CONTRACT_FRESH_MS + 1);
    c.connector_event = 1;
    expectOfflineOnce(now);
    c.connector_event = 0;
    c.quarantined = 1;
    expectOfflineOnce(now);
    c.quarantined = 0;
    sm8750_contract_fail(&c, SM8750_CONTRACT_RETURN, 0);
    expectOfflineOnce(now);
}

void testDualPackCombineAndMap()
{
    // Two parallel 4600 mAh packs charging at +1500 mA and +1400 mA
    FakeGauge a(4100, 1500, 72, 3300, 4550, 4600, 3032, 0x0080, 14, kTimeUnknown, 50);
    FakeGauge b(4120, 1400, 70, 3200, 4550, 4600, 3062, 0x0080, 16, kTimeUnknown, 55);
    a.glitchOnce = true;  // verify single-word implausible reread succeeds

    bq27z561::GaugeReading packs[2];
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
    ChargeView view{};
    assert(populatePbmState(bm, c, true, view));

    Sm8750ChargeContract ucsi{};
    sm8750_contract_init(&ucsi);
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

void testInstantPower()
{
    // Current can change sign or reach zero before AverageCurrent catches up.
    auto read = [](int mv, int ma, int avg) {
        FakeGauge g(mv, ma, 2, 90, 4500, 4600, 2982, 0, 4, 8);
        g.regs[kAverageCurrent] = uint16_t(avg);
        return readGauge([&](uint8_t cmd, uint16_t *out) { return g.readWord(cmd, out); });
    };
    auto sample = [](bq27z561::GaugeReading a, bq27z561::GaugeReading b) {
        bq27z561::GaugeReading packs[] = {a, b};
        PbmState bm{};
        ChargeView view{};
        assert(populatePbmState(bm, combinePacks(packs, 2), true, view));
        bm.value[PbmUsbVoltage] = 5000000;
        bm.value[PbmUsbCurrent] = 1600000;
        bm.valid |= pagani_bm_bit(PbmUsbVoltage) | pagani_bm_bit(PbmUsbCurrent);
        return mapPower(bm, {}, view, 0);
    };
    auto p = sample(read(4000, -125, 375), read(4000, -125, 375));
    assert(p.valid && p.amperageMa == 750 && !p.charging);
    assert(p.instantMa == -250);
    assert(p.batteryPowerMw == -1000 && p.systemLoadMw == 9000);
    p = sample(read(4000, 0, 375), read(4000, 0, 375));
    assert(p.instantMa == 0 && p.batteryPowerMw == 0 && p.systemLoadMw == 8000);

    // Power must use each pack's own voltage. A mean voltage would give 0.
    p = sample(read(4050, 500, 0), read(3950, -500, 0));
    assert(p.batteryPowerMw == 50 && p.systemLoadMw == 7950);
    // Sum both products before rounding the half mW, including negative ties.
    for (int sign : {-1, 1}) {
        p = sample(read(4001, sign * 250, 0), read(4001, sign * 250, 0));
        assert(p.batteryPowerMw == sign * 2001 && p.amperageMa == sign * 500);
    }

    // Reserve and time estimates keep using the existing current at 2%.
    p = sample(read(4000, 375, -125), read(4000, 375, -125));
    assert(p.percent == 2 && p.amperageMa == -250 && !p.charging);
    assert(p.batteryPowerMw == 3000 && p.systemLoadMw == 5000);
    Reserve r{};
    auto v = reserve(r, p, 0);
    assert(v.external && !v.critical && v.remaining == 65535);
    v = reserve(r, p, kDrainSettleMs);
    assert(!v.external && v.warn && v.critical && v.remaining == 8);
}

void testSinglePackDegradedMode()
{
    // Pack A reads (~4550 mAh), Pack B NACKs; single-pack fallback must still publish validly
    // because kMinFullMah == 2000 on piano.
    FakeGauge a(3850, -900, 50, 2275, 4550, 4600, 2982, kStatusDsg, 10, 150, kTimeUnknown);
    FakeGauge b(3850, -900, 50, 2275, 4550, 4600, 2982, kStatusDsg, 10);
    b.fail = true;

    bq27z561::GaugeReading packs[2];
    packs[0] = readGauge([&](uint8_t cmd, uint16_t *out) { return a.readWord(cmd, out); });
    packs[1] = readGauge([&](uint8_t cmd, uint16_t *out) { return b.readWord(cmd, out); });
    assert(packs[0].ok && !packs[1].ok);

    const CombinedPack c = combinePacks(packs, 2);
    assert(c.ok && c.packs == 1u);
    assert(c.fullMah == 4550 && c.designMah == 4600 && c.discharging && c.timeToEmpty == 150u);

    PbmState bm{};
    pagani_bm_init(&bm);
    ChargeView view{};
    assert(populatePbmState(bm, c, false, view));
    Sm8750ChargeContract ucsi{};
    sm8750_contract_init(&ucsi);
    const PowerValues pv = mapPower(bm, ucsi, view, 1000);
    assert(pv.valid && !pv.online && !pv.charging && pv.amperageMa == -900 && pv.toEmpty == 150u);
    assert(pv.instantMa == -900 && pv.batteryPowerMw == -3465);
    assert(!populatePbmState(bm, {}, false, view));
    assert(!view.hasInstant && !bm.valid);
}

}  // namespace

int main()
{
    testPianoBoardHeader();
    testInputQueue();
    testInputLimits();
    testInput();
    testDirectGaugeRefresh();
    testDualPackCombineAndMap();
    testInstantPower();
    testSinglePackDegradedMode();
    printf("Piano BQ27Z561 power host tests passed\n");
    return 0;
}
