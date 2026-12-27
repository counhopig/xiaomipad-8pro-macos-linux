// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750HidSensor.h>

SM8750_HID_SENSOR_SERVICE(Sm8750ThermalHidService)

namespace sm8750thermal {
inline constexpr sm8750_hid::Sensor kThermalHidSensors[] = {
    {"eACC MTR Temp Sensor0", "cpu0-temp-deci-c", sm8750_hid::kTemperature, 10},
    {"pACC MTR Temp Sensor0", "cpu1-temp-deci-c", sm8750_hid::kTemperature, 10},
    {"GPU MTR Temp Sensor0", "gpu-temp-deci-c", sm8750_hid::kTemperature, 10},
};

// TSENS temperatures are signed 12-bit values. No sample lies below -2048.
inline constexpr int kNoTsensSample = -2049;
// Keep the policy peak across read failures. Only a fresh sample may be published.
inline bool updateThermalPeak(IOService *owner, unsigned cluster, int sample, int &policyPeak) {
    if (sample == kNoTsensSample) {
        owner->removeProperty(kThermalHidSensors[cluster].key);
        return false;
    }
    policyPeak = sample;
    return true;
}
}
