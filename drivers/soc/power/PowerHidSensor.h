// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750HidSensor.h>
#include "protocol/BatteryBattmgr.h"

SM8750_HID_SENSOR_SERVICE(PowerHidService)

namespace sm8750power {
// Current and voltage are the battery's; the power rails that a Mac reports on this page have no reading here.
inline constexpr sm8750_hid::Sensor kBatteryHidSensors[] = {
    {"gas gauge battery", "PackTemperatureCentiC", sm8750_hid::kTemperature, 100},
    {"Battery Current", "NetChargeCurrentUA", sm8750_hid::kCurrent, 1000000},
    {"Battery Voltage", "PackVoltageUV", sm8750_hid::kVoltage, 1000000},
};

// The dual gauges feed the same validated sample as AppleSmartBattery. A failed poll
// or charger restart withdraws all three readings until the next good sample.
inline void updateBatteryHid(IOService *owner, const PbmState *sample) {
    if (!sample) {
        for (const auto &sensor : kBatteryHidSensors) owner->removeProperty(sensor.key);
        return;
    }
    const auto &v = sample->value;
    owner->setProperty("PackTemperatureCentiC", uint64_t(int64_t(v[PbmTemperature])), 64);
    // PbmCurrent is positive on discharge. HID reports net current into the battery.
    owner->setProperty("NetChargeCurrentUA", uint64_t(-int64_t(v[PbmCurrent])), 64);
    owner->setProperty("PackVoltageUV", uint32_t(v[PbmVoltage]), 32);
}
}
