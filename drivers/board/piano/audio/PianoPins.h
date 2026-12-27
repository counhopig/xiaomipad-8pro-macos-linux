// SPDX-License-Identifier: GPL-2.0-or-later
// Piano (Xiaomi Pad 8 Pro, SM8750) main TLMM pin configuration helpers for FS19xx audio:
//   - TDM pins (gpio121-124): function 1 (i2s1_sck/data0/ws/data1), 8 mA, no bias.
//   - Amplifier reset pins (gpio129/108/128/107, active low): GPIO output enabled; eGPIO-capable
//     pins (gpio107/108) are claimed for the main TLMM by setting eGPIO enable (bit 12).
//   - Software I2C bus (gpio64/65, i2c_hub_0): open-drain GPIO with pull-up, released after burst.
#pragma once
#include <stdint.h>

namespace pianoaudio {

constexpr uint32_t kCtlPull = 3u;
constexpr uint32_t kCtlPullUp = 3u;
constexpr uint32_t kCtlFunction = 0xfu << 2;
constexpr uint32_t kCtlDrive = 7u << 6;
constexpr uint32_t kCtlOe = 1u << 9;
constexpr uint32_t kCtlEgpioPresent = 1u << 11;
constexpr uint32_t kCtlEgpioEnable = 1u << 12;
// sm8750-xiaomi-piano.dts requests 2200 ohms on hub_i2c0_data_clk.
// pinctrl-sm8750.c defines PINGROUP.i2c_pull_bit alongside the normal bias.
constexpr uint32_t kCtlI2cPull = 1u << 13;
constexpr uint32_t kIoOut = 1u << 1;

constexpr unsigned kFunctionI2s1 = 1u;
constexpr unsigned kTdmDriveCode = 3u;  // (8 mA / 2) - 1

// Pin routed to island (LPI) TLMM: eGPIO present with main-TLMM enable clear.
inline bool foreign(uint32_t ctl) {
    return (ctl & kCtlEgpioPresent) != 0 && (ctl & kCtlEgpioEnable) == 0;
}

inline uint32_t tdmCtl(uint32_t found) {
    return (found & ~(kCtlPull | kCtlFunction | kCtlDrive | kCtlOe)) |
           (kFunctionI2s1 << 2) | (kTdmDriveCode << 6);
}

inline uint32_t resetCtl(uint32_t found) {
    uint32_t v = (found & ~(kCtlFunction | kCtlOe)) | kCtlOe;
    if (found & kCtlEgpioPresent) {
        v |= kCtlEgpioEnable;
    }
    return v;
}

inline uint32_t resetIo(bool release) {
    return release ? kIoOut : 0u;
}

inline uint32_t i2cCtl(uint32_t found, bool low) {
    return (found & ~(kCtlFunction | kCtlOe | kCtlPull)) | kCtlPullUp | kCtlI2cPull |
           (low ? kCtlOe : 0u);
}

}  // namespace pianoaudio
