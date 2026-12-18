// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only hardware probe for the Southchip SC8541 2:1 charge pump on Xiaomi Pad 8 Pro (piano).
// Register map reference: linux-sm8750 drivers/power/supply/sc8541_charger.c and
// UniXNU-piano/package/PianoPower/ChargePump.h.
// Strictly read-only: never writes any SC8541 register or enables switching.
#pragma once
#include <stdint.h>

namespace pianopump::sc8541 {

constexpr uint8_t kDefaultAddress = 0x6au;
constexpr uint8_t kRegUsbOvp = 0x0eu;      // VAC OVP [7:5]; stock 0x60 (14000 mV)
constexpr uint8_t kRegCtrl2 = 0x0fu;       // bit 4 CHG_EN, bit 3 EN_BYPASS
constexpr uint8_t kRegDeviceId = 0x22u;    // expected 0x41
constexpr uint8_t kRegAdcCtrl1 = 0x23u;    // bit 7 ADC_EN

constexpr uint8_t kDeviceId = 0x41u;
constexpr uint8_t kCtrl2ChgEn = 0x10u;
constexpr uint8_t kCtrl2EnBypass = 0x08u;
constexpr uint8_t kUsbOvpMask = 0xe0u;
constexpr uint8_t kUsbOvpStock = 0x60u;
constexpr uint8_t kAdcEnable = 0x80u;

struct ProbeResult {
    bool i2cOk = false;
    bool present = false;
    int lastError = 0;
    uint8_t deviceId = 0;
    uint8_t ctrl2 = 0;
    bool switching = false;
    bool bypass = false;
    uint8_t usbOvp = 0;
    bool usbOvpStock = false;
    uint8_t adcCtrl1 = 0;
    bool adcEnabled = false;

    // Identification can succeed before the first control register fails.
    // Publish the register snapshot only when all four reads succeeded.
    template <class Properties>
    void describe(Properties &primary) const
    {
        primary.flag("i2c-ack", i2cOk);
        primary.flag("present", present);
        if (i2cOk) primary.num("device-id", deviceId);
        if (!present || lastError) return;
        primary.num("ctrl2", ctrl2);
        primary.flag("switching", switching);
        primary.flag("bypass", bypass);
        primary.num("usbovp", usbOvp);
        primary.flag("usbovp-stock", usbOvpStock);
        primary.num("adc-ctrl1", adcCtrl1);
        primary.flag("adc-enabled", adcEnabled);
    }
};

template <typename ReadByteFn>
inline ProbeResult probeReadOnly(ReadByteFn &&readByte)
{
    ProbeResult r;
    int rc = readByte(kRegDeviceId, &r.deviceId);
    if (rc != 0) {
        r.lastError = rc;
        return r;
    }
    r.i2cOk = true;
    r.present = (r.deviceId == kDeviceId);
    if (!r.present) return r;

    rc = readByte(kRegCtrl2, &r.ctrl2);
    if (rc != 0) {
        r.lastError = rc;
        return r;
    }
    r.switching = (r.ctrl2 & kCtrl2ChgEn) != 0;
    r.bypass = (r.ctrl2 & kCtrl2EnBypass) != 0;

    rc = readByte(kRegUsbOvp, &r.usbOvp);
    if (rc != 0) {
        r.lastError = rc;
        return r;
    }
    r.usbOvpStock = (r.usbOvp & kUsbOvpMask) == kUsbOvpStock;

    rc = readByte(kRegAdcCtrl1, &r.adcCtrl1);
    if (rc != 0) {
        r.lastError = rc;
        return r;
    }
    r.adcEnabled = (r.adcCtrl1 & kAdcEnable) != 0;
    return r;
}

}  // namespace pianopump::sc8541
