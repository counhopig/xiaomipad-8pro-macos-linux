// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for piano SC8541 read-only probe and board safety invariants.
#include <assert.h>
#include <map>
#include <stdio.h>
#include <string>
#include "PianoPumpBoard.h"
#include "Sc8541Probe.h"

namespace {

using namespace pianopump;
using namespace pianopump::sc8541;

struct FakeSc8541 {
    uint8_t regs[0x40] = {};
    int nackReg = -1;
    unsigned reads = 0;

    FakeSc8541()
    {
        regs[kRegDeviceId] = kDeviceId;
        regs[kRegCtrl2] = 0x00;
        regs[kRegUsbOvp] = kUsbOvpStock;
        regs[kRegAdcCtrl1] = kAdcEnable;
    }

    int readByte(uint8_t reg, uint8_t *val)
    {
        ++reads;
        if (reg == nackReg || reg >= sizeof(regs)) return -6;
        *val = regs[reg];
        return 0;
    }
};

struct Properties {
    std::map<std::string, unsigned> values;
    void num(const char *key, unsigned value) { values.emplace(key, value); }
    void flag(const char *key, bool value) { num(key, value); }
};

void testPianoBoardSafetyFlags()
{
    // Piano has single SC8541 at 0x6a on GPIO 52/53, no IRQ GPIO (irq_gpio=0 must NOT claim GPIO 0
    // secondary backlight SDA), and DIO4485 at 0x42 (must NOT run WCD939x-USBSS writes).
    assert(kPumpAddress == 0x6au);
    assert(kPumpPins[0][0] == 52u && kPumpPins[0][1] == 53u);
    assert(kPumpIsSc8541);
    assert(!kHasDualPump);
    assert(!kHasIrq);
    assert(!kHasWcd939xUsbss);
}

void testSc8541ReadOnlyProbe()
{
    FakeSc8541 chip;
    const auto r = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(r.i2cOk && r.present && r.deviceId == 0x41u);
    assert(!r.switching && !r.bypass);
    assert(r.usbOvpStock && r.adcEnabled);
    assert(chip.reads == 4u);
    Properties stopped;
    r.describe(stopped);
    assert(stopped.values.at("ctrl2") == 0 && !stopped.values.at("switching"));

    // Active switching + bypass detection
    chip.regs[kRegCtrl2] = kCtrl2ChgEn | kCtrl2EnBypass;
    chip.regs[kRegUsbOvp] = 0x20u;
    const auto r2 = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(r2.present && r2.switching && r2.bypass && !r2.usbOvpStock);
    Properties enabled;
    r2.describe(enabled);
    assert(enabled.values.at("switching") && enabled.values.at("bypass"));
    assert(enabled.values.at("usbovp") == 0x20 && enabled.values.at("adc-enabled"));

    // A failed read after identification must not turn untouched fields into a measured zero.
    for (int reg : {kRegCtrl2, kRegUsbOvp, kRegAdcCtrl1}) {
        chip.nackReg = reg;
        chip.reads = 0;
        const auto partial = probeReadOnly([&](uint8_t index, uint8_t *val) { return chip.readByte(index, val); });
        assert(partial.lastError == -6 && chip.reads == (reg == kRegCtrl2 ? 2u : reg == kRegUsbOvp ? 3u : 4u));
        Properties p;
        partial.describe(p);
        assert(p.values.at("i2c-ack") && p.values.at("present") && p.values.at("device-id") == kDeviceId);
        assert(p.values.size() == 3);
    }
    chip.nackReg = -1;

    // Wrong device ID (e.g. SC8547A 0x67) rejected cleanly
    chip.regs[kRegDeviceId] = 0x67u;
    const auto wrong = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(wrong.i2cOk && !wrong.present && wrong.deviceId == 0x67u);
    Properties other;
    wrong.describe(other);
    assert(other.values.at("device-id") == 0x67 && !other.values.count("ctrl2"));

    // A failed TLMM map leaves the initial result and no I2C transaction.
    Properties skipped;
    ProbeResult{}.describe(skipped);
    assert(skipped.values.size() == 2 && !skipped.values.at("i2c-ack") && !skipped.values.at("present"));

    // NACK handled cleanly
    chip.nackReg = kRegDeviceId;
    const auto absent = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(!absent.i2cOk && !absent.present && absent.lastError == -6);
    Properties missing;
    absent.describe(missing);
    assert(!missing.values.at("i2c-ack") && !missing.values.count("device-id"));
}

}  // namespace

int main()
{
    testPianoBoardSafetyFlags();
    testSc8541ReadOnlyProbe();
    printf("SC8541 pump probe host tests passed\n");
    return 0;
}
