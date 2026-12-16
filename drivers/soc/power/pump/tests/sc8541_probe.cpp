// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for piano SC8541 read-only probe and board safety invariants.
#include <assert.h>
#include <stdio.h>
#include "ErhaiPumpBoard.h"
#include "Sc8541Probe.h"

namespace {

using namespace erhaipump;
using namespace erhaipump::sc8541;

struct FakeSc8541 {
    uint8_t regs[0x40] = {};
    bool nack = false;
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
        if (nack || reg >= sizeof(regs)) return -6;
        *val = regs[reg];
        return 0;
    }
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

    // Active switching + bypass detection
    chip.regs[kRegCtrl2] = kCtrl2ChgEn | kCtrl2EnBypass;
    chip.regs[kRegUsbOvp] = 0x20u;
    const auto r2 = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(r2.present && r2.switching && r2.bypass && !r2.usbOvpStock);

    // Wrong device ID (e.g. SC8547A 0x67) rejected cleanly
    chip.regs[kRegDeviceId] = 0x67u;
    const auto wrong = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(wrong.i2cOk && !wrong.present && wrong.deviceId == 0x67u);

    // NACK handled cleanly
    chip.nack = true;
    const auto absent = probeReadOnly([&](uint8_t reg, uint8_t *val) { return chip.readByte(reg, val); });
    assert(!absent.i2cOk && !absent.present && absent.lastError == -6);
}

}  // namespace

int main()
{
    testPianoBoardSafetyFlags();
    testSc8541ReadOnlyProbe();
    printf("SC8541 pump probe host tests passed\n");
    return 0;
}
