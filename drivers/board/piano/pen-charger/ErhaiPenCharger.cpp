// SPDX-License-Identifier: BSD-2-Clause-Patent
// Safe read-only/probe-only board driver for the Southchip SC96231 wireless stylus
// transmitter on Xiaomi Pad 8 Pro (piano).
// Hardware reference: linux-sm8750 sm8750-xiaomi-piano.dts (&i2c13 pen-transmitter@38,
// GPIO 20/21, enable GPIO 14, lp-enable GPIO 99, irq GPIO 78, hall GPIOs 200/196/201/197/55/59,
// keyboard GPIOs 80/11) and drivers/power/supply/sc96231_charger.c.
//
// Bring-up safety invariants:
//   - Never enables pen_boost (ADSP MCA 0x200f/0x2010) or writes TX_ENABLE / SC_COMMAND.
//   - Never writes to any SC96231 I2C register.
//   - Never reconfigures CTL or drives output on enable, lp-enable, irq, hall, or keyboard GPIOs
//     (GPIO 80 is shared with the lid Hall sensor).
//   - Burst-muxes I2C13 (GPIO 20/21) only for the read-only probe and immediately restores pinmux.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <Sm8750TlmmPins.h>
#include "Sc96231Logic.h"
#include "ErhaiPenChargerBoard.h"

namespace pianopencharger {
namespace {

using sm8750tlmm::Gpio;
using sm8750tlmm::I2cBus;

struct Props {
    OSDictionary *dict = OSDictionary::withCapacity(32);
    ~Props() { OSSafeReleaseNULL(dict); }
    void num(const char *key, uint64_t value, unsigned bits = 32)
    {
        OSNumber *n = OSNumber::withNumber(value, bits);
        if (dict && n) dict->setObject(key, n);
        OSSafeReleaseNULL(n);
    }
    void text(const char *key, const char *value)
    {
        OSString *s = OSString::withCString(value);
        if (dict && s) dict->setObject(key, s);
        OSSafeReleaseNULL(s);
    }
    void flag(const char *key, bool value)
    {
        if (dict) dict->setObject(key, value ? kOSBooleanTrue : kOSBooleanFalse);
    }
    void publish(IOService *service, const char *key)
    {
        if (dict) service->setProperty(key, dict);
    }
};

// Strictly read-only GPIO sample: maps the TLMM page, reads IN bit (regs[1] & 1), unmaps immediately.
bool sampleGpioLevel(unsigned pin, bool *highOut)
{
    Gpio g;
    if (!g.open(kTlmm, pin)) return false;
    *highOut = g.high();
    g.close();
    return true;
}

// 16-bit big-endian register read on SC96231 (sc96231_charger.c sc96231_regmap).
int readSc96231Reg(I2cBus &bus, uint16_t reg, uint8_t *buf, unsigned len)
{
    if (!isReadOnlyRegister(reg)) return -22;
    const uint8_t addr[2] = {uint8_t(reg >> 8), uint8_t(reg)};
    return bus.writeRead(kBoardI2cAddress, addr, sizeof addr, buf, len);
}

}  // namespace
}  // namespace pianopencharger

using namespace pianopencharger;

class ErhaiPenCharger : public IOService {
    OSDeclareDefaultStructors(ErhaiPenCharger)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};
OSDefineMetaClassAndStructors(ErhaiPenCharger, IOService)

bool ErhaiPenCharger::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;

    HallState hs{};
    bool gpioOk = true;
    for (unsigned i = 0; i < kHallCount; ++i) {
        bool high = true;
        if (sampleGpioLevel(kHallGpios[i], &high)) hs.hall[i] = !high;  // active low
        else gpioOk = false;
    }
    for (unsigned i = 0; i < kKeyboardCount; ++i) {
        bool high = true;
        if (sampleGpioLevel(kKeyboardGpios[i], &high)) hs.keyboard[i] = !high;  // active low
        else gpioOk = false;
    }
    if (!sampleGpioLevel(kEnableGpio, &hs.enableHigh)) gpioOk = false;
    if (!sampleGpioLevel(kLpEnableGpio, &hs.lpEnableHigh)) gpioOk = false;
    if (!sampleGpioLevel(kIrqGpio, &hs.irqHigh)) gpioOk = false;

    const DockEvaluation dock = evaluateHallDock(hs.hall, hs.keyboard);

    ProbeSnapshot snap{};
    bool busMapped = false;
    unsigned idleLines = 0;
    {
        I2cBus bus;
        busMapped = bus.map(kTlmm, kI2cPins);
        if (busMapped) {
            bus.take(sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs));
            idleLines = bus.idle;
            snap = probeReadOnly([&](uint16_t reg, uint8_t *buf, unsigned len) {
                return readSc96231Reg(bus, reg, buf, len);
            });
            bus.close();
        } else {
            snap.lastError = -12;
        }
    }

    Props probe;
    probe.text("Chip", "SC96231");
    probe.text("Mode", "read-only-probe");
    probe.num("I2CAddress", kBoardI2cAddress);
    probe.num("I2CSdaGpio", kI2cPins[0]);
    probe.num("I2CSclGpio", kI2cPins[1]);
    probe.flag("BusMapped", busMapped);
    probe.num("IdleLines", idleLines);
    probe.flag("I2CAck", snap.i2cAck);
    probe.flag("ChipPowered", snap.chipPowered);
    probe.num("I2CLastError", uint64_t(int64_t(snap.lastError)), 64);
    if (snap.fwValid) probe.num("FirmwareVersion", snap.fwVersion);
    if (snap.i2cAck) probe.num("IrqStatus", snap.irqStatus);
    if (snap.socValid) {
        probe.num("PenSOC", uint64_t(snap.penSoc));
        probe.flag("PenFull", snap.penFull);
    }
    if (snap.macValid) probe.text("BleMacAddress", snap.bleMac);
    probe.flag("GpiosMapped", gpioOk);
    probe.num("EnableGpio", kEnableGpio);
    probe.flag("EnableHigh", hs.enableHigh);
    probe.num("LpEnableGpio", kLpEnableGpio);
    probe.flag("LpEnableHigh", hs.lpEnableHigh);
    probe.num("IrqGpio", kIrqGpio);
    probe.flag("IrqHigh", hs.irqHigh);
    probe.num("HallMask", dock.hallMask);
    probe.num("KeyboardMask", dock.keyboardMask);
    probe.flag("Docked", dock.docked);
    probe.flag("Misplaced", dock.misplaced);
    probe.publish(this, "PenChargerProbe");

    Props status;
    status.text("Phase", snap.chipPowered ? "ProbeOnlyPowered" : "ProbeOnlyUnpowered");
    status.flag("Ready", busMapped && gpioOk);
    status.flag("Attached", dock.docked);
    status.flag("Charging", false);
    status.flag("Full", snap.penFull);
    status.flag("Mislocated", dock.misplaced);
    if (snap.fwValid) status.num("FirmwareVersion", snap.fwVersion);
    if (snap.socValid) status.num("PenSOC", uint64_t(snap.penSoc));
    if (snap.macValid) status.text("BleMacAddress", snap.bleMac);
    status.publish(this, "PenChargerStatus");

    IOLog("ErhaiPenCharger: SC96231 probe-only ready (addr 0x%02x, ack %u, fw 0x%x, en %u, lp %u, irq %u, hall 0x%x, kbd 0x%x, docked %u)\n",
          unsigned(kBoardI2cAddress), unsigned(snap.i2cAck), snap.fwVersion,
          unsigned(hs.enableHigh), unsigned(hs.lpEnableHigh), unsigned(hs.irqHigh),
          dock.hallMask, dock.keyboardMask, unsigned(dock.docked));
    registerService();
    return true;
}

void ErhaiPenCharger::stop(IOService *provider)
{
    IOService::stop(provider);
}
